// Flake++ — ogg.cpp
// Ogg-FLAC writer + reader. SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/ogg.hpp"
#include "flakepp/frame.hpp"
#include "flakepp/metadata.hpp"
#include "flakepp/bytes.hpp"

#include <algorithm>
#include <cstring>
#include <random>
#include <optional>

namespace flakepp::ogg {

namespace {

constexpr std::size_t kHeaderSize = 27;
constexpr std::size_t kMaxSegments = 255;

// Parsed page header (everything except the payload).
struct PageInfo {
    u8 header_type = 0;
    u64 granule = 0;
    u32 serial = 0;
    u32 seqno = 0;
    u8 nseg = 0;
    std::size_t total_size = 0;
};

std::optional<PageInfo> peek_page(std::span<const u8> data,
                                    std::size_t pos) {
    if (pos + kHeaderSize > data.size()) return std::nullopt;
    if (std::memcmp(data.data() + pos, "OggS", 4) != 0) {
        return std::nullopt;
    }
    const u8 nseg = data[pos + 26];
    if (pos + kHeaderSize + nseg > data.size()) return std::nullopt;
    std::size_t body = 0;
    for (u8 i = 0; i < nseg; ++i) {
        body += data[pos + kHeaderSize + i];
    }
    const std::size_t total = kHeaderSize + nseg + body;
    if (pos + total > data.size()) return std::nullopt;
    PageInfo info;
    info.header_type = data[pos + 5];
    info.granule = bytes::rd_le64(data.data() + pos + 6);
    info.serial = bytes::rd_le32(data.data() + pos + 14);
    info.seqno = bytes::rd_le32(data.data() + pos + 18);
    info.nseg = nseg;
    info.total_size = total;
    return info;
}



// A single logical Ogg stream (one link in a chained file).
struct OggLink {
    u32 serial = 0;
    std::vector<u8> bytes;    // raw Ogg pages for this link
    u64 total_samples = 0;    // granule of the final page
};

// Split a (possibly chained or multiplexed) Ogg byte stream into
// logical links. Pages of the same logical stream share a 32-bit
// serial number; the order of appearance defines link order.
std::vector<OggLink> split_links(std::span<const u8> ogg_stream) {
    std::vector<OggLink> links;
    std::size_t pos = 0;
    while (auto info = peek_page(ogg_stream, pos)) {
        const bool is_bos = (info->header_type & 0x02) != 0;
        auto it = std::find_if(
            links.begin(), links.end(),
            [info](const OggLink& l) { return l.serial == info->serial; });
        // A new BOS page always starts a new link, even
        // if the serial number matches an existing link:
        // chained Ogg streams may legally reuse serials
        // across links.
        if (is_bos || it == links.end()) {
            links.push_back(OggLink{info->serial, {}, 0});
            it = std::prev(links.end());
        }
        it->bytes.insert(
            it->bytes.end(),
            ogg_stream.begin() + static_cast<std::ptrdiff_t>(pos),
            ogg_stream.begin() + static_cast<std::ptrdiff_t>(pos + info->total_size));
        it->total_samples = info->granule;
        pos += info->total_size;
    }
    return links;
}

} // namespace

u32 crc32(std::span<const u8> data) {
    // Полином 0x04C11DB7, init 0, no reflect, no final xor.
    u32 crc = 0;
    for (u8 b : data) {
        crc ^= static_cast<u32>(b) << 24;
        for (int i = 0; i < 8; ++i) {
            crc = (crc & 0x80000000u)
                    ? (crc << 1) ^ 0x04C11DB7u
                    : (crc << 1);
        }
    }
    return crc;
}

std::vector<u8> write_page(const Page& p, bool packet_continues) {
    std::vector<u8> out;
    out.reserve(kHeaderSize + kMaxSegments + p.body.size());
    out.push_back('O'); out.push_back('g'); out.push_back('g'); out.push_back('S');
    out.push_back(0);            // version
    out.push_back(p.header_type);
    bytes::append_le64(out, p.granule);
    bytes::append_le32(out, p.serial);
    bytes::append_le32(out, p.seqno);
    const std::size_t crc_pos = out.size();
    bytes::append_le32(out, 0);             // CRC placeholder

    // Разбиваем body на сегменты по 255 байт.
    // Если body.size() кратно 255, добавляем финальный сегмент [0],
    // чтобы читатель понял, что пакет завершён на этой странице
    // (сегмент 255 означает «продолжение следует»).
    const std::size_t body_size = p.body.size();
    std::size_t nseg;
if (packet_continues) {
    // Continuation page: every segment is 255 (last segment 255
    // means "packet continues on the next page"); no terminating
    // zero segment is emitted (RFC 3533).
    if (body_size == 0 || body_size % 255 != 0) {
        throw FormatError(
            "ogg: continued page body must be a positive "
            "multiple of 255");
    }
    nseg = body_size / 255;
} else if (body_size == 0) {
    nseg = 1;   // пустой пакет — сегмент [0]
} else {
    nseg = (body_size + 254) / 255;
    if (body_size % 255 == 0) nseg += 1;
}
    if (nseg > kMaxSegments) {
        // RFC 3533 allows a packet to span multiple pages. The
        // current writer emits one packet per page, so metadata
        // blocks or audio frames larger than 255*255-1 bytes
        // cannot be represented. Fail with an actionable message.
        throw FormatError(
            "ogg: packet exceeds the single-page limit (255*255-1 bytes). "
            "Attach a smaller picture, reduce block size, or use native FLAC.");
    }
    out.push_back(static_cast<u8>(nseg));
    std::size_t remaining = body_size;
    for (std::size_t i = 0; i < nseg; ++i) {
        const std::size_t sz = (remaining >= 255) ? 255 : remaining;
        out.push_back(static_cast<u8>(sz));
        remaining -= sz;
    }
    out.insert(out.end(), p.body.begin(), p.body.end());

    // CRC считается по всей странице с обнулённым CRC-полем.
    const u32 c = crc32(out);
    out[crc_pos + 0] = static_cast<u8>( c        & 0xFF);
    out[crc_pos + 1] = static_cast<u8>((c >>  8) & 0xFF);
    out[crc_pos + 2] = static_cast<u8>((c >> 16) & 0xFF);
    out[crc_pos + 3] = static_cast<u8>((c >> 24) & 0xFF);
    return out;
}

// Emit one logical packet as one or more Ogg pages (RFC 3533).
// Continuation pages carry header_type 0x01; granule/EOS belong
// to the page that completes the packet.
static void append_packet(std::vector<u8>& out, std::span<const u8> body,
                          u32 serial, u32& seq, u64 granule, bool eos) {
    // Non-final pages carry 255*255 bytes: 255 segments of 255,
// last segment 255 => "packet continues on next page".
// The final page carries the remainder with the normal
// terminating-segment rule (RFC 3533).
constexpr std::size_t kFullPage = 255 * 255;
std::size_t off = 0;
bool first = true;
do {
    const std::size_t remaining = body.size() - off;
    const bool last = (remaining < kFullPage);
    const std::size_t take = last ? remaining : kFullPage;
    Page pg;
    pg.header_type = first ? 0x00 : 0x01;
    if (last && eos) pg.header_type |= 0x04;
    pg.serial = serial;
    pg.seqno = seq++;
    pg.granule = last ? granule : static_cast<u64>(-1);
    pg.body.assign(body.begin() + static_cast<std::ptrdiff_t>(off),
                   body.begin() + static_cast<std::ptrdiff_t>(off + take));
    auto bytes = write_page(pg, /*packet_continues=*/!last);
    out.insert(out.end(), bytes.begin(), bytes.end());
    off += take;
    first = false;
} while (off < body.size());
// Exact multiple of kFullPage: the loop ended on a continued
// page; emit an empty terminating page so the packet completes.
if (!body.empty() && body.size() % kFullPage == 0) {
    Page pg;
    pg.header_type = 0x01 | (eos ? 0x04 : 0x00);
    pg.serial = serial;
    pg.seqno = seq++;
    pg.granule = granule;
    auto bytes = write_page(pg);
    out.insert(out.end(), bytes.begin(), bytes.end());
}
}

u32 deterministic_serial(u64 sample_rate, u64 channels,
u64 bits_per_sample, u64 total_frames) {
u32 serial = 2166136261u;
auto mix = [&serial](u64 v) {
for (int i = 0; i < 8; ++i) {
serial ^= static_cast<u8>((v >> (i * 8)) & 0xFFu);
serial *= 16777619u;
}
};
mix(sample_rate); mix(channels); mix(bits_per_sample); mix(total_frames);
return serial;
}
std::vector<u8> wrap_flac(std::span<const u8> flac_stream, u32 serial) {
    if (flac_stream.size() < 4 ||
        std::memcmp(flac_stream.data(), "fLaC", 4) != 0) {
        throw FormatError("ogg::wrap_flac: bad FLAC marker");
    }

    // --- Парсим metadata-блоки нативного FLAC ---
    metadata::BlockWalk walk;
    try {
        walk = metadata::walk_metadata(flac_stream);
    } catch (const FormatError& e) {
        throw FormatError(std::string("ogg::wrap_flac: ") + e.what());
    }
    if (walk.blocks.empty() || walk.blocks[0].type != 0) {
        throw FormatError("ogg::wrap_flac: first block must be STREAMINFO");
    }
    if (walk.blocks[0].length != 4 + 34) {
        throw FormatError("ogg::wrap_flac: STREAMINFO length != 34");
    }
    const std::size_t audio_start = walk.audio_start;

    // Adapter kept so downstream code stays unchanged.
    struct MB { std::size_t off; std::size_t total; int type; };
    std::vector<MB> blocks;
    blocks.reserve(walk.blocks.size());
    for (const auto& b : walk.blocks) {
        blocks.push_back({b.offset, b.length, b.type});
    }


    u64 total_samples = 0;
    {
        const u8* b = flac_stream.data() + blocks[0].off + 4;
        total_samples = (static_cast<u64>(b[13] & 0x0Fu) << 32)
                      | (static_cast<u64>(b[14]) << 24)
                      | (static_cast<u64>(b[15]) << 16)
                      | (static_cast<u64>(b[16]) << 8)
                      |  static_cast<u64>(b[17]);
    }

    const u32 nheaders = static_cast<u32>(blocks.size());

    std::vector<u8> out;
    out.reserve(flac_stream.size() + 128);

    Page bos;
    bos.header_type = 0x02;
    bos.granule = 0;
    bos.serial = serial;
    bos.seqno = 0;

    bos.body.push_back(0x7F);
    bos.body.push_back('F'); bos.body.push_back('L');
    bos.body.push_back('A'); bos.body.push_back('C');
    bos.body.push_back(1);
    bos.body.push_back(0);
    bos.body.push_back(static_cast<u8>((nheaders >> 8) & 0xFF));
    bos.body.push_back(static_cast<u8>(nheaders & 0xFF));
    bos.body.push_back('f'); bos.body.push_back('L');
    bos.body.push_back('a'); bos.body.push_back('C');
    bos.body.insert(bos.body.end(),
                    flac_stream.begin() + static_cast<std::ptrdiff_t>(blocks[0].off),
                    flac_stream.begin() + static_cast<std::ptrdiff_t>(blocks[0].off + blocks[0].total));

    {
        auto bytes = write_page(bos);
        out.insert(out.end(), bytes.begin(), bytes.end());
    }

    u32 seq = 1;
    for (std::size_t i = 1; i < blocks.size(); ++i) {
        append_packet(out, std::span<const u8>(
            flac_stream.data() + blocks[i].off, blocks[i].total),
            serial, seq, 0, false);
    }

    // Определяем разрядность из STREAMINFO — она нужна
    // frame::find_frame_end для корректного парсинга заголовков.
    int stream_bps = 16;
    {
        const u8* b = flac_stream.data() + blocks[0].off + 4;
        stream_bps = ((static_cast<int>(b[12] & 0x01u) << 4)
                    | (static_cast<int>(b[13]) >> 4)) + 1;
    }

    // Each FLAC frame is one packet (RFC 5334); large frames span
    // multiple pages via append_packet. Granule = cumulative samples
    // on the page that completes each frame.
    std::size_t fp = audio_start;
    u64 granule = 0;
    bool any_frame = false;
    while (fp < flac_stream.size()) {
        const std::size_t end = frame::find_frame_end(
            flac_stream.data(), flac_stream.size(), fp, stream_bps);
        if (end == frame::npos) break;
        try {
            BitReader br(flac_stream.data() + fp, end - fp);
            const auto h = frame::parse_header(br, stream_bps);
            granule += static_cast<u64>(h.block_size);
        } catch (...) {}
        const bool is_last = (end >= flac_stream.size());
        append_packet(out, std::span<const u8>(
            flac_stream.data() + fp, end - fp),
            serial, seq, is_last ? total_samples : granule, is_last);
        any_frame = true;
        fp = end;
    }

    // Empty audio stream: the loop above never ran, so no page
    // carried the EOS flag. RFC 3533 requires the last page of a
    // logical stream to be flagged EOS, so emit an explicit
    // terminal page with granule = total_samples (0 for empty).
    if (!any_frame) {
        Page pg;
        pg.header_type = 0x04;
        pg.serial = serial;
        pg.seqno = seq++;
        pg.granule = total_samples;
        auto bytes = write_page(pg);
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    return out;
}

// Прочитать все Ogg-пакеты из потока. Учитывает продолжения
// (сегмент 255 = «packet continues on next page»).
//
// Перед обработкой каждой страницы проверяется CRC-32; несовпадение
// трактуется как повреждение контейнера и приводит к FormatError
// (libFLAC 1.5.0 ведёт себя так же).
static std::vector<std::vector<u8>> read_packets(std::span<const u8> ogg_stream) {
    std::vector<std::vector<u8>> packets;
    std::vector<u8> acc;
    std::size_t pos = 0;
    while (auto info = peek_page(ogg_stream, pos)) {
        const u32 stored_crc = bytes::rd_le32(ogg_stream.data() + pos + 22);
        std::vector<u8> page_copy(
            ogg_stream.begin() + static_cast<std::ptrdiff_t>(pos),
            ogg_stream.begin() + static_cast<std::ptrdiff_t>(pos + info->total_size));
        page_copy[22] = page_copy[23] = 0;
        page_copy[24] = page_copy[25] = 0;
        if (crc32(page_copy) != stored_crc) {
            throw FormatError("ogg::read_packets: page CRC mismatch");
        }
        const bool continued = (info->header_type & 0x01) != 0;
        if (!continued && !acc.empty()) acc.clear();
        const u8* segs = ogg_stream.data() + pos + kHeaderSize;
        std::size_t cursor = pos + kHeaderSize + info->nseg;
        for (int i = 0; i < static_cast<int>(info->nseg); ++i) {
            const std::size_t sz = segs[i];
            acc.insert(acc.end(),
                ogg_stream.begin() + static_cast<std::ptrdiff_t>(cursor),
                ogg_stream.begin() + static_cast<std::ptrdiff_t>(cursor + sz));
            cursor += sz;
            if (sz < 255) {
                packets.push_back(std::move(acc));
                acc.clear();
            }
        }
        pos += info->total_size;
    }
    return packets;
}

std::vector<u8> unwrap_flac(std::span<const u8> ogg_stream) {
    const auto packets = read_packets(ogg_stream);
    if (packets.empty()) {
        throw FormatError("ogg::unwrap: no packets");
    }

    const auto& first = packets[0];
    if (first.size() < 13 ||
        first[0] != 0x7F ||
        std::memcmp(first.data() + 1, "FLAC", 4) != 0) {
        throw FormatError("ogg::unwrap: missing FLAC signature");
    }
    const u32 nheaders = (static_cast<u32>(first[7]) << 8) | first[8];
    if (nheaders < 1) {
        throw FormatError("ogg::unwrap: nheaders == 0");
    }
    if (std::memcmp(first.data() + 9, "fLaC", 4) != 0) {
        throw FormatError("ogg::unwrap: missing fLaC signature");
    }
    if (first.size() < 13 + 4 + 34) {
        throw FormatError("ogg::unwrap: truncated STREAMINFO");
    }

    std::vector<u8> flac;
    flac.push_back('f'); flac.push_back('L');
    flac.push_back('a'); flac.push_back('C');

    // STREAMINFO: переустанавливаем last-флаг в зависимости от nheaders.
    {
        std::vector<u8> si(first.begin() + 13, first.begin() + 13 + 4 + 34);
        if (nheaders == 1) si[0] |= 0x80u;
        else               si[0] &= 0x7Fu;
        flac.insert(flac.end(), si.begin(), si.end());
    }

    for (u32 i = 1; i < nheaders; ++i) {
        if (i >= packets.size()) {
            throw FormatError("ogg::unwrap: fewer packets than nheaders");
        }
        const auto& p = packets[i];
        if (p.size() < 4) {
            throw FormatError("ogg::unwrap: truncated metadata block");
        }
        std::vector<u8> blk = p;
        if (i + 1 == nheaders) blk[0] |= 0x80u;
        else                   blk[0] &= 0x7Fu;
        flac.insert(flac.end(), blk.begin(), blk.end());
    }

    for (std::size_t i = nheaders; i < packets.size(); ++i) {
        flac.insert(flac.end(), packets[i].begin(), packets[i].end());
    }
    return flac;
}

// ---------------------------------------------------------------------------
// Chained Ogg FLAC (RFC 5334 + FLAC 1.5.0 semantics).
//
// A chained Ogg file contains multiple logical streams, each a complete
// FLAC stream, distinguished by the 32-bit serial number in the page
// header. The functions below expose chained decoding and a lightweight
// seek-to-end helper that mirrors libFLAC 1.5.0's find_total_samples().
// ---------------------------------------------------------------------------

std::vector<u8> unwrap_flac_chained(std::span<const u8> ogg_stream,
                                    ChainedInfo* out_info) {
    const auto links = split_links(ogg_stream);
    std::vector<u8> out;
    ChainedInfo info;

    for (const auto& link : links) {
        ChainedInfo::Link entry;
        entry.byte_offset = out.size();
        entry.total_samples = link.total_samples;

        std::vector<u8> flac;
        try {
            flac = unwrap_flac(std::span<const u8>(
                link.bytes.data(), link.bytes.size()));
        } catch (const FormatError&) {
            // Skip malformed links; keep the well-formed prefix.
            break;
        }
        out.insert(out.end(), flac.begin(), flac.end());
        entry.byte_length = flac.size();
        info.links.push_back(entry);
    }

    if (out_info) *out_info = std::move(info);
    return out;
}

u64 find_total_samples_ogg(std::span<const u8> ogg_stream) {
    u64 total = 0;
    for (const auto& link : split_links(ogg_stream)) {
        total += link.total_samples;
    }
    return total;
}

} // namespace flakepp::ogg