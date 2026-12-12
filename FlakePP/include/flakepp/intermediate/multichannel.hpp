// Flake++ — intermediate/multichannel.hpp
// Shared helper for assembling multichannel audio from per-channel
// or per-pair sub-streams. Used by WavPack, ALAC, TTA and WMA
// Lossless decoders; eliminates duplication of the interleaving
// loop that previously lived in each decoder.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"

#include <span>
#include <vector>

namespace flakepp::intermediate::multichannel {

// Channel-mask bits (Microsoft WAVEFORMATEXTENSIBLE order).
// A mask of 0 means "unknown / plain stereo".
inline constexpr u32 kFrontLeft  = 0x00000001u;
inline constexpr u32 kFrontRight = 0x00000002u;
inline constexpr u32 kFrontCenter = 0x00000004u;
inline constexpr u32 kLfe        = 0x00000008u;
inline constexpr u32 kBackLeft   = 0x00000010u;
inline constexpr u32 kBackRight  = 0x00000020u;
inline constexpr u32 kFrontLeftOfCenter  = 0x00000040u;
inline constexpr u32 kFrontRightOfCenter = 0x00000080u;
inline constexpr u32 kBackCenter = 0x00000100u;
inline constexpr u32 kSideLeft   = 0x00000200u;
inline constexpr u32 kSideRight  = 0x00000400u;

// Assemble interleaved samples from per-channel buffers.
//   channels : vector of per-channel sample buffers (each of size n_frames)
//   mask     : channel_mask to store in the resulting AudioBuffer
// The output AudioBuffer has samples interleaved in the order the
// channels appear in `channels`. The mask is stored verbatim; callers
// are responsible for supplying channels in Microsoft order.
[[nodiscard]] encode::AudioBuffer assemble(
    std::vector<std::span<const i32>> channels,
    int bits_per_sample,
    int sample_rate,
    u32 channel_mask);

// Convenience overload taking a vector<vector<i32>>.
[[nodiscard]] encode::AudioBuffer assemble(
    const std::vector<std::vector<i32>>& channels,
    int bits_per_sample,
    int sample_rate,
    u32 channel_mask);

// Planar counterpart of assemble(): moves channels into a
// PlanarAudioBuffer without interleaving. One interleave happens
// later via encode::planar_to_interleaved() at the encode
// boundary. See PlanarAudioBuffer in encode.hpp.
[[nodiscard]] encode::PlanarAudioBuffer assemble_planar(
    std::vector<std::vector<i32>> channels,
    int bits_per_sample,
    int sample_rate,
    u32 channel_mask);

// Return a sensible channel mask for a given channel count and a
// known WAVE-style layout. Returns 0 when the layout is unknown.
[[nodiscard]] u32 default_mask_for_channels(int channels) noexcept;

} // namespace flakepp::intermediate::multichannel
