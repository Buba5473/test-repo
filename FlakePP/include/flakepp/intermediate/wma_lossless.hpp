// Flake++ — intermediate/wma_lossless.hpp
// Native WMA Lossless decoder (ASF container).
// Reference: FFmpeg wmalosslessdec.c and WaxFlow (bit-exact).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include <span>
namespace flakepp::intermediate::wma_lossless {
[[nodiscard]] encode::AudioBuffer decode(std::span<const u8> data);

// Seek-based header-only probe: reads only the ASF Header Object
// (typically < 64 KiB) and extracts format + duration.
[[nodiscard]] encode::AudioBuffer probe_file(
    const std::filesystem::path& path);

// Header-only probe: fills channels / bits_per_sample /
// sample_rate / total_frames; leaves samples empty.
// Falls back to full decode for formats whose header requires
// walking complex containers (ALAC, WMA, DSD).
[[nodiscard]] encode::AudioBuffer probe(std::span<const u8> data);
} // namespace flakepp::intermediate::wma_lossless
