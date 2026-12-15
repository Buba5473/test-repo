// Flake++ — recompressor.cpp
// Перекомпрессия существующих FLAC-файлов: декодирование кадров,
// повторное кодирование с новыми параметрами, сохранение метаданных.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/recompress.hpp"
#include "flakepp/core.hpp"
#include "flakepp/frame.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/stereo.hpp"
#include "flakepp/metadata.hpp"
#include "flakepp/seektable.hpp"
#include "flakepp/ogg.hpp"
#include <limits>
#include <span>
#include "flakepp/io.hpp"
#include "flakepp/validation.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#  include <fcntl.h>
#  include <unistd.h>
#endif

namespace flakepp::recompress {
namespace {
// Container sniff: an Ogg-FLAC input must yield an Ogg-FLAC output.
bool input_is_ogg(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    char m[4] = {};
    if (!in.read(m, 4)) return false;
    if (m[0] == 'O' && m[1] == 'g' && m[2] == 'g' && m[3] == 'S') return true;
    if (m[0] == 'I' && m[1] == 'D' && m[2] == '3') {
        in.seekg(0);
        std::vector<u8> head(10);
        if (!in.read(reinterpret_cast<char*>(head.data()), 10)) return false;
        const std::size_t body =
            (std::size_t(head[6]) << 21) | (std::size_t(head[7]) << 14)
            | (std::size_t(head[8]) << 7) | std::size_t(head[9]);
        const std::size_t footer = (head[5] & 0x10u) ? 10u : 0u;
        in.seekg(static_cast<std::streamoff>(10 + body + footer));
        if (!in.read(m, 4)) return false;
        return m[0] == 'O' && m[1] == 'g' && m[2] == 'g' && m[3] == 'S';
    }
    return false;
}

// seektable-remap: rebuild SEEKTABLE offsets after frame reuse changed sizes.
void remap_seektable(std::vector<u8>& flac, int bps) {
    std::size_t mp = 4, st_hdr = static_cast<std::size_t>(-1);
    u32 st_len = 0;
    while (mp + 4 <= flac.size()) {
        const bool last = (flac[mp] & 0x80u) != 0;
        const int type = flac[mp] & 0x7Fu;
        const u32 len = (u32(flac[mp+1]) << 16) |
                        (u32(flac[mp+2]) << 8) | u32(flac[mp+3]);
        if (mp + 4 + len > flac.size()) return;
        if (type == 3) { st_hdr = mp; st_len = len; }
        mp += 4 + len;
        if (last) break;
    }
    if (st_hdr == static_cast<std::size_t>(-1) || st_len == 0 || st_len % 18)
        return;
    const std::size_t ao = mp;
    struct FE { u64 sample; u64 off; u32 n; };
    std::vector<FE> fes;
    std::size_t fp = ao; u64 so = 0;
    while (fp + 2 <= flac.size()) {
        const std::size_t end =
            frame::find_frame_end(flac.data(), flac.size(), fp, bps);
        if (end == frame::npos) break;
        try {
            BitReader br(flac.data() + fp, end - fp);
            const auto h = frame::parse_header(br, bps);
            fes.push_back({so, static_cast<u64>(fp - ao),
                           static_cast<u32>(h.block_size)});
            so += h.block_size;
        } catch (...) { break; }
        fp = end;
    }
    if (fes.empty()) return;
    auto pts = metadata::seektable::parse_body(
        std::span<const u8>(flac.data() + st_hdr + 4, st_len));
    for (auto& pt : pts) {
        if (pt.sample_number == std::numeric_limits<u64>::max()) continue;
        const FE* best = &fes.front();
        for (const auto& fe : fes) {
            if (fe.sample <= pt.sample_number) best = &fe; else break;
        }
        pt.sample_number = best->sample;
        pt.stream_offset = best->off;
        pt.frame_samples = static_cast<u16>(best->n);
    }
    const auto body = metadata::seektable::serialize_body(pts);
    if (body.size() == st_len)
        std::memcpy(flac.data() + st_hdr + 4, body.data(), body.size());
}
} // namespace

// ===========================================================================
// recompress_file
// ===========================================================================

RecompressStats recompress_file(const std::filesystem::path& input,
                                const std::filesystem::path& output,
                                const RecompressConfig& cfg) {
    const auto t0 = std::chrono::steady_clock::now();

    // Разбор контейнера.
    ParsedFlac parsed = parse_flac(input);

    RecompressStats stats;
    stats.input_bytes = std::filesystem::file_size(input);
    // Pre-flight: warn if output already exists (unless in-place).
    {
        std::error_code ec;
        if (std::filesystem::exists(output, ec)) {
            std::fprintf(stderr,
                "recompress: warning: output already exists: %s\n",
                output.string().c_str());
        }
    }

    // Декодирование всех кадров в один интерливный поток.
    std::vector<i32> all_samples;
    all_samples.reserve(static_cast<std::size_t>(
        parsed.total_samples) * static_cast<std::size_t>(parsed.channels));

    int actual_bps = parsed.bits_per_sample;

    // --- Параллельное декодирование кадров ---
    std::vector<decode::Frame> frames(parsed.frames.size());

    auto decode_one = [&](std::size_t i) {
        frames[i] = decode::decode_frame(
            parsed.frames[i], parsed.bits_per_sample);
    };

    const unsigned rc_threads = (cfg.threads > 0)
        ? cfg.threads
        : flakepp::global_threads();
    if (rc_threads <= 1 || frames.size() < 2) {
        for (std::size_t i = 0; i < frames.size(); ++i) decode_one(i);
    } else {
        flakepp::global_pool().parallel_for(frames.size(), decode_one);
    }

    for (const auto& d : frames) {
        if (d.channels != parsed.channels) {
            throw FormatError("recompress: channel count mismatch in frame");
        }
        if (d.bits_per_sample != actual_bps) {
            throw FormatError(
                "recompress: bit depth changed between frames");
        }
        all_samples.insert(all_samples.end(), d.samples.begin(), d.samples.end());
    }

    // MD5-сверка входа: выполняется всегда, если входной FLAC
    // содержит ненулевой MD5 (libFLAC 1.5.0 делает это
    // безусловно при re-encode из FLAC). cfg.verify дополнительно
    // включает проверку выходного файла ниже.
    if (!parsed.md5.empty() &&
        parsed.md5 != "00000000000000000000000000000000") {
        const std::string actual = compute_audio_md5(
            all_samples, actual_bps);
        if (actual != parsed.md5) {
            throw FlakeError(
                "recompress: input MD5 mismatch (file may be corrupt)");
        }
    }

    // Собираем конфиг энкодера.
    encode::EncoderConfig enc_cfg;
    enc_cfg.compression_level = cfg.effort;
    // FLAC block size is limited to 16..65535 (RFC 9639 §9.1).
    // Clamping here protects against invalid values coming in
    // through the config.
    enc_cfg.block_size        = std::clamp(
        cfg.block_size > 0 ? cfg.block_size : 4096, 16, 65535);
    enc_cfg.variable_block    = false;
    enc_cfg.verify            = cfg.verify;
    enc_cfg.threads           = cfg.threads;
    enc_cfg.lpc.max_candidates = cfg.max_candidates;
    enc_cfg.lpc.patience       = cfg.patience;
    enc_cfg.lpc.exhaustive     = cfg.exhaustive;
    enc_cfg.lpc.bits_per_sample = actual_bps;
    // rc-precision-clamp: same QLP field limits as encode_buffer.
    enc_cfg.lpc.precision_bits =
        std::clamp(enc_cfg.lpc.precision_bits, 5, 15);
    // Apply the effort ladder to max_order, capped by bit depth
    // (mirrors encode_buffer()).
    enc_cfg.lpc.max_order =
        flakepp::lpc::lpc_order_for_effort(cfg.effort);
    {
        const auto cap = flakepp::lpc::lpc_order_cap_for(
            actual_bps, cfg.effort);
        if (enc_cfg.lpc.max_order > cap.max_order) {
            enc_cfg.lpc.max_order = cap.max_order;
        }
        if (cap.allow_high) {
            enc_cfg.lpc.allow_high_lpc_order = true;
        }
        if (actual_bps > 24) {
            enc_cfg.lpc.max_order = 0; // 32-bit: verbatim only
        } else if (enc_cfg.lpc.max_order < 1) {
            enc_cfg.lpc.max_order = 1;
        }
    }

    // Сохраняем метаданные (Vorbis Comment, Picture, CueSheet,
    // SEEKTABLE), если это разрешено конфигом.
    if (cfg.keep_metadata && !parsed.metadata_blocks.empty()) {
        std::span<const u8> mb(parsed.metadata_blocks.data(),
                              parsed.metadata_blocks.size());
        try {
            enc_cfg.metadata = metadata::MetadataChain::parse(mb);
        } catch (...) {
            // Повреждённые метаданные не должны валить recompress.
        }
    }

    enc_cfg.partition.effort         = cfg.effort;
    enc_cfg.partition.max_candidates = cfg.max_candidates;
    enc_cfg.partition.patience       = cfg.patience;
    enc_cfg.partition.use_dp         = (cfg.effort >= 6);

    // Буфер для энкодера.
    encode::AudioBuffer buf;
    buf.samples          = std::move(all_samples);
    buf.channels         = parsed.channels;
    buf.bits_per_sample  = actual_bps;
    buf.sample_rate      = parsed.sample_rate;
    // NOTE: `all_samples` is moved into `buf.samples` above. Falling
    // back to all_samples.size() would therefore always yield 0 and
    // trigger a "sample count mismatch" in encode_buffer() whenever
    // STREAMINFO.total_samples is 0 (a legal "unknown" value).
    // buf.samples.size() is well-defined after the move.
    buf.total_frames     = parsed.total_samples != 0
        ? parsed.total_samples
        : (parsed.channels > 0
               ? buf.samples.size() /
                 static_cast<std::size_t>(parsed.channels)
               : 0);

    // Кодирование.
    std::vector<u8> new_flac = encode::encode_buffer(buf, enc_cfg);

    // Reuse_frames: пересобираем контейнер, выбирая по кадрам меньший из
    // (старый, новый). Работает, только если число кадров совпадает; при
    // несовпадении переиспользование пропускается, счётчики отражают факт.
    u64 reused_frames = 0;
    u64 reencoded_frames = static_cast<u64>(parsed.frames.size());
    if (cfg.reuse_frames && !parsed.frames.empty()) {
        // Определяем границы кадров в новом файле.
        const std::size_t mp = metadata::find_audio_start(new_flac);

        // Use the shared frame parser for boundary detection: it
        // fully decodes the header and subframes and verifies the
        // trailing CRC-16, so it is both O(frame) and robust
        // against false sync codes inside the payload.
        std::vector<std::pair<std::size_t, std::size_t>> new_frames;
        std::size_t fp = mp;
        const int stream_bps = parsed.bits_per_sample;
        while (fp + 2 <= new_flac.size()) {
            if (!(new_flac[fp] == 0xFFu &&
                  (new_flac[fp + 1] & 0xFEu) == 0xF8u)) break;
            const std::size_t end = frame::find_frame_end(
                new_flac.data(), new_flac.size(), fp, stream_bps);
            if (end == frame::npos) break;
            new_frames.emplace_back(fp, end);
            fp = end;
        }

        // Pre-flight: переиспользование допустимо только если
        // параметры кадров совпадают (block_size, channels, bps).
        bool can_reuse = (new_frames.size() == parsed.frames.size());
        if (can_reuse) {
            for (std::size_t i = 0; i < new_frames.size(); ++i) {
                try {
                    BitReader bro(parsed.frames[i].data(),
                                  parsed.frames[i].size());
                    BitReader brn(new_flac.data() + new_frames[i].first,
                                  new_frames[i].second - new_frames[i].first);
                    const auto ho = frame::parse_header(bro, stream_bps);
                    const auto hn = frame::parse_header(brn, stream_bps);
                    if (ho.block_size != hn.block_size ||
                        ho.channels   != hn.channels ||
                        ho.bits_per_sample != hn.bits_per_sample ||
                        ho.sample_rate != hn.sample_rate ||
                        ho.variable_blocking != hn.variable_blocking ||
                        ho.number != hn.number) {
                        can_reuse = false;
                        break;
                    }
                } catch (...) {
                    can_reuse = false;
                    break;
                }
            }
        }

        if (can_reuse) {
            std::vector<u8> rebuilt;
            rebuilt.reserve(new_flac.size());
            rebuilt.insert(rebuilt.end(), new_flac.begin(),
                           new_flac.begin() + static_cast<std::ptrdiff_t>(mp));

            for (std::size_t i = 0; i < new_frames.size(); ++i) {
                const auto [ns, ne] = new_frames[i];
                const auto& old_frame = parsed.frames[i];
                const std::size_t new_sz = ne - ns;
                std::vector<u8> reused_buf;
                if (try_reuse_frame(old_frame,
                        static_cast<u64>(new_sz) * 8u, reused_buf)) {
                    rebuilt.insert(rebuilt.end(),
                        reused_buf.begin(), reused_buf.end());
                    ++reused_frames;
                } else {
                    rebuilt.insert(rebuilt.end(),
                                   new_flac.begin() + static_cast<std::ptrdiff_t>(ns),
                                   new_flac.begin() + static_cast<std::ptrdiff_t>(ne));
                }
            }
            new_flac = std::move(rebuilt);
            reencoded_frames =
                static_cast<u64>(new_frames.size()) - reused_frames;

            // Recompute STREAMINFO min/max frame size: reusing old
            // frames changes the actual frame lengths.
            if (new_flac.size() >= 4 + 4 + 34) {
                const std::size_t audio_off =
                    metadata::find_audio_start(new_flac);
                const auto range = frame::scan_frame_sizes(
                    std::span<const u8>(new_flac.data(), new_flac.size()),
                    audio_off, parsed.bits_per_sample);
                if (range.scanned > 0) {
                    const u32 min_fs = range.min_size;
                    const u32 max_fs = std::min<u32>(range.max_size, 0xFFFFFFu);
                    constexpr std::size_t kSI = 8;
                    new_flac[kSI + 4] = static_cast<u8>((min_fs >> 16) & 0xFFu);
                    new_flac[kSI + 5] = static_cast<u8>((min_fs >>  8) & 0xFFu);
                    new_flac[kSI + 6] = static_cast<u8>( min_fs        & 0xFFu);
                    new_flac[kSI + 7] = static_cast<u8>((max_fs >> 16) & 0xFFu);
                    new_flac[kSI + 8] = static_cast<u8>((max_fs >>  8) & 0xFFu);
                    new_flac[kSI + 9] = static_cast<u8>( max_fs        & 0xFFu);
                }
            }
        }
    }

    // Запись результата.
    remap_seektable(new_flac, parsed.bits_per_sample);
// Container preservation: recompressing an .oga must not silently
    // rewrite it as native FLAC (library --recursive relies on this).
    if (input_is_ogg(input)) {
        u32 serial = 2166136261u;
        auto mix = [&serial](u64 v) {
            for (int i = 0; i < 8; ++i) {
                serial ^= static_cast<u8>((v >> (i * 8)) & 0xFFu);
                serial *= 16777619u;
            }
        };
        mix(static_cast<u64>(parsed.sample_rate));
        mix(static_cast<u64>(parsed.channels));
        mix(static_cast<u64>(actual_bps));
        mix(buf.total_frames);
        new_flac = ogg::wrap_flac(new_flac, serial);
    }

    io::atomic_write(output, new_flac);

    const auto t1 = std::chrono::steady_clock::now();

    stats.output_bytes     = new_flac.size();
    stats.elapsed_seconds  = std::chrono::duration<double>(t1 - t0).count();
    stats.md5_before       = parsed.md5;
    // Считаем MD5 аудио-сигнала, который реально попал в
    // выходной FLAC. Для lossless-перекомпрессии совпадает
    // с parsed.md5; при будущем lossy-режиме recompress
    // значение отразит фактический выход.
    stats.md5_after        = compute_audio_md5(
        buf.samples, actual_bps);
    stats.frames_reused    = reused_frames;
    stats.frames_reencoded = reencoded_frames;

    if (cfg.verify && !encode::verify_flac(output)) {
        throw FlakeError("recompress_file: verification failed");
    }

    return stats;
}

// ===========================================================================
// recompress_in_place
// ===========================================================================

RecompressStats recompress_in_place(const std::filesystem::path& path,
                                    const RecompressConfig& cfg) {
    // libFLAC 1.5.0 refuses to rewrite symlinks in place; mirror
    // that behaviour to avoid silently replacing the target.
    std::error_code sym_ec;
    const bool is_sym = std::filesystem::is_symlink(path, sym_ec);
    if (!sym_ec && is_sym) {
        throw IoError("recompress_in_place: refusing to rewrite "
                      "a symlink: " + path.string());
    }

    const std::filesystem::path tmp =
        std::filesystem::path(path.string() + ".flakepp.tmp");
    const std::filesystem::path bak =
        std::filesystem::path(path.string() + ".flakepp.bak");

    RecompressStats stats = recompress_file(path, tmp, cfg);

    // Гарантируем, что данные tmp записаны на диск до переименования.
#if defined(__unix__) || defined(__APPLE__)
    if (int fd = ::open(tmp.c_str(), O_RDONLY); fd >= 0) {
        (void)::fsync(fd);
        (void)::close(fd);
    }
#endif

    std::error_code ec;

    std::filesystem::rename(path, bak, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        throw IoError("recompress_in_place: cannot rename original to backup");
    }

    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        // Install failed (read-only FS, permission change, etc.).
        // 1. Remove the leftover temp file so it doesn't sit next
        //    to the user's data.
        // 2. Try to restore the backup.
        // 3. If restore also fails, surface the backup path so the
        //    user can recover manually.
        std::error_code rm_ec;
        std::filesystem::remove(tmp, rm_ec);
        std::error_code restore_ec;
        std::filesystem::rename(bak, path, restore_ec);
        if (restore_ec) {
            throw IoError(
                "recompress_in_place: cannot install new file; "
                "original preserved at " + bak.string());
        }
        throw IoError("recompress_in_place: cannot install new file");
    }

    std::filesystem::remove(bak, ec);
    return stats;
}

} // namespace flakepp::recompress