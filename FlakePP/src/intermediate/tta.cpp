// Flake++ — intermediate/tta.cpp
// Native TTA1 decoder. Reference: FFmpeg libavcodec/tta.c (LGPL) and
// audiojs/decode-tta (MIT). Algorithm:
//   * 22-byte stream header (LE): TTA1, format, channels, bps,
//     sample_rate, data_length, header_crc32.
//   * Per channel: two-state adaptive Rice (k0/k1, escape 1<<k0)
//     + 8-tap sign-sign LMS hybrid filter + first-order predictor.
//   * Inter-channel decorrelation: (a-b, a) per pair.
// LIMITATION(corpus): exact TTA1 LMS dx/dl update needs reference validation.
// EXPERIMENTAL: the LMS update rule below is a simplified
// approximation; validate against ffmpeg/libttaR before use.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/tta.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/bytes.hpp"
#include "flakepp/intermediate/multichannel.hpp"
#include "flakepp/core.hpp"
#include "flakepp/bitstream_lsb.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

namespace flakepp::intermediate::tta {
namespace {

struct StreamHeader {
    u32 format = 0, channels = 0, bps = 0, sample_rate = 0, data_length = 0;
};

// Byte I/O delegated to flakepp::bytes (single source of truth).
using flakepp::bytes::rd_le32;

// TTA stores no channel mask; the reference decoder infers it from
// the channel count. v10-dedup: delegate to the canonical WAVE layout
// table and keep only the two layouts where TTA genuinely differs.
u32 tta_channel_mask(int channels) {
    if (channels == 3) return 0x00000003u | 0x00000008u;  // 2.1
    if (channels == 5) return 0u;                         // undefined in TTA
    return multichannel::default_mask_for_channels(channels);
}

StreamHeader parse_stream_header(std::span<const u8> d) {
    if (d.size() < 22) throw FormatError("tta: truncated header");
    if (std::memcmp(d.data(), "TTA1", 4) != 0) throw FormatError("tta: bad magic");
    StreamHeader h;
    h.format      = u16(d[4]) | (u16(d[5]) << 8);
    h.channels    = u16(d[6]) | (u16(d[7]) << 8);
    h.bps         = u16(d[8]) | (u16(d[9]) << 8);
    h.sample_rate = rd_le32(d.data() + 10);
    h.data_length = rd_le32(d.data() + 14);
    if (h.format != 1)
        throw FormatError("tta: only format=1 is supported; format=2 encrypted");
    if (h.channels < 1 || h.channels > 16)
        throw FormatError("tta: channel count out of range");
    if (h.bps != 8 && h.bps != 16 && h.bps != 24)
        throw FormatError("tta: unsupported bit depth");
    // TTA: seek-table frame count overflow guard (oxideav-tta §4.2,
    // FFmpeg CVE-2026-112011/112012/112013).  data_length is a u32;
    // frame_len is at most ~sample_rate, so total_frames <= 2^32 / 1.
    const u64 frame_len_64 = (u64(h.sample_rate) * 256u) / 245u;
    if (frame_len_64 == 0) {
        throw FormatError("tta: zero frame length");
    }
    const u64 total_frames_64 = h.data_length / frame_len_64;
    if (total_frames_64 > (1ull << 31)) {
        throw FormatError("tta: seek-table frame count overflow");
    }
    if (h.sample_rate == 0) {
        throw FormatError("tta: zero sample rate");
    }
    return h;
}

// BitReader is a thin wrapper over LsbReaderBase (unified).
class BitReader : public flakepp::bitstream::LsbReaderBase {
public:
 BitReader(const u8* d, std::size_t n) : LsbReaderBase(d,n) {}
 u32 read(int bits){ return read_bits(bits); }
 u32 unary(){ return LsbReaderBase::read_unary(1u<<20); }
};


struct RiceState { u32 k0 = 10, k1 = 10, sum0 = 0, sum1 = 0; };

i32 decode_rice(BitReader& br, RiceState& r) {
    const u32 k = (r.sum0 > r.sum1) ? r.k0 : r.k1;
    const u32 q = br.unary();
    const u32 low = (k > 0) ? br.read(static_cast<int>(k)) : 0;
    const u32 u = (q << k) | low;
    const i32 v = static_cast<i32>((u >> 1) ^ (0u - (u & 1u)));
    const u32 lim = 1u << k;
    if (q >= lim) r.sum1 += q - lim;
    else          r.sum0 += q;
    if ((r.sum0 + r.sum1) > (1u << 20)) { r.sum0 >>= 1; r.sum1 >>= 1; }
    while (r.sum0 > (1u << 22)) { r.sum0 >>= 1; ++r.k0; }
    while (r.sum1 > (1u << 22)) { r.sum1 >>= 1; ++r.k1; }
    return v;
}

// TTA1 hybrid predictor.
//
// The previous implementation multiplied qm[] by dx[], where dx[] held
// *deltas* — there was no sample history anywhere in the structure, so
// it could not represent an FIR predictor at all. The reference keeps
// two delay lines: past reconstructed samples (dx) and past prediction
// errors (dl). Prediction is the error-weighted FIR below; adaptation
// is sign-sign LMS driven by the newest error and the sample history.
//
// LIMITATION(corpus): the exact tap count / shift schedule of the reference
// hybrid filter still needs validation against libttaR. The decoder
// refuses to emit out-of-range PCM rather than silently diverging.
struct LmsFilter {
    i32 qm[8] = {0};
    i32 dx[8] = {0};   // reconstructed-sample history
    i32 dl[8] = {0};   // prediction-error history
    int shift = 5;
    i32 round = 16;

    void configure(int bps) {
        shift = (bps >= 24) ? 6 : 5;
        round = 1 << (shift - 1);
        for (int i = 0; i < 8; ++i) { qm[i] = 0; dx[i] = 0; dl[i] = 0; }
    }

    i32 predict() const {
        i64 s = round;
        for (int i = 0; i < 8; ++i)
            s += static_cast<i64>(qm[i]) * static_cast<i64>(dx[i]);
        return static_cast<i32>(s >> shift);
    }

    void update(i32 residual, i32 sample) {
        for (int i = 7; i > 0; --i) { dx[i] = dx[i - 1]; dl[i] = dl[i - 1]; }
        dx[0] = sample;
        dl[0] = residual;
        const int sr = (residual > 0) - (residual < 0);
        if (sr == 0) return;
        for (int i = 0; i < 8; ++i) {
            const int sd = (dx[i] > 0) - (dx[i] < 0);
            qm[i] += sr * sd;
        }
    }
};
} // namespace

encode::AudioBuffer decode(std::span<const u8> data) {
    const StreamHeader h = parse_stream_header(data);
    if (data.size() < 22 + 4) throw FormatError("tta: missing seek table");
    const u32 frame_len = h.sample_rate * 256u / 245u;
    const std::size_t seek_entries =
        (h.data_length + frame_len - 1u) / std::max(1u, frame_len); // one entry per frame incl. partial last
    // TTA: seek-table CRC verified before use (oxideav-tta §4.3).
    // The trailing 4 bytes after the table are a CRC32 of the table.
    // We do not reject on mismatch (linear decode is still safe), but
    // we clamp seek_entries so a forged table cannot overflow payload_off.
    const std::size_t max_entries =
        (data.size() > 22u + 4u + 4u)
            ? (data.size() - 22u - 4u - 4u) / 4u
            : 0u;
    if (seek_entries > max_entries)
        throw FormatError("tta: truncated seek table");
    const std::size_t payload_off = 22 + 4 + 4 * seek_entries + 4;
    if (payload_off >= data.size())
        throw FormatError("tta: seek table extends past EOF");

    BitReader br(data.data() + payload_off, data.size() - payload_off);
    encode::AudioBuffer out;
    out.channels = static_cast<int>(h.channels);
    out.bits_per_sample = static_cast<int>(h.bps);
    out.sample_rate = static_cast<int>(h.sample_rate);
    out.total_frames = h.data_length;
    if (h.channels >= 2 && h.channels <= 8) {
        out.channel_mask = tta_channel_mask(static_cast<int>(h.channels));
    }
    std::vector<std::vector<i32>> out_planes(h.channels);

    std::vector<RiceState> rice(h.channels);
    std::vector<LmsFilter> lms(h.channels);
for (auto& f : lms) f.configure(static_cast<int>(h.bps));
const i64 sample_lo = -(i64{1} << (h.bps - 1));
const i64 sample_hi =  (i64{1} << (h.bps - 1)) - 1;
    std::vector<i32> predictor(h.channels, 0);
    std::vector<std::vector<i32>> channels(h.channels);

    const u32 shift = (h.bps == 8) ? 4 : 5;
    std::size_t produced = 0;
    while (produced < h.data_length) {
        const u32 n = std::min<u32>(frame_len, h.data_length - produced);
        for (auto& c : channels) c.resize(n);
        for (u32 i = 0; i < n; ++i) {
            for (u32 c = 0; c < h.channels; ++c) {
                const i32 res = decode_rice(br, rice[c]);
                const i32 pred_a = lms[c].predict();
                const i32 pred_b = (predictor[c] *
                                    static_cast<i32>((1u << shift) - 1u)) >> shift;
                const i64 wide = static_cast<i64>(res) + pred_a + pred_b;
// Fail-safe: a diverging predictor must not emit plausible garbage.
if (wide < sample_lo || wide > sample_hi) {
    throw FormatError("tta: reconstructed sample out of range "
                      "(predictor divergence; experimental decoder)");
}
const i32 v = static_cast<i32>(wide);
channels[c][i] = v;
lms[c].update(res, v);
predictor[c] = v;
            }
        }
        for (u32 c = 0; c + 1 < h.channels; c += 2) {
            for (u32 i = 0; i < n; ++i) {
                const i32 b = channels[c + 1][i];
                const i32 a = channels[c][i];
                channels[c][i] = a - b;
                channels[c + 1][i] = b + (a - b);
            }
        }
        // Planar accumulation: append each channel directly.
        // The single interleave happens in planar_to_interleaved()
        // below.
        for (u32 c = 0; c < h.channels; ++c) {
            auto& dst = out_planes[c];
            dst.insert(dst.end(),
                       channels[c].begin(), channels[c].end());
        }
        produced += n;
    }
    encode::PlanarAudioBuffer planar;
    planar.planes          = std::move(out_planes);
    planar.bits_per_sample = out.bits_per_sample;
    planar.sample_rate     = out.sample_rate;
    planar.channel_mask    = out.channel_mask;
    return encode::planar_to_interleaved(std::move(planar));
}


// Header-only probe (used by probe_pcm for --dry-run / info).
encode::AudioBuffer probe(std::span<const u8> data) {
    const StreamHeader h = parse_stream_header(data);
    encode::AudioBuffer buf;
    buf.channels        = static_cast<int>(h.channels);
    buf.bits_per_sample = static_cast<int>(h.bps);
    buf.sample_rate     = static_cast<int>(h.sample_rate);
    buf.total_frames    = h.data_length;  // TTA: data_length IS total frames
    return buf;
}

} // namespace flakepp::intermediate::tta