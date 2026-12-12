// Flake++ — flac_parser.cpp
// Разбор контейнера FLAC: маркер, метаданные, границы кадров.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/recompress.hpp"
#include "flakepp/core.hpp"
#include "flakepp/frame.hpp"
#include "flakepp/ogg.hpp"
#include "flakepp/metadata.hpp"

#include <cstring>
#include <fstream>
#include <vector>
#include "flakepp/io.hpp"

namespace flakepp::recompress {

namespace {

std::vector<u8> read_all(const std::filesystem::path& path) {
    return flakepp::io::read_all(path);
}

} // namespace

// ---------------------------------------------------------------------------
// parse_flac
// ---------------------------------------------------------------------------

ParsedFlac parse_flac(const std::filesystem::path& path) {
    std::vector<u8> data = read_all(path);
    if (data.size() < 4) throw FormatError("parse_flac: file too small");

    // Skip an ID3v2 prefix if present (non-standard but common).
    const std::size_t id3_len = metadata::skip_id3v2(data);
    if (id3_len > 0) {
        data.erase(data.begin(),
                   data.begin() +
                       static_cast<std::ptrdiff_t>(id3_len));
        if (data.size() < 4) {
            throw FormatError(
                "parse_flac: file too small after ID3v2");
        }
    }

    // Ogg-обёртка?
    if (data[0] == 'O' && data[1] == 'g' && data[2] == 'g' && data[3] == 'S') {
        // Use the chained-aware unwrapper so single-link files work
        // unchanged and multi-link chained files get a clear error
        // instead of silently producing garbage.
        ogg::ChainedInfo info;
        auto unwrapped = ogg::unwrap_flac_chained(data, &info);
        if (info.links.empty()) {
            throw FormatError("parse_flac: failed to unwrap Ogg FLAC");
        }
        if (info.links.size() > 1) {
            throw FormatError(
                "parse_flac: multi-link chained Ogg FLAC is not "
                "supported for recompression");
        }
        data = std::move(unwrapped);
    }

    if (std::memcmp(data.data(), "fLaC", 4) != 0) {
        throw FormatError("parse_flac: not a FLAC file");
    }

    ParsedFlac out;

    // --- Метаданные ---
    metadata::BlockWalk walk;
    try {
        walk = metadata::walk_metadata(data);
    } catch (const FormatError& e) {
        throw FormatError(std::string("parse_flac: ") + e.what());
    }
    if (walk.found_streaminfo && walk.streaminfo_body_len >= 34) {
        out.block_count = walk.block_count;
        const auto si = metadata::StreamInfo::parse(
            std::span<const u8>(data.data() + walk.streaminfo_body_pos,
                                walk.streaminfo_body_len));
        out.channels        = si.channels;
        out.sample_rate     = si.sample_rate;
        out.bits_per_sample = si.bits_per_sample;
        out.total_samples   = si.total_samples;
        out.md5 = flakepp::Md5::to_hex(si.md5);
    }
    // Save all metadata blocks (including headers) verbatim.
    out.metadata_blocks.assign(
        data.begin() + 4,
        data.begin() + static_cast<std::ptrdiff_t>(walk.audio_start));

    std::size_t pos = walk.audio_start;

    // --- Кадры ---
    // Границы кадров определяет общий парсер flakepp::frame::find_frame_end:
    // он полностью разбирает заголовок и сабфреймы и проверяет CRC-16,
    // что делает его устойчивым к ложным sync-кодам внутри данных кадра.
    // После разбора метаданных нам известна разрядность out.bits_per_sample,
    // необходимая для корректного парсинга заголовков.
    while (pos < data.size()) {
        if (pos + 2 > data.size()) break;
        if (!(data[pos] == 0xFFu &&
              (data[pos + 1] & 0xFEu) == 0xF8u)) {
            ++pos;
            continue;
        }
        const std::size_t end = flakepp::frame::find_frame_end(
            data.data(), data.size(), pos, out.bits_per_sample);
        if (end == flakepp::frame::npos) {
            // Не удалось разобрать кадр — трактуем остаток как
            // последний кадр (best-effort). В корректном файле это
            // не происходит.
            out.frames.emplace_back(
                data.begin() + static_cast<std::ptrdiff_t>(pos),
                data.end());
            break;
        }
        out.frames.emplace_back(
            data.begin() + static_cast<std::ptrdiff_t>(pos),
            data.begin() + static_cast<std::ptrdiff_t>(end));
        pos = end;
    }

    return out;
}

// ---------------------------------------------------------------------------
// find_total_samples
// ---------------------------------------------------------------------------
u64 find_total_samples(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw IoError("find_total_samples: cannot open "
                           + path.string());
    // Skip an ID3v2 prefix if present (10-byte header +
    // syncsafe body size + optional 10-byte footer).
    std::streamoff id3_skip = 0;
    {
        u8 id3[10] = {};
        if (!in.read(reinterpret_cast<char*>(id3), 10)) {
            throw FormatError(
                "find_total_samples: file too small");
        }
        if (id3[0] == 'I' && id3[1] == 'D' && id3[2] == '3') {
            const std::size_t body =
                (std::size_t(id3[6]) << 21)
              | (std::size_t(id3[7]) << 14)
              | (std::size_t(id3[8]) <<  7)
              |  std::size_t(id3[9]);
            const std::size_t footer = (id3[5] & 0x10) ? 10 : 0;
            id3_skip = static_cast<std::streamoff>(
                10 + body + footer);
        }
        in.clear();
        in.seekg(id3_skip);
    }

    char magic[4] = {};
    if (!in.read(magic, 4)) {
        throw FormatError("find_total_samples: file too small");
    }

    // Ogg-FLAC: delegate to the page-level walker, which sums
    // the granule of the last page of every logical link.
    if (std::memcmp(magic, "OggS", 4) == 0) {
        in.seekg(0, std::ios::end);
        const auto sz = in.tellg();
        in.seekg(0, std::ios::beg);
        std::vector<u8> data(static_cast<std::size_t>(sz));
        if (!in.read(reinterpret_cast<char*>(data.data()),
                     static_cast<std::streamsize>(data.size()))) {
            throw IoError("find_total_samples: read failed");
        }
        return ogg::find_total_samples_ogg(data);
    }

    if (std::memcmp(magic, "fLaC", 4) != 0) {
        throw FormatError("find_total_samples: not a FLAC file");
    }

    // Native FLAC: read the 4-byte metadata header and the 34-byte
    // STREAMINFO body directly. total_samples lives in the low
    // nibble of byte 13 and the four following big-endian bytes.
    in.seekg(id3_skip + 4);
    u8 hdr[4];
    if (!in.read(reinterpret_cast<char*>(hdr), 4)) {
        throw FormatError("find_total_samples: truncated header");
    }
    const int type = hdr[0] & 0x7Fu;
    const u32 len = (static_cast<u32>(hdr[1]) << 16)
                  | (static_cast<u32>(hdr[2]) << 8)
                  |  static_cast<u32>(hdr[3]);
    if (type != 0 || len < 34) {
        throw FormatError("find_total_samples: first block is not STREAMINFO");
    }
    u8 body[34];
    if (!in.read(reinterpret_cast<char*>(body), 34)) {
        throw FormatError("find_total_samples: truncated STREAMINFO");
    }
    return metadata::StreamInfo::parse(std::span<const u8>(body, 34))
        .total_samples;
}

// ---------------------------------------------------------------------------
// try_reuse_frame
// ---------------------------------------------------------------------------
//
// Переиспользует существующий кадр, если он не длиннее нового.
// Возвращает true и заполняет out, если кадр взят из existing.
bool try_reuse_frame(const std::vector<u8>& existing,
                     u64 new_bits,
                     std::vector<u8>& out) {
    const u64 existing_bits = static_cast<u64>(existing.size()) * 8ull;
    if (existing_bits <= new_bits) {
        out = existing;
        return true;
    }
    return false;
}

} // namespace flakepp::recompress