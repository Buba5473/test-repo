// Flake++ — intermediate/alac_codec.hpp
// Per-frame ALAC decoding, factored out of alac.cpp so that
// Mp4Demuxer + AlacPacketDecoder can decode one MP4 sample at a
// time without re-walking atoms.
//
// The caller supplies the AlacCookie (parsed once at demuxer open
// time) and the raw sample bytes. decode() returns interleaved
// i32 PCM for that one sample.
//
// NOT a container parser: no MP4 atoms, no stbl — those are
// handled by mp4_atoms.hpp and the Mp4Demuxer itself.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"

#include <span>

namespace flakepp::intermediate::alac {

// ALAC decoder cookie (24-byte ALACSpecificConfig).
struct Cookie {
    u32 frame_length          = 4096;
    u8  bit_depth             = 16;
    u8  rice_history_mult     = 40;
    u8  rice_initial_history  = 10;
    u8  rice_kmodifier        = 14;
    u8  num_channels          = 2;
    u16 max_run               = 255;
    u32 max_frame_bytes       = 0;
    u32 avg_bit_rate          = 0;
    u32 sample_rate           = 44100;
};

// Parse a 24-byte cookie. Throws FormatError on truncation or
// unsupported bit depth.
[[nodiscard]] Cookie parse_cookie(std::span<const u8> body);

// Decode one ALAC frame (MP4 sample). Returns interleaved i32 PCM.
// `cookie.num_channels` must match the frame's element structure;
// throws FormatError otherwise.
[[nodiscard]] encode::AudioBuffer decode_frame(
    std::span<const u8> frame, const Cookie& cookie);

} // namespace flakepp::intermediate::alac
