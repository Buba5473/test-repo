// Flake++ — metadata/wave_metadata.hpp
// FlakePP\0WAVE: preserves original WAV non-PCM chunks across encode/decode.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include <span>
#include <vector>

namespace flakepp::metadata::wave_preserve {

struct Chunks {
    std::vector<u8> head;   // chunks before 'data'
    std::vector<u8> tail;   // chunks after 'data'
};

// Serialize into an APPLICATION payload (without the 4-byte block header).
std::vector<u8> serialize(const Chunks& c);

// Parse an APPLICATION payload; returns false if magic is wrong.
bool deserialize(std::span<const u8> payload, Chunks& out);

// Extract from an entire FLAC stream (walks metadata chain).
bool extract_from_flac(std::span<const u8> flac, Chunks& out);

} // namespace flakepp::metadata::wave_preserve
