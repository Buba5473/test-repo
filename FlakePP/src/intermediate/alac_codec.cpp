// Flake++ — src/intermediate/alac_codec.cpp
// reference-faithful ALAC core: ported from FFmpeg libavcodec/alac.c
// (LGPL-2.1+), rewritten for C++23. See NOTICE.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/alac_codec.hpp"
#include "flakepp/bytes.hpp"
#include "flakepp/bitstream_msb.hpp"
#include <algorithm>
#include <cstring>
#include <vector>

namespace flakepp::intermediate::alac {
namespace {
using flakepp::bytes::rd_be32;

class BitReaderAlac : public flakepp::bitstream::MsbReaderBase {
public:
    BitReaderAlac(const u8* d, std::size_t n) : MsbReaderBase(d, n) {}
    std::size_t pos() const noexcept { return bit_position(); }
    void set_pos(std::size_t p) noexcept { seek_bit(p); }
};

inline int sign_only(i32 v) noexcept { return (v > 0) - (v < 0); }
inline i32 sign_extend(i32 x, int bps) noexcept {
    const int sh = 32 - bps;
    if (sh <= 0) return x;
    return static_cast<i32>(static_cast<u32>(x) << sh) >> sh;
}
inline int log2i(u32 v) noexcept { return v ? flakepp::bit_width(v) - 1 : 0; }

// ALAC's non-standard Rice scalar (FFmpeg decode_scalar).
u32 decode_scalar(BitReaderAlac& br, int k, int bps) {
    u32 x = 0;
    while (x < 9 && br.read_bits(1) == 0) ++x;
    if (x > 8) return br.read_bits(bps);
    if (k != 1) {
        const std::size_t save = br.pos();
        const u32 extra = br.read_bits(k);
        x = (x << k) - x;
        if (extra > 1) x += extra - 1;
        else br.set_pos(save + static_cast<std::size_t>(k - 1));
    }
    return x;
}

void rice_decompress(BitReaderAlac& br, std::vector<i32>& out, int n, int bps,
                     int hist_mult, u32 initial_history, int rice_limit) {
    out.assign(static_cast<std::size_t>(n), 0);
    u32 history = initial_history;
    int sign_modifier = 0;
    for (int i = 0; i < n; ++i) {
        u32 v = (history >> 9) + 3; int k = 0;
        while (v > 1) { v >>= 1; ++k; }
        k = std::min(k, rice_limit);
        u32 x = decode_scalar(br, k, bps);
        x += static_cast<u32>(sign_modifier); sign_modifier = 0;
        out[static_cast<std::size_t>(i)] =
            static_cast<i32>((x >> 1) ^ (0u - (x & 1u)));
        if (x > 0xFFFFu) history = 0xFFFFu;
        else history += x * static_cast<u32>(hist_mult)
                      - ((history * static_cast<u32>(hist_mult)) >> 9);
        if (history < 128 && i + 1 < n) {
            int k2 = 7 - log2i(history) + static_cast<int>((history + 16) >> 6);
            k2 = std::clamp(k2, 0, rice_limit);
            int block = static_cast<int>(decode_scalar(br, k2, 16));
            if (block > 0) {
                if (block >= n - i) block = n - i - 1;
                for (int j = 1; j <= block; ++j)
                    out[static_cast<std::size_t>(i + j)] = 0;
                i += block;
            }
            if (block <= 0xFFFF) sign_modifier = 1;
            history = 0;
        }
    }
}

// Adaptive FIR predictor with per-sample coefficient adaptation (FFmpeg).
void lpc_prediction(const std::vector<i32>& err, std::vector<i32>& out,
                    int n, int bps, std::vector<i32>& coefs,
                    int order, int quant) {
    out.assign(static_cast<std::size_t>(n), 0);
    out[0] = err[0];
    if (n <= 1) return;
    if (order == 0) {
        for (int i = 1; i < n; ++i)
            out[static_cast<std::size_t>(i)] = err[static_cast<std::size_t>(i)];
        return;
    }
    if (order == 31) {
        for (int i = 1; i < n; ++i)
            out[static_cast<std::size_t>(i)] = sign_extend(
                out[static_cast<std::size_t>(i - 1)] +
                err[static_cast<std::size_t>(i)], bps);
        return;
    }
    int i = 1;
    for (; i <= order && i < n; ++i)
        out[static_cast<std::size_t>(i)] = sign_extend(
            out[static_cast<std::size_t>(i - 1)] +
            err[static_cast<std::size_t>(i)], bps);
    int pred_idx = 0;
    for (; i < n; ++i) {
        const i32 d = out[static_cast<std::size_t>(pred_idx++)];
        i64 val = 0;
        for (int j = 0; j < order; ++j)
            val += static_cast<i64>(out[static_cast<std::size_t>(i - 1 - j)] - d)
                 * coefs[static_cast<std::size_t>(j)];
        val = (val + (i64{1} << (quant - 1))) >> quant;
        val += d + err[static_cast<std::size_t>(i)];
        out[static_cast<std::size_t>(i)] = sign_extend(static_cast<i32>(val), bps);
        u32 error_val = static_cast<u32>(err[static_cast<std::size_t>(i)]);
        const int error_sign = sign_only(err[static_cast<std::size_t>(i)]);
        if (error_sign) {
            for (int j = 0; j < order &&
                 static_cast<int>(error_val * static_cast<u32>(error_sign)) > 0; ++j) {
                int dv = d - out[static_cast<std::size_t>(i - 1 - j)];
                const int sgn = sign_only(dv) * error_sign;
                coefs[static_cast<std::size_t>(j)] -= static_cast<i32>(sgn);
                dv *= sgn;
                error_val -= static_cast<u32>((dv >> quant) * (j + 1));
            }
        }
    }
}

void decode_element(BitReaderAlac& br, std::vector<std::vector<i32>>& planes,
                    std::size_t ch_start, int n, int channels,
                    const Cookie& cookie, int extra_bits) {
    const int bps = cookie.bit_depth - extra_bits + channels - 1;
    if (bps < 1 || bps > 32) throw FormatError("alac: invalid bps");
    int decorr_shift = 0, decorr_weight = 0;
    if (channels == 2) {
        decorr_shift  = static_cast<int>(br.read_bits(8));
        decorr_weight = static_cast<int>(br.read_bits(8));
        if (decorr_weight && decorr_shift > 31)
            throw FormatError("alac: invalid decorrelation shift");
    }
    std::vector<i32> coefs[2]; int order[2] = {0, 0}, quant[2] = {0, 0};
    int rmod[2] = {0, 0}, ptype[2] = {0, 0};
    for (int c = 0; c < channels; ++c) {
        ptype[c] = static_cast<int>(br.read_bits(4));
        quant[c] = static_cast<int>(br.read_bits(4));
        rmod[c]  = static_cast<int>(br.read_bits(3));
        order[c] = static_cast<int>(br.read_bits(5));
        if (order[c] > 32 || quant[c] == 0)
            throw FormatError("alac: invalid predictor header");
        coefs[c].assign(static_cast<std::size_t>(order[c]), 0);
        for (int i = order[c] - 1; i >= 0; --i)
            coefs[c][static_cast<std::size_t>(i)] = br.read_signed(16);
    }
    std::vector<std::vector<i32>> extra(
        static_cast<std::size_t>(channels),
        std::vector<i32>(static_cast<std::size_t>(n), 0));
    if (extra_bits) {
        for (int i = 0; i < n; ++i)
            for (int c = 0; c < channels; ++c)
                extra[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] =
                    static_cast<i32>(br.read_bits(extra_bits));
    }
    std::vector<i32> err, pcm[2];
    for (int c = 0; c < channels; ++c) {
        const int hm = rmod[c] * cookie.rice_history_mult / 4;
        rice_decompress(br, err, n, bps, hm,
                        cookie.rice_initial_history, cookie.rice_kmodifier);
        if (ptype[c] == 15)
            lpc_prediction(err, err, n, bps, coefs[c], 31, 0);
        else if (ptype[c] > 0)
            throw FormatError("alac: unknown prediction type");
        lpc_prediction(err, pcm[c], n, bps, coefs[c], order[c], quant[c]);
    }
    if (channels == 2 && decorr_weight) {
        for (int i = 0; i < n; ++i) {
            i32 a = pcm[0][static_cast<std::size_t>(i)];
            i32 b = pcm[1][static_cast<std::size_t>(i)];
            a -= static_cast<i32>((static_cast<i64>(b) * decorr_weight) >> decorr_shift);
            b += a;
            pcm[0][static_cast<std::size_t>(i)] = b;
            pcm[1][static_cast<std::size_t>(i)] = a;
        }
    }
    for (int c = 0; c < channels; ++c) {
        auto& dst = planes[ch_start + static_cast<std::size_t>(c)];
        dst.reserve(dst.size() + static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) {
            i32 s = pcm[c][static_cast<std::size_t>(i)];
            if (extra_bits)
                s = (s << extra_bits) |
                    extra[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)];
            dst.push_back(s);
        }
    }
}
} // namespace

Cookie parse_cookie(std::span<const u8> body) {
    if (body.size() < 24) throw FormatError("alac: cookie shorter than 24 bytes");
    Cookie c;
    c.frame_length         = rd_be32(body.data() + 0);
    c.bit_depth            = body[5];
    c.rice_history_mult    = body[6];
    c.rice_initial_history = body[7];
    c.rice_kmodifier       = body[8];
    c.num_channels         = body[9];
    c.max_run              = static_cast<u16>((u16(body[10]) << 8) | body[11]);
    c.max_frame_bytes      = rd_be32(body.data() + 12);
    c.avg_bit_rate         = rd_be32(body.data() + 16);
    c.sample_rate          = rd_be32(body.data() + 20);
    if (c.bit_depth != 16 && c.bit_depth != 20 &&
        c.bit_depth != 24 && c.bit_depth != 32)
        throw FormatError("alac: unsupported bit depth");
    if (c.rice_kmodifier == 0)
        throw FormatError("alac: rice limit 0 not supported");
    return c;
}

encode::AudioBuffer decode_frame(std::span<const u8> frame, const Cookie& cookie) {
    if (frame.empty()) throw FormatError("alac: empty frame");
    const int n_channels = cookie.num_channels;
    if (n_channels < 1 || n_channels > 8)
        throw FormatError("alac: channel count out of range");
    BitReaderAlac br(frame.data(), frame.size());
    std::vector<std::vector<i32>> planes(static_cast<std::size_t>(n_channels));
    std::size_t ch_idx = 0;
    while (!br.eof()) {
        const int element = static_cast<int>(br.read_bits(3));
        if (element == 7) break;                       // END
        if (element == 5 || element == 6)
            throw FormatError("alac: CCE/PCE elements not supported");
        if (element > 4) throw FormatError("alac: bad element type");
        const int elem_channels = (element == 1 || element == 2) ? 2 : 1;
        (void)br.read_bits(4);                          // instance tag
        (void)br.read_bits(12);                         // unused
        const bool has_size = br.read_bits(1) != 0;
        const int extra_bits = static_cast<int>(br.read_bits(2)) << 3;
        const bool is_compressed = br.read_bits(1) == 0;
        int n = static_cast<int>(cookie.frame_length);
        if (has_size) n = static_cast<int>(br.read_bits(32));
        if (n <= 0 || n > (1 << 20))
            throw FormatError("alac: unreasonable frame length");
        if (ch_idx + static_cast<std::size_t>(elem_channels) > planes.size())
            throw FormatError("alac: too many element channels");
        if (is_compressed) {
            decode_element(br, planes, ch_idx, n, elem_channels, cookie, extra_bits);
        } else {
            for (int i = 0; i < n; ++i)
                for (int c = 0; c < elem_channels; ++c)
                    planes[ch_idx + static_cast<std::size_t>(c)]
                        .push_back(br.read_signed(cookie.bit_depth));
        }
        ch_idx += static_cast<std::size_t>(elem_channels);
    }
    if (ch_idx != static_cast<std::size_t>(n_channels))
        throw FormatError("alac: channel count mismatch");
    encode::AudioBuffer out;
    out.channels        = n_channels;
    out.bits_per_sample = cookie.bit_depth;
    out.sample_rate     = static_cast<int>(cookie.sample_rate);
    const std::size_t n = planes[0].size();
    out.total_frames    = n;
    out.samples.resize(n * static_cast<std::size_t>(n_channels));
    for (std::size_t i = 0; i < n; ++i)
        for (std::size_t c = 0; c < planes.size(); ++c)
            out.samples[i * planes.size() + c] = planes[c][i];
    return out;
}
} // namespace flakepp::intermediate::alac
