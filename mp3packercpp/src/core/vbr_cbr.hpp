// ============================================================================
//  mp3packercpp — VBR ↔ CBR lossless conversion
//  ---------------------------------------------------------------------------
//  This header defines the machinery for converting between Variable Bitrate
//  (VBR) and Constant Bitrate (CBR) MP3 streams *without* re-encoding the
//  audio.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_VBR_CBR_HPP
#define MP3PACKER_CORE_VBR_CBR_HPP

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
//  Project headers
// ---------------------------------------------------------------------------
#include "core/bit_reservoir.hpp"
#include "core/frame_packer.hpp"
#include "core/mpeg_tables.hpp"
#include "core/placement.hpp"     // PlacementPolicy
#include "core/types.hpp"

// Use the project-wide macro (defined in core/types.hpp) instead of
// duplicating the #pragma stack — keeps the diagnostic state
// consistent across translation units.
namespace mp3packer::core {

// ============================================================================
//  Compile-time constants
// ============================================================================

// Aliases for the canonical constants in mpeg_tables.hpp.
inline constexpr std::uint8_t kMaxBitrateIndex = mpeg_tables::kMaxBitrateIndex;
inline constexpr std::uint8_t kMinBitrateIndex = mpeg_tables::kMinBitrateIndex;
inline constexpr MP3PACKER_API_EXTENSION std::size_t  kNumCbrBitratesMpeg1 = mpeg_tables::kNumValidBitrates;
inline constexpr MP3PACKER_API_EXTENSION std::size_t  kNumCbrBitratesMpeg2 = mpeg_tables::kNumValidBitrates;

// NOTE: kNumCbrBitratesMpeg1 == kNumCbrBitratesMpeg2 == 14.
// Both MPEG-1 and MPEG-2 have 14 valid CBR bitrate indices.
// The two names are retained for external API compatibility;
// new code should use mpeg_tables::kNumValidBitrates directly.
inline constexpr std::size_t kDefaultSafetyMargin = 4;

/// Fraction of frames that must share the dominant bitrate
/// index for the stream to be classified as ABR rather than VBR.
/// ABR encoders keep ~90%+ of frames at the target bitrate, while
/// VBR tracks complexity and rarely exceeds 70-80%. A threshold of
/// 0.90 is a compromise that errs on the side of VBR when the
/// distribution is ambiguous.
inline constexpr double kAbrDominantThreshold = 0.90;

// ============================================================================
//  Bitrate mode
// ============================================================================

enum class BitrateMode : std::uint8_t {
    Unknown = 0,
    CBR,
    VBR,
    ABR,
};

[[nodiscard]] constexpr std::string_view to_string(BitrateMode m) noexcept {
    switch (m) {
        case BitrateMode::Unknown: return "unknown";
        case BitrateMode::CBR:     return "CBR";
        case BitrateMode::VBR:     return "VBR";
        case BitrateMode::ABR:     return "ABR";
    }
    return "?";
}

// ============================================================================
//  Error type
// ============================================================================

enum class VbrCbrError : std::uint8_t {
    Ok = 0,
    EmptyInput,
    InconsistentSampleRate,
    InconsistentVersion,
    UnsupportedBitrate,
    TargetBitrateTooLow,
    FrameTooLarge,
    ReservoirViolation,
    OutputBufferTooSmall,
    InsufficientFrames,
};

[[nodiscard]] constexpr std::string_view to_string(VbrCbrError e) noexcept {
    switch (e) {
        case VbrCbrError::Ok:                     return "ok";
        case VbrCbrError::EmptyInput:             return "empty input";
        case VbrCbrError::InconsistentSampleRate: return "inconsistent sample rate";
        case VbrCbrError::InconsistentVersion:    return "inconsistent MPEG version";
        case VbrCbrError::UnsupportedBitrate:     return "unsupported bitrate (free-format or reserved)";
        case VbrCbrError::TargetBitrateTooLow:    return "target CBR bitrate is too low for this stream";
        case VbrCbrError::FrameTooLarge:          return "a frame's payload exceeds the target capacity";
        case VbrCbrError::ReservoirViolation:     return "bit reservoir solver failed";
        case VbrCbrError::OutputBufferTooSmall:   return "output buffer too small";
        case VbrCbrError::InsufficientFrames:     return "need at least 2 frames for analysis";
    }
    return "unknown";
}

// ============================================================================
//  Bitrate analysis
// ============================================================================

struct FrameMeasurement {
    /// Original bitrate index from the frame header (1..14).
    std::uint8_t original_bitrate_idx{0};

    /// Original frame size in bytes, including header and padding.
    std::uint16_t original_frame_bytes{0};

    /// Exact number of main-data bits (sum of part2_3_length over all
    /// granules/channels). This is the bit-precise value the reservoir
    /// solver must consume; `payload_bytes * 8` is an over-approximation
    /// that wastes up to 7 bits per frame. Zero means "unknown" — the
    /// converters fall back to payload_bytes*8 in that case.
    std::uint32_t main_data_bits{0};

    /// Size in bytes of this frame's audio payload (rounded up). Kept for
    /// compatibility with code paths that only need an estimate.
    std::uint16_t payload_bytes{0};

    /// Original `main_data_begin` value from the side info.
    std::uint16_t original_main_data_begin{0};

    /// True if the frame's header has a CRC.
    bool has_crc{false};

    /// Set by measure_stream() / apply_bitrate_control() and
    /// CONSUMED in-tree by BitrateController::compute(), which treats
    /// position 0 as first and honours this flag when set.
    bool is_first{false};

    /// Padding bit from the original header.
    bool original_padding{false};

    /// MPEG version of the source stream (all frames must agree).
    MpegVersion version{MpegVersion::Mpeg1};

    /// Channel mode of the source stream.
    ChannelMode channel_mode{ChannelMode::Stereo};

    /// Audio-critical header fields that MUST survive VBR<->CBR conversion:
    /// mode_ext carries the per-frame MS-stereo flag; emphasis drives the
    /// decoder's de-emphasis filter. Packed into the existing tail padding
    /// so sizeof(FrameMeasurement) stays <= 24.
    std::uint8_t mode_ext : 2 = 0;
    Emphasis     emphasis : 2 = Emphasis::None;
    bool         copyright : 1 = false;
    bool         original  : 1 = true;
    bool         is_private : 1 = false;
    /// Sample rate in Hz.
    std::uint32_t sample_rate_hz{0};

    [[nodiscard]] constexpr bool operator==(const FrameMeasurement&) const noexcept = default;
};

struct BitrateAnalysis {
    BitrateMode mode{BitrateMode::Unknown};
    MpegVersion version{MpegVersion::Mpeg1};
    ChannelMode channel_mode{ChannelMode::Stereo};
    std::uint32_t sample_rate_hz{0};

    std::size_t frame_count{0};
    std::size_t total_bytes{0};

    std::uint32_t min_bitrate_kbps{std::numeric_limits<std::uint32_t>::max()};
    std::uint32_t max_bitrate_kbps{0};
    std::uint32_t avg_bitrate_kbps{0};

    std::uint16_t max_payload_bytes{0};
    std::uint16_t min_payload_bytes{std::numeric_limits<std::uint16_t>::max()};
    /// true if ANY source frame carries a CRC.
    bool has_crc{false};

    // Dominant-bitrate statistics, which distinguish ABR from
    // true VBR. ABR encoders (e.g. LAME --abr) target an average
    // bitrate and deviate by only one or two steps; VBR encoders
    // spread the frames across a much wider range.
    std::uint8_t  dominant_bitrate_idx{0};   // most frequent index
    std::uint32_t dominant_bitrate_kbps{0};  // its kbps value
    double        dominant_ratio{0.0};       // fraction of frames

    std::vector<FrameMeasurement> frames;

    // is_cbr() is used by optimize_streamed's prescan reclassification
    // gate; is_vbr() remains an external convenience classifier.
[[nodiscard]] MP3PACKER_API_EXTENSION constexpr bool is_vbr() const noexcept {
        return mode == BitrateMode::VBR || mode == BitrateMode::ABR;
    }
    [[nodiscard]] constexpr bool is_cbr() const noexcept {
        return mode == BitrateMode::CBR;
    }
};

// ============================================================================
//  Configuration
// ============================================================================

struct VbrToCbrConfig {

    /// How the target CBR bitrate is chosen.
    enum class TargetMode : u8 {
        /// Use `explicit_target_kbps` exactly; every frame must fit.
        Explicit          = 0,
        /// Match the source's maximum bitrate. CLI: `--cbr max`.
        MatchMaximum      = 1,
        /// Smallest sufficient index at or above the dominant
        /// bitrate. Preserves the encoder's dominant rate while
        /// escalating only when the payload requires it.
        AutoMinimum       = 2,
        /// True minimum sufficient index, ignoring the dominant
        /// bitrate. Used by `--smallest-cbr`.
        AutoMinimumStrict = 3,
        /// Per-frame escalation above `explicit_target_kbps`: the
        /// target is the average; escalated frames use the smallest
        /// sufficient index above it. Lossless.
        Abr               = 4,
    };

    TargetMode    target_mode{TargetMode::AutoMinimum};
    std::uint32_t explicit_target_kbps{0};

    bool variable_padding{true};

    /// Frame index this conversion starts at. The padding accumulator is
    /// seeded from it so chunked CBR/ABR keeps the same fractional padding
    /// phase as a whole-stream conversion (0 = start of stream).
    std::size_t padding_frame_offset{0};
    std::size_t safety_margin{kDefaultSafetyMargin};

    /// Data placement policy (-r / -R semantics). Biases per-frame
    /// reservoir hints and the ReservoirConfig passed to the solver.
    /// See core/bit_reservoir.hpp for the mapping.
    PlacementPolicy placement{PlacementPolicy::Balanced};

    /// If true, solve_and_fill() re-checks the capacity invariant
    /// (written + padding <= slot + borrowed) for every frame after
    /// solving. Structural only; PCM verification lives in the golden
    /// tests via core/decoder.hpp.
    ///
    bool verify_round_trip{false};

    // Consulted by the ABR escalation path: when true, a frame that
    // fits no legal bitrate index aborts conversion with
    // TargetBitrateTooLow; when false, the frame is clamped to the
    // highest index and the packer reports the overflow explicitly.
    bool strict_fit{true};
};

struct CbrToVbrConfig {
    /// API extension: no longer read in-tree. The optimizer emits a
    /// dedicated XING slot, so CbrToVbrConverter does not reserve
    /// room inside the first audio frame. Kept for external callers
    /// that overwrite the first frame themselves.
    MP3PACKER_API_EXTENSION bool write_xing_header{true};
    /// Keep the source bitrate indices instead of lowering each frame to
    /// its minimum slot. CLI: `--vbr-keep-bitrate`.
    bool keep_original_bitrate{false};

    /// Data placement policy (-r / -R semantics). Biases per-frame
    /// reservoir hints and the ReservoirConfig passed to the solver.
    /// See core/bit_reservoir.hpp for the mapping.
    PlacementPolicy placement{PlacementPolicy::Balanced};

    bool verify_round_trip{false};
};

// ============================================================================
//  Statistics
// ============================================================================

/// API extension (external use only): output_bitrate_idx / frames_written / size_delta_bytes / solve_time
/// are external diagnostics; the optimizer reads only output_avg_bitrate_kbps,
/// frames_borrowed and peak_reservoir_bits.
struct VbrCbrStats {
    BitrateAnalysis input;
    std::uint8_t output_bitrate_idx{0};
    std::uint32_t output_avg_bitrate_kbps{0};
    std::size_t frames_written{0};
    std::size_t frames_borrowed{0};
    std::size_t frames_padded{0};
    std::int64_t size_delta_bytes{0};
    BitCount peak_reservoir_bits{};
    std::chrono::microseconds solve_time{0};
};

// ============================================================================
//  Free analysis functions
// ============================================================================

/// Analyse a frame sequence.
///
/// `copy_frames = true` (default) copies the input measurements into
/// `BitrateAnalysis::frames`, preserving backwards compatibility for
/// external consumers. Pass `false` when the caller already owns the
/// measurement array (e.g. `VbrToCbrConverter::convert`) — saves an
/// O(n) vector copy.
[[nodiscard]] std::expected<BitrateAnalysis, VbrCbrError>
analyze_bitrate(std::span<const FrameMeasurement> frames,
                bool copy_frames = true) noexcept;

[[nodiscard]] std::expected<std::uint32_t, VbrCbrError>
select_cbr_target(const BitrateAnalysis& analysis,
                  VbrToCbrConfig::TargetMode mode,
                  std::uint32_t explicit_kbps = 0,
                  std::size_t safety_margin = kDefaultSafetyMargin) noexcept;

[[nodiscard]] std::vector<bool>
compute_padding_pattern(std::uint32_t bitrate_kbps,
                        std::uint32_t sample_rate_hz,
                        std::size_t   n,
                        MpegVersion   version = MpegVersion::Mpeg1,
                        std::size_t   phase_offset = 0) noexcept;

// ============================================================================
//  Diagnostic helpers
// ============================================================================

MP3PACKER_WARN_CONVERSION_PUSH

namespace detail {

/// Shared CBR/VBR/ABR classification from a bitrate-index
/// histogram. Used by both analyze_bitrate() (whole array) and
/// BitrateAnalysisAccumulator::finalize() (streaming) so the
/// heuristic has a single implementation.
struct ModeClassification {
    BitrateMode mode{BitrateMode::Unknown};
    std::uint8_t  dominant_idx{0};
    std::uint32_t dominant_count{0};
    double        dominant_ratio{0.0};
};

[[nodiscard]] inline ModeClassification
classify_mode(const std::array<std::uint32_t, 16>& hist,
              std::size_t count) noexcept
{
    std::uint8_t dominant_idx = 0;
    std::uint32_t dominant_count = 0;
    bool all_same = true;
    std::uint8_t first_idx = 0;
    bool first = true;
    for (std::uint8_t i = 1; i < 15; ++i) {
        if (hist[i] == 0) continue;
        if (first) { first_idx = i; first = false; }
        else if (i != first_idx) { all_same = false; }
        if (hist[i] > dominant_count) {
            dominant_count = hist[i];
            dominant_idx = i;
        }
    }
    const double ratio = count > 0
        ? static_cast<double>(dominant_count) / static_cast<double>(count)
        : 0.0;

    ModeClassification out{};
    if (all_same) {
        out.mode = BitrateMode::CBR;
    } else if (ratio >= kAbrDominantThreshold) {
        out.mode = BitrateMode::ABR;
    } else {
        out.mode = BitrateMode::VBR;
    }
    out.dominant_idx = dominant_idx;
    out.dominant_count = dominant_count;
    out.dominant_ratio = ratio;
    return out;
}

/// ONE source for numerator / denominator / fraction, shared by
/// compute_padding_pattern() and compute_pattern_stats().
struct PaddingFraction {
    std::uint64_t numerator{0};
    std::uint64_t denominator{0};
    std::uint64_t frac{0};
    std::uint32_t mult{0};
};
[[nodiscard]] inline PaddingFraction
padding_fraction(std::uint32_t bitrate_kbps,
                 std::uint32_t sample_rate_hz,
                 MpegVersion   version = MpegVersion::Mpeg1) noexcept
{
    PaddingFraction f{};
    if (sample_rate_hz == 0) return f;
    f.mult = mpeg_tables::layer3_multiplier(version);
    f.numerator = static_cast<std::uint64_t>(f.mult)
                * bitrate_kbps * 1000ull;
    f.denominator = sample_rate_hz;
    f.frac = f.numerator % f.denominator;
    return f;
}

struct PatternStats {
    std::size_t   actual_padded{0};
    std::size_t   expected_padded{0};
    std::uint64_t total_bytes{0};
    std::uint32_t mult{0};
};

[[nodiscard]] inline PatternStats
compute_pattern_stats(std::uint32_t bitrate_kbps,
                      std::uint32_t sample_rate_hz,
                      std::size_t   n,
                      MpegVersion   version = MpegVersion::Mpeg1) noexcept
{
    PatternStats s{};
    if (n == 0 || sample_rate_hz == 0) return s;
    const auto pattern = compute_padding_pattern(
        bitrate_kbps, sample_rate_hz, n, version);
    const auto pf = padding_fraction(bitrate_kbps, sample_rate_hz, version);
    s.mult = pf.mult;
    s.actual_padded = static_cast<std::size_t>(
        std::count(pattern.begin(), pattern.end(), true));
    if (bitrate_kbps > 0) {
        s.expected_padded = (pf.frac * n) / pf.denominator;
        const std::uint64_t base_bytes = pf.numerator / pf.denominator;
        for (bool padded : pattern)
            s.total_bytes += base_bytes + (padded ? 1u : 0u);
    }
    return s;
}

[[nodiscard]] MP3PACKER_API_EXTENSION inline std::size_t
padding_pattern_error(std::uint32_t bitrate_kbps,
                      std::uint32_t sample_rate_hz,
                      std::size_t   n,
                      MpegVersion   version = MpegVersion::Mpeg1) noexcept
{
    const auto s = compute_pattern_stats(
        bitrate_kbps, sample_rate_hz, n, version);
    return s.actual_padded > s.expected_padded
         ? s.actual_padded - s.expected_padded
         : s.expected_padded - s.actual_padded;
}

[[nodiscard]] inline std::int64_t
achieved_bitrate_bps(std::uint32_t bitrate_kbps,
                     std::uint32_t sample_rate_hz,
                     std::size_t   n,
                     MpegVersion   version = MpegVersion::Mpeg1) noexcept
{
    const auto s = compute_pattern_stats(
        bitrate_kbps, sample_rate_hz, n, version);
    if (s.mult == 0 || sample_rate_hz == 0) return 0;

    const std::uint64_t achieved_bps =
        (s.total_bytes * sample_rate_hz)
        / (static_cast<std::uint64_t>(n) * s.mult);
    return static_cast<std::int64_t>(achieved_bps);
}

// ---------------------------------------------------------------------------
//  Convert helpers — shared by VbrToCbrConverter and CbrToVbrConverter.
// Mechanical helpers shared by VbrToCbrConverter and
// CbrToVbrConverter: header construction, reservoir-input
// construction, solve-and-fill. Each converter keeps its own
// target-selection and stats-finishing logic.
// ---------------------------------------------------------------------------

/// Fill a FrameHeader from a per-frame (bitrate_idx, padding) plan.
inline void
build_headers_from_plan(
    const BitrateAnalysis&            analysis,
    std::span<const FrameMeasurement> measurements,
    std::span<const std::uint8_t>     bitrate_idx_per_frame,
    std::span<const std::uint8_t>     padding_per_frame,
    std::span<FrameHeader>            out_headers) noexcept
{
    for (std::size_t i = 0; i < measurements.size(); ++i) {
        FrameHeader h{};
        h.version        = analysis.version;
        h.layer          = MpegLayer::Layer3;
        h.has_crc        = measurements[i].has_crc;
        h.bitrate_idx    = mask_to<u8, 4>(bitrate_idx_per_frame[i]);
        h.samplerate_idx = mask_to<u8, 2>(mpeg_tables::samplerate_index(
            analysis.version, analysis.sample_rate_hz));
        h.padding        = padding_per_frame[i] != 0;
        h.is_private     = measurements[i].is_private;
        // Preserve ChannelMode AND mode_ext: the MS-stereo flag lives in
        // mode_ext and is audio-critical for joint stereo.
        h.mode           = measurements[i].channel_mode;
        h.mode_ext       = measurements[i].mode_ext;
        h.copyright      = measurements[i].copyright;
        h.original       = measurements[i].original;
        h.emphasis       = measurements[i].emphasis;
        out_headers[i]   = h;
    }
}

/// Build FrameInput[] from FrameHeader[] with per-frame placement hints.
inline std::expected<std::vector<FrameInput>, VbrCbrError>
build_reservoir_inputs(
    std::span<const FrameMeasurement> measurements,
    std::span<const FrameHeader>      headers,
    PlacementPolicy                   placement) noexcept
{
    std::vector<FrameInput> ri;
    try {
        ri.reserve(measurements.size());
    } catch (...) {
        return std::unexpected(VbrCbrError::OutputBufferTooSmall);  // Descriptive error
    }
    for (std::size_t i = 0; i < measurements.size(); ++i) {
        FrameHeader bare = headers[i];
        bare.padding = false;
        const u32 bits = measurements[i].main_data_bits != 0
            ? measurements[i].main_data_bits
            : static_cast<std::uint32_t>(measurements[i].payload_bytes) * 8u;
        // ONE raw builder + ONE surplus formula; the last
        // frame of a chunk flushes so solver carry matches the packer.
        FrameInput in = detail::make_frame_input_raw(
            bits, headers[i].main_data_bytes(),
            max_main_data_begin(headers[i].version),
            /*forces_flush=*/(i + 1 == measurements.size()),
            measurements[i].original_main_data_begin,
            detail::surplus_hint(bare.main_data_bytes(), headers[i].padding,
                                 bits, placement));
        ri.push_back(in);
    }
    return ri;
}

/// Solve the reservoir, fill out_mdb, fill common stats fields.
inline std::expected<void, VbrCbrError>
solve_and_fill(
    const std::vector<FrameInput>&  inputs,
    PlacementPolicy                 placement,
    bool                            verify_round_trip,
    std::span<const FrameHeader>    headers,
    std::span<std::uint16_t>        out_mdb,
    VbrCbrStats&                    stats) noexcept
{
    ReservoirConfig rcfg = ::mp3packer::core::make_reservoir_config(placement);
    rcfg.use_simd = true;
    // Canonical verification lives in BitReservoirSolver::verify_round_trip;
    // do not re-derive capacity accounting here.
    rcfg.verify_round_trip = verify_round_trip;

    // Cheap necessary-condition pre-check: false means solve()
    // will definitely fail. Reject before allocating output
    // buffers, giving a clearer error path.
    if (!BitReservoirSolver{rcfg}.can_satisfy(inputs)) {
        return std::unexpected(VbrCbrError::ReservoirViolation);  // Descriptive error
    }

    auto t0 = std::chrono::steady_clock::now();
    auto solver_rc = solve_reservoir(inputs, rcfg);
    auto t1 = std::chrono::steady_clock::now();
    if (!solver_rc.has_value()) {
        return std::unexpected(VbrCbrError::ReservoirViolation);  // Descriptive error
    }
    const auto& outputs = *solver_rc;

    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const std::uint32_t bytes = (i == 0) ? 0u
                        : outputs[i - 1].reservoir_after_bits.to_bytes_ceil();
        if (bytes > max_main_data_begin(headers[i].version)) {
            return std::unexpected(VbrCbrError::FrameTooLarge);  // Descriptive error
        }
        out_mdb[i] = static_cast<std::uint16_t>(bytes);
    }

    stats.frames_padded = static_cast<std::size_t>(
        std::count_if(headers.begin(), headers.end(),
            [](const FrameHeader& h) { return h.padding; }));
    stats.frames_borrowed = static_cast<std::size_t>(
        std::count_if(outputs.begin(), outputs.end(),
            [](const FrameOutput& o) { return o.borrowed_bits.value > 0; }));
    stats.solve_time = std::chrono::duration_cast<std::chrono::microseconds>(
        t1 - t0);

    BitCount peak{0};
    for (const auto& o : outputs) {
        if (o.reservoir_after_bits > peak) peak = o.reservoir_after_bits;
    }
    stats.peak_reservoir_bits = peak;

    std::int64_t new_total = 0;
    for (const auto& h : headers) {
        new_total += static_cast<std::int64_t>(h.frame_bytes());
    }
    stats.size_delta_bytes =
        new_total - static_cast<std::int64_t>(stats.input.total_bytes);

    return {};
}

/// Smallest bitrate index whose main-data capacity fits
/// `payload_bytes` (plus optional XING reserve).
///
/// Extracted from `CbrToVbrConverter` so both converters
/// (VbrToCbr for ABR escalation, CbrToVbr for per-frame
/// minimums) share one implementation.
///
/// Returns 0 if no valid index fits.
// ---------------------------------------------------------------------------
//  Main-data capacity — ONE ISO implementation
// ---------------------------------------------------------------------------
//  main_data_capacity(), select_min_bitrate_for_payload() and
//  BitrateController::compute_frame_size() all route through here, so the
//  three modules cannot disagree about main-data size.
// ---------------------------------------------------------------------------
[[nodiscard]] inline usize
main_data_capacity_for(MpegVersion   version,
                       ChannelMode   mode,
                       std::uint32_t sample_rate_hz,
                       std::uint8_t  bitrate_idx,
                       bool          padding,
                       bool          has_crc) noexcept
{
    FrameHeader h{};
    h.version        = version;
    h.layer          = MpegLayer::Layer3;
    h.has_crc        = has_crc;
    h.bitrate_idx    = mask_to<u8, 4>(bitrate_idx);
    h.samplerate_idx = mask_to<u8, 2>(
        mpeg_tables::samplerate_index(version, sample_rate_hz));
    h.mode           = mode;
    h.padding        = padding;
    return h.main_data_bytes();
}

/// Chosen slot: bitrate index plus whether the padding byte is needed.
struct MinBitrateSlot {
    std::uint8_t idx{0};
    bool         padding{false};
};
/// Smallest slot that fits `payload_bytes`. At 44.1 kHz one padding byte
/// often avoids jumping to the next (15..50 byte larger) bitrate index,
/// so `allow_padding` tries the padded variant of each index before
/// moving on. Returns idx == 0 when no legal slot fits.
[[nodiscard]] inline MinBitrateSlot
select_min_bitrate_slot(MpegVersion   version,
                        ChannelMode   mode,
                        std::uint32_t sample_rate_hz,
                        std::size_t   payload_bytes,
                        bool          has_crc,
                        bool          allow_padding) noexcept
{
    for (std::uint8_t i = kMinBitrateIndex; i <= kMaxBitrateIndex; ++i) {
        if (main_data_capacity_for(version, mode, sample_rate_hz,
                                   i, false, has_crc) >= payload_bytes) {
            return MinBitrateSlot{i, false};
        }
        if (allow_padding
            && main_data_capacity_for(version, mode, sample_rate_hz,
                                      i, true, has_crc) >= payload_bytes) {
            return MinBitrateSlot{i, true};
        }
    }
    return MinBitrateSlot{};
}
/// Smallest bitrate index whose main-data capacity fits `payload_bytes`
/// (plus optional XING reserve). Returns 0 if no valid index fits.
/// Thin wrapper over select_min_bitrate_slot(): one scan implementation.
[[nodiscard]] inline std::uint8_t
select_min_bitrate_for_payload(MpegVersion   version,
                               ChannelMode   mode,
                               std::uint32_t sample_rate_hz,
                               std::size_t   payload_bytes,
                               bool          has_crc,
                               bool          leave_room_for_xing) noexcept
{
    constexpr std::size_t kXingReserve = 200;
    const std::size_t effective_payload =
        leave_room_for_xing ? payload_bytes + kXingReserve : payload_bytes;
    return select_min_bitrate_slot(version, mode, sample_rate_hz,
                                   effective_payload, has_crc,
                                   /*allow_padding=*/false).idx;
}
} // namespace detail

MP3PACKER_WARN_CONVERSION_POP

// ============================================================================
//  VBR → CBR converter
// ============================================================================


// ============================================================================
//  BitrateAnalysisAccumulator
// ============================================================================
//
//  O(1)-memory replacement for analyze_bitrate() when the caller cannot
//  hold the full measurement array (streaming pipeline, huge files).
//  finalize() returns a BitrateAnalysis whose `frames` vector is empty —
//  exactly what select_cbr_target() and every other consumer needs.
//
class BitrateAnalysisAccumulator {
public:
    BitrateAnalysisAccumulator() noexcept { reset(); }

    MP3PACKER_API_EXTENSION void reset() noexcept {
        hist_.fill(0);
        min_kbps_ = std::numeric_limits<std::uint32_t>::max();
        max_kbps_ = 0;
        sum_kbps_ = 0;
        max_payload_ = 0;
        min_payload_ = std::numeric_limits<std::uint16_t>::max();
        total_bytes_ = 0;
        count_ = 0;
        version_ = MpegVersion::Mpeg1;
        channel_mode_ = ChannelMode::Stereo;
        sample_rate_hz_ = 0;
        initialized_ = false;
        //  clear the sticky error flags too — reset() must
        // fully restore the freshly-constructed state so that
        // reusing an accumulator (or a future BitrateAnalysisAccumulator
        // reuse pattern) does not inherit invalidity from a prior run.
        invalid_ = false;
        inconsistent_ = false;
        inconsistent_sr_ = false;
        has_crc_ = false;
    }

    void add(const FrameMeasurement& m) noexcept {
        if (!mpeg_tables::is_valid_bitrate_index(m.original_bitrate_idx)) {
            invalid_ = true;
            return;
        }
        if (!initialized_) {
            version_ = m.version;
            channel_mode_ = m.channel_mode;
            sample_rate_hz_ = m.sample_rate_hz;
            initialized_ = true;
        } else if (m.version != version_) {
            inconsistent_ = true;
            return;
        } else if (m.sample_rate_hz != sample_rate_hz_) {
            // A sample-rate change is not a version change: reporting it as
            // one hides the real cause from the caller.
            inconsistent_sr_ = true;
            return;
        }
        const std::uint32_t kbps = mpeg_tables::bitrate_kbps(
            version_, m.original_bitrate_idx);
        if (kbps == 0) {
            invalid_ = true;
            return;
        }
        hist_[m.original_bitrate_idx]++;
        min_kbps_ = std::min(min_kbps_, kbps);
        max_kbps_ = std::max(max_kbps_, kbps);
        sum_kbps_ += kbps;
        max_payload_ = std::max(max_payload_, m.payload_bytes);
        min_payload_ = std::min(min_payload_, m.payload_bytes);
        total_bytes_ += m.original_frame_bytes;
        has_crc_ = has_crc_ || m.has_crc;
        ++count_;
    }

    [[nodiscard]] std::expected<BitrateAnalysis, VbrCbrError>
    finalize() const noexcept {
        if (invalid_) {
            return std::unexpected(VbrCbrError::UnsupportedBitrate);  // Descriptive error
        }
        if (inconsistent_) {
            return std::unexpected(VbrCbrError::InconsistentVersion);  // Descriptive error
        }
        if (inconsistent_sr_) {
            return std::unexpected(VbrCbrError::InconsistentSampleRate);
        }
        if (count_ < 1) {
            return std::unexpected(VbrCbrError::InsufficientFrames);  // Descriptive error
        }
        if (sample_rate_hz_ == 0
            || mpeg_tables::samplerate_index(version_, sample_rate_hz_) == 0xFF) {
            return std::unexpected(VbrCbrError::InconsistentSampleRate);  // Descriptive error
        }

        const auto cls = detail::classify_mode(hist_, count_);

        BitrateAnalysis a{};
        a.mode = cls.mode;
        a.dominant_bitrate_idx  = cls.dominant_idx;
        a.dominant_bitrate_kbps = mpeg_tables::bitrate_kbps(
            version_, cls.dominant_idx);
        a.dominant_ratio        = cls.dominant_ratio;
        a.version = version_;
        a.channel_mode = channel_mode_;
        a.sample_rate_hz = sample_rate_hz_;
        a.frame_count = count_;
        a.total_bytes = static_cast<std::size_t>(total_bytes_);
        a.min_bitrate_kbps = min_kbps_ == std::numeric_limits<std::uint32_t>::max()
            ? 0u : min_kbps_;
        a.max_bitrate_kbps = max_kbps_;
        a.avg_bitrate_kbps = count_ > 0
            ? static_cast<std::uint32_t>(sum_kbps_ / count_) : 0u;
        a.max_payload_bytes = max_payload_;
        a.has_crc = has_crc_;
        a.min_payload_bytes = min_payload_ == std::numeric_limits<std::uint16_t>::max()
            ? 0u : min_payload_;
        // frames intentionally empty — no consumer of
        // select_cbr_target() reads it.
        return a;
    }

private:
    std::array<std::uint32_t, 16> hist_{};
    std::uint32_t min_kbps_{0};
    std::uint32_t max_kbps_{0};
    std::uint64_t sum_kbps_{0};
    std::uint16_t max_payload_{0};
    std::uint16_t min_payload_{0};
    std::uint64_t total_bytes_{0};
    std::size_t   count_{0};
    MpegVersion   version_{MpegVersion::Mpeg1};
    ChannelMode   channel_mode_{ChannelMode::Stereo};
    std::uint32_t sample_rate_hz_{0};
    bool          initialized_{false};
    bool          invalid_{false};
    bool          inconsistent_{false};
    bool          inconsistent_sr_{false};
    bool          has_crc_{false};
};


// ============================================================================
//  VbrToCbrConverter::convert_with_analysis
// ============================================================================
//
//  Streaming variant: the caller supplies a pre-computed BitrateAnalysis
//  (typically from BitrateAnalysisAccumulator in a prescan pass) instead
//  of letting the converter run its own analyze_bitrate().
//
//  Behavior is otherwise identical to convert(): same target selection,
//  same per-frame escalation (ABR), same reservoir hints.
//
class VbrToCbrConverter {
public:
    explicit VbrToCbrConverter(VbrToCbrConfig cfg = {}) noexcept
        : cfg_(cfg) {}

    VbrToCbrConverter(const VbrToCbrConverter&)            = delete;
    VbrToCbrConverter& operator=(const VbrToCbrConverter&) = delete;
    VbrToCbrConverter(VbrToCbrConverter&&) noexcept        = default;
    VbrToCbrConverter& operator=(VbrToCbrConverter&&) noexcept = default;
    ~VbrToCbrConverter() = default;

    [[nodiscard]] std::expected<VbrCbrStats, VbrCbrError>
    convert(std::span<const FrameMeasurement> measurements,
            std::span<FrameHeader>            out_headers,
            std::span<std::uint16_t>          out_mdb) noexcept
    {
        // Delegates to convert_with_analysis: analyze first, then
        // reuse the analysis-aware path. Removes ~90 lines of
        // duplicated ABR escalation and reservoir solving.
        auto analysis_rc = analyze_bitrate(measurements,
                                            /*copy_frames=*/false);
        if (!analysis_rc.has_value()) {
            return std::unexpected(analysis_rc.error());
        }
        return convert_with_analysis(measurements, *analysis_rc,
                                     out_headers, out_mdb);
    }

std::expected<VbrCbrStats, VbrCbrError>
convert_with_analysis(
    std::span<const FrameMeasurement> measurements,
    const BitrateAnalysis&            analysis,
    std::span<FrameHeader>            out_headers,
    std::span<std::uint16_t>          out_mdb) noexcept
{
    if (measurements.empty()) {
        return std::unexpected(VbrCbrError::EmptyInput);  // Descriptive error
    }
    if (out_headers.size() != measurements.size()
        || out_mdb.size() != measurements.size())
    {
        return std::unexpected(VbrCbrError::OutputBufferTooSmall);  // Descriptive error
    }

    auto target_rc = select_cbr_target(
        analysis,
        cfg_.target_mode,
        cfg_.explicit_target_kbps,
        cfg_.safety_margin);
    if (!target_rc.has_value()) {
        return std::unexpected(target_rc.error());
    }
    const std::uint32_t target_kbps = *target_rc;

    const std::uint8_t target_idx =
        bitrate_to_index(analysis.version, target_kbps);
    if (target_idx == 0) {
        return std::unexpected(VbrCbrError::UnsupportedBitrate);  // Descriptive error
    }

    std::vector<std::uint8_t> padding;
    std::vector<std::uint8_t> idx_per_frame;
    try {
        padding.assign(measurements.size(), 0u);
        idx_per_frame.assign(measurements.size(), target_idx);
    } catch (...) {
        return std::unexpected(VbrCbrError::OutputBufferTooSmall);  // Descriptive error
    }

    if (cfg_.target_mode == VbrToCbrConfig::TargetMode::Abr) {
        for (std::size_t i = 0; i < measurements.size(); ++i) {
            const std::uint8_t min_idx =
                detail::select_min_bitrate_for_payload(
                    analysis.version, analysis.channel_mode,
                    analysis.sample_rate_hz,
                    measurements[i].payload_bytes,
                    measurements[i].has_crc,
                    false);
            if (min_idx == 0) {
                // strict_fit (default) rejects frames that fit no legal index.
                // With strict_fit == false the caller accepts a best-effort
                // clamp to the highest index; the packer then reports the
                // overflow explicitly instead of the converter guessing.
                if (cfg_.strict_fit) {
                    return std::unexpected(VbrCbrError::TargetBitrateTooLow);
                }
                idx_per_frame[i] = kMaxBitrateIndex;
                continue;
            }
            idx_per_frame[i] = std::max(target_idx, min_idx);
        }
    }
    if (cfg_.variable_padding) {
        const auto pad_bool = compute_padding_pattern(
            target_kbps, analysis.sample_rate_hz,
            measurements.size(), analysis.version,
            cfg_.padding_frame_offset);
        for (std::size_t i = 0; i < pad_bool.size(); ++i) {
            if (cfg_.target_mode == VbrToCbrConfig::TargetMode::Abr
                && idx_per_frame[i] > target_idx) {
                padding[i] = 0u;
            } else {
                padding[i] = pad_bool[i] ? 1u : 0u;
            }
        }
    }

    detail::build_headers_from_plan(
        analysis, measurements, idx_per_frame, padding, out_headers);

    auto ri_rc = detail::build_reservoir_inputs(
        measurements, out_headers, cfg_.placement);
    if (!ri_rc.has_value()) return std::unexpected(ri_rc.error());

    VbrCbrStats stats;
    stats.input                   = analysis;
    stats.output_bitrate_idx      = target_idx;
    stats.output_avg_bitrate_kbps = target_kbps;
    stats.frames_written          = measurements.size();

    if (cfg_.target_mode == VbrToCbrConfig::TargetMode::Abr) {
        std::uint64_t sum = 0;
        for (auto idx : idx_per_frame) {
            sum += mpeg_tables::bitrate_kbps(analysis.version, idx);
        }
        stats.output_avg_bitrate_kbps = static_cast<std::uint32_t>(
            sum / std::max<std::size_t>(1, idx_per_frame.size()));
    }

    if (cfg_.target_mode != VbrToCbrConfig::TargetMode::Abr) {
        // CBR: report the bitrate actually achieved by the padding
        // schedule instead of the nominal target. They differ by <1 kbps
        // for fractional frame sizes (e.g. 128 kbps @ 44.1 kHz).
        const auto achieved = detail::achieved_bitrate_bps(
            target_kbps, analysis.sample_rate_hz,
            measurements.size(), analysis.version);
        if (achieved > 0) {
            stats.output_avg_bitrate_kbps = static_cast<std::uint32_t>(
                (achieved + 500) / 1000);
        }
    }
    auto solve_rc = detail::solve_and_fill(
        *ri_rc, cfg_.placement, cfg_.verify_round_trip,
        out_headers, out_mdb, stats);
    if (!solve_rc.has_value()) return std::unexpected(solve_rc.error());
    return stats;
}

    [[nodiscard]] const VbrToCbrConfig& config() const noexcept { return cfg_; }
    MP3PACKER_API_EXTENSION void set_config(VbrToCbrConfig cfg) noexcept { cfg_ = cfg; }

    [[nodiscard]] static std::uint8_t
    bitrate_to_index(MpegVersion version, std::uint32_t kbps) noexcept
    {
        return mpeg_tables::bitrate_index(version, kbps);
    }

    [[nodiscard]] static std::uint8_t
    samplerate_index(MpegVersion version, std::uint32_t hz) noexcept
    {
        return mpeg_tables::samplerate_index(version, hz);
    }

private:
    VbrToCbrConfig cfg_;
};

// ============================================================================
//  CBR → VBR converter
// ============================================================================

class CbrToVbrConverter {
public:
    explicit CbrToVbrConverter(CbrToVbrConfig cfg = {}) noexcept
        : cfg_(cfg) {}

    CbrToVbrConverter(const CbrToVbrConverter&)            = delete;
    CbrToVbrConverter& operator=(const CbrToVbrConverter&) = delete;
    CbrToVbrConverter(CbrToVbrConverter&&) noexcept        = default;
    CbrToVbrConverter& operator=(CbrToVbrConverter&&) noexcept = default;
    ~CbrToVbrConverter() = default;

    [[nodiscard]] std::expected<VbrCbrStats, VbrCbrError>
    convert(std::span<const FrameMeasurement> measurements,
            std::span<FrameHeader>            out_headers,
            std::span<std::uint16_t>          out_mdb) noexcept
    {
        if (measurements.empty()) {
            return std::unexpected(VbrCbrError::EmptyInput);  // Descriptive error
        }
        if (out_headers.size() != measurements.size() ||
            out_mdb.size()     != measurements.size())
        {
            return std::unexpected(VbrCbrError::OutputBufferTooSmall);  // Descriptive error
        }

        auto analysis_rc = analyze_bitrate(measurements,
            /*copy_frames=*/false);
        if (!analysis_rc.has_value()) {
            return std::unexpected(analysis_rc.error());
        }
        BitrateAnalysis analysis = std::move(*analysis_rc);

        std::vector<std::uint8_t> idx_per_frame;
        std::vector<std::uint8_t> padding;
        try {
            idx_per_frame.assign(measurements.size(), 0u);
            padding.assign(measurements.size(), 0u);
        } catch (...) {
            return std::unexpected(VbrCbrError::OutputBufferTooSmall);  // Descriptive error
        }
        for (std::size_t i = 0; i < measurements.size(); ++i) {
            std::uint8_t idx = measurements[i].original_bitrate_idx;
            if (!cfg_.keep_original_bitrate) {
                idx = detail::select_min_bitrate_for_payload(
                    analysis.version,
                    analysis.channel_mode,
                    analysis.sample_rate_hz,
                    measurements[i].payload_bytes,
                    measurements[i].has_crc,
                    /*leave_room_for_xing=*/false);  // optimizer writes a dedicated slot
                if (idx == 0) {
                    idx = measurements[i].original_bitrate_idx;
                }
            }
            idx_per_frame[i] = idx;
            padding[i] = measurements[i].original_padding ? 1u : 0u;
        }

        detail::build_headers_from_plan(
            analysis, measurements, idx_per_frame, padding, out_headers);

        auto ri_rc = detail::build_reservoir_inputs(
            measurements, out_headers, cfg_.placement);
        if (!ri_rc.has_value()) return std::unexpected(ri_rc.error());

        VbrCbrStats stats;
        stats.input             = analysis;
        stats.output_bitrate_idx = 0;
        stats.frames_written    = measurements.size();

        // Realised average bitrate of the VBR output. Computed here so
        // every caller (optimizer, tests, external tools) sees the same
        // number without re-walking out_headers.
        {
            std::uint64_t sum_kbps = 0;
            for (const auto& h : out_headers) {
                sum_kbps += h.bitrate_kbps();
            }
            if (!out_headers.empty()) {
                stats.output_avg_bitrate_kbps = static_cast<std::uint32_t>(
                    (sum_kbps + out_headers.size() / 2) / out_headers.size());
            }
        }

        auto solve_rc = detail::solve_and_fill(
            *ri_rc, cfg_.placement, cfg_.verify_round_trip,
            out_headers, out_mdb, stats);
        if (!solve_rc.has_value()) return std::unexpected(solve_rc.error());

        return stats;
    }

    [[nodiscard]] const CbrToVbrConfig& config() const noexcept { return cfg_; }

private:
    CbrToVbrConfig cfg_;
};

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(std::is_trivially_copyable_v<FrameMeasurement>);
static_assert(std::is_move_constructible_v<BitrateAnalysis>);
static_assert(sizeof(FrameMeasurement) <= 24,
    "FrameMeasurement must fit in a single cache line for batch processing");

} // namespace mp3packer::core
#endif // MP3PACKER_CORE_VBR_CBR_HPP