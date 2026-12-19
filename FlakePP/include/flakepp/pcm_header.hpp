// Flake++ — pcm_header.hpp
// Unified WAV / AIFF chunk parser over an abstract Source.
// Header-only. Both read_wav(span) and WavReader (stream) use
// parse_wav(); same for AIFF.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/extended80.hpp"

#include <algorithm>
#include <cstring>
#include <cmath>
#include <istream>
#include <memory>
#include <span>

namespace flakepp::pcm_header {

// =========================================================================
//  Header structs
// =========================================================================

struct WavHeader {
    int         channels       = 0;
    int         container_bits = 0;   // 8 / 16 / 24
    int         valid_bits     = 0;   // 8 / 12 / 16 / 20 / 24
    int         sample_rate    = 0;
    u64         total_frames   = 0;   // derived from pcm_size
    std::size_t pcm_offset     = 0;
    std::size_t pcm_size       = 0;
    bool        is_rf64        = false;
};

struct AiffHeader {
    int         channels       = 0;
    int         valid_bits     = 0;   // 8 / 12 / 16 / 20 / 24
    int         sample_rate    = 0;
    u64         comm_frames    = 0;   // from COMM chunk
    u64         total_frames   = 0;   // derived from pcm_size
    std::size_t pcm_offset     = 0;
    std::size_t pcm_size       = 0;
    bool        is_aifc        = false;
bool        little_endian  = false;
// AIFC 'raw ' stores UNSIGNED 8-bit; AIFF/'NONE'/'sowt' are signed.
bool        signed_8bit    = true;
};

struct AuHeader {
    int         channels       = 0;
    int         container_bits = 0;   // 8 / 16 / 24 / 32
    int         sample_rate    = 0;
    u64         total_frames   = 0;
    std::size_t pcm_offset     = 0;
    std::size_t pcm_size       = 0;
    bool        big_endian     = true;
    bool        signed_8bit    = true;
};

struct CafHeader {
    int         channels       = 0;
    int         container_bits = 0;   // 8 / 16 / 24
    int         valid_bits     = 0;   // 8 / 12 / 16 / 20 / 24
    int         sample_rate    = 0;
    u64         total_frames   = 0;   // derived from pcm_size
    std::size_t pcm_offset     = 0;
    std::size_t pcm_size       = 0;   // 0 = unknown (size == -1)
    bool        pcm_size_known = false; // true when data size explicit
    bool        big_endian     = false;
    bool        signed_8bit    = true;
};

// =========================================================================
//  Abstract byte source
// =========================================================================

class Source {
public:
    virtual ~Source() = default;
    [[nodiscard]] u32 read_u32_be() {
        u8 b[4];
        if (read_bytes(b, 4) < 4) throw FormatError("pcm_header: eof");
        return (u32(b[0]) << 24) | (u32(b[1]) << 16)
             | (u32(b[2]) << 8)  |  u32(b[3]);
    }
    [[nodiscard]] u32 read_u32_le() {
        u8 b[4];
        if (read_bytes(b, 4) < 4) throw FormatError("pcm_header: eof");
        return u32(b[0]) | (u32(b[1]) << 8)
             | (u32(b[2]) << 16) | (u32(b[3]) << 24);
    }
    [[nodiscard]] u16 read_u16_be() {
        u8 b[2];
        if (read_bytes(b, 2) < 2) throw FormatError("pcm_header: eof");
        return static_cast<u16>((static_cast<u16>(b[0]) << 8) | b[1]);
    }
    [[nodiscard]] u16 read_u16_le() {
        u8 b[2];
        if (read_bytes(b, 2) < 2) throw FormatError("pcm_header: eof");
        return static_cast<u16>((static_cast<u16>(b[1]) << 8) | b[0]);
    }
    [[nodiscard]] u64 read_u64_be() {
        u8 b[8];
        if (read_bytes(b, 8) < 8) throw FormatError("pcm_header: eof");
        u64 v = 0;
        for (int i = 0; i < 8; ++i) v = (v << 8) | b[i];
        return v;
    }
[[nodiscard]] u64 read_u64_le() {
u8 b[8];
if (read_bytes(b, 8) < 8) throw FormatError("pcm_header: eof");
u64 v = 0;
for (int i = 7; i >= 0; --i) v = (v << 8) | b[i];
return v;
}
    [[nodiscard]] double read_f64_be() {
        const u64 v = read_u64_be();
        double d;
        std::memcpy(&d, &v, 8);
        return d;
    }
    virtual std::size_t tell() = 0;
    virtual void        seek(std::size_t abs_pos) = 0;
    // Returns the number of bytes actually read (may be < n on EOF).
    virtual std::size_t read_bytes(u8* dst, std::size_t n) = 0;
    virtual bool        at_end() = 0;
};

namespace detail {

class SpanSource final : public Source {
public:
    explicit SpanSource(std::span<const u8> data) noexcept : data_(data) {}

    std::size_t read_bytes(u8* dst, std::size_t n) override {
        if (pos_ >= data_.size()) return 0;
        const std::size_t avail = data_.size() - pos_;
        const std::size_t take = std::min(n, avail);
        std::memcpy(dst, data_.data() + pos_, take);
        pos_ += take;
        return take;
    }

    std::size_t tell() override { return pos_; }
    void seek(std::size_t pos) override {
        pos_ = std::min(pos, data_.size());
    }
    bool at_end() override { return pos_ >= data_.size(); }

private:
    std::span<const u8> data_;
    std::size_t pos_ = 0;
};

class StreamSource final : public Source {
public:
    explicit StreamSource(std::istream& in) noexcept : in_(in) {}

    std::size_t read_bytes(u8* dst, std::size_t n) override {
        in_.read(reinterpret_cast<char*>(dst),
                 static_cast<std::streamsize>(n));
        return static_cast<std::size_t>(in_.gcount());
    }

    std::size_t tell() override {
        const auto p = in_.tellg();
        return (p < 0) ? std::size_t(-1) : static_cast<std::size_t>(p);
    }
    void seek(std::size_t pos) override {
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(pos), std::ios::beg);
    }
    bool at_end() override {
        return in_.peek() == std::char_traits<char>::eof();
    }

private:
    std::istream& in_;
};

} // namespace detail

inline std::unique_ptr<Source> make_span_source(std::span<const u8> data) {
    return std::make_unique<detail::SpanSource>(data);
}
inline std::unique_ptr<Source> make_stream_source(std::istream& in) {
    return std::make_unique<detail::StreamSource>(in);
}

// =========================================================================
//  WAV parser
// =========================================================================

namespace detail {

inline void safe_skip(Source& src, std::size_t delta) {
    const std::size_t cur = src.tell();
    if (cur == std::size_t(-1)) return;
    src.seek(cur + delta);
}

} // namespace detail

[[nodiscard]] inline WavHeader parse_wav(Source& src) {
    WavHeader h;
    u8 magic[12];
    if (src.read_bytes(magic, 12) < 12) {
        throw FormatError("pcm_header: truncated WAV header");
    }
    const bool is_riff = std::memcmp(magic, "RIFF", 4) == 0;
    const bool is_rf64 = std::memcmp(magic, "RF64", 4) == 0
                      || std::memcmp(magic, "BW64", 4) == 0;
    if ((!is_riff && !is_rf64) || std::memcmp(magic + 8, "WAVE", 4) != 0) {
        throw FormatError("pcm_header: not RIFF/WAVE");
    }
    h.is_rf64 = is_rf64;

    u64  rf64_data_size = 0;
    bool have_ds64 = false;
    bool have_fmt = false;

    for (;;) {
        u8 ch[8];
        if (src.read_bytes(ch, 8) < 8) break;
        const u32 size = u32(ch[4]) | (u32(ch[5]) << 8)
                       | (u32(ch[6]) << 16) | (u32(ch[7]) << 24);

        if (std::memcmp(ch, "fmt ", 4) == 0) {
            const std::size_t want = std::min<std::size_t>(size, 64);
            u8 body[64] = {};
            const std::size_t got = src.read_bytes(body, want);
            if (got < 16) throw FormatError("pcm_header: short fmt");
            const u16 tag = static_cast<u16>(
                static_cast<u16>(body[0]) | (static_cast<u16>(body[1]) << 8));
            h.channels = int(body[2]) | (int(body[3]) << 8);
            h.sample_rate = int(body[4]) | (int(body[5]) << 8)
                          | (int(body[6]) << 16) | (int(body[7]) << 24);
            h.container_bits = int(body[14]) | (int(body[15]) << 8);
            h.valid_bits = h.container_bits;
            if (tag == 0xFFFE && got >= 20) {
                const int vb = int(body[18]) | (int(body[19]) << 8);
                if (vb > 0 && vb <= h.container_bits) h.valid_bits = vb;
            }
            if (tag != 1 && tag != 0xFFFE) {
                throw FormatError("pcm_header: only PCM is supported");
            }
            if (got < size) detail::safe_skip(src, size - got);
            have_fmt = true;
        } else if (std::memcmp(ch, "ds64", 4) == 0) {
            u8 body[32] = {};
            const std::size_t got = src.read_bytes(
                body, std::min<std::size_t>(size, 32));
            if (got >= 16) {
                rf64_data_size = 0;
                for (int i = 0; i < 8; ++i) {
                    rf64_data_size = (rf64_data_size << 8) | body[8 + i];
                }
                have_ds64 = true;
            }
            if (got < size) detail::safe_skip(src, size - got);
        } else if (std::memcmp(ch, "data", 4) == 0) {
            h.pcm_offset = src.tell();
            if (size == 0xFFFFFFFFu && is_rf64) {
                if (!have_ds64) {
                    throw FormatError("pcm_header: RF64 without ds64");
                }
                h.pcm_size = static_cast<std::size_t>(rf64_data_size);
            } else {
                h.pcm_size = size;
            }
            break;
        } else {
            detail::safe_skip(src, static_cast<std::size_t>(size)
                                   + (size & 1));
            continue;
        }
        if (size & 1) detail::safe_skip(src, 1);
    }

    if (!have_fmt) throw FormatError("pcm_header: missing fmt");
    if (h.pcm_size == 0) throw FormatError("pcm_header: missing data");
    if (h.channels < 1 || h.channels > 8) {
        throw FormatError("pcm_header: invalid channel count");
    }
    if (h.container_bits != 8 && h.container_bits != 16
        && h.container_bits != 24 && h.container_bits != 32) {
        throw FormatError("pcm_header: unsupported container width");
    }
    if (h.valid_bits != 8 && h.valid_bits != 12 && h.valid_bits != 16
        && h.valid_bits != 20 && h.valid_bits != 24
        && h.valid_bits != 32) {
        throw FormatError("pcm_header: unsupported valid bits");
    }
    h.total_frames = h.pcm_size /
        (static_cast<std::size_t>(h.container_bits / 8)
       * static_cast<std::size_t>(h.channels));
    return h;
}

// =========================================================================
//  AIFF parser
// =========================================================================

[[nodiscard]] inline AiffHeader parse_aiff(Source& src) {
    AiffHeader h;
    u8 magic[12];
    if (src.read_bytes(magic, 12) < 12) {
        throw FormatError("pcm_header: truncated AIFF header");
    }
    if (std::memcmp(magic, "FORM", 4) != 0) {
        throw FormatError("pcm_header: missing FORM");
    }
    if (std::memcmp(magic + 8, "AIFF", 4) == 0) {
        h.is_aifc = false;
    } else if (std::memcmp(magic + 8, "AIFC", 4) == 0) {
        h.is_aifc = true;
    } else {
        throw FormatError("pcm_header: not AIFF/AIFC");
    }

    bool have_comm = false;

    for (;;) {
        u8 ch[8];
        if (src.read_bytes(ch, 8) < 8) break;
        const u32 size = (static_cast<u32>(ch[4]) << 24)
                       | (static_cast<u32>(ch[5]) << 16)
                       | (static_cast<u32>(ch[6]) << 8)
                       |  static_cast<u32>(ch[7]);

        if (std::memcmp(ch, "COMM", 4) == 0) {
            const std::size_t want = std::min<std::size_t>(size, 32);
            u8 body[32] = {};
            const std::size_t got = src.read_bytes(body, want);
            if (got < 18) throw FormatError("pcm_header: short COMM");
            h.channels = (int(body[0]) << 8) | body[1];
            h.comm_frames = (static_cast<u64>(body[2]) << 24)
                          | (static_cast<u64>(body[3]) << 16)
                          | (static_cast<u64>(body[4]) << 8)
                          |  static_cast<u64>(body[5]);
            h.valid_bits = (int(body[6]) << 8) | body[7];
            // 80-bit extended sample rate at body[8..17].
            h.sample_rate = static_cast<int>(std::lround(
                flakepp::extended80::read(body + 8)));
            if (h.is_aifc && got >= 22) {
                const char c0 = static_cast<char>(body[18]);
                const char c1 = static_cast<char>(body[19]);
                const char c2 = static_cast<char>(body[20]);
                const char c3 = static_cast<char>(body[21]);
                const bool pcm =
                    (c0 == 'N' && c1 == 'O' && c2 == 'N' && c3 == 'E') ||
                    (c0 == 's' && c1 == 'o' && c2 == 'w' && c3 == 't') ||
                    (c0 == 'r' && c1 == 'a' && c2 == 'w' && c3 == ' ');
                if (!pcm) {
                    throw FormatError(
                        "pcm_header: AIFC compression type not PCM");
                }
                h.little_endian =
                                    (c0 == 's' && c1 == 'o' &&
                                     c2 == 'w' && c3 == 't');
                const bool is_raw =
                (c0 == 'r' && c1 == 'a' &&
                c2 == 'w' && c3 == ' ');
                if (is_raw && h.valid_bits == 8) h.signed_8bit = false;
            }
            if (got < size) detail::safe_skip(src, size - got);
            have_comm = true;
        } else if (std::memcmp(ch, "SSND", 4) == 0) {
            u8 ssnd[8];
            if (src.read_bytes(ssnd, 8) < 8) {
                throw FormatError("pcm_header: short SSND");
            }
            const u32 offset = (static_cast<u32>(ssnd[0]) << 24)
                             | (static_cast<u32>(ssnd[1]) << 16)
                             | (static_cast<u32>(ssnd[2]) << 8)
                             |  static_cast<u32>(ssnd[3]);
            const std::size_t pos = src.tell();
            if (pos == std::size_t(-1)) {
                throw FormatError("pcm_header: tell failed");
            }
            if (8 + static_cast<std::size_t>(offset) > size) {
                throw FormatError("pcm_header: SSND offset out of range");
            }
            h.pcm_offset = pos + offset;
            h.pcm_size = size - 8 - offset;
            break;
        } else {
            detail::safe_skip(src, static_cast<std::size_t>(size)
                                   + (size & 1));
        }
    }

    if (!have_comm) throw FormatError("pcm_header: missing COMM");
    if (h.pcm_size == 0) throw FormatError("pcm_header: missing SSND");
    if (h.channels < 1 || h.channels > 8) {
        throw FormatError("pcm_header: invalid channel count");
    }
    if (h.valid_bits != 8 && h.valid_bits != 12 && h.valid_bits != 16
        && h.valid_bits != 20 && h.valid_bits != 24
        && h.valid_bits != 32) {
        throw FormatError("pcm_header: unsupported bits_per_sample");
    }
    const int container_bytes = (h.valid_bits + 7) / 8;
    h.total_frames = h.pcm_size /
        (static_cast<std::size_t>(container_bytes)
       * static_cast<std::size_t>(h.channels));
    // COMM's numSampleFrames may disagree with SSND size; trust the data.
    if (h.comm_frames != 0 && h.comm_frames < h.total_frames) {
        h.total_frames = h.comm_frames;
    }
    return h;
}

[[nodiscard]] inline CafHeader parse_caf(Source& src) {
    CafHeader h;
    u8 magic[4];
    if (src.read_bytes(magic, 4) < 4 ||
        std::memcmp(magic, "caff", 4) != 0) {
        throw FormatError("pcm_header: not CAF");
    }
    (void)src.read_u16_be();  // mFileVersion
    (void)src.read_u16_be();  // mFileFlags

    bool have_desc = false;

    for (;;) {
        u8 ch[8];
        if (src.read_bytes(ch, 8) < 8) break;
        const u32 tag = (static_cast<u32>(ch[0]) << 24)
                      | (static_cast<u32>(ch[1]) << 16)
                      | (static_cast<u32>(ch[2]) << 8)
                      |  static_cast<u32>(ch[3]);
        const u64 raw_size = src.read_u64_be();
        const bool unknown = (raw_size == ~0ull);
        const std::size_t size = unknown ? 0
            : static_cast<std::size_t>(raw_size);

        if (tag == 0x64657363u) {  // 'desc'
            if (size < 32) throw FormatError("pcm_header: short desc");
            h.sample_rate = static_cast<int>(std::lround(
                src.read_f64_be()));
            u8 fmt[4];
            if (src.read_bytes(fmt, 4) < 4 ||
                std::memcmp(fmt, "lpcm", 4) != 0) {
                throw FormatError("pcm_header: CAF is not lpcm");
            }
            const u32 flags = src.read_u32_be();
            const u32 bytes_per_packet = src.read_u32_be();
            const u32 frames_per_packet = src.read_u32_be();
            h.channels = static_cast<int>(src.read_u32_be());
            h.valid_bits = static_cast<int>(src.read_u32_be());
            if (flags & 1u) {
                throw FormatError("pcm_header: CAF float not supported");
            }
            if (frames_per_packet != 1 || h.channels < 1 ||
                h.channels > 8) {
                throw FormatError("pcm_header: CAF non-PCM layout");
            }
            if (bytes_per_packet == 0 ||
                bytes_per_packet % static_cast<u32>(h.channels) != 0) {
                throw FormatError("pcm_header: CAF bad bytesPerPacket");
            }
            h.container_bits = static_cast<int>(
                (bytes_per_packet / static_cast<u32>(h.channels)) * 8u);
            if (h.container_bits != 8 && h.container_bits != 16 &&
                h.container_bits != 24 && h.container_bits != 32) {
                throw FormatError("pcm_header: CAF unsupported container");
            }
            if (h.valid_bits != 8 && h.valid_bits != 12 &&
                h.valid_bits != 16 && h.valid_bits != 20 &&
                h.valid_bits != 24 && h.valid_bits != 32) {
                throw FormatError("pcm_header: CAF unsupported valid bits");
            }
            // CAF lpcm: bit0 float, bit1 little-endian, bit2 non-interleaved.
// Integer lpcm is always signed (Apple CAF spec).
if (flags & 4u) throw FormatError("pcm_header: CAF non-interleaved lpcm");
h.big_endian  = (flags & 2u) == 0;
h.signed_8bit = true;
            if (size > 32) detail::safe_skip(src, size - 32);
            have_desc = true;
        } else if (tag == 0x64617461u) {  // 'data'
            if (!unknown && size < 4) {
                throw FormatError(
                    "pcm_header: CAF data chunk too small");
            }
            (void)src.read_u32_be();      // mEditCount
            h.pcm_offset = src.tell();
            if (h.pcm_offset == std::size_t(-1)) {
                throw FormatError("pcm_header: CAF tell failed");
            }
            h.pcm_size = unknown ? 0 : size - 4;
            h.pcm_size_known = !unknown;
            break;
        } else {
            if (unknown) break;
            detail::safe_skip(src, size);
        }
    }

    if (!have_desc) throw FormatError("pcm_header: CAF missing desc");
    if (h.pcm_size != 0) {
        const std::size_t frame_bytes =
            static_cast<std::size_t>(h.container_bits / 8)
          * static_cast<std::size_t>(h.channels);
        h.total_frames = h.pcm_size / frame_bytes;
    }
    return h;
}

// Sun/NeXT .au files). Both read_pcm() and probe_pcm() dispatch
// to this parser.
// =========================================================================
//  AU (Sun/NeXT) parser — 24-byte big-endian header + optional annotation.
// =========================================================================
[[nodiscard]] inline AuHeader parse_au(Source& src) {
    AuHeader h;
    u8 magic[4];
    if (src.read_bytes(magic, 4) < 4 ||
        std::memcmp(magic, ".snd", 4) != 0) {
        throw FormatError("pcm_header: not AU");
    }
    const u32 data_offset = src.read_u32_be();
    const u32 data_size   = src.read_u32_be();
    const u32 encoding    = src.read_u32_be();
    h.sample_rate         = static_cast<int>(src.read_u32_be());
    h.channels            = static_cast<int>(src.read_u32_be());
    if (data_offset < 24) throw FormatError("pcm_header: AU bad offset");
    switch (encoding) {
        case 2:  h.container_bits = 8;  h.signed_8bit = true;  break;
        case 3:  h.container_bits = 16; h.signed_8bit = true;  break;
        case 4:  h.container_bits = 24; h.signed_8bit = true;  break;
        case 5:  h.container_bits = 32; h.signed_8bit = true;  break;
        case 6:
throw FormatError("pcm_header: AU float32 (encoding 6) is not integer PCM");
        default: throw FormatError("pcm_header: AU unsupported encoding");
    }
    h.pcm_offset = data_offset;
    h.pcm_size = (data_size == 0xFFFFFFFFu) ? 0 : data_size;
    if (h.pcm_size != 0) {
        const std::size_t fb =
            static_cast<std::size_t>(h.container_bits / 8) *
            static_cast<std::size_t>(h.channels);
        h.total_frames = h.pcm_size / fb;
    }
    return h;
}

// Both read_pcm() and probe_pcm() dispatch to this parser.
// =========================================================================
//  Wave64 (Sony) parser — 16-byte GUIDs + 64-bit sizes, little-endian.
// =========================================================================
[[nodiscard]] inline WavHeader parse_wave64(Source& src) {
WavHeader h;
u8 guid[16];
if (src.read_bytes(guid, 16) < 16)
throw FormatError("pcm_header: truncated Wave64 header");
static const u8 kRiffGuid[16] = {
0x72,0x69,0x66,0x66,0x2E,0x91,0xCF,0x11,
0xA5,0xD6,0x28,0xDB,0x04,0xC1,0x00,0x00};
if (std::memcmp(guid, kRiffGuid, 16) != 0)
throw FormatError("pcm_header: not Wave64 (RIFF GUID)");
(void)src.read_u64_le(); // riff size (LE, includes 24-byte header)
bool have_fmt = false;
for (;;) {
const std::size_t chunk_start = src.tell();
if (chunk_start == std::size_t(-1))
throw FormatError("pcm_header: Wave64 tell failed");
u8 ck[16];
if (src.read_bytes(ck, 16) < 16) break;
const u64 csize = src.read_u64_le();
if (csize < 24) throw FormatError("pcm_header: Wave64 bad chunk");
const u64 body = csize - 24;
if (std::memcmp(ck, "fmt ", 4) == 0) {
u8 b[40] = {};
const std::size_t got = src.read_bytes(
b, std::min<std::size_t>(static_cast<std::size_t>(body), 40));
if (got < 16) throw FormatError("pcm_header: Wave64 short fmt");
const u16 tag = u16(b[0]) | (u16(b[1]) << 8);
h.channels = int(b[2]) | (int(b[3]) << 8);
h.sample_rate = int(b[4]) | (int(b[5]) << 8) | (int(b[6]) << 16) | (int(b[7]) << 24);
h.container_bits = int(b[14]) | (int(b[15]) << 8);
h.valid_bits = h.container_bits;
if (tag == 0xFFFE && got >= 20) {
const int vb = int(b[18]) | (int(b[19]) << 8);
if (vb > 0 && vb <= h.container_bits) h.valid_bits = vb;
}
if (tag != 1 && tag != 0xFFFE)
throw FormatError("pcm_header: Wave64 only PCM");
have_fmt = true;
} else if (std::memcmp(ck, "data", 4) == 0) {
h.pcm_offset = src.tell();
h.pcm_size = static_cast<std::size_t>(body);
break;
}
// Wave64 chunks are 8-byte aligned; csize includes the 24-byte header.
const std::size_t next = (chunk_start + static_cast<std::size_t>(csize) + 7u)
& ~static_cast<std::size_t>(7u);
src.seek(next);
}
if (!have_fmt) throw FormatError("pcm_header: Wave64 missing fmt");
if (h.pcm_size == 0) throw FormatError("pcm_header: Wave64 missing data");
if (h.channels < 1 || h.channels > 8)
throw FormatError("pcm_header: Wave64 invalid channel count");
if (h.container_bits != 8 && h.container_bits != 16 &&
h.container_bits != 24 && h.container_bits != 32)
throw FormatError("pcm_header: Wave64 unsupported container width");
h.total_frames = h.pcm_size /
(static_cast<std::size_t>(h.container_bits / 8) *
static_cast<std::size_t>(h.channels));
return h;
}


} // namespace flakepp::pcm_header