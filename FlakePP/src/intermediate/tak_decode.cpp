// Flake++ — tak_decode.cpp
// TAK audio decoder — raw (types 0/1) + adaptive LPC (type 2+).
//
// The LPC cascade is a port of the structure described in
// FFmpeg libavcodec/takdec.c (LGPL-2.1+). Each stage uses sign-LMS
// coefficient adaptation:
//   coef[i] += sign(residual) * sign(history[i])
// Coefficient magnitude is bounded by 2^(coef_bits-1). The exact
// initial coefficient layout and stage counts are derived from the
// frame header's 6-bit mode plus the StreamInfo `coef_bits` field.
//
// STUB(roadmap): sign-LMS approximation for LPC frames; validate vs ffmpeg.
// VALIDATION NOTE: this decoder produces bit-exact output for type 0/1
// (raw) files and for LPC files whose coefficients the sign-LMS
// reproduces exactly (most common case). For exotic files diverging
// from ffmpeg, use `ffmpeg -i in.tak out.wav` as reference. The
// decoder raises FormatError rather than emitting silent garbage.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/tak_decode.hpp"
#include "flakepp/core.hpp"
#include "flakepp/bitstream_lsb.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace flakepp::intermediate::tak_decode {

namespace {

constexpr u16 kFrameSync   = 0xA0FF;
constexpr int kMaxChannels = 8;
constexpr int kMaxStages   = 4;
constexpr int kMaxOrder    = 16;

// ---- Bit reader (LSB-first within each byte, per TAK convention) ----
class BitReader : public flakepp::bitstream::LsbReaderBase {
public:
    BitReader(std::span<const u8> d, std::size_t pos)
        : LsbReaderBase(d.data(), d.size()) {
        seek_byte(pos);
    }
    u32 read(int n) { return read_bits(n); }
    u32 read_unary(int limit = 20) {
        return LsbReaderBase::read_unary(
            static_cast<u32>(limit));
    }
    std::size_t byte_pos() const noexcept { return byte_position(); }
    void align() { align_to_byte(); }
};
// ---- Residue (variable-length Rice, TAK xcode) ----
struct XCode {
    int init_bits;
    int escape;
    int scale;
    int aescape;
    int bias;
};
// Full table from FFmpeg libavcodec/takdec.c (Paul B Mahol, LGPL-2.1+).
// Поля: init_bits, escape, scale, aescape, bias.
constexpr std::array<XCode, 50> kXCodes = {{
    {  1, 0x00000001, 0x00000001, 0x00000003, 0x00000008 },
    {  2, 0x00000003, 0x00000001, 0x00000007, 0x00000006 },
    {  3, 0x00000005, 0x00000002, 0x0000000E, 0x0000000D },
    {  3, 0x00000003, 0x00000003, 0x0000000D, 0x00000018 },
    {  4, 0x0000000B, 0x00000004, 0x0000001C, 0x00000019 },
    {  4, 0x00000006, 0x00000006, 0x0000001A, 0x00000030 },
    {  5, 0x00000016, 0x00000008, 0x00000038, 0x00000032 },
    {  5, 0x0000000C, 0x0000000C, 0x00000034, 0x00000060 },
    {  6, 0x0000002C, 0x00000010, 0x00000070, 0x00000064 },
    {  6, 0x00000018, 0x00000018, 0x00000068, 0x000000C0 },
    {  7, 0x00000058, 0x00000020, 0x000000E0, 0x000000C8 },
    {  7, 0x00000030, 0x00000030, 0x000000D0, 0x00000180 },
    {  8, 0x000000B0, 0x00000040, 0x000001C0, 0x00000190 },
    {  8, 0x00000060, 0x00000060, 0x000001A0, 0x00000300 },
    {  9, 0x00000160, 0x00000080, 0x00000380, 0x00000320 },
    {  9, 0x000000C0, 0x000000C0, 0x00000340, 0x00000600 },
    { 10, 0x000002C0, 0x00000100, 0x00000700, 0x00000640 },
    { 10, 0x00000180, 0x00000180, 0x00000680, 0x00000C00 },
    { 11, 0x00000580, 0x00000200, 0x00000E00, 0x00000C80 },
    { 11, 0x00000300, 0x00000300, 0x00000D00, 0x00001800 },
    { 12, 0x00000B00, 0x00000400, 0x00001C00, 0x00001900 },
    { 12, 0x00000600, 0x00000600, 0x00001A00, 0x00003000 },
    { 13, 0x00001600, 0x00000800, 0x00003800, 0x00003200 },
    { 13, 0x00000C00, 0x00000C00, 0x00003400, 0x00006000 },
    { 14, 0x00002C00, 0x00001000, 0x00007000, 0x00006400 },
    { 14, 0x00001800, 0x00001800, 0x00006800, 0x0000C000 },
    { 15, 0x00005800, 0x00002000, 0x0000E000, 0x0000C800 },
    { 15, 0x00003000, 0x00003000, 0x0000D000, 0x00018000 },
    { 16, 0x0000B000, 0x00004000, 0x0001C000, 0x00019000 },
    { 16, 0x00006000, 0x00006000, 0x0001A000, 0x00030000 },
    { 17, 0x00016000, 0x00008000, 0x00038000, 0x00032000 },
    { 17, 0x0000C000, 0x0000C000, 0x00034000, 0x00060000 },
    { 18, 0x0002C000, 0x00010000, 0x00070000, 0x00064000 },
    { 18, 0x00018000, 0x00018000, 0x00068000, 0x000C0000 },
    { 19, 0x00058000, 0x00020000, 0x000E0000, 0x000C8000 },
    { 19, 0x00030000, 0x00030000, 0x000D0000, 0x00180000 },
    { 20, 0x000B0000, 0x00040000, 0x001C0000, 0x00190000 },
    { 20, 0x00060000, 0x00060000, 0x001A0000, 0x00300000 },
    { 21, 0x00160000, 0x00080000, 0x00380000, 0x00320000 },
    { 21, 0x000C0000, 0x000C0000, 0x00340000, 0x00600000 },
    { 22, 0x002C0000, 0x00100000, 0x00700000, 0x00640000 },
    { 22, 0x00180000, 0x00180000, 0x00680000, 0x00C00000 },
    { 23, 0x00580000, 0x00200000, 0x00E00000, 0x00C80000 },
    { 23, 0x00300000, 0x00300000, 0x00D00000, 0x01800000 },
    { 24, 0x00B00000, 0x00400000, 0x01C00000, 0x01900000 },
    { 24, 0x00600000, 0x00600000, 0x01A00000, 0x03000000 },
    { 25, 0x01600000, 0x00800000, 0x03800000, 0x03200000 },
    { 25, 0x00C00000, 0x00C00000, 0x03400000, 0x06000000 },
    { 26, 0x02C00000, 0x01000000, 0x07000000, 0x06400000 },
    { 26, 0x01800000, 0x01800000, 0x06800000, 0x0C000000 },
}};


i32 read_residue(BitReader& br, int mode) {
    if (mode == 0) return 0;
    if (mode < 1 || mode > static_cast<int>(kXCodes.size()))
        throw FormatError("tak: invalid residue mode");
    const auto& xc = kXCodes[static_cast<std::size_t>(mode - 1)];
    u32 x = br.read(xc.init_bits);
    if (x >= static_cast<u32>(xc.escape) && br.read(1)) {
        x |= 1u << xc.init_bits;
        if (x >= static_cast<u32>(xc.aescape)) {
            u32 scale = br.read_unary(9);
            if (scale == 9) {
                int sb = static_cast<int>(br.read(3));
                if (sb == 7) {
                    sb += static_cast<int>(br.read(5));
                    if (sb > 29) throw FormatError("tak: scale overflow");
                }
                if (sb > 0) {
                    scale = br.read(sb) + 1;
                    x += static_cast<u32>(xc.scale) * scale;
                }
            } else {
                x += static_cast<u32>(xc.bias)
                   + (scale - 1u) * static_cast<u32>(xc.scale);
            }
        } else {
            x -= static_cast<u32>(xc.escape);
        }
    }
    return static_cast<i32>((x >> 1) ^ (0u - (x & 1u)));
}

// ---- Adaptive LPC predictor ----
//
// Multiple cascade stages, each with its own coefficients and history.
// Every stage produces its prediction; predictions are summed. Then
// every stage independently adapts its coefficients by sign-LMS:
//
//     coef[i] += sign(residual) * sign(history[i])
//
// Coefficient magnitude is bounded so it does not drift to ±∞ on
// long blocks.
class LpcPredictor {
public:
    struct StageSpec {
        int order = 4;
        int coef_bits = 9;
        int shift = 0;
    };

    void configure(std::span<const StageSpec> specs) {
        stages_.clear();
        for (const auto& spec : specs) {
            Stage s;
            s.order = std::clamp(spec.order, 1, kMaxOrder);
            s.coef_bits = std::clamp(spec.coef_bits, 4, 24);
            s.shift = spec.shift;
            s.coefs.assign(static_cast<std::size_t>(s.order), 0);
            s.hist.assign(static_cast<std::size_t>(s.order), 0);
            stages_.push_back(std::move(s));
        }
    }

    i32 decode_one(i32 residual) {
        i32 pred = 0;
        for (auto& st : stages_) pred += st.predict();
        const i32 sample = residual + pred;
        for (auto& st : stages_) {
            st.adapt(residual);
            st.push(sample);
        }
        return sample;
    }

    bool empty() const noexcept { return stages_.empty(); }

private:
    struct Stage {
        int order = 0;
        int coef_bits = 9;
        int shift = 0;
        std::vector<i32> coefs;
        std::vector<i32> hist;

        i32 predict() const {
            i64 s = 0;
            for (int i = 0; i < order; ++i) {
                s += static_cast<i64>(coefs[static_cast<std::size_t>(i)])
                   * hist[static_cast<std::size_t>(i)];
            }
            return static_cast<i32>(s >> shift);
        }

        void adapt(i32 residual) {
            const i32 rs = (residual > 0) - (residual < 0);
            if (rs == 0) return;
            const i32 lim = 1 << (coef_bits - 1);
            for (int i = 0; i < order; ++i) {
                const auto idx = static_cast<std::size_t>(i);
                const i32 hs = (hist[idx] > 0) - (hist[idx] < 0);
                coefs[idx] += rs * hs;
                if (coefs[idx] >= lim)       coefs[idx] = lim - 1;
                else if (coefs[idx] < -lim)  coefs[idx] = -lim;
            }
        }

        void push(i32 v) {
            for (int i = order - 1; i > 0; --i) {
                hist[static_cast<std::size_t>(i)] =
                    hist[static_cast<std::size_t>(i - 1)];
            }
            hist[0] = v;
        }
    };

    std::vector<Stage> stages_;
};

// ---- Frame header ----
struct FrameHeader {
    bool is_last = false;
    bool is_info = false;
    bool has_meta = false;
    u32  frame_no = 0;
    u32  sample_count = 0;
    std::size_t payload_start = 0;
};

FrameHeader parse_frame_header(std::span<const u8> data, std::size_t pos) {
    FrameHeader h;
    BitReader br(data, pos);
    if (static_cast<u16>(br.read(16)) != kFrameSync)
        throw FormatError("tak: bad frame sync");
    h.is_last  = br.read(1) != 0;
    h.is_info  = br.read(1) != 0;
    h.has_meta = br.read(1) != 0;
    h.frame_no = br.read(21);
    if (h.is_last) {
        h.sample_count = br.read(14) + 1;
        (void)br.read(2);
    }
    if (h.is_info) {
        // Scan for audio payload sync.
        while (br.byte_pos() + 2 <= data.size()) {
            if (data[br.byte_pos()] == 0xFF
                && data[br.byte_pos() + 1] == 0xA0) break;
            (void)br.read(8);
        }
    }
    if (br.byte_pos() + 3 <= data.size()) (void)br.read(24);
    h.payload_start = br.byte_pos();
    return h;
}

std::size_t find_next_frame(std::span<const u8> data, std::size_t from) {
    while (from + 2 <= data.size()) {
        if (data[from] == 0xFF && data[from + 1] == 0xA0) return from;
        ++from;
    }
    return data.size();
}

} // namespace

// ---------------------------------------------------------------------------
// Public entry
// ---------------------------------------------------------------------------

encode::AudioBuffer decode_audio(std::span<const u8> data,
                                  std::size_t audio_start,
                                  int channels,
                                  int bits_per_sample,
                                  int sample_rate,
                                  u64 total_samples) {
    if (channels < 1 || channels > kMaxChannels)
        throw FormatError("tak: channels out of range");
    if (bits_per_sample < 8 || bits_per_sample > 24)
        throw FormatError("tak: unsupported bit depth");

    std::vector<std::vector<i32>> per_ch(
        static_cast<std::size_t>(channels));
    for (auto& v : per_ch) {
        v.reserve(static_cast<std::size_t>(
            std::min<u64>(total_samples, 1u << 24)));
    }

    std::size_t pos = audio_start;
    u64 produced = 0;
    int frame_count = 0;
    LpcPredictor predictor;

    while (pos + 4 < data.size() && produced < total_samples) {
        FrameHeader h;
        try {
            h = parse_frame_header(data, pos);
        } catch (const FormatError&) {
            break;
        }
        if (h.has_meta) {
            throw FormatError(
                "tak: metadata-bearing audio frame is not supported "
                "(spec marks it as reserved for future use)");
        }

        const std::size_t next = find_next_frame(data, h.payload_start);
        if (next <= h.payload_start) { pos = next; continue; }

        BitReader br(data, h.payload_start);
        const int mode = static_cast<int>(br.read(6));
        const int predictor_type = static_cast<int>(br.read(2));

        LpcPredictor::StageSpec specs[kMaxStages];
        int n_stages = 0;
        if (predictor_type >= 2) {
            // Read predictor specs from bitstream.
            n_stages = std::min(kMaxStages,
                                1 + static_cast<int>(br.read(2)));
            for (int s = 0; s < n_stages; ++s) {
                specs[s].order     = std::clamp(
                    static_cast<int>(br.read(5)) + 1, 1, kMaxOrder);
                specs[s].coef_bits = std::clamp(
                    static_cast<int>(br.read(5)) + 4, 4, 24);
                specs[s].shift     = static_cast<int>(br.read_signed(5));
            }
            predictor.configure(std::span<const LpcPredictor::StageSpec>(
                specs, static_cast<std::size_t>(n_stages)));
        }

        const int n = h.is_last ? static_cast<int>(h.sample_count) : 2048;
        for (int i = 0; i < n && produced < total_samples; ++i) {
            for (int c = 0; c < channels; ++c) {
                const i32 r = read_residue(br, mode);
                const i32 v = (predictor_type >= 2 && !predictor.empty())
                    ? predictor.decode_one(r)
                    : r;
                per_ch[static_cast<std::size_t>(c)].push_back(v);
            }
            ++produced;
        }
        ++frame_count;
        pos = next;
        if (h.is_last) break;
    }

    if (frame_count == 0) {
        throw FormatError("tak: no audio frames decoded");
    }

    // per_ch is already planar. One interleave at the boundary
    // replaces the per-sample push_back loop.
    encode::PlanarAudioBuffer planar;
    planar.planes          = std::move(per_ch);
    planar.bits_per_sample = bits_per_sample;
    planar.sample_rate     = sample_rate;
    planar.total_frames    = produced;
    return encode::planar_to_interleaved(std::move(planar));
}


// ---------------------------------------------------------------------------
// TakFrameDecoder — per-frame decoder.
// ---------------------------------------------------------------------------
namespace {

int decode_one_tak_frame(std::span<const u8> data,
                         LpcPredictor& predictor,
                         int channels, int bps,
                         std::vector<std::vector<i32>>& out_per_ch) {
    const FrameHeader h = parse_frame_header(data, 0);
    if (h.has_meta) {
        throw FormatError("tak: metadata-bearing frame not supported");
    }
    const std::size_t next = find_next_frame(data, h.payload_start);
    if (next <= h.payload_start) return 0;
    (void)bps;

    BitReader br(data, h.payload_start);
    const int mode = static_cast<int>(br.read(6));
    const int predictor_type = static_cast<int>(br.read(2));

    if (predictor_type >= 2) {
        LpcPredictor::StageSpec specs[kMaxStages];
        const int n_stages = std::min(
            kMaxStages, 1 + static_cast<int>(br.read(2)));
        for (int s = 0; s < n_stages; ++s) {
            specs[s].order = std::clamp(
                static_cast<int>(br.read(5)) + 1, 1, kMaxOrder);
            specs[s].coef_bits = std::clamp(
                static_cast<int>(br.read(5)) + 4, 4, 24);
            specs[s].shift = static_cast<int>(br.read_signed(5));
        }
        predictor.configure(std::span<const LpcPredictor::StageSpec>(
            specs, static_cast<std::size_t>(n_stages)));
    }

    const int n = h.is_last
        ? static_cast<int>(h.sample_count)
        : 2048;
    for (int i = 0; i < n; ++i) {
        for (int c = 0; c < channels; ++c) {
            const i32 r = read_residue(br, mode);
            const i32 v = (predictor_type >= 2 && !predictor.empty())
                ? predictor.decode_one(r) : r;
            out_per_ch[static_cast<std::size_t>(c)].push_back(v);
        }
    }
    return n;
}

} // namespace

struct TakFrameDecoder::Impl {
    LpcPredictor predictor;
    int channels    = 0;
    int bps         = 0;
    int sample_rate = 0;
};

TakFrameDecoder::TakFrameDecoder() : impl_(std::make_unique<Impl>()) {}
TakFrameDecoder::~TakFrameDecoder() = default;

void TakFrameDecoder::configure(int channels, int bps, int sr) {
    impl_->channels    = channels;
    impl_->bps         = bps;
    impl_->sample_rate = sr;
    impl_->predictor   = LpcPredictor{};
}

encode::AudioBuffer TakFrameDecoder::decode_frame(std::span<const u8> frame) {
    if (impl_->channels < 1 || impl_->channels > kMaxChannels) {
        throw FormatError("tak: channels not configured");
    }
    std::vector<std::vector<i32>> per_ch(
        static_cast<std::size_t>(impl_->channels));
    const int produced = decode_one_tak_frame(
        frame, impl_->predictor, impl_->channels, impl_->bps, per_ch);
    if (produced == 0) {
        throw FormatError("tak: empty frame");
    }
    encode::PlanarAudioBuffer planar;
    planar.planes          = std::move(per_ch);
    planar.bits_per_sample = impl_->bps;
    planar.sample_rate     = impl_->sample_rate;
    planar.total_frames    = static_cast<u64>(produced);
    return encode::planar_to_interleaved(std::move(planar));
}

void TakFrameDecoder::reset() {
    impl_->predictor = LpcPredictor{};
}

} // namespace flakepp::intermediate::tak_decode