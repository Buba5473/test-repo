// Flake++ — seektable.hpp
// FLAC SEEKTABLE metadata block (type 3). Monkey's Audio-inspired
// seekability support, expressed natively as a FLAC metadata block.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include <span>
#include <vector>

namespace flakepp::metadata::seektable {

struct SeekPoint {
    u64 sample_number = 0;   // absolute sample index
    u64 stream_offset = 0;   // bytes from first frame
    u16 frame_samples = 0;   // samples in this frame
};

// Serialise the SEEKTABLE body (not including the 4-byte block header).
std::vector<u8> serialize_body(const std::vector<SeekPoint>& points);

// Parse the SEEKTABLE body. Throws FormatError on truncated input.
std::vector<SeekPoint> parse_body(std::span<const u8> data);

// Choose up to `n_points` seek points from a vector of (sample, offset,
// frame_samples) tuples, evenly spaced by sample number.
std::vector<SeekPoint> pick_evenly(const std::vector<SeekPoint>& candidates,
                                   std::size_t n_points,
                                   u64 total_samples);

// Rebuild SEEKTABLE stream offsets after metadata edits / frame reuse.
// `flac` is a complete native FLAC stream; no-op without SEEKTABLE.
void remap_stream(std::vector<u8>& flac, int bits_per_sample);
} // namespace flakepp::metadata::seektable