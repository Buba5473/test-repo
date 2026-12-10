// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// encode.hpp — WAV/PCM → AC-3 encoding (--encode mode).
//
// Uses the bundled libaften encoder via the public aften.h API, and the
// bundled pcm/*.c reader for WAV/PCM input. Exposes the PCM
// reader, channel remapper (aften_remap_wav_to_a52), VBR
// allocator and DRC-profile machinery through the CLI.
// ---------------------------------------------------------------------------

#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace ac3syncer {

// Upper bound for --threads. Mirrors MAX_NUM_THREADS in
// third_party/libaften/CMakeLists.txt (libaften also clamps
// internally). Single source of truth for the CLI check.
inline constexpr std::uint32_t kMaxEncoderThreads = 32;

// Upper bound for --quality (VBR only). Mirrors A52_MAX_VBR_QUALITY from
// third_party/libaften/aften-types.h; encode.cpp static_asserts the match.
inline constexpr std::uint32_t kMaxVbrQuality = 1023;

// Upper bound for --bwcode / --min-bwcode / --max-bwcode. Mirrors
// A52_MAX_BWCODE; encode.cpp static_asserts the match.
inline constexpr std::uint32_t kMaxBwCode = 60;

// Верхняя граница --skip-ms / --limit-ms. INT32_MAX оставляет огромный
// запас: limit_ms * sample_rate <= 2147483647 * 48000 ~ 1.03e14, что на
// пять порядков ниже UINT64_MAX. Единый источник истины для проверки CLI
// и для static_assert в encode.cpp (раньше число дублировалось).
inline constexpr std::uint32_t kMaxSegmentMs = 2147483647u;

// Единая таблица DRC-профилей: CLI (валидация имени) и encode.cpp
// (значение DynRngProfile). Сверяется static_assert'ами в encode.cpp.
struct DrcProfileEntry { std::string_view name; int value; };

inline constexpr DrcProfileEntry kDrcProfiles[] = {
{ "film-light",     0 },
{ "film-standard",  1 },
{ "music-light",    2 },
{ "music-standard", 3 },
{ "speech",         4 },
{ "none",           5 },
};

[[nodiscard]] constexpr int
drc_profile_value(std::string_view name) noexcept
{
for (const auto& e : kDrcProfiles)
if (e.name == name)
return e.value;
return -1;
}

struct EncodeOptions {
    std::filesystem::path input;    // WAV, auto-detected; raw PCM otherwise

    // If true, read WAV/PCM from stdin instead of opts.input.
    // opts.input is then ignored.
    bool input_stdin = false;

    std::filesystem::path output;   // AC-3 elementary stream

    // CBR bitrate in kbps. 0 = auto (libaften default for channel count).
    std::uint32_t bitrate_kbps = 0;

    // VBR mode. Conflicts with bitrate_kbps for CBR.
    bool          vbr     = false;
    std::uint32_t quality = 240;    // 0..1023, VBR only

    // DRC profile name: none, film-light, film-standard,
    // music-light, music-standard, speech.
    std::string drc_profile = "none";

    // Optional filters. Disabled by default (matches AC-3 defaults).
    bool dc_filter       = false;
    bool bw_filter       = false;
// Линейно-фазный FIR для bandwidth low-pass (0 = Butterworth II).
std::uint32_t bw_filter_fir_taps = 0;
    // Порядок Butterworth для bw_filter: 1 или 2 (по умолчанию 2).
    std::uint32_t bw_filter_order = 2;
    // Direct Form полосового биквада: 1 = DF-I, 2 = DF-II.
    std::uint32_t bw_filter_df = 2;
    bool lfe_filter      = false;
    bool block_switching = false;

    // Expected channel count (0 = auto-detect). If non-zero and
    // the detected count differs, encoding fails.
    std::uint32_t channels = 0;

    // Raw PCM input format (used only when the input is not WAV).
    // "s16le", "s16be", "s24le", "s24be", "s32le", "s32be",
    // "f32le", "f32be". Empty = "s16le".
    std::string raw_format;
    std::uint32_t raw_channels = 0;   // 0 = default 2
    std::uint32_t raw_rate     = 0;   // 0 = default 48000

    // Raw PCM channel order: "wav" (default) or "mpeg".
    // Affects only RAW input (ignored for WAV files).
    std::string raw_order;
        // Bandwidth: -1 adaptive, -2 variable per frame, 0..60 fixed.
        int           bwcode      = -1;
        std::uint32_t min_bwcode  = 0;
        std::uint32_t max_bwcode  = 60;
        bool          bitalloc_fast = false;
        bool          expstr_best   = false;
        bool          expstr_fast   = false;
        bool          rematrixing   = true;
        std::uint32_t dialnorm      = 31;
        std::uint32_t dsurmod       = 0;

// Encoder threads. 0 = auto-detect (get_ncpus() inside libaften).
    std::uint32_t threads = 0;

    // Disable runtime SIMD dispatch (portable fallback).
    bool no_simd = false;

    bool verbose = false;
    bool force   = false;

// Сегментное кодирование: задействует seek/position API PCM-ридера.
std::uint32_t skip_ms  = 0;
std::uint32_t limit_ms = 0;

// Режекторный фильтр сетевого фона (FILTER_TYPE_BANDSTOP).
std::uint32_t hum_hz = 0;
    // Notch width in Hz (0 = default 8 Hz).
    std::uint32_t hum_width = 0;

// Метаданные A/52, включая alternate bit stream syntax (bsid = 6).
std::uint32_t bsmod         = 0;
std::uint32_t cmixlev       = 0;
std::uint32_t surmixlev     = 0;
std::uint32_t dmixmod       = 0;
std::uint32_t ltrt_cmixlev  = 4;
std::uint32_t ltrt_smixlev  = 4;
std::uint32_t loro_cmixlev  = 4;
std::uint32_t loro_smixlev  = 4;
std::uint32_t dsurexmod     = 0;
std::uint32_t dheadphonmod  = 0;
std::uint32_t adconvtyp     = 0;
bool          xbsi1         = false;
bool          xbsi2         = false;
// Метаданные syncinfo, ранее доступные только --repair (silence.cpp):
    // теперь выставлены и из CLI, чтобы --encode не был беднее восстановления.
    std::uint32_t dialnorm2  = 0;   // 0 = зеркалит dialnorm (dual mono)
    std::uint32_t copyrightb = 0;
    std::uint32_t origbs     = 1;
    // 6 = alternate bit stream syntax, 8 = normal. Флаги xbsi тоже включают 6.
    std::uint32_t bsid       = 8;
};

struct EncodeStats {
    std::uint64_t frames       = 0;
    std::uint32_t sample_rate  = 0;
    std::uint32_t channels     = 0;
    std::uint32_t bitrate_kbps = 0;
    double        duration     = 0.0;
};

// Reads opts.input (WAV/PCM), encodes to opts.output (AC-3 elementary
// stream). Returns EncodeStats on success, or a human-readable error.
[[nodiscard]] std::expected<EncodeStats, std::string>
encode_wav_to_ac3(const EncodeOptions& opts);

}  // namespace ac3syncer