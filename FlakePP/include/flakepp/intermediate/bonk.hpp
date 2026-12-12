// Flake++ — intermediate/bonk.hpp
// Native Bonk decoder (Paul Harrison, 2001, GPL-2.0+).
//
// Bonk is a lossy/lossless audio codec built on a very-high-order
// lattice predictor (default 128 taps, up to 2048). Lossy mode adds
// optional downsampling and quantization; lossless mode is bit-exact.
//
// Format quirks (from bonk.cc 0.6):
//   * Header is prefixed by arbitrary text; the magic is `\0BONK`.
//   * Q10 fixed-point for lattice coefficients, Q4 for samples.
//   * Adaptive column-wise RLE for entropy (write_list/read_list).
//   * Predictor state carried across packets (predictor_initer).
//
// Reimplemented from the published algorithm (bonk.cc, GPLv2+ ->
// GPLv3+). No code copied; see NOTICE.
//
// Scope: 16-bit PCM, 1-2 channels. Formats with >2 channels do not
// exist in the wild and are rejected.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"

#include <span>

namespace flakepp::intermediate::bonk {

[[nodiscard]] encode::AudioBuffer decode(std::span<const u8> data);
[[nodiscard]] encode::AudioBuffer probe(std::span<const u8> data);

} // namespace flakepp::intermediate::bonk
