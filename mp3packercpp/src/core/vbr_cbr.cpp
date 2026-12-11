// ============================================================================
//  mp3packercpp — VBR ↔ CBR conversion implementation
//  ---------------------------------------------------------------------------
//  This translation unit implements the free functions declared in
//  `vbr_cbr.hpp`:
//
//      analyze_bitrate()         — detect CBR/VBR mode + gather statistics
//      select_cbr_target()       — choose a target CBR bitrate
//      compute_padding_pattern() — fractional-bitrate padding schedule
//
//  The converters themselves (VbrToCbrConverter, CbrToVbrConverter) are
//  fully defined inline in the header, because they only orchestrate calls
//  to the free functions and to BitReservoirSolver.
//
//  Design notes
//  ------------
//  * analyze_bitrate() cannot determine MPEG version / channel mode /
//    sample rate from FrameMeasurement alone. We therefore return an
//    analysis populated with the values carried by the measurement
//    struct (`version`, `channel_mode`, `sample_rate_hz` are carried).
//
//  * compute_padding_pattern() uses integer-only arithmetic, matching the
//    MPEG reference implementation. The pattern is periodic with period
//    equal to `denominator / gcd(numerator, denominator)` frames.
//
//  * All functions are `noexcept` per the header contract. OOM is handled
//    by returning `OutputBufferTooSmall` (analyze/select) or an empty
//    vector (padding), never by propagating an exception.
//
//  License: MIT
// ============================================================================

#include "core/vbr_cbr.hpp"
#include "core/mpeg_tables.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstdint>
#include <limits>
#include <numeric>
#include <span>
#include <vector>

MP3PACKER_WARN_CONVERSION_PUSH

namespace mp3packer::core {

// ============================================================================
//  Anonymous namespace: internal helpers and lookup tables
// ============================================================================

namespace {
// Bitrate/sample-rate tables accessed via mpeg_tables::bitrate_table()
// (single source of truth).
using mpeg_tables::bitrate_table;  // shared canonical helper

[[nodiscard]] inline bool
is_valid_bitrate(MpegVersion v, std::uint32_t kbps) noexcept
{
    return mpeg_tables::is_valid_bitrate(v, kbps);
}

[[nodiscard]] inline std::size_t
main_data_capacity(MpegVersion   v,
                   ChannelMode   m,
                   std::uint32_t sr,
                   std::uint32_t kbps,
                   bool          has_crc = true) noexcept
{
    // Single source of truth: detail::main_data_capacity_for().
    return detail::main_data_capacity_for(
        v, m, sr, mpeg_tables::bitrate_index(v, kbps),
        /*padding=*/false, has_crc);
}
} // anonymous namespace

// ============================================================================
//  analyze_bitrate
// ============================================================================

std::expected<BitrateAnalysis, VbrCbrError>
analyze_bitrate(std::span<const FrameMeasurement> frames,
                bool copy_frames) noexcept
{
    if (frames.empty()) {
        return std::unexpected(VbrCbrError::EmptyInput);  // Descriptive error
    }

    const std::uint8_t reference_idx = frames[0].original_bitrate_idx;
    if (reference_idx == 0 || reference_idx == 15) {
        return std::unexpected(VbrCbrError::UnsupportedBitrate);  // Descriptive error
    }

    const MpegVersion actual_version = frames[0].version;
    const auto& kbps_table = bitrate_table(actual_version);

    // Public API allows arbitrary FrameMeasurement, so we
    // cannot rely on the parser's InconsistentStream check.
    for (std::size_t i = 1; i < frames.size(); ++i) {
        if (frames[i].version != actual_version) {
            return std::unexpected(VbrCbrError::InconsistentVersion);  // Descriptive error
        }
        if (frames[i].sample_rate_hz != frames[0].sample_rate_hz) {
            return std::unexpected(VbrCbrError::InconsistentSampleRate);  // Descriptive error
        }
    }


    // Validate sample_rate_hz: every downstream consumer
    // (bitrate lookup, padding pattern, reservoir slot
    // calculation, frame header serialization) requires a
    // recognised MPEG sample rate. An unrecognised value
    // (e.g. 0 from a corrupt frame) would otherwise map to the
    // reserved samplerate index 0x03 and produce frames no
    // decoder accepts.
    if (frames[0].sample_rate_hz == 0u) {
        return std::unexpected(VbrCbrError::InconsistentSampleRate);  // Descriptive error
    }
    {
        const auto sr_idx = mpeg_tables::samplerate_index(
            actual_version, frames[0].sample_rate_hz);
        if (sr_idx == 0xFFu) {
            return std::unexpected(VbrCbrError::InconsistentSampleRate);  // Descriptive error
        }
    }
    std::uint64_t sum_kbps = 0;
    std::uint32_t min_kbps          = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t max_kbps = 0;
    std::uint16_t max_payload_bytes = 0;
    std::uint16_t min_payload_bytes = std::numeric_limits<std::uint16_t>::max();
    std::size_t total_bytes = 0;

    for (const auto& fm : frames) {
        if (!mpeg_tables::is_valid_bitrate_index(
                fm.original_bitrate_idx)) {
            return std::unexpected(VbrCbrError::UnsupportedBitrate);  // Descriptive error
        }

        const std::uint32_t kbps = kbps_table[fm.original_bitrate_idx];
        if (kbps == 0) {
            return std::unexpected(VbrCbrError::UnsupportedBitrate);  // Descriptive error
        }

        sum_kbps += kbps;
        min_kbps = std::min(min_kbps, kbps);
        max_kbps = std::max(max_kbps, kbps);

        max_payload_bytes = std::max(max_payload_bytes, fm.payload_bytes);
        min_payload_bytes = std::min(min_payload_bytes, fm.payload_bytes);

        total_bytes += fm.original_frame_bytes;
    }

    // ---- Dominant bitrate (for ABR detection) ---------------------
    //  Histogram of bitrate indices; the most frequent one is the
    //  "dominant" index. ABR encoders keep >= 90% of frames at the
    //  target bitrate, VBR rarely exceeds 70-80%.
    std::array<std::uint32_t, 16> hist{};
    for (const auto& fm : frames) {
        if (fm.original_bitrate_idx < hist.size()) {
            ++hist[fm.original_bitrate_idx];
        }
    }
    // Shared with BitrateAnalysisAccumulator::finalize() via
    // detail::classify_mode — single source of truth for the
    // CBR / VBR / ABR heuristic.
    const auto cls = detail::classify_mode(hist, frames.size());

    BitrateAnalysis a{};
    a.mode = cls.mode;
    a.dominant_bitrate_idx  = cls.dominant_idx;
    a.dominant_bitrate_kbps = cls.dominant_idx < kbps_table.size()
        ? static_cast<std::uint32_t>(kbps_table[cls.dominant_idx])
        : 0u;
    a.dominant_ratio        = cls.dominant_ratio;
    a.version        = actual_version;
    a.channel_mode   = frames[0].channel_mode;
    a.sample_rate_hz = frames[0].sample_rate_hz;
    a.frame_count        = frames.size();
    a.total_bytes        = total_bytes;
    a.min_bitrate_kbps   = min_kbps;
    a.max_bitrate_kbps   = max_kbps;
    a.avg_bitrate_kbps   = static_cast<std::uint32_t>(sum_kbps / frames.size());
    a.max_payload_bytes  = max_payload_bytes;
    a.min_payload_bytes  = min_payload_bytes;
    for (const auto& fm : frames) a.has_crc = a.has_crc || fm.has_crc;

    if (copy_frames) {
        try {
            a.frames.assign(frames.begin(), frames.end());
        } catch (...) {
            return std::unexpected(VbrCbrError::OutputBufferTooSmall);  // Descriptive error
        }
    }

    return a;
}

// ============================================================================
//  select_cbr_target
// ============================================================================

std::expected<std::uint32_t, VbrCbrError>
select_cbr_target(const BitrateAnalysis&          analysis,
                  VbrToCbrConfig::TargetMode      mode,
                  std::uint32_t                   explicit_kbps,
                  std::size_t                     safety_margin) noexcept
{
    if (analysis.sample_rate_hz == 0) {
        return std::unexpected(VbrCbrError::InconsistentSampleRate);  // Descriptive error
    }
    if (analysis.frame_count == 0) {
        return std::unexpected(VbrCbrError::EmptyInput);  // Descriptive error
    }

    const MpegVersion version = analysis.version;
    const ChannelMode mode_ch = analysis.channel_mode;

    switch (mode) {

    case VbrToCbrConfig::TargetMode::Explicit: {
        if (!is_valid_bitrate(version, explicit_kbps)) {
            return std::unexpected(VbrCbrError::UnsupportedBitrate);  // Descriptive error
        }
        const std::size_t cap = main_data_capacity(
            version, mode_ch, analysis.sample_rate_hz, explicit_kbps,
            /*has_crc=*/true);
        if (cap < static_cast<std::size_t>(analysis.max_payload_bytes) + safety_margin) {
            return std::unexpected(VbrCbrError::TargetBitrateTooLow);  // Descriptive error
        }
        return explicit_kbps;
    }

    case VbrToCbrConfig::TargetMode::MatchMaximum: {
        if (analysis.max_bitrate_kbps == 0) {
            return std::unexpected(VbrCbrError::EmptyInput);  // Descriptive error
        }
        if (!is_valid_bitrate(version, analysis.max_bitrate_kbps)) {
            return std::unexpected(VbrCbrError::UnsupportedBitrate);  // Descriptive error
        }
        return analysis.max_bitrate_kbps;
    }

    case VbrToCbrConfig::TargetMode::Abr: {
        // ABR: the explicit kbps is the average target; per-frame
        // escalation is handled by the converter. Only validate
        // that the target is a legal MPEG bitrate; skip the strict
        // per-frame fit check (escalated frames satisfy it).
        if (!is_valid_bitrate(version, explicit_kbps)) {
            return std::unexpected(VbrCbrError::UnsupportedBitrate);  // Descriptive error
        }
        return explicit_kbps;
    }

    case VbrToCbrConfig::TargetMode::AutoMinimumStrict: {
        // Original AutoMinimum behaviour: true minimum sufficient
        // index, ignoring the dominant bitrate. Used by
        // --smallest-cbr where the query is "what's the
        // absolute floor?"
        const std::size_t need =
            static_cast<std::size_t>(analysis.max_payload_bytes)
            + safety_margin;
        const auto& table = bitrate_table(version);
        for (std::uint8_t i = kMinBitrateIndex;
             i <= kMaxBitrateIndex; ++i) {
            const std::uint32_t kbps = table[i];
            const std::size_t cap = main_data_capacity(
                version, mode_ch, analysis.sample_rate_hz, kbps,
                /*has_crc=*/true);
            if (cap >= need) {
                return kbps;
            }
        }
        return std::unexpected(VbrCbrError::TargetBitrateTooLow);  // Descriptive error
    }

    case VbrToCbrConfig::TargetMode::AutoMinimum:
    default: {
        // Start scanning from the dominant bitrate (the
        // encoder's own average choice), not from the absolute
        // minimum. The result is "smallest sufficient index
        // >= dominant", preserving the encoder's quality
        // decision; escalates only when the payload requires it.
        const std::size_t need =
            static_cast<std::size_t>(analysis.max_payload_bytes)
            + safety_margin;
        const auto& table = bitrate_table(version);
        std::uint8_t start_idx = kMinBitrateIndex;
        if (analysis.dominant_bitrate_idx >= kMinBitrateIndex
            && analysis.dominant_bitrate_idx <= kMaxBitrateIndex
            && analysis.dominant_ratio > 0.0) {
            start_idx = analysis.dominant_bitrate_idx;
        }
        for (std::uint8_t i = start_idx;
             i <= kMaxBitrateIndex; ++i) {
            const std::uint32_t kbps = table[i];
            const std::size_t cap = main_data_capacity(
                version, mode_ch, analysis.sample_rate_hz, kbps,
                /*has_crc=*/true);
            if (cap >= need) {
                return kbps;
            }
        }
        return std::unexpected(VbrCbrError::TargetBitrateTooLow);  // Descriptive error
    }

    } // switch

    return std::unexpected(VbrCbrError::TargetBitrateTooLow);  // Descriptive error
}

// ============================================================================
//  compute_padding_pattern
// ============================================================================

std::vector<bool>
compute_padding_pattern(std::uint32_t bitrate_kbps,
                        std::uint32_t sample_rate_hz,
                        std::size_t   n,
                        MpegVersion   version) noexcept
{
    if (n == 0) {
        return {};
    }

    if (bitrate_kbps == 0 || sample_rate_hz == 0) {
        try {
            return std::vector<bool>(n, false);
        } catch (...) {
            return {};
        }
    }

    const std::uint32_t mult = mpeg_tables::layer3_multiplier(version);
    const std::uint64_t numerator =
        static_cast<std::uint64_t>(mult) * bitrate_kbps * 1000ull;
    const std::uint64_t denominator = sample_rate_hz;

    const std::uint64_t frac = numerator % denominator;

    std::vector<bool> pattern;
    try {
        pattern.assign(n, false);
    } catch (...) {
        return {};
    }

    if (frac == 0) {
        return pattern;
    }

    std::uint64_t accum = 0;
    for (std::size_t i = 0; i < n; ++i) {
        accum += frac;
        if (accum >= denominator) {
            pattern[i] = true;
            accum -= denominator;
        }
    }

    return pattern;
}

// ============================================================================
//  Compile-time validation of internal tables
// ============================================================================

namespace {

static_assert(mpeg_tables::kBitrateTableMpeg1.size() == 16);
static_assert(mpeg_tables::kBitrateTableMpeg2.size() == 16);
static_assert(mpeg_tables::kBitrateTableMpeg1[0]  == 0);
static_assert(mpeg_tables::kBitrateTableMpeg1[15] == 0);
static_assert(mpeg_tables::kBitrateTableMpeg2[0]  == 0);
static_assert(mpeg_tables::kBitrateTableMpeg2[15] == 0);
static_assert(mpeg_tables::kSampleRateTableMpeg1.size() == 4);
static_assert(mpeg_tables::kSampleRateTableMpeg2.size() == 4);
static_assert(mpeg_tables::kSampleRateTableMpeg1[3] == 0);
static_assert(mpeg_tables::kSampleRateTableMpeg2[3] == 0);

static_assert((144ull * 128ull * 1000ull) % 44100ull != 0,
    "128 kbps @ 44.1 kHz must have a non-trivial padding pattern");

static_assert((144ull * 128ull * 1000ull) % 32000ull == 0,
    "128 kbps @ 32 kHz must be an exact integer frame size");

} // anonymous namespace

} // namespace mp3packer::core

// Restore the diagnostic state pushed at the top of this TU.
MP3PACKER_WARN_CONVERSION_POP