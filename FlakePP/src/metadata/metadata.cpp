// Flake++ — metadata.cpp
// Vorbis Comments, обложки, CUE-листы, padding, цепочка метаданных.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Формат блоков метаданных FLAC (по спецификации):
//   header: 1 бит last-flag, 7 бит type, 24 бита length (BE)
//   Vorbis Comment: little-endian
//   Picture, CueSheet: big-endian
//   Padding: произвольные байты (обычно нули)

#include "flakepp/metadata.hpp"
#include "flakepp/seektable.hpp"
#include "flakepp/core.hpp"
#include "flakepp/unicode.hpp"
#include "flakepp/bytes.hpp"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace flakepp::metadata {

namespace {

// ---------------------------------------------------------------------------
// Big-endian append-to-vector helpers. The fixed-position readers and
// writers live in flakepp::bytes (bytes::rd_be32, bytes::wr_be32, …);
// these variants append to a growable buffer for serialization.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Утилиты
// ---------------------------------------------------------------------------

[[nodiscard]] std::string lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        out.push_back((c >= 'A' && c <= 'Z')
                      ? static_cast<char>(c - 'A' + 'a')
                      : c);
    }
    return out;
}

void need(std::size_t have, std::size_t want, const char* what) {
    if (have < want) {
        throw FormatError(std::string("metadata: truncated ") + what);
    }
}

[[nodiscard]] std::string guess_mime(const std::filesystem::path& path) {
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".png")  return "image/png";
    if (ext == ".gif")  return "image/gif";
    return "application/octet-stream";
}

} // namespace

// ===========================================================================
// VorbisComment
// ===========================================================================

void VorbisComment::set(std::string key, std::string value) {
    value = unicode::normalize_nfc(value);
    const std::string lower = lower_ascii(key);
    for (auto& [k, v] : entries) {
        if (lower_ascii(k) == lower) {
            k = std::move(key);
            v = std::move(value);
            return;
        }
    }
    entries.emplace_back(std::move(key), std::move(value));
}

std::optional<std::string>
VorbisComment::get(std::string_view key) const {
    const std::string lower = lower_ascii(key);
    for (const auto& [k, v] : entries) {
        if (lower_ascii(k) == lower) return v;
    }
    return std::nullopt;
}

void VorbisComment::remove(std::string_view key) {
    const std::string lower = lower_ascii(key);
    entries.erase(
        std::remove_if(entries.begin(), entries.end(),
                       [&](const auto& kv) {
                           return lower_ascii(kv.first) == lower;
                       }),
        entries.end());
}

std::vector<u8> VorbisComment::serialize() const {
    std::vector<u8> out;

    bytes::append_le32(out, static_cast<u32>(vendor.size()));
    out.insert(out.end(), vendor.begin(), vendor.end());

    bytes::append_le32(out, static_cast<u32>(entries.size()));

    for (const auto& [k, v] : entries) {
        std::string s = k;
        s.push_back('=');
        s.append(v);
        bytes::append_le32(out, static_cast<u32>(s.size()));
        out.insert(out.end(), s.begin(), s.end());
    }

    return out;
}

VorbisComment VorbisComment::parse(std::span<const u8> data) {
    VorbisComment vc;
    const u8* p = data.data();
    std::size_t remaining = data.size();

    need(remaining, 4, "vendor length");
    const u32 vendor_len = bytes::rd_le32(p);
    p += 4; remaining -= 4;

    need(remaining, vendor_len, "vendor string");
    vc.vendor.assign(reinterpret_cast<const char*>(p), vendor_len);
    p += vendor_len; remaining -= vendor_len;

    need(remaining, 4, "entry count");
    const u32 count = bytes::rd_le32(p);
    p += 4; remaining -= 4;

    for (u32 i = 0; i < count; ++i) {
        need(remaining, 4, "entry length");
        const u32 len = bytes::rd_le32(p);
        p += 4; remaining -= 4;

        need(remaining, len, "entry string");
        std::string entry(reinterpret_cast<const char*>(p), len);
        p += len; remaining -= len;

        const auto eq = entry.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        vc.entries.emplace_back(
            entry.substr(0, eq),
            unicode::normalize_nfc(entry.substr(eq + 1)));
    }

    return vc;
}

// ===========================================================================
// Picture
// ===========================================================================

std::vector<u8> Picture::serialize() const {
    std::vector<u8> out;
    bytes::append_be32(out, picture_type);
    bytes::append_be32(out, static_cast<u32>(mime_type.size()));
    out.insert(out.end(), mime_type.begin(), mime_type.end());
    bytes::append_be32(out, static_cast<u32>(description.size()));
    out.insert(out.end(), description.begin(), description.end());
    bytes::append_be32(out, width);
    bytes::append_be32(out, height);
    bytes::append_be32(out, depth);
    bytes::append_be32(out, colors);
    bytes::append_be32(out, static_cast<u32>(data.size()));
    out.insert(out.end(), data.begin(), data.end());
    return out;
}

Picture Picture::parse(std::span<const u8> in) {
    Picture pic;
    const u8* p = in.data();
    std::size_t remaining = in.size();

    need(remaining, 4, "picture type");
    pic.picture_type = bytes::rd_be32(p);
    p += 4; remaining -= 4;

    need(remaining, 4, "mime length");
    const u32 mime_len = bytes::rd_be32(p);
    p += 4; remaining -= 4;

    need(remaining, mime_len, "mime string");
    pic.mime_type.assign(reinterpret_cast<const char*>(p), mime_len);
    p += mime_len; remaining -= mime_len;

    need(remaining, 4, "description length");
    const u32 desc_len = bytes::rd_be32(p);
    p += 4; remaining -= 4;

    need(remaining, desc_len, "description string");
    pic.description.assign(reinterpret_cast<const char*>(p), desc_len);
    p += desc_len; remaining -= desc_len;

    need(remaining, 20, "picture dimensions");
    pic.width  = bytes::rd_be32(p); p += 4;
    pic.height = bytes::rd_be32(p); p += 4;
    pic.depth  = bytes::rd_be32(p); p += 4;
    pic.colors = bytes::rd_be32(p); p += 4;
    const u32 data_len = bytes::rd_be32(p);
    p += 4; remaining -= 20;

    need(remaining, data_len, "picture data");
    pic.data.assign(p, p + data_len);

    return pic;
}

Picture Picture::from_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw IoError("Picture::from_file: cannot open " + path.string());
    }
    in.seekg(0, std::ios::end);
    const auto size = in.tellg();
    if (size < 0) {
        throw IoError("Picture::from_file: cannot get size of " + path.string());
    }
    in.seekg(0, std::ios::beg);

    Picture pic;
    pic.picture_type = 3; // front cover
    pic.mime_type = guess_mime(path);
    pic.data.resize(static_cast<std::size_t>(size));
    if (!in.read(reinterpret_cast<char*>(pic.data.data()),
                 static_cast<std::streamsize>(pic.data.size()))) {
        throw IoError("Picture::from_file: read failed for " + path.string());
    }
    return pic;
}

// ===========================================================================
// CueSheet
// ===========================================================================

std::vector<u8> CueSheet::serialize() const {
    if (raw.size() < 128 + 8 + 1 + 258) {
        return raw;
    }
    std::vector<u8> out = raw;
    std::fill(out.begin(), out.begin() + 128, 0);
    const std::size_t n =
        std::min<std::size_t>(media_catalog.size(), 128);
    std::copy_n(media_catalog.begin(), n, out.begin());
    for (int i = 0; i < 8; ++i) {
        out[128 + static_cast<std::size_t>(i)] =
            static_cast<u8>((lead_in_samples >> (56 - i * 8))
                            & 0xFFu);
    }
    out[136] = is_cd ? static_cast<u8>(out[136] | 0x80u)
                     : static_cast<u8>(out[136] & 0x7Fu);
    return out;
}

CueSheet CueSheet::parse(std::span<const u8> in) {
    CueSheet cs;
    cs.raw.assign(in.begin(), in.end());

    // RFC 9639 §8.7: CUESHEET body begins with
    //   media catalog number : 128 bytes, ASCII, NUL-padded
    //   lead-in samples      : 64-bit big-endian
    //   flags                : 1 bit is_cd, 7+258*8 reserved
    // The structured fields are populated for introspection.
    // serialize() rewrites them into a copy of the raw buffer,
    // so mutations survive serialization.
    if (in.size() >= 128 + 8 + 1 + 258) {
        std::size_t cat_len = 0;
        while (cat_len < 128 && in[cat_len] != 0) ++cat_len;
        cs.media_catalog.assign(
            reinterpret_cast<const char*>(in.data()), cat_len);

        u64 lead = 0;
        for (int i = 0; i < 8; ++i) {
            lead = (lead << 8) | static_cast<u64>(in[128 + i]);
        }
        cs.lead_in_samples = lead;
        cs.is_cd = (in[136] & 0x80u) != 0;
    }
    return cs;
}

// ===========================================================================
// MetadataChain
// ===========================================================================

void MetadataChain::add_vorbis(VorbisComment vc) {
    blocks_.emplace_back(BlockType::VorbisComment, vc.serialize());
}

void MetadataChain::merge_or_add_vorbis(std::string key, std::string value) {
    for (auto& [type, payload] : blocks_) {
        if (type != BlockType::VorbisComment) continue;
        VorbisComment vc = VorbisComment::parse(payload);
        vc.set(std::move(key), std::move(value));
        payload = vc.serialize();
        return;
    }
    VorbisComment vc;
    vc.set(std::move(key), std::move(value));
    blocks_.emplace_back(BlockType::VorbisComment, vc.serialize());
}

void MetadataChain::add_picture(Picture pic) {
    blocks_.emplace_back(BlockType::Picture, pic.serialize());
}

void MetadataChain::add_cue(CueSheet cue) {
    blocks_.emplace_back(BlockType::CueSheet, cue.serialize());
}

void MetadataChain::add_padding(std::size_t size) {
    std::vector<u8> zeros(size, 0);
    blocks_.emplace_back(BlockType::Padding, std::move(zeros));
}

void MetadataChain::add_raw_block(BlockType type,
                                  std::vector<u8> payload) {
    blocks_.emplace_back(type, std::move(payload));
}

std::vector<u8> MetadataChain::serialize() const {
    std::vector<u8> out;
    if (blocks_.empty()) return out;

    for (std::size_t i = 0; i < blocks_.size(); ++i) {
        const bool last = (i + 1 == blocks_.size());
        const auto& [type, payload] = blocks_[i];

        append_block_header(out, static_cast<int>(type), payload.size(), last);

        out.insert(out.end(), payload.begin(), payload.end());
    }

    return out;
}

MetadataChain MetadataChain::parse(std::span<const u8> data) {
    MetadataChain chain;
    std::size_t pos = 0;
    bool saw_last = false;
    while (pos + 4 <= data.size()) {
        auto h = read_block_header(data, pos);
        if (!h) {
            throw FormatError(
                "MetadataChain::parse: block exceeds buffer");
        }
        const u8* body = data.data() + h->header_offset + 4;
        chain.blocks_.emplace_back(
            static_cast<BlockType>(h->type),
            std::vector<u8>(body, body + h->length));
        if (h->is_last) {
            saw_last = true;
            break;
        }
    }
    if (!saw_last && data.size() >= 4) {
        throw FormatError(
            "MetadataChain::parse: missing last-metadata-block flag");
    }
    return chain;
}


// ---------------------------------------------------------------------------
// Tags — flat, case-insensitive tag map.
// ---------------------------------------------------------------------------

Tags Tags::from_vorbis_comment(const VorbisComment& vc) {
    Tags t;
    for (const auto& [k, v] : vc.entries) {
        t.set(k, v);
    }
    return t;
}

VorbisComment Tags::to_vorbis_comment() const {
    VorbisComment vc;
    vc.vendor = "flakepp";
    for (const auto& [k, v] : entries_) {
        vc.entries.emplace_back(k, v);
    }
    return vc;
}

void Tags::set(std::string key, std::string value) {
    value = unicode::normalize_nfc(value);
    const std::string lower = lower_ascii(key);
    for (auto& [k, v] : entries_) {
        if (lower_ascii(k) == lower) {
            k = std::move(key);
            v = std::move(value);
            return;
        }
    }
    entries_.emplace_back(std::move(key), std::move(value));
}

void Tags::remove(std::string_view key) {
    const std::string lower = lower_ascii(key);
    entries_.erase(
        std::remove_if(entries_.begin(), entries_.end(),
            [&](const auto& kv) {
                return lower_ascii(kv.first) == lower;
            }),
        entries_.end());
}

std::optional<std::string> Tags::get(std::string_view key) const {
    const std::string lower = lower_ascii(key);
    for (const auto& [k, v] : entries_) {
        if (lower_ascii(k) == lower) return v;
    }
    return std::nullopt;
}

bool Tags::contains(std::string_view key) const {
    return get(key).has_value();
}

// ===========================================================================
// copy_metadata
// ===========================================================================

void copy_metadata(const MetadataChain& src, MetadataChain& dst) {
    const std::vector<u8> src_bytes = src.serialize();
    if (src_bytes.empty()) return;
    const std::span<const u8> src_span(src_bytes.data(), src_bytes.size());
    std::size_t pos = 0;
    while (auto h = read_block_header(src_span, pos)) {
        if (h->type != static_cast<int>(BlockType::StreamInfo)) {
            const u8* body = src_bytes.data() + h->header_offset + 4;
            dst.add_raw_block(static_cast<BlockType>(h->type),
                              std::vector<u8>(body, body + h->length));
        }
        if (h->is_last) break;
    }
}

// ===========================================================================
// write_new_file
// ===========================================================================

u64 MetadataChain::write_new_file(const std::filesystem::path& input,
                                  const std::filesystem::path& output) const {
    std::ifstream in(input, std::ios::binary);
    if (!in) throw IoError("write_new_file: cannot open " + input.string());
    in.seekg(0, std::ios::end);
    const auto sz = in.tellg();
    if (sz < 4) throw FormatError("write_new_file: file too small");
    in.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<std::size_t>(sz));
    if (!in.read(reinterpret_cast<char*>(data.data()),
                 static_cast<std::streamsize>(data.size()))) {
        throw IoError("write_new_file: read failed for " + input.string());
    }
    if (std::memcmp(data.data(), "fLaC", 4) != 0) {
        throw FormatError("write_new_file: not a native FLAC file");
    }

    const BlockWalk walk = walk_metadata(data);
    if (walk.blocks.empty() || walk.blocks[0].type != 0) {
        throw FormatError("write_new_file: first metadata block is not STREAMINFO");
    }
    const std::size_t pos = walk.audio_start;
    std::vector<u8> streaminfo(
        data.begin() + static_cast<std::ptrdiff_t>(walk.blocks[0].offset),
        data.begin() + static_cast<std::ptrdiff_t>(walk.blocks[0].offset + walk.blocks[0].length));

    // Strip STREAMINFO from the chain: write_new_file preserves
    // the input file's canonical STREAMINFO separately, so
    // emitting a second one here would violate RFC 9639 § 8.2.
    std::vector<u8> chain_bytes;
    {
        const auto raw = serialize();
        const std::span<const u8> raw_span(raw.data(), raw.size());
        std::size_t cp = 0;
        while (auto h = read_block_header(raw_span, cp)) {
            if (h->type != 0) {
                chain_bytes.insert(chain_bytes.end(),
                    raw.begin() + static_cast<std::ptrdiff_t>(h->header_offset),
                    raw.begin() + static_cast<std::ptrdiff_t>(h->header_offset + 4 + h->length));
            }
            if (h->is_last) break;
        }
    }
    if (chain_bytes.empty()) {
        streaminfo[0] |= 0x80u;
    } else {
        streaminfo[0] &= 0x7Fu;
        // Ensure exactly one last-flag: the final surviving block.
        finalize_last_flag(chain_bytes);
    }

    std::vector<u8> out;
    out.reserve(data.size() + chain_bytes.size());
    out.insert(out.end(), data.begin(),
               data.begin() + static_cast<std::ptrdiff_t>(4));
    out.insert(out.end(), streaminfo.begin(), streaminfo.end());
    out.insert(out.end(), chain_bytes.begin(), chain_bytes.end());
    out.insert(out.end(),
               data.begin() + static_cast<std::ptrdiff_t>(pos), data.end());

    {
const auto si = StreamInfo::parse(std::span<const u8>(
streaminfo.data() + 4, streaminfo.size() - 4));
seektable::remap_stream(out, si.bits_per_sample);
}
std::ofstream fout(output, std::ios::binary | std::ios::trunc);
    if (!fout) throw IoError("write_new_file: cannot open " + output.string());
    fout.write(reinterpret_cast<const char*>(out.data()),
               static_cast<std::streamsize>(out.size()));
    if (!fout) throw IoError("write_new_file: write failed for " + output.string());
    return out.size();
}

// ===========================================================================
// read_block_header
// ===========================================================================
void append_block_header(std::vector<u8>& out, int type,
std::size_t payload_len, bool last) {
if (payload_len > 0x00FFFFFFu) {
throw FlakeError("append_block_header: block too large");
}
const u32 len = static_cast<u32>(payload_len);
out.push_back(static_cast<u8>((last ? 0x80u : 0x00u) |
(static_cast<u8>(type) & 0x7Fu)));
out.push_back(static_cast<u8>((len >> 16) & 0xFFu));
out.push_back(static_cast<u8>((len >>  8) & 0xFFu));
out.push_back(static_cast<u8>( len        & 0xFFu));
}

std::optional<RawBlockHeader> read_block_header(
std::span<const u8> data, std::size_t& pos) {
    if (pos + 4 > data.size()) return std::nullopt;
    const u8 first = data[pos];
    const u32 len = (static_cast<u32>(data[pos + 1]) << 16)
                  | (static_cast<u32>(data[pos + 2]) << 8)
                  |  static_cast<u32>(data[pos + 3]);
    if (pos + 4 + len > data.size()) return std::nullopt;
    RawBlockHeader h;
    h.type = first & 0x7Fu;
    h.is_last = (first & 0x80u) != 0;
    h.length = len;
    h.header_offset = pos;
    pos += 4 + len;
    return h;
}

// ===========================================================================
// walk_metadata
// ===========================================================================
void clear_last_flags(std::vector<u8>& blocks) {
    std::size_t hp = 0;
    while (hp + 4 <= blocks.size()) {
        const u32 len = (static_cast<u32>(blocks[hp + 1]) << 16)
                      | (static_cast<u32>(blocks[hp + 2]) << 8)
                      |  static_cast<u32>(blocks[hp + 3]);
        if (hp + 4 + len > blocks.size()) break;  // corrupt block
        blocks[hp] &= 0x7Fu;
        hp += 4 + len;
    }
}

void finalize_last_flag(std::vector<u8>& blocks) {
    clear_last_flags(blocks);
    std::size_t hp = 0, last_hdr = static_cast<std::size_t>(-1);
    while (hp + 4 <= blocks.size()) {
        const u32 len = (static_cast<u32>(blocks[hp + 1]) << 16)
                      | (static_cast<u32>(blocks[hp + 2]) << 8)
                      |  static_cast<u32>(blocks[hp + 3]);
        if (hp + 4 + len > blocks.size()) break;
        last_hdr = hp;
        hp += 4 + len;
    }
    if (last_hdr != static_cast<std::size_t>(-1)) {
        blocks[last_hdr] |= 0x80u;
    }
}

BlockWalk walk_metadata(std::span<const u8> data, std::size_t start) {
    BlockWalk w;
    std::size_t pos = start;
    bool saw_last = false;
    while (auto h = read_block_header(data, pos)) {
        if (h->type == 0 && !w.found_streaminfo) {
            w.found_streaminfo = true;
            w.streaminfo_body_pos = h->header_offset + 4;
            w.streaminfo_body_len = h->length;
        }
        w.blocks.push_back({h->header_offset, 4 + h->length, h->type});
        ++w.block_count;
        if (h->is_last) {
            saw_last = true;
            break;
        }
    }
    // Documented contract: truncated chains throw. Only fires
    // when the caller actually handed us bytes to walk; an
    // empty span at `start` is caller error, not truncation.
    if (!saw_last && start < data.size()) {
        throw FormatError(
            "walk_metadata: metadata chain missing last-flag");
    }
    w.audio_start = pos;
    return w;
}

// ---------------------------------------------------------------------------
// skip_id3v2
// ---------------------------------------------------------------------------
std::size_t skip_id3v2(std::span<const u8> data) noexcept {
    if (data.size() < 10) return 0;
    if (data[0] != 'I' || data[1] != 'D' || data[2] != '3') return 0;
    // Syncsafe size: 7 bits per byte, high bit must be 0.
    if ((data[6] | data[7] | data[8] | data[9]) & 0x80u) return 0;
    const std::size_t body =
        (static_cast<std::size_t>(data[6]) << 21)
      | (static_cast<std::size_t>(data[7]) << 14)
      | (static_cast<std::size_t>(data[8]) <<  7)
      |  static_cast<std::size_t>(data[9]);
    const std::size_t footer = (data[5] & 0x10u) ? 10u : 0u;
    const std::size_t total = 10 + body + footer;
    return total <= data.size() ? total : 0;
}

// ---------------------------------------------------------------------------
// StreamInfo::parse
// ---------------------------------------------------------------------------
StreamInfo StreamInfo::parse(std::span<const u8> body) {
    if (body.size() < 34) {
        throw FormatError("StreamInfo: truncated body");
    }
    StreamInfo si;
    si.min_block_size = (static_cast<int>(body[0]) << 8) | body[1];
    si.max_block_size = (static_cast<int>(body[2]) << 8) | body[3];
    si.min_frame_size = (static_cast<int>(body[4]) << 16)
                      | (static_cast<int>(body[5]) << 8) | body[6];
    si.max_frame_size = (static_cast<int>(body[7]) << 16)
                      | (static_cast<int>(body[8]) << 8) | body[9];
    si.sample_rate = (static_cast<int>(body[10]) << 12)
                   | (static_cast<int>(body[11]) << 4)
                   | (static_cast<int>(body[12]) >> 4);
    si.channels = static_cast<int>((body[12] >> 1) & 0x07u) + 1;
    si.bits_per_sample = static_cast<int>(
        ((static_cast<u32>(body[12]) & 0x01u) << 4)
        | (static_cast<u32>(body[13]) >> 4)) + 1;
    si.total_samples = (static_cast<u64>(body[13] & 0x0Fu) << 32)
                     | (static_cast<u64>(body[14]) << 24)
                     | (static_cast<u64>(body[15]) << 16)
                     | (static_cast<u64>(body[16]) << 8)
                     |  static_cast<u64>(body[17]);
    std::memcpy(si.md5.data(), body.data() + 18, 16);
    return si;
}


// go-flac-inspired incremental metadata parser.
bool MetadataStreamParser::feed(std::span<const u8> data) {
    buf_.insert(buf_.end(), data.begin(), data.end());
if (buf_.size() > 64u * 1024u * 1024u) {
throw FormatError("MetadataStreamParser: metadata chain exceeds 64 MiB");
}
    while (!done_ && pos_ + 4 <= buf_.size()) {
        const u8   first = buf_[pos_];
        const bool last  = (first & 0x80u) != 0;
        const int  type  = first & 0x7Fu;
        const u32  len   = (static_cast<u32>(buf_[pos_ + 1]) << 16)
                         | (static_cast<u32>(buf_[pos_ + 2]) <<  8)
                         |  static_cast<u32>(buf_[pos_ + 3]);
        if (pos_ + 4 + len > buf_.size()) break;
        const u8* body = buf_.data() + pos_ + 4;
        blocks_.emplace_back(static_cast<BlockType>(type),
                              std::vector<u8>(body, body + len));
        pos_ += 4 + len;
        if (last) done_ = true;
    }
    if (pos_ > 0 && pos_ > buf_.size() / 2) {
        buf_.erase(buf_.begin(),
                   buf_.begin() + static_cast<std::ptrdiff_t>(pos_));
        pos_ = 0;
    }
    return done_;
}

} // namespace flakepp::metadata