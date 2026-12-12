// Flake++ — intermediate/shorten.hpp
// Native Shorten (SHN) decoder. Ported from FFmpeg
// libavcodec/shorten.c (LGPL-2.1+), rewritten for C++23 and the
// Flake++ intermediate-decoder contract.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"

#include <span>

namespace flakepp::intermediate::shorten {

[[nodiscard]] encode::AudioBuffer decode(std::span<const u8> data);

[[nodiscard]] encode::AudioBuffer probe(std::span<const u8> data);

} // namespace flakepp::intermediate::shorten
