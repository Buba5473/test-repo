// Flake++ — intermediate/tta.hpp
// Native TTA1 (True Audio) decoder. Ported from the public TTA1
// specification, FFmpeg libavcodec/tta.c and audiojs/decode-tta.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include <span>
namespace flakepp::intermediate::tta {
[[nodiscard]] encode::AudioBuffer decode(std::span<const u8> data);

// Header-only probe: fills channels / bits_per_sample /
// sample_rate / total_frames; leaves samples empty.
// Falls back to full decode for formats whose header requires
// walking complex containers (ALAC, WMA, DSD).
[[nodiscard]] encode::AudioBuffer probe(std::span<const u8> data);
} // namespace flakepp::intermediate::tta
