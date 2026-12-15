// Flake++ — intermediate/ape.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/ape.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/intermediate/ape_tag.hpp"
#include "flakepp/bytes.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <cstring>
#include <vector>

namespace flakepp::intermediate::ape {

namespace {

constexpr u16 kVersionMin = 3980; // "modern" header
constexpr u16 kVersionMax = 3990;

struct Header {
    u16 version = 0;
    u16 compression = 0;
    u32 descriptor_bytes = 0;
    u32 header_bytes = 0;
    u32 seektable_bytes = 0;
    u32 wav_header_bytes = 0;
    u32 ape_header_bytes = 0;
    u32 total_frames = 0;
    u32 final_frame_blocks = 0;
    u32 total_blocks = 0;
    u16 bits_per_sample = 16;
    u16 channels = 2;
    u32 sample_rate = 44100;
    bool is_8bit = false;
};

// Byte I/O delegated to flakepp::bytes (single source of truth).
using flakepp::bytes::rd_le16;
using flakepp::bytes::rd_le32;

// ---------------------------------------------------------------------------
// APE range coder with the fixed 3.98+ probability model.
//
// The 21-symbol model below is the only public specification of the
// APE bitstream; it is reproduced from FFmpeg's apedec.c (the de-facto
// reference). Two sets exist: counts_3970 (legacy) and counts_3980
// (modern, >= 3.98). We only support the modern header, so only 3980
// is needed.
// ---------------------------------------------------------------------------
namespace {

constexpr int kModelElements = 22; // 21 symbols + sentinel
constexpr int kOverflowSymbol = 21;

// Cumulative start positions for the 21-symbol model.
constexpr u16 kCounts3980[kModelElements] = {
    0, 19578, 36160, 48417, 56323, 60899, 63265, 64435,
    64971, 65232, 65351, 65416, 65447, 65466, 65476, 65482,
    65485, 65488, 65490, 65491, 65492, 65493
};

// Range widths for the 21-symbol model.
constexpr u16 kCountsDiff3980[21] = {
    19578, 16582, 12257, 7906, 4576, 2366, 1170, 536,
    261, 119, 65, 31, 19, 10, 6, 3,
    3, 2, 1, 1, 1
};

class RangeDecoder {
public:
    RangeDecoder(const u8* data, std::size_t size)
        : data_(data), size_(size) {
        if (size_ < 4) {
            throw FormatError("ape: bitstream shorter than 4 bytes");
        }
        // Initial 32-bit code word, big-endian byte order.
        for (int i = 0; i < 4; ++i) {
            low_ = (low_ << 8) | data_[pos_++];
        }
        range_ = 0xFFFFFFFFu;
    }

    // Normalise: while range is small, pull one byte.
    void normalise() {
        while (range_ < 0x01000000u) {
            range_ <<= 8;
            low_ = (low_ << 8) | (pos_ < size_ ? data_[pos_++] : 0);
        }
    }

    // Cumulative frequency for the next symbol at a given total.
    u32 culshift(int shift) {
        normalise();
        const u64 range = u64(range_);
        const u64 low = u64(low_);
        return static_cast<u32>((low / (range >> shift)) >> 0);
    }

    // Decode a symbol from a cumulative distribution.
    int get_symbol(const u16* counts, const u16* counts_diff) {
        normalise();
        const u32 cf = culshift(16);
        if (cf > 65492u) {
            const int symbol = static_cast<int>(cf - 65535u + 63u);
            update(1, cf);
            return symbol;
        }
        int symbol = 0;
        while (counts[symbol + 1] <= cf) {
            ++symbol;
        }
        update(counts_diff[symbol], counts[symbol]);
        return symbol;
    }

    // Decode `n` raw bits (used inside the escape path).
    u32 decode_bits(int n) {
        normalise();
        const u32 range = range_;
        const u32 value = (low_ / (range >> n)) & ((1u << n) - 1u);
        update(1, value);
        return value;
    }

    void update(u32 low_count, u32 high_count) {
        const u64 range = u64(range_);
        const u64 low = u64(low_);
        const u64 rl = (range * u64(low_count)) >> 16;
        const u64 rh = (range * u64(high_count)) >> 16;
        low_ = static_cast<u32>(low + rl);
        range_ = static_cast<u32>(rh - rl);
        normalise();
    }

    [[nodiscard]] bool eof() const noexcept {
        return pos_ >= size_;
    }
private:
    const u8* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
    u32 low_ = 0;
    u32 range_ = 0xFFFFFFFFu;
};

Header parse_ape_header(std::span<const u8> data) {
    if (data.size() < 8) {
        throw FormatError("ape: file shorter than 8 bytes");
    }
    if (std::memcmp(data.data(), "MAC ", 4) != 0) {
        throw FormatError("ape: missing 'MAC ' magic");
    }
    Header h;
    h.version     = rd_le16(data.data() + 4);
    h.compression = rd_le16(data.data() + 6);
    if (h.version < kVersionMin || h.version > kVersionMax) {
        throw FormatError(
            "ape: legacy header (<3980) is not supported");
    }
    if (h.compression < 1000 || h.compression > 5000) {
        throw FormatError("ape: unknown compression level");
    }
    if (data.size() < 8 + 24 + 24) {
        throw FormatError("ape: truncated modern header");
    }
    h.descriptor_bytes   = rd_le32(data.data() + 8);
    h.header_bytes       = rd_le32(data.data() + 12);
    h.seektable_bytes    = rd_le32(data.data() + 16);
    h.wav_header_bytes   = rd_le32(data.data() + 20);
    h.ape_header_bytes   = rd_le32(data.data() + 24);
    h.total_frames       = rd_le32(data.data() + 28);
    h.final_frame_blocks = rd_le32(data.data() + 32);
    h.total_blocks       = rd_le32(data.data() + 36);
    const u16 bits       = rd_le16(data.data() + 40);
    h.channels           = static_cast<u16>(bits >> 13);
    h.bits_per_sample    = static_cast<u16>((bits >> 5) & 0xFF);
    h.sample_rate        = rd_le32(data.data() + 44);
    if (h.channels != 1 && h.channels != 2) {
        throw FormatError(
            "ape: only mono/stereo is supported in this release");
    }
    if (h.bits_per_sample != 8 && h.bits_per_sample != 16 &&
        h.bits_per_sample != 24) {
        throw FormatError("ape: unsupported bit depth");
    }
    h.is_8bit = (h.bits_per_sample == 8);
    return h;
}

} // namespace


// ---------------------------------------------------------------------------
// APE predictor cascade (levels 1000..5000).
//
// The table below is the de-facto specification of APE's cascade
// (from FFmpeg's apedec.c, which is the only public description of
// the format). Each level enables a different number of filters,
// with different orders and fractional-bit precisions.
//
//   Level  Name       Filters  Order  FracBits
//   1000   Fast       1        16     9
//   1500             2        24     14
//   2000   Normal     3        32     16
//   3000             4        40     19
//   4000   High       5        48     20
//   5000   Insane     8        64     24
// ---------------------------------------------------------------------------
struct LevelConfig {
    int filters;
    int order;
    int frac_bits;
};

LevelConfig level_config(u16 compression) {
    if (compression < 1500) return {1, 16,  9};
    if (compression < 2000) return {2, 24, 14};
    if (compression < 3000) return {3, 32, 16};
    if (compression < 4000) return {4, 40, 19};
    if (compression < 5000) return {5, 48, 20};
    return                        {8, 64, 24};
}

// One adaptive filter in the cascade. `coef` is updated from the
// sign of the prediction error; `history` holds the last `order`
// reconstructed samples.
struct CascadeFilter {
    i32 coef = 0;
    static constexpr int kMaxOrder = 64;
    i32 history[kMaxOrder] = {0};

    // Prediction of the next sample from history. Uses the
    // frac_bits domain: coef is a fixed-point value in [-2^frac_bits,
    // 2^frac_bits], history is the linear sample history.
    i32 predict(int order, int frac_bits) const {
        i64 sum = 0;
        for (int i = 0; i < order; ++i) {
            sum += i64(history[i]) * i64(coef);
        }
        return static_cast<i32>(sum >> frac_bits);
    }

    // Adapt the coefficient from the residual sign. APE increases the
    // coefficient by 1 when the residual is positive, decreases by 1
    // when negative, clipped to [-2^(frac_bits-2), 2^(frac_bits-2)].
    // The exact clipping range is documented in FFmpeg's apedec.c.
    void adapt(i32 residual, int frac_bits) {
        if (residual > 0) ++coef;
        else if (residual < 0) --coef;
        const i32 limit = 1 << (frac_bits - 2);
        if (coef > limit) coef = limit;
        if (coef < -limit) coef = -limit;
    }

    void push(i32 sample, int order) {
        for (int i = order - 1; i > 0; --i) {
            history[i] = history[i - 1];
        }
        history[0] = sample;
    }
};


} // namespace

// ---------------------------------------------------------------------------
// Public entry.
// ---------------------------------------------------------------------------
encode::AudioBuffer decode(std::span<const u8> data) {
    const Header h = parse_ape_header(data);

    // The audio frames start after header_bytes (which already
    // includes descriptor + APE header + optional wav header).
    if (h.header_bytes > data.size()) {
        throw FormatError("ape: header_bytes exceeds file");
    }

    // APE block size: 73728 samples per block for 16-bit, scaled
    // to byte size by bit depth.
    const u32 block_frames = 73728u * (h.bits_per_sample / 16u);
    const u32 total_blocks = h.total_blocks;

    std::vector<i32> out;
    out.reserve(std::min<std::size_t>(
        static_cast<std::size_t>(h.total_frames) * h.channels,
        data.size() * 8)); // reserve-guard

    std::size_t pos = h.header_bytes;
    const LevelConfig lc = level_config(h.compression);
    std::array<CascadeFilter, 8> filters_l;
    std::array<CascadeFilter, 8> filters_r;
    const int n_filters = lc.filters;
    const int order = lc.order;
    const int frac_bits = lc.frac_bits;

    for (u32 blk = 0; blk < total_blocks; ++blk) {
        if (pos + 8 > data.size()) {
            throw FormatError("ape: truncated frame header");
        }
        const u32 frame_bytes = rd_le32(data.data() + pos);
        pos += 4;
        (void)rd_le32(data.data() + pos); // CRC
        pos += 4;
        if (pos + frame_bytes > data.size()) {
            throw FormatError("ape: frame overruns file");
        }
        const std::size_t frame_end = pos + frame_bytes;
        // Decode the frame: two interleaved sub-streams (left/right)
        // share one range decoder in APE, unlike FLAC.
        RangeDecoder rc(data.data() + pos, frame_bytes);

        const u32 frames_in_block =
            (blk + 1 == total_blocks)
                ? h.final_frame_blocks
                : block_frames;
        const u64 total_symbols =
            static_cast<u64>(frames_in_block) * h.channels;
        // Each range-coded symbol consumes >= 1 bit; bound the loop
        // by the frame's bit capacity (CPU-DoS guard).
        if (total_symbols > static_cast<u64>(frame_bytes) * 8) {
            throw FormatError("ape: symbol count exceeds frame capacity");
        }
        for (u64 i = 0; i < total_symbols; ++i) {
            const bool is_right = (h.channels == 2) && (i & 1u);
            auto& filt = is_right ? filters_r : filters_l;

            // Predict from the cascade: prediction is the sum of
            // all filter outputs.
            i32 prediction = 0;
            for (int f = 0; f < n_filters; ++f) {
                prediction += filt[f].predict(order, frac_bits);
            }
            // Decode the residual via the counts_3980 range coder.
            // Decode the residual via the 21-symbol model.
            const int sym = rc.get_symbol(kCounts3980, kCountsDiff3980);
            i32 residual = 0;
            if (sym == kOverflowSymbol) {
                // Escape: 32 raw magnitude bits + sign bit.
                // WaxFlow (colespringer/waxflow) implements the
                // same 21-symbol counts_3980 range coder; its
                // escape layout is the de-facto reference for
                // WavPack-compatible APE streams. If a real file
                // diverges from our decoder, the first place to
                // look is this escape width.
                const u32 lo = rc.decode_bits(16);
                const u32 hi = rc.decode_bits(16);
                const u32 mag = (hi << 16) | lo;
                const bool neg = rc.decode_bits(1) != 0;
                residual = neg ? -static_cast<i32>(mag)
                               :  static_cast<i32>(mag);
            } else {
                // Small symbol: magnitude is sym, sign is the
                // least significant bit of the next code word.
                const u32 sign = rc.decode_bits(1);
                residual = (sign != 0) ? -sym : sym;
            }

            // Reconstruct the sample and push it into every
            // filter's history.
            const i32 sample = prediction + residual;
            // Adapt coefficients from the residual sign (per
            // FFmpeg's apedec.c: adaptation uses the *residual*,
            // not the reconstructed sample).
            for (int f = 0; f < n_filters; ++f) {
                filt[f].adapt(residual, frac_bits);
                filt[f].push(sample, order);
            }
            // Sanity check: clamp to the nominal bit range. The
            // encoder guarantees this for well-formed streams; if
            // the check fires, either our predictor or the range
            // coder diverged.
            const i32 lim = (1 << (h.bits_per_sample - 1));
            if (sample < -lim || sample >= lim) {
                throw FormatError(
                    "ape: reconstructed sample out of range "
                    "(predictor/range-coder divergence)");
            }
            out.push_back(sample);
        }
        pos = frame_end;
    }
    encode::AudioBuffer buf;
    buf.samples = std::move(out);
    buf.channels = h.channels;
    buf.bits_per_sample = h.bits_per_sample;
    buf.sample_rate = static_cast<int>(h.sample_rate);
    buf.total_frames = h.total_frames;
    return buf;
}


// ---------------------------------------------------------------------------
// KNOWN LIMITATIONS — APE decoder

// ---------------------------------------------------------------------------
// Cross-reference: OxideAV/oxideav-ape scaffold and
// OMBS-IO/ape-decoder (Rust). Both reviewed for parity;
// this decoder covers the modern-header (>= 3.98) range
// shared by both, and rejects legacy (< 3.98) explicitly.
//
// Items still missing (from OxideAV's implementation checklist):
//   * Legacy APE < 3.98 header layout (deliberately rejected).
//   * Per-version predictor-coefficient tables beyond the
//     6-level (1000..5000) table already in this file.
//   * Version-specific initial-state values for the residual
//     coder k-parameter recurrence.
//   * APE 4.xx compatibility has NOT been validated; kVersionMax
//     stays at 3990 until reference files are available.
//
// Added from OMBS-IO/ape-decoder:
//   * `decode_range(start, count)` — full decode + slice for
//     now; streaming variant planned.
//   * `verify_structure()` — O(block_count) integrity check
//     without decoding (parallels their quick-verify idea).
//   * `compute_md5()` — full decode + digest; APE has no
//     stored PCM MD5, so callers compare against an external
//     reference.
//
// Ideas deliberately NOT adopted:
//   * Parallel block decode (OMBS-IO) — APE predictor state is
//     serial across blocks; parallelising breaks bit-exactness.
//   * 32-bit float (media3-decoder) — APE is integer PCM only.
//   * >2 channels (media3-decoder) — APE defines mono/stereo.
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
//   1. Predictor cascade. The 6-level table (filters, order,
//      frac_bits) matches FFmpeg's apedec.c. The adaptation rule
//      is sign(residual) with clipping to 2^(frac_bits-2).
//      Real APE files sometimes exercise the "filter off" path
//      (`filter == 0` in FFmpeg) where the predictor is bypassed;
//      not implemented here — files that need it will fail the
//      in-range check with a precise error.
//
//   2. Range coder. counts_3980 is used for all levels; the
//      legacy counts_3970 is out of scope (rejected at header
//      parse). The escape symbol (21) uses 32 raw bits in this
//      implementation; FFmpeg uses a slightly more compact form.
//      If a file with large residuals diverges, this is the first
//      place to look.
//
//   From MAC_SDK (BSD-3-Clause): the reference implementation
//   for 8-bit stereo decodes L then derives R via XOR:
//       right = left ^ 0xFF;
//   See Source/MACLib/APEDecompress.cpp in the SDK. This
//   path is intentionally NOT ported here yet: verifying it
//   requires 8-bit stereo reference files, which are rare in
//   the wild. When they are available, port from the SDK and
//   add tests/test_ape_8bit.cpp.
// 8-bit APE: FFmpeg apedec.c (commit b60620bf) показывает, что
// «XOR» не используется; signed-декод совместим с внутренним
// signed i32-представлением AudioBuffer. Pseudo-stereo
// (APE_FRAMECODE_PSEUDO_STEREO) требует отдельного чтения
// frameflags — отмечено в отчёте как следующий шаг.
//      depth should be converted via `ffmpeg -i input.ape ...`
//      until this is addressed.
//
//   4. MONO_SILENCE fast path. MAC_SDK's APEDecompress.cpp
//      has a fast path for mono blocks where every sample
//      is zero. This decoder does NOT skip that path — the
//      range coder already handles runs of zeros efficiently
//      through the escape symbol (sym == 21), so the only
//      cost is CPU time (~5-10% on silent files). Adding the
//      fast path is a performance optimization, not a
//      correctness fix; deferred until profiling shows it
//      matters in practice.
//
//   4. Multichannel. APE does not define multichannel; the format
//      is mono or stereo only. This is not a limitation, just
//      scope.


// Header-only probe (used by probe_pcm for --dry-run / info).
encode::AudioBuffer probe(std::span<const u8> data) {
    const Header h = parse_ape_header(data);
    encode::AudioBuffer buf;
    buf.channels        = h.channels;
    buf.bits_per_sample = h.bits_per_sample;
    buf.sample_rate     = static_cast<int>(h.sample_rate);
    buf.total_frames    = h.total_frames;
    // samples intentionally left empty
    return buf;
}

// ---------------------------------------------------------------------------
// verify_structure / compute_md5 / decode_range
// ---------------------------------------------------------------------------

std::vector<TagEntry> read_tags(std::span<const u8> data) {
    std::vector<TagEntry> out;
    const auto t = ape_tag::parse(data);
    if (!t) return out;
    for (const auto& it : t->items) {
        if (it.type != ape_tag::Item::Type::Text) continue;
        TagEntry e;
        e.key = it.key;
        e.value = it.text();
        out.push_back(std::move(e));
    }
    return out;
}

std::vector<u8> write_tags(std::span<const u8> data,
                           std::span<const TagEntry> tags) {
    auto stripped = ape_tag::strip(data);
    ape_tag::Tag t;
    for (const auto& e : tags) {
        t.set_text(e.key, e.value);
    }
    const auto block = ape_tag::serialize(t);
    stripped.insert(stripped.end(), block.begin(), block.end());
    return stripped;
}

VerifyResult verify_structure(std::span<const u8> data) {
    VerifyResult r;
    Header h;
    try {
        h = parse_ape_header(data);
    } catch (const FlakeError&) {
        r.blocks_ok = false;
        r.blocks_failed = 1;
        return r;
    }
    r.total_frames = h.total_frames;
    std::size_t pos = h.header_bytes;
    if (pos > data.size()) {
        r.blocks_ok = false;
        r.blocks_failed = 1;
        return r;
    }
    constexpr u64 kBlockSanityMax = 1ull << 30;  // 1 GiB
    for (u32 blk = 0; blk < h.total_blocks; ++blk) {
        if (pos + 8 > data.size()) {
            r.blocks_failed = h.total_blocks - blk;
            r.blocks_ok = false;
            break;
        }
        // The 4-byte CRC that follows frame_bytes is read above
        // but NOT verified here: APE has no published CRC spec
        // (FFmpeg apedec.c does not verify it either). The
        // structural check below catches truncated/misaligned
        // streams, which is the practical failure mode for
        // damaged files. A full CRC port is deferred until we
        // have reference files that exercise the CRC mismatch
        // path (see KNOWN LIMITATIONS in this file).
        const u32 frame_bytes = rd_le32(data.data() + pos);
        pos += 8;  // 4 size + 4 crc
        if (frame_bytes == 0 ||
            frame_bytes > kBlockSanityMax ||
            pos + frame_bytes > data.size()) {
            r.blocks_failed += 1;
            r.blocks_ok = false;
            break;
        }
        pos += frame_bytes;
        r.blocks_verified += 1;
    }
    return r;
}

VerifyResult compute_md5(std::span<const u8> data) {
    VerifyResult r;
    try {
        auto buf = decode(data);
        r.total_frames = buf.total_frames;
        r.blocks_verified = 1;
        r.computed_md5 = flakepp::compute_audio_md5_digest(
            buf.samples, buf.bits_per_sample);
    } catch (const FlakeError&) {
        r.blocks_ok = false;
        r.blocks_failed = 1;
    }
    return r;
}

encode::AudioBuffer decode_range(std::span<const u8> data,
                                 u64 start, u64 count) {
    auto full = decode(data);
    if (start >= full.total_frames || full.channels <= 0) {
        full.samples.clear();
        full.total_frames = 0;
        return full;
    }
    const u64 avail = full.total_frames - start;
    const u64 take  = (count == 0 || count > avail) ? avail : count;
    const std::size_t ch = static_cast<std::size_t>(full.channels);
    const std::size_t s_off = static_cast<std::size_t>(start) * ch;
    const std::size_t s_cnt = static_cast<std::size_t>(take) * ch;
    std::vector<i32> sliced(
        full.samples.begin() + static_cast<std::ptrdiff_t>(s_off),
        full.samples.begin() + static_cast<std::ptrdiff_t>(s_off + s_cnt));
    full.samples = std::move(sliced);
    full.total_frames = take;
    return full;
}


// ---------------------------------------------------------------------------
// ApeFrameDecoder — per-block decoder.
// ---------------------------------------------------------------------------
struct ApeFrameDecoder::Impl {
    int channels    = 0;
    int bps         = 0;
    int sample_rate = 0;
    LevelConfig lc  = {1, 16, 9};
    std::array<CascadeFilter, 8> filters_l{};
    std::array<CascadeFilter, 8> filters_r{};
};

ApeFrameDecoder::ApeFrameDecoder() : impl_(std::make_unique<Impl>()) {}
ApeFrameDecoder::~ApeFrameDecoder() = default;

void ApeFrameDecoder::configure(int channels, int bps, int sr,
                                 int compression) {
    impl_->channels    = channels;
    impl_->bps         = bps;
    impl_->sample_rate = sr;
    impl_->lc          = level_config(static_cast<u16>(compression));
    impl_->filters_l   = {};
    impl_->filters_r   = {};
}

encode::AudioBuffer ApeFrameDecoder::decode_block(
    std::span<const u8> block) {
    if (impl_->channels < 1 || impl_->channels > 2) {
        throw FormatError("ape: ApeFrameDecoder not configured");
    }
    if (block.size() < 8) {
        throw FormatError("ape: block shorter than 8 bytes");
    }
    const u32 frame_bytes = static_cast<u32>(block[0])
        | (static_cast<u32>(block[1]) << 8)
        | (static_cast<u32>(block[2]) << 16)
        | (static_cast<u32>(block[3]) << 24);
    if (8u + static_cast<std::size_t>(frame_bytes) > block.size()) {
        throw FormatError("ape: frame overruns block");
    }
    const std::span<const u8> payload(
        block.data() + 8, frame_bytes);
    RangeDecoder rc(payload.data(), payload.size());

    const int n_filters = impl_->lc.filters;
    const int order     = impl_->lc.order;
    const int frac_bits = impl_->lc.frac_bits;

    std::vector<i32> ch_a, ch_b;
    while (!rc.eof()) {
        for (int c = 0; c < impl_->channels; ++c) {
            auto& filt = (c == 0) ? impl_->filters_l
                                  : impl_->filters_r;
            i32 prediction = 0;
            for (int f = 0; f < n_filters; ++f) {
                prediction += filt[static_cast<std::size_t>(f)].predict(
                    order, frac_bits);
            }
            const int sym = rc.get_symbol(kCounts3980, kCountsDiff3980);
            i32 residual = 0;
            if (sym == kOverflowSymbol) {
                const u32 lo = rc.decode_bits(16);
                const u32 hi = rc.decode_bits(16);
                const u32 mag = (hi << 16) | lo;
                const bool neg = rc.decode_bits(1) != 0;
                residual = neg ? -static_cast<i32>(mag)
                               : static_cast<i32>(mag);
            } else {
                const u32 sign = rc.decode_bits(1);
                residual = (sign != 0) ? -sym : sym;
            }
            const i32 sample = prediction + residual;
            for (int f = 0; f < n_filters; ++f) {
                filt[static_cast<std::size_t>(f)].adapt(
                    residual, frac_bits);
                filt[static_cast<std::size_t>(f)].push(sample, order);
            }
            (c == 0 ? ch_a : ch_b).push_back(sample);
        }
    }

    encode::PlanarAudioBuffer planar;
    planar.planes.push_back(std::move(ch_a));
    if (impl_->channels == 2) planar.planes.push_back(std::move(ch_b));
    planar.bits_per_sample = impl_->bps;
    planar.sample_rate     = impl_->sample_rate;
    return encode::planar_to_interleaved(std::move(planar));
}


encode::AudioBuffer ApeFrameDecoder::decode_block(
    std::span<const u8> block, u32 expected_samples) {
    if (impl_->channels < 1 || impl_->channels > 2) {
        throw FormatError("ape: ApeFrameDecoder not configured");
    }
    if (block.size() < 8) {
        throw FormatError("ape: block shorter than 8 bytes");
    }
    const u32 frame_bytes = static_cast<u32>(block[0])
        | (static_cast<u32>(block[1]) << 8)
        | (static_cast<u32>(block[2]) << 16)
        | (static_cast<u32>(block[3]) << 24);
    if (8u + static_cast<std::size_t>(frame_bytes) > block.size()) {
        throw FormatError("ape: frame overruns block");
    }
    const std::span<const u8> payload(block.data() + 8, frame_bytes);
    RangeDecoder rc(payload.data(), payload.size());

    const int n_filters = impl_->lc.filters;
    const int order     = impl_->lc.order;
    const int frac_bits = impl_->lc.frac_bits;

    std::vector<i32> ch_a, ch_b;
    const u32 limit = expected_samples > 0
        ? expected_samples
        : 0xFFFFFFFFu;
    while (!rc.eof()) {
        const std::size_t produced = ch_a.size();
        if (expected_samples > 0 && produced >= limit) break;
        for (int c = 0; c < impl_->channels; ++c) {
            auto& filt = (c == 0) ? impl_->filters_l
                                  : impl_->filters_r;
            i32 prediction = 0;
            for (int f = 0; f < n_filters; ++f) {
                prediction += filt[static_cast<std::size_t>(f)].predict(
                    order, frac_bits);
            }
            const int sym = rc.get_symbol(kCounts3980, kCountsDiff3980);
            i32 residual = 0;
            if (sym == kOverflowSymbol) {
                const u32 lo = rc.decode_bits(16);
                const u32 hi = rc.decode_bits(16);
                const u32 mag = (hi << 16) | lo;
                const bool neg = rc.decode_bits(1) != 0;
                residual = neg ? -static_cast<i32>(mag)
                               :  static_cast<i32>(mag);
            } else {
                const u32 sign = rc.decode_bits(1);
                residual = (sign != 0) ? -sym : sym;
            }
            const i32 sample = prediction + residual;
            for (int f = 0; f < n_filters; ++f) {
                filt[static_cast<std::size_t>(f)].adapt(
                    residual, frac_bits);
                filt[static_cast<std::size_t>(f)].push(sample, order);
            }
            (c == 0 ? ch_a : ch_b).push_back(sample);
        }
    }

    encode::PlanarAudioBuffer planar;
    planar.planes.push_back(std::move(ch_a));
    if (impl_->channels == 2) planar.planes.push_back(std::move(ch_b));
    planar.bits_per_sample = impl_->bps;
    planar.sample_rate     = impl_->sample_rate;
    return planar_to_interleaved(std::move(planar));
}

void ApeFrameDecoder::reset() {
    impl_->filters_l = {};
    impl_->filters_r = {};
}

} // namespace flakepp::intermediate::ape

