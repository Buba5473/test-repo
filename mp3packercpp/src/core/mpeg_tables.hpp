// ============================================================================
//  mp3packercpp — Canonical MPEG bitrate / sample-rate tables
//  ---------------------------------------------------------------------------
//  Single source of truth for the MPEG-1/2 Layer III lookup tables used
//  across frame_packer.cpp, bitrate_ctrl.cpp, vbr_cbr.cpp, and vbr_cbr.hpp.
//
//  All tables are `inline constexpr` so the linker deduplicates them at
//  LTO time and each translation unit sees the same values.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_MPEG_TABLES_HPP
#define MP3PACKER_CORE_MPEG_TABLES_HPP

#include <array>
#include <cstdint>
#include <limits>

#include "core/frame_packer.hpp"
#include "core/types.hpp"

namespace mp3packer::core::mpeg_tables {

// ---------------------------------------------------------------------------
//  Bitrate tables (indexed by the 4-bit bitrate field)
// ---------------------------------------------------------------------------
//  Index 0  = free-format (unsupported)
//  Index 15 = reserved
//  Indices 1..14 = valid bitrates in kbps
// ---------------------------------------------------------------------------

inline constexpr std::array<std::uint16_t, 16> kBitrateTableMpeg1 = {
    0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
};

inline constexpr std::array<std::uint16_t, 16> kBitrateTableMpeg2 = {
    0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0
};

// ---------------------------------------------------------------------------
//  Sample-rate tables (indexed by the 2-bit samplerate field)
// ---------------------------------------------------------------------------
//  Index 3 is reserved (value 0).
// ---------------------------------------------------------------------------

inline constexpr std::array<std::uint32_t, 4> kSampleRateTableMpeg1 = {
    44100, 48000, 32000, 0
};

inline constexpr std::array<std::uint32_t, 4> kSampleRateTableMpeg2 = {
    22050, 24000, 16000, 0
};

// ---------------------------------------------------------------------------
//  Layer III multiplier
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------
//  Bitrate-index range (ISO 11172-3 / 13818-3)
// ---------------------------------------------------------------------
//  Index 0 = free-format (unsupported), index 15 = reserved.
//  Indices 1..14 are the valid CBR bitrates. Single source of
//  truth — bitrate_ctrl.hpp and vbr_cbr.hpp expose per-module
//  aliases that resolve to these values.
// ---------------------------------------------------------------------
inline constexpr std::uint8_t kMinBitrateIndex = 1;
inline constexpr std::uint8_t kMaxBitrateIndex = 14;
inline constexpr std::size_t  kNumValidBitrates = 14;
//  frame_bytes = (multiplier * bitrate_kbps * 1000) / sample_rate_hz + pad
// ---------------------------------------------------------------------------

inline constexpr std::uint32_t kLayer3MultiplierMpeg1 = 144u;
inline constexpr std::uint32_t kLayer3MultiplierMpeg2 = 72u;

// ---------------------------------------------------------------------------
//  Constexpr helpers
// ---------------------------------------------------------------------------

/// Canonical bitrate table for `v` (indexed by the 4-bit
/// bitrate field). Single source of truth — callers that need
/// the raw array use this instead of re-deriving the ternary.
[[nodiscard]] constexpr const std::array<std::uint16_t, 16>&
bitrate_table(MpegVersion v) noexcept
{
    return (v == MpegVersion::Mpeg1) ? kBitrateTableMpeg1
                                     : kBitrateTableMpeg2;
}

[[nodiscard]] constexpr std::uint32_t
bitrate_kbps(MpegVersion v, std::uint8_t idx) noexcept
{
    if (idx > 15u) return 0;
    return (v == MpegVersion::Mpeg1) ? kBitrateTableMpeg1[idx]
                                     : kBitrateTableMpeg2[idx];
}

[[nodiscard]] constexpr std::uint32_t
sample_rate_hz(MpegVersion v, std::uint8_t idx) noexcept
{
    if (idx > 3u) return 0;
    return (v == MpegVersion::Mpeg1) ? kSampleRateTableMpeg1[idx]
                                     : kSampleRateTableMpeg2[idx];
}

[[nodiscard]] constexpr std::uint32_t
layer3_multiplier(MpegVersion v) noexcept
{
    return (v == MpegVersion::Mpeg1) ? kLayer3MultiplierMpeg1
                                     : kLayer3MultiplierMpeg2;
}

/// Размер кадра в байтах по канонической формуле ISO/IEC 11172-3 §2.4.1.3.
[[nodiscard]] constexpr std::size_t
frame_bytes(MpegVersion    v,
            std::uint32_t  sample_rate_hz,
            std::uint32_t  kbps,
            bool           padding) noexcept
{
    if (sample_rate_hz == 0 || kbps == 0) return 0;
    const std::uint32_t mult = layer3_multiplier(v);
    const std::uint64_t num  = static_cast<std::uint64_t>(mult)
                             * kbps * 1000ull;
    // `num` — u64; на 64-битных size_t == u64, поэтому
    // static_cast был useless. Оставляем явное расширение
    // только для 32-битных платформ через u64-промежуточное.
    const std::uint64_t base = num / sample_rate_hz;
    // -Wuseless-cast: on 64-bit targets size_t == uint64_t makes the
    // cast a no-op; keep the overflow guard only where it can fire.
    if constexpr (sizeof(std::size_t) < sizeof(std::uint64_t)) {
        if (base > static_cast<std::uint64_t>(
                std::numeric_limits<std::size_t>::max())) return 0;
    }
    return static_cast<std::size_t>(base) + (padding ? 1u : 0u);
}

/// Bytes of frame overhead before main data: 4-byte header + side info
/// (optional CRC excluded). Consumed by theoretical_minimum_size() and
/// available to any caller that needs the same geometry.
[[nodiscard]] constexpr std::size_t
frame_overhead_bytes(MpegVersion v, ChannelMode m) noexcept
{
    // Canonical side-info sizes (frame_packer.hpp) — no second copy of
    // the 17/32/9/17 table here.
    const std::size_t si = (v == MpegVersion::Mpeg1)
        ? ((m == ChannelMode::Mono) ? kSideInfoBytesMpeg1Mono
                                    : kSideInfoBytesMpeg1Stereo)
        : ((m == ChannelMode::Mono) ? kSideInfoBytesMpeg2Mono
                                    : kSideInfoBytesMpeg2Stereo);
    return 4u + si;
}

/// Return the MPEG bitrate index for `kbps`, or 0 if not a valid bitrate.
[[nodiscard]] constexpr std::uint8_t
bitrate_index(MpegVersion v, std::uint32_t kbps) noexcept
{
    const auto& t = (v == MpegVersion::Mpeg1) ? kBitrateTableMpeg1
                                              : kBitrateTableMpeg2;
    for (std::uint8_t i = 1; i < 15; ++i) {
        if (t[i] == kbps) return i;
    }
    return 0;
}

/// Return the MPEG samplerate index for `hz`, or 0xFF if not present.
[[nodiscard]] constexpr std::uint8_t
samplerate_index(MpegVersion v, std::uint32_t hz) noexcept
{
    const auto& t = (v == MpegVersion::Mpeg1) ? kSampleRateTableMpeg1
                                              : kSampleRateTableMpeg2;
    for (std::uint8_t i = 0; i < 4; ++i) {
        if (t[i] == hz) return i;
    }
    return 0xFFu;
}

[[nodiscard]] constexpr bool
is_valid_bitrate(MpegVersion v, std::uint32_t kbps) noexcept
{
    return bitrate_index(v, kbps) != 0;
}

/// Check a 4-bit bitrate index (0 = free, 15 = reserved, 1..14 = valid).
[[nodiscard]] constexpr bool
is_valid_bitrate_index(std::uint8_t idx) noexcept
{
    return idx >= kMinBitrateIndex && idx <= kMaxBitrateIndex;
}

/// Check a 2-bit samplerate index (0..2 = valid, 3 = reserved).
[[nodiscard]] constexpr bool
is_valid_samplerate_index(std::uint8_t idx) noexcept
{
    return idx <= 2;
}

// ---- Compile-time invariants --------------------------------------
static_assert(kBitrateTableMpeg1.size() == 16);
static_assert(kBitrateTableMpeg2.size() == 16);
static_assert(kBitrateTableMpeg1[ 0] == 0);
static_assert(kBitrateTableMpeg1[15] == 0);
static_assert(kBitrateTableMpeg1[14] == 320);
static_assert(kBitrateTableMpeg2[14] == 160);
static_assert(kSampleRateTableMpeg1.size() == 4);
static_assert(kSampleRateTableMpeg2.size() == 4);
static_assert(kSampleRateTableMpeg1[0] == 44100);
static_assert(kSampleRateTableMpeg2[0] == 22050);
static_assert(kSampleRateTableMpeg1[3] == 0);
static_assert(kSampleRateTableMpeg2[3] == 0);
static_assert(kLayer3MultiplierMpeg1 == 144);
static_assert(kLayer3MultiplierMpeg2 ==  72);
static_assert(kMinBitrateIndex == 1);
static_assert(kMaxBitrateIndex == 14);
static_assert(kNumValidBitrates
              == kMaxBitrateIndex - kMinBitrateIndex + 1);
static_assert(frame_bytes(MpegVersion::Mpeg1, 44100, 128, false)
              == 417);
static_assert(frame_bytes(MpegVersion::Mpeg1, 32000, 128, false)
              == 576);

} // namespace mp3packer::core::mpeg_tables

#endif // MP3PACKER_CORE_MPEG_TABLES_HPP