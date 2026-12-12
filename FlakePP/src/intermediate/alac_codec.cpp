// Flake++ — src/intermediate/alac_codec.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/alac_codec.hpp"

#include "flakepp/bytes.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

namespace flakepp::intermediate::alac {

namespace {

using flakepp::bytes::rd_be32;

class BitReaderAlac {
public:
    BitReaderAlac(const u8* d, std::size_t n) : d_(d), n_(n) {}

    u32 read_bits(int bits) {
        if (bits < 0 || bits > 32) {
            throw FormatError("alac: bad read_bits width");
        }
        u32 v = 0;
        for (int i = 0; i < bits; ++i) {
            if (pos_ >= n_ * 8) {
                throw FormatError("alac: unexpected end of stream");
            }
            const std::size_t byte = pos_ >> 3;
            const int bit = 7 - int(pos_ & 7u);
            ++pos_;
            v = (v << 1) | ((d_[byte] >> bit) & 1u);
        }
        return v;
    }
    i32 read_signed(int n) {
        const u32 v = read_bits(n);
        if (n < 32 && (v & (1u << (n - 1)))) {
            return static_cast<i32>(v | ~((1u << n) - 1u));
        }
        return static_cast<i32>(v);
    }
    bool eof() const noexcept { return pos_ >= n_ * 8; }

private:
    const u8* d_;
    std::size_t n_;
    std::size_t pos_ = 0;
};

struct ChannelSamples {
    std::vector<i32> data;
    int order = 0;
    int shift = 0;
    std::vector<i32> coefs;
};

void decode_channel(BitReaderAlac& br, ChannelSamples& ch,
                    int n_samples, int bps,
                    int rice_history_mult, int rice_initial_history,
                    int k_modifier) {
    ch.data.resize(static_cast<std::size_t>(n_samples));
    const int prediction_type = int(br.read_bits(8));
    if (prediction_type != 0) {
        for (int i = 0; i < n_samples; ++i) {
            ch.data[static_cast<std::size_t>(i)] = br.read_signed(bps);
        }
        return;
    }
    const int quant = int(br.read_bits(4));
    const int rice_mod = int(br.read_bits(3));
    (void)br.read_bits(1);
    const int order = int(br.read_bits(5));
    if (order > 32) {
        throw FormatError("alac: predictor order > 32");
    }
    ch.order = order;
    ch.shift = quant;
    ch.coefs.assign(static_cast<std::size_t>(order), 0);
    for (int i = 0; i < order; ++i) {
        ch.coefs[static_cast<std::size_t>(i)] = br.read_signed(16);
    }
    for (int i = 0; i < order; ++i) {
        ch.data[static_cast<std::size_t>(i)] = br.read_signed(bps);
    }
    u32 history = static_cast<u32>(rice_initial_history);
    const int effective_km = (k_modifier > 0) ? k_modifier
                                               : rice_mod + 4;
    for (int i = order; i < n_samples; ++i) {
        u32 v = (history >> 9) + 3;
        int k = 0;
        while (v > 1) { v >>= 1; ++k; }
        if (effective_km > 0 && k > effective_km) k = effective_km;
        if (k > bps) k = bps;
        u32 unary = 0;
        while (unary < 9 && br.read_bits(1) == 0) ++unary;
        u32 zz;
        if (unary == 9) {
            zz = br.read_bits(bps);
        } else if (k > 0) {
            zz = (unary << k) | br.read_bits(k);
        } else {
            zz = unary;
        }
        const i32 sample =
            static_cast<i32>((zz >> 1) ^ (0u - (zz & 1u)));
        if (zz > 0xFFFFu) {
            history = 0xFFFFu;
        } else {
            const i32 delta =
                static_cast<i32>(zz * static_cast<u32>(rice_history_mult))
              - static_cast<i32>(
                    (history * static_cast<u32>(rice_history_mult)) >> 9);
            const i32 h = static_cast<i32>(history) + delta;
            history = static_cast<u32>(h < 0 ? 0 : h);
        }
        i64 pred = 0;
        for (int j = 0; j < order; ++j) {
            pred += i64(ch.coefs[static_cast<std::size_t>(j)]) *
                    i64(ch.data[static_cast<std::size_t>(i - 1 - j)]);
        }
        pred >>= quant;
        ch.data[static_cast<std::size_t>(i)] =
            static_cast<i32>(i64(sample) + pred);
    }
}

void decode_element(BitReaderAlac& br,
                    std::vector<std::vector<i32>>& planes,
                    std::size_t ch_start,
                    int n_frames, int channels, int bps,
                    int rice_history_mult, int rice_initial_history,
                    int k_modifier) {
    ChannelSamples ch0, ch1;
    if (channels == 1) {
        decode_channel(br, ch0, n_frames, bps,
                       rice_history_mult, rice_initial_history, k_modifier);
        auto& dst = planes[ch_start];
        dst.reserve(dst.size() + static_cast<std::size_t>(n_frames));
        for (int i = 0; i < n_frames; ++i) {
            dst.push_back(ch0.data[static_cast<std::size_t>(i)]);
        }
        return;
    }
    const int interlacing_shift      = int(br.read_bits(8));
    const int interlacing_leftweight = int(br.read_bits(8));
    decode_channel(br, ch0, n_frames, bps,
                   rice_history_mult, rice_initial_history, k_modifier);
    decode_channel(br, ch1, n_frames, bps,
                   rice_history_mult, rice_initial_history, k_modifier);
    auto& dst_l = planes[ch_start];
    auto& dst_r = planes[ch_start + 1];
    if (interlacing_shift == 0) {
        for (int i = 0; i < n_frames; ++i) {
            dst_l.push_back(ch0.data[static_cast<std::size_t>(i)]);
            dst_r.push_back(ch1.data[static_cast<std::size_t>(i)]);
        }
        return;
    }
    for (int i = 0; i < n_frames; ++i) {
        const i64 u = ch0.data[static_cast<std::size_t>(i)];
        const i64 v = ch1.data[static_cast<std::size_t>(i)];
        const i64 left  = v + ((u * interlacing_leftweight)
                               >> interlacing_shift);
        const i64 right = left - u;
        dst_l.push_back(static_cast<i32>(left));
        dst_r.push_back(static_cast<i32>(right));
    }
}

} // namespace

Cookie parse_cookie(std::span<const u8> body) {
    if (body.size() < 24) {
        throw FormatError("alac: cookie shorter than 24 bytes");
    }
    Cookie c;
    c.frame_length = rd_be32(body.data() + 0);
    c.bit_depth    = body[5];
    c.rice_history_mult    = body[6];
    c.rice_initial_history = body[7];
    c.rice_kmodifier       = body[8];
    c.num_channels         = body[9];
    c.max_run              = static_cast<u16>(
        (u16(body[10]) << 8) | body[11]);
    c.max_frame_bytes = rd_be32(body.data() + 12);
    c.avg_bit_rate    = rd_be32(body.data() + 16);
    c.sample_rate     = rd_be32(body.data() + 20);
    if (c.bit_depth != 16 && c.bit_depth != 20 &&
        c.bit_depth != 24 && c.bit_depth != 32) {
        throw FormatError("alac: unsupported bit depth");
    }
    return c;
}

encode::AudioBuffer decode_frame(std::span<const u8> frame,
                                  const Cookie& cookie) {
    if (frame.empty()) {
        throw FormatError("alac: empty frame");
    }
    const int n_channels = cookie.num_channels;
    if (n_channels < 1 || n_channels > 8) {
        throw FormatError("alac: channel count out of range");
    }
    BitReaderAlac br(frame.data(), frame.size());
    std::vector<std::vector<i32>> planes(
        static_cast<std::size_t>(n_channels));
    std::size_t ch_idx = 0;
    while (!br.eof()) {
        const int element_type = int(br.read_bits(3));
        if (element_type == 7) break;   // END
        if (element_type == 4 || element_type == 5 ||
            element_type == 6) {
            continue;
        }
        if (element_type < 0 || element_type > 3) {
            throw FormatError("alac: bad element type");
        }
        const int elem_channels =
            (element_type == 1 || element_type == 2) ? 2 : 1;
        (void)br.read_bits(4);
        (void)br.read_bits(12);
        const bool has_size = br.read_bits(1) != 0;
        const int uncompressed_bytes = int(br.read_bits(2));
        const bool is_not_compressed = br.read_bits(1) != 0;
        int frame_len = int(cookie.frame_length);
        if (has_size) frame_len = int(br.read_bits(32));
        if (frame_len <= 0 || frame_len > (1 << 20)) {
            throw FormatError("alac: unreasonable frame length");
        }
        const int bps = cookie.bit_depth;
        if (ch_idx + static_cast<std::size_t>(elem_channels) >
            planes.size()) {
            throw FormatError("alac: too many element channels");
        }
        if (is_not_compressed) {
            const int sample_bytes = (bps + 7) / 8;
            (void)uncompressed_bytes;
            for (int i = 0; i < frame_len; ++i) {
                for (int c = 0; c < elem_channels; ++c) {
                    planes[ch_idx + static_cast<std::size_t>(c)]
                        .push_back(br.read_signed(sample_bytes * 8));
                }
            }
        } else {
            decode_element(br, planes, ch_idx, frame_len, elem_channels,
                           bps, cookie.rice_history_mult,
                           cookie.rice_initial_history,
                           cookie.rice_kmodifier);
        }
        ch_idx += static_cast<std::size_t>(elem_channels);
    }
    if (ch_idx != static_cast<std::size_t>(n_channels)) {
        throw FormatError("alac: channel count mismatch");
    }
    encode::AudioBuffer out;
    out.channels        = n_channels;
    out.bits_per_sample = cookie.bit_depth;
    out.sample_rate     = static_cast<int>(cookie.sample_rate);
    const std::size_t n = planes[0].size();
    out.total_frames    = n;
    out.samples.resize(n * static_cast<std::size_t>(n_channels));
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t c = 0; c < planes.size(); ++c) {
            out.samples[i * planes.size() + c] = planes[c][i];
        }
    }
    return out;
}

} // namespace flakepp::intermediate::alac
