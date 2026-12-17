// Flake++ — intermediate/tak.hpp
// Native TAK (Tom's lossless Audio Kompressor) decoder. Ported
// from FFmpeg libavcodec/takdec.c (LGPL-2.1+), rewritten for C++23
// and the Flake++ intermediate-decoder contract.
//
// TAK is a closed format; FFmpeg's decoder is the de-facto
// specification. Supported: integer PCM, 1..6 channels, 8/16/24-bit.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/intermediate/decoder.hpp"

#include <array>
#include <span>

namespace flakepp::intermediate::tak {

// Rich info from the metadata chain (encoder version,
// preset, MD5, last frame). Filled by probe_info().
struct TakInfo {
    int      channels         = 0;
    int      bits_per_sample  = 0;
    int      sample_rate      = 0;
    u64      total_samples    = 0;
std::size_t audio_start   = 0;
    int      encoder_version  = 0;
    int      preset           = -1;
    int      evaluation       = -1;
    bool     has_md5          = false;
    bool     has_last_frame   = false;
    u64      last_frame_pos   = 0;
    u32      last_frame_size  = 0;
std::array<u8, 16> md5{};
    // Bridge to the common DecoderProperties surface.
    [[nodiscard]] DecoderProperties to_decoder_properties() const noexcept;
};


// Bridge to the common DecoderProperties surface. All common
// fields (channels, bps, rate, total_frames, md5, encoder
// version, preset, last-frame) are populated from this
// TakInfo; only `evaluation` and `channel_mask` are
// TAK-specific and channel_mask is populated by the caller
// (see dispatch.cpp::probe_extended).



[[nodiscard]] encode::AudioBuffer decode(std::span<const u8> data);

[[nodiscard]] encode::AudioBuffer probe(std::span<const u8> data);


[[nodiscard]] TakInfo probe_info(std::span<const u8> data);

} // namespace flakepp::intermediate::tak