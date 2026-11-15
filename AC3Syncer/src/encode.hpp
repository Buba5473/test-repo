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

namespace ac3syncer {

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

    // Encoder threads. 0 = auto-detect (get_ncpus() inside libaften).
    std::uint32_t threads = 0;

    // Disable runtime SIMD dispatch (portable fallback).
    bool no_simd = false;

    bool verbose = false;
    bool force   = false;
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
