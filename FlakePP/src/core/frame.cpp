// Flake++ — frame.cpp
// Implementation of the shared FLAC frame parser.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/frame.hpp"
#include "flakepp/core.hpp"

#include <limits>

namespace flakepp::frame {

namespace {

int block_size_from_code(int code, BitReader& br) {
    switch (code) {
        case 0:  throw FormatError("frame: reserved block size code");
        case 1:  return 192;
        case 2:  return 576;
        case 3:  return 1152;
        case 4:  return 2304;
        case 5:  return 4608;
        case 6:  return static_cast<int>(br.read_bits(8)) + 1;
        case 7:  return static_cast<int>(br.read_bits(16)) + 1;
        default: return 256 << (code - 8);
    }
}

int sample_rate_from_code(int code, BitReader& br) {
    switch (code) {
        case 0:  return 0;
        case 1:  return 88200;
        case 2:  return 176400;
        case 3:  return 192000;
        case 4:  return 8000;
        case 5:  return 16000;
        case 6:  return 22050;
        case 7:  return 24000;
        case 8:  return 32000;
        case 9:  return 44100;
        case 10: return 48000;
        case 11: return 96000;
        case 12: return static_cast<int>(br.read_bits(8)) * 1000;
        case 13: return static_cast<int>(br.read_bits(16));
        case 14: return static_cast<int>(br.read_bits(16)) * 10;
        default: throw FormatError("frame: invalid sample rate code");
    }
}

int bps_from_code(int code, int stream_bps) {
    switch (code) {
        case 0:  return stream_bps;
        case 1:  return 8;
        case 2:  return 12;
        case 4:  return 16;
        case 5:  return 20;
        case 6:  return 24;
        // 3 and 7 are reserved in RFC 9639.
        default: throw FormatError("frame: reserved sample-size code");
    }
}

u64 read_utf8_number(BitReader& br) {
    const u32 first = br.read_bits(8);
    int extra = 0;
    u64 value = 0;
    if      ((first & 0x80u) == 0)     { value = first; }
    else if ((first & 0xE0u) == 0xC0u) { value = first & 0x1Fu; extra = 1; }
    else if ((first & 0xF0u) == 0xE0u) { value = first & 0x0Fu; extra = 2; }
    else if ((first & 0xF8u) == 0xF0u) { value = first & 0x07u; extra = 3; }
    else if ((first & 0xFCu) == 0xF8u) { value = first & 0x03u; extra = 4; }
    else if ((first & 0xFEu) == 0xFCu) { value = first & 0x01u; extra = 5; }
    // RFC 9639 7-byte form carries a 36-bit sample
    // number (variable-block streams longer than 2^31 samples).
    else if (first == 0xFEu) { value = 0; extra = 6; }
    else throw FormatError("frame: bad UTF-8 number");

    for (int i = 0; i < extra; ++i) {
        const u32 b = br.read_bits(8);
        if ((b & 0xC0u) != 0x80u) {
            throw FormatError("frame: bad UTF-8 continuation byte");
        }
        value = (value << 6) | (b & 0x3Fu);
    }
    return value;
}

void skip_residual(BitReader& br, int block_size, int order) {
    const int method = static_cast<int>(br.read_bits(2));
    if (method > 1) throw FormatError("frame: bad residual method");
    const int param_bits  = (method == 0) ? 4 : 5;
    const int escape_val  = (1 << param_bits) - 1;
    const int partition_order = static_cast<int>(br.read_bits(4));
    const int partitions  = 1 << partition_order;
    if (block_size % partitions != 0) {
        throw FormatError("frame: block size not divisible by partitions");
    }
    const int partition_samples = block_size / partitions;

    for (int p = 0; p < partitions; ++p) {
        int count = partition_samples;
        if (p == 0) count -= order;
        if (count < 0) throw FormatError("frame: negative partition size");
        const int param = static_cast<int>(br.read_bits(param_bits));
        if (param == escape_val) {
            const int raw_bits = static_cast<int>(br.read_bits(5));
            if (raw_bits > 0) {
                for (int i = 0; i < count; ++i) br.read_bits(raw_bits);
            }
        } else {
            for (int i = 0; i < count; ++i) br.read_rice_unsigned(param);
        }
    }
}

void skip_subframe(BitReader& br, int block_size, int bps) {
    br.read_bits(1); // zero padding bit
    const int type = static_cast<int>(br.read_bits(6));

    const bool has_wasted = br.read_bits(1) != 0;
    int wasted = 0;
    if (has_wasted) {
        wasted = 1;
        while (br.read_bits(1) == 0) ++wasted;
    }
    const int ebps = bps - wasted;
    if (ebps <= 0) throw FormatError("frame: invalid wasted bits");

    if (type == 0b000000) {                       // constant
        br.read_bits(ebps);
        return;
    }
    if (type == 0b000001) {                       // verbatim
        for (int i = 0; i < block_size; ++i) br.read_bits(ebps);
        return;
    }
    if ((type & 0b111000) == 0b001000) {          // fixed
        const int order = type & 0b000111;
        if (order > 4) throw FormatError("frame: bad fixed order");
        for (int i = 0; i < order; ++i) br.read_bits(ebps);
        skip_residual(br, block_size, order);
        return;
    }
    if ((type & 0b100000) != 0) {                 // LPC
        const int order = (type & 0b011111) + 1;
        for (int i = 0; i < order; ++i) br.read_bits(ebps);
        const int precision = static_cast<int>(br.read_bits(4)) + 1;
        if (precision == 16) throw FormatError("frame: bad LPC precision");
        br.read_bits(5);                          // shift
        for (int i = 0; i < order; ++i) br.read_bits(precision);
        skip_residual(br, block_size, order);
        return;
    }
    throw FormatError("frame: unsupported subframe type");
}

} // namespace

Header parse_header(BitReader& br, int stream_bps) {
    Header h;
    const u32 sync = br.read_bits(14);
    if (sync != 0x3FFEu) throw FormatError("frame: bad sync code");
    br.read_bits(1); // reserved
    h.variable_blocking = br.read_bits(1) != 0;
    const int bs_code = static_cast<int>(br.read_bits(4));
    const int sr_code = static_cast<int>(br.read_bits(4));

    h.chan_code = static_cast<int>(br.read_bits(4));
    if (h.chan_code > 10) throw FormatError("frame: bad channel assignment");
    h.channels = (h.chan_code < 8) ? h.chan_code + 1 : 2;

    const int size_code = static_cast<int>(br.read_bits(3));
    br.read_bits(1); // reserved

    h.number = read_utf8_number(br);
    h.block_size = block_size_from_code(bs_code, br);
    h.sample_rate = sample_rate_from_code(sr_code, br);
    h.bits_per_sample = bps_from_code(size_code, stream_bps);

    const u32 stored_crc8 = br.read_bits(8);
    // RFC 9639 §9.1: CRC-8 covers every header byte before itself.
    const std::size_t hlen = br.byte_position();
    if (hlen >= 2 &&
        crc8(br.data(), hlen - 1) != static_cast<u8>(stored_crc8)) {
        throw FormatError("frame: header CRC-8 mismatch");
    }
    return h;
}

void skip_subframes(BitReader& br, const Header& h) {
    if (h.channels == 2 && h.chan_code >= 8) {
        skip_subframe(br, h.block_size, h.bits_per_sample);
        skip_subframe(br, h.block_size, h.bits_per_sample + 1);
    } else {
        for (int c = 0; c < h.channels; ++c) {
            skip_subframe(br, h.block_size, h.bits_per_sample);
        }
    }
}

u16 read_crc16(BitReader& br) {
    br.align_to_byte();
    const u32 hi = br.read_bits(8);
    const u32 lo = br.read_bits(8);
    return static_cast<u16>((hi << 8) | lo);
}

std::size_t find_frame_end(const u8* data, std::size_t size,
                           std::size_t start, int stream_bps) {
    if (start + 2 > size) return npos;
    if (!(data[start] == 0xFFu && (data[start + 1] & 0xFEu) == 0xF8u)) {
        return npos;
    }

    try {
        BitReader br(data + start, size - start);
        const Header h = parse_header(br, stream_bps);
        skip_subframes(br, h);
        (void)read_crc16(br);

        const std::size_t end = start + br.byte_position();
        if (end > size || end < start + 2) return npos;

        const u16 stored = static_cast<u16>(
            (static_cast<u16>(data[end - 2]) << 8) | data[end - 1]);
        const u16 computed = crc16(data + start, end - 2 - start);
        return (stored == computed) ? end : npos;
    } catch (...) {
        return npos;
    }
}

FrameSizeRange scan_frame_sizes(std::span<const u8> data,
                                std::size_t audio_start,
                                int stream_bps) {
    FrameSizeRange r;
    u32 min_fs = 0xFFFFFFu, max_fs = 0;
    std::size_t fp = audio_start;
    while (fp + 2 <= data.size()) {
        if (!(data[fp] == 0xFFu &&
              (data[fp + 1] & 0xFEu) == 0xF8u)) break;
        const std::size_t end = find_frame_end(
            data.data(), data.size(), fp, stream_bps);
        if (end == npos) break;
        const u32 fs = static_cast<u32>(end - fp);
        if (fs < min_fs) min_fs = fs;
        if (fs > max_fs) max_fs = fs;
        ++r.scanned;
        fp = end;
    }
    if (min_fs != 0xFFFFFFu) {
        r.min_size = min_fs;
        r.max_size = max_fs;
    }
    return r;
}

} // namespace flakepp::frame

// -----------------------------------------------------------------
// anonymous namespace scoped to this block so they do not leak
// into the public frame:: namespace.
// -----------------------------------------------------------------
#include <optional>
#include <span>
#include <vector>

namespace flakepp::frame {
namespace {
constexpr std::size_t kCompactAt = 64u * 1024u;
constexpr std::size_t kMaxFrameBytes = 4u * 1024u * 1024u;
} // namespace

void FrameScanner::feed(std::span<const u8> data) {
    // Compact before append: any span returned by
    // next_frame() is invalidated here, which is exactly
    // the documented contract ("valid until the next
    // feed()"). Compacting here rather than inside
    // next_frame() keeps the returned span pointing at
    // valid bytes for the full lifetime its caller sees.
    if (pos_ >= kCompactAt && pos_ >= buf_.size() / 2) {
        bytes_discarded_ += pos_;
        buf_.erase(buf_.begin(),
                   buf_.begin() + static_cast<std::ptrdiff_t>(pos_));
        pos_ = 0;
    }
    buf_.insert(buf_.end(), data.begin(), data.end());
}

std::optional<std::span<const u8>>
FrameScanner::next_frame() {
    for (;;) {
        if (pos_ >= buf_.size()) return std::nullopt;
        const std::size_t sync = [&]() -> std::size_t {
            std::size_t p = pos_;
            while (p + 2 <= buf_.size()) {
                if (buf_[p] == 0xFFu
                    && (buf_[p + 1] & 0xFEu) == 0xF8u) return p;
                ++p;
            }
            return std::size_t(-1);
        }();
        if (sync == std::size_t(-1)) {
            const std::size_t dropped = buf_.size() - pos_ - 1;
            bytes_discarded_ += dropped;
            pos_ = buf_.size() - 1;
            return std::nullopt;
        }
        if (sync > pos_) {
            bytes_discarded_ += sync - pos_;
            pos_ = sync;
        }
        const std::size_t end = find_frame_end(
            buf_.data(), buf_.size(), pos_, stream_bps_);
        if (end != npos) {
            ++frames_emitted_;
            const auto result = std::span<const u8>(
                buf_.data() + pos_, end - pos_);
            pos_ = end;
            return result;
        }
        if (buf_.size() - pos_ > kMaxFrameBytes) {
            throw FormatError(
                "FrameScanner: frame exceeds kMaxFrameBytes");
        }
        return std::nullopt;
    }
}
} // namespace flakepp::frame