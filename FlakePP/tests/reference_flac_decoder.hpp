// Flake++ — reference_flac_decoder.hpp
// Independent FLAC decoder used as a cross-check in tests.
//
// Does NOT share any code with flakepp::decode / flakepp::frame /
// flakepp::lpc — the goal is to catch bugs where encoder and decoder
// are "wrong together". Inspired by miniaudio's self-contained
// dr_flac-style decoders.
//
// Supports the FLAC subset that Flake++ emits:
//   * 8/12/16/20/24/32-bit PCM
//   * Mono and stereo (independent, left/side, right/side, mid/side)
//   * Subframe types: constant, verbatim, fixed(0..4), LPC
//   * Rice partitions: 4-bit and 5-bit params, escape codes
//
// Throws std::runtime_error on any parse/decode failure.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace ref_flac {

using u8  = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

struct StreamInfo {
    int min_block_size  = 0;
    int max_block_size  = 0;
    int sample_rate     = 0;
    int channels        = 0;
    int bits_per_sample = 0;
    u64 total_samples   = 0;
    std::array<u8, 16> md5{};
};

struct Result {
    std::vector<i32> samples;
    StreamInfo info;
    std::size_t frames_decoded = 0;
};

// ---------------------------------------------------------------------------
// Minimal bit reader — independent, deliberately simple.
// ---------------------------------------------------------------------------
class BitReader {
public:
    BitReader(const u8* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    u32 read_bits(int n) {
        if (n < 1 || n > 32) {
            throw std::runtime_error("ref_flac: bad read_bits width");
        }
        u32 v = 0;
        for (int i = 0; i < n; ++i) {
            v = (v << 1) | next_bit();
        }
        return v;
    }

    i32 read_signed(int n) {
        const u32 v = read_bits(n);
        // n == 32 needs no sign extension (the u32 already has all bits).
        if (n < 32 && (v & (1u << (n - 1)))) {
            const u32 ext = ~((1u << n) - 1u);
            return static_cast<i32>(v | ext);
        }
        return static_cast<i32>(v);
    }

    u32 read_unary() {
        u32 count = 0;
        while (next_bit() == 0) {
            ++count;
            if (count > 100000u) {
                throw std::runtime_error(
                    "ref_flac: unary run too long");
            }
        }
        return count;
    }

    u32 read_rice(int param) {
        const u32 q = read_unary();
        const u32 r = (param > 0) ? read_bits(param) : 0u;
        return (q << param) | r;
    }

    i32 read_rice_signed(int param) {
        const u32 u = read_rice(param);
        return static_cast<i32>((u >> 1) ^ (~(u & 1u) + 1u));
    }

    void align_to_byte() {
        while (bit_pos_ & 7u) (void)next_bit();
    }

    std::size_t byte_position() const noexcept { return bit_pos_ >> 3; }

private:
    u32 next_bit() {
        if (bit_pos_ >= size_ * 8) {
            throw std::runtime_error(
                "ref_flac: unexpected end of input");
        }
        const std::size_t byte_idx = bit_pos_ >> 3;
        const int bit = 7 - static_cast<int>(bit_pos_ & 7u);
        ++bit_pos_;
        return (data_[byte_idx] >> bit) & 1u;
    }

    const u8* data_;
    std::size_t size_;
    std::size_t bit_pos_ = 0;
};

// ---------------------------------------------------------------------------
// Decoding primitives.
// ---------------------------------------------------------------------------
namespace detail {

inline i64 fixed_predict(const i32* hist, int order) {
    // `hist` points one past the last decoded sample. hist[-1] is the
    // most recent.
    switch (order) {
        case 0: return 0;
        case 1: return hist[-1];
        case 2: return 2 * i64(hist[-1]) - i64(hist[-2]);
        case 3: return 3 * i64(hist[-1]) - 3 * i64(hist[-2])
                     + i64(hist[-3]);
        case 4: return 4 * i64(hist[-1]) - 6 * i64(hist[-2])
                     + 4 * i64(hist[-3]) - i64(hist[-4]);
        default: throw std::runtime_error(
                     "ref_flac: bad fixed predictor order");
    }
}

inline void decode_residual(BitReader& br, i32* out,
                            int block_size, int order) {
    const int method = static_cast<int>(br.read_bits(2));
    if (method > 1) {
        throw std::runtime_error("ref_flac: unsupported residual method");
    }
    const int pbits = (method == 0) ? 4 : 5;
    const int escape = (1 << pbits) - 1;
    const int porder = static_cast<int>(br.read_bits(4));
    const int parts = 1 << porder;
    if (parts == 0 || block_size % parts != 0) {
        throw std::runtime_error(
            "ref_flac: block_size not divisible by partition count");
    }
    const int ps = block_size / parts;
    int idx = order;
    for (int p = 0; p < parts; ++p) {
        int count = ps - (p == 0 ? order : 0);
        if (count < 0) {
            throw std::runtime_error("ref_flac: negative partition size");
        }
        const int rp = static_cast<int>(br.read_bits(pbits));
        if (rp == escape) {
            const int rb = static_cast<int>(br.read_bits(5));
            if (rb == 0) {
                for (int i = 0; i < count; ++i) out[idx++] = 0;
            } else {
                for (int i = 0; i < count; ++i) {
                    out[idx++] = br.read_signed(rb);
                }
            }
        } else {
            for (int i = 0; i < count; ++i) {
                out[idx++] = br.read_rice_signed(rp);
            }
        }
    }
}

inline void decode_subframe(BitReader& br, i32* out,
                             int block_size, int bps) {
    (void)br.read_bits(1); // zero padding bit
    const int type = static_cast<int>(br.read_bits(6));
    const bool has_wasted = br.read_bits(1) != 0;
    int wasted = 0;
    if (has_wasted) {
        wasted = 1;
        while (br.read_bits(1) == 0) ++wasted;
    }
    const int ebps = bps - wasted;
    if (ebps <= 0) {
        throw std::runtime_error("ref_flac: wasted >= bps");
    }

    if (type == 0) { // constant
        const i32 v = br.read_signed(ebps) << wasted;
        for (int i = 0; i < block_size; ++i) out[i] = v;
        return;
    }
    if (type == 1) { // verbatim
        for (int i = 0; i < block_size; ++i) {
            out[i] = br.read_signed(ebps) << wasted;
        }
        return;
    }
    if ((type & 0b111000) == 0b001000) { // fixed
        const int order = type & 0b111;
        if (order > 4) {
            throw std::runtime_error("ref_flac: bad fixed order");
        }
        for (int i = 0; i < order; ++i) out[i] = br.read_signed(ebps);
        std::vector<i32> res(static_cast<std::size_t>(block_size), 0);
        decode_residual(br, res.data(), block_size, order);
        for (int i = order; i < block_size; ++i) {
            const i64 pred = fixed_predict(&out[i], order);
            const i64 v = i64(res[static_cast<std::size_t>(i)]) + pred;
            if (v < std::numeric_limits<i32>::min() ||
                v > std::numeric_limits<i32>::max()) {
                throw std::runtime_error(
                    "ref_flac: reconstructed sample out of i32");
            }
            out[i] = static_cast<i32>(v);
        }
        if (wasted) for (int i = 0; i < block_size; ++i) out[i] <<= wasted;
        return;
    }
    if ((type & 0b100000) != 0) { // LPC
        const int order = (type & 0b11111) + 1;
        for (int i = 0; i < order; ++i) out[i] = br.read_signed(ebps);
        const int prec = static_cast<int>(br.read_bits(4)) + 1;
        if (prec == 16) {
            throw std::runtime_error("ref_flac: bad LPC precision");
        }
        const int shift = br.read_signed(5);
        std::vector<i32> coefs(static_cast<std::size_t>(order));
        for (auto& c : coefs) c = br.read_signed(prec);
        std::vector<i32> res(static_cast<std::size_t>(block_size), 0);
        decode_residual(br, res.data(), block_size, order);
        for (int i = order; i < block_size; ++i) {
            i64 sum = 0;
            for (int j = 0; j < order; ++j) {
                sum += i64(coefs[static_cast<std::size_t>(j)]) *
                       i64(out[i - 1 - j]);
            }
            const i64 pred = (shift >= 0)
                ? (sum >> shift)
                : (sum * (i64{1} << static_cast<unsigned>(-shift)));
            const i64 v = i64(res[static_cast<std::size_t>(i)]) + pred;
            if (v < std::numeric_limits<i32>::min() ||
                v > std::numeric_limits<i32>::max()) {
                throw std::runtime_error(
                    "ref_flac: reconstructed sample out of i32");
            }
            out[i] = static_cast<i32>(v);
        }
        if (wasted) for (int i = 0; i < block_size; ++i) out[i] <<= wasted;
        return;
    }
    throw std::runtime_error("ref_flac: unknown subframe type");
}

} // namespace detail

// ---------------------------------------------------------------------------
// Top-level decode.
// ---------------------------------------------------------------------------
inline StreamInfo parse_streaminfo(std::span<const u8> flac) {
    if (flac.size() < 4 + 4 + 34) {
        throw std::runtime_error("ref_flac: file too short");
    }
    if (std::memcmp(flac.data(), "fLaC", 4) != 0) {
        throw std::runtime_error("ref_flac: missing fLaC marker");
    }
    if ((flac[4] & 0x7F) != 0) {
        throw std::runtime_error(
            "ref_flac: first block is not STREAMINFO");
    }
    const u32 len = (u32(flac[5]) << 16) | (u32(flac[6]) << 8) | u32(flac[7]);
    if (len < 34) {
        throw std::runtime_error("ref_flac: short STREAMINFO");
    }
    const u8* b = flac.data() + 8;
    StreamInfo si;
    si.min_block_size = (int(b[0]) << 8) | b[1];
    si.max_block_size = (int(b[2]) << 8) | b[3];
    si.sample_rate = (int(b[10]) << 12) | (int(b[11]) << 4)
                   | (int(b[12]) >> 4);
    si.channels = int((b[12] >> 1) & 0x07) + 1;
    si.bits_per_sample = int(((u32(b[12]) & 0x01) << 4)
                            | (u32(b[13]) >> 4)) + 1;
    si.total_samples = (u64(b[13] & 0x0F) << 32)
                     | (u64(b[14]) << 24)
                     | (u64(b[15]) << 16)
                     | (u64(b[16]) << 8)
                     |  u64(b[17]);
    std::memcpy(si.md5.data(), b + 18, 16);
    return si;
}

inline Result decode(std::span<const u8> flac) {
    Result out;
    out.info = parse_streaminfo(flac);
    const int stream_bps = out.info.bits_per_sample;

    // Skip metadata chain.
    std::size_t pos = 4;
    while (pos + 4 <= flac.size()) {
        const u8 first = flac[pos];
        const bool last = (first & 0x80u) != 0;
        const u32 len = (u32(flac[pos + 1]) << 16)
                      | (u32(flac[pos + 2]) << 8)
                      |  u32(flac[pos + 3]);
        pos += 4 + len;
        if (last) break;
    }
    if (pos > flac.size()) {
        throw std::runtime_error("ref_flac: truncated metadata chain");
    }

    // Decode frames.
    while (pos + 2 <= flac.size()) {
        if (flac[pos] != 0xFF || (flac[pos + 1] & 0xFE) != 0xF8) {
            throw std::runtime_error("ref_flac: bad frame sync");
        }
        const std::size_t frame_start = pos;
        BitReader br(flac.data() + pos, flac.size() - pos);

        // --- Frame header ---
        const u32 sync = br.read_bits(14);
        if (sync != 0x3FFE) {
            throw std::runtime_error("ref_flac: bad sync code");
        }
        (void)br.read_bits(1); // reserved
        (void)br.read_bits(1); // blocking strategy
        const int bs_code = static_cast<int>(br.read_bits(4));
        const int sr_code = static_cast<int>(br.read_bits(4));
        const int ch_code = static_cast<int>(br.read_bits(4));
        const int ss_code = static_cast<int>(br.read_bits(3));
        (void)br.read_bits(1); // reserved
        // UTF-8 frame/sample number.
        const u32 first_byte = br.read_bits(8);
        if ((first_byte & 0x80u) == 0) {
            // single byte
        } else if ((first_byte & 0xE0u) == 0xC0u) {
            (void)br.read_bits(8);
        } else if ((first_byte & 0xF0u) == 0xE0u) {
            (void)br.read_bits(8); (void)br.read_bits(8);
        } else if ((first_byte & 0xF8u) == 0xF0u) {
            (void)br.read_bits(8); (void)br.read_bits(8);
            (void)br.read_bits(8);
        } else if ((first_byte & 0xFCu) == 0xF8u) {
            (void)br.read_bits(8); (void)br.read_bits(8);
            (void)br.read_bits(8); (void)br.read_bits(8);
        } else if ((first_byte & 0xFEu) == 0xFCu) {
            for (int i = 0; i < 5; ++i) (void)br.read_bits(8);
        } else if (first_byte == 0xFEu) {
            // 7-byte form (36-bit sample number).
            for (int i = 0; i < 6; ++i) (void)br.read_bits(8);
        } else {
            throw std::runtime_error("ref_flac: bad UTF-8 number");
        }
        int block_size = 0;
        switch (bs_code) {
            case 1: block_size = 192; break;
            case 2: block_size = 576; break;
            case 3: block_size = 1152; break;
            case 4: block_size = 2304; break;
            case 5: block_size = 4608; break;
            case 6: block_size = static_cast<int>(br.read_bits(8)) + 1; break;
            case 7: block_size = static_cast<int>(br.read_bits(16)) + 1; break;
            case 0:
                throw std::runtime_error("ref_flac: reserved block size code");
            default:
                block_size = 256 << (bs_code - 8);
                break;
        }
        switch (sr_code) {
            case 12: (void)br.read_bits(8); break;
            case 13: case 14: (void)br.read_bits(16); break;
            default: break;
        }
        int bps = stream_bps;
        switch (ss_code) {
            case 0: bps = stream_bps; break;
            case 1: bps = 8;  break;
            case 2: bps = 12; break;
            case 4: bps = 16; break;
            case 5: bps = 20; break;
            case 6: bps = 24; break;
            default:
                throw std::runtime_error("ref_flac: bad sample-size code");
        }
        (void)br.read_bits(8); // CRC-8 (skipped; goal is sample
                                // cross-check, not strict validation)
        const int channels = (ch_code < 8) ? ch_code + 1 : 2;

        // --- Subframes ---
        // one buffer per channel. The previous two-buffer
        // form aliased channels 2..7 onto ch1.
        std::vector<std::vector<i32>> chs(
            static_cast<std::size_t>(channels),
            std::vector<i32>(static_cast<std::size_t>(block_size)));
        const bool stereo_decorr = (ch_code == 8 || ch_code == 9
                                    || ch_code == 10);
        if (stereo_decorr) {
            detail::decode_subframe(br, chs[0].data(), block_size, bps);
            detail::decode_subframe(br, chs[1].data(), block_size, bps + 1);
        } else {
            for (int c = 0; c < channels; ++c) {
                detail::decode_subframe(
                    br, chs[static_cast<std::size_t>(c)].data(),
                    block_size, bps);
            }
        }
        // --- Align + CRC-16 ---
        br.align_to_byte();
        (void)br.read_bits(16);
        const std::size_t frame_end = frame_start + br.byte_position();
        if (frame_end > flac.size()) {
            throw std::runtime_error("ref_flac: frame overruns file");
        }
        // --- Interleave ---
        std::vector<i32> interleaved(
            static_cast<std::size_t>(block_size) *
            static_cast<std::size_t>(channels));
        for (int i = 0; i < block_size; ++i) {
            const std::size_t ui = static_cast<std::size_t>(i);
            if (stereo_decorr) {
                const i32 x = chs[0][ui];
                const i32 y = chs[1][ui];
                i32 l = 0, r = 0;
                switch (ch_code) {
                case 8:  l = x;     r = x - y; break;
                case 9:  l = y + x; r = x;     break;
                default: {
                    const i32 half = y >> 1;
                    const i32 odd  = y & 1;
                    l = x + half + odd;
                    r = x - half;
                    break;
                }
                }
                interleaved[ui * 2 + 0] = l;
                interleaved[ui * 2 + 1] = r;
            } else {
                for (int c = 0; c < channels; ++c) {
                    interleaved[ui * static_cast<std::size_t>(channels) +
                                static_cast<std::size_t>(c)] =
                        chs[static_cast<std::size_t>(c)][ui];
                }
            }
        }
        out.samples.insert(out.samples.end(),
                           interleaved.begin(), interleaved.end());
        ++out.frames_decoded;
        pos = frame_end;
    }
    return out;
}

} // namespace ref_flac