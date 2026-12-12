// Flake++ — intermediate/alac.hpp
// Native ALAC decoder (MP4 container). validate against ffmpeg.
//
// Scope:
//   * 16/20/24-bit PCM
//   * Mono, stereo (including mid/side decorrelation)
//   * SCE (mono) and CPE (stereo pair) elements
//   * Adaptive LPC predictor (order 1..32) + verbatim fallback
//   * MP4 atoms: ftyp, moov/trak/mdia/minf/stbl/{stsd,stsz,stco,co64,stsc}
//
// Not (yet) supported:
//   * Multichannel (CCE/LFE/PCE elements) — returns FormatError
//   * CAF-ALAC container — future
//   * Encoder — decode only
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"

#include <span>

namespace flakepp::intermediate::alac {

[[nodiscard]] encode::AudioBuffer decode(std::span<const u8> data);

// Seek-based header-only probe: parses MP4 atoms, loads only the
// moov atom, reads stsd (ALAC cookie) + mdhd (duration). Reads
// O(moov) bytes, not O(file).
[[nodiscard]] encode::AudioBuffer probe_file(
    const std::filesystem::path& path);

// Header-only probe: fills channels / bits_per_sample /
// sample_rate / total_frames; leaves samples empty.
// Falls back to full decode for formats whose header requires
// walking complex containers (ALAC, WMA, DSD).
[[nodiscard]] encode::AudioBuffer probe(std::span<const u8> data);

} // namespace flakepp::intermediate::alac
