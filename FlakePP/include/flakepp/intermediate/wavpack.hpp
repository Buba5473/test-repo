// Flake++ — intermediate/wavpack.hpp
// Native WavPack decoder (lossless, integer PCM).
//
// Reference: WavPack 5 File/Block Format (David Bryant, 2020).
//
// Supported:
//   * 8/16/24/32-bit integer samples
//   * Mono, stereo and multichannel (INITIAL_BLOCK /
//     FINAL_BLOCK framing + ID_CHANNEL_INFO 0x0D)
//   * Decorrelation terms 1..8, 17, 18, cross-channel -1/-2/-3
//   * False stereo (mono data in a stereo-flagged block)
//   * Float (ID_FLOAT_INFO 0x08): samples hold IEEE-754 bit
//     patterns; callers that know a stream is float should use
//     std::bit_cast<float>(samples[i])
//   * 32-bit int (ID_INT32_INFO 0x09): low bits re-extended
//   * DSD (mode 0 raw decoded to PCM via 8:1 decimation;
//     mode 1/3 range-coded path is best-effort until a full
//     port of unpack_dsd.c lands — see TODO in wavpack.cpp)
//   * Hybrid (lossy) + .wvc correction: lockstep residual merge
//     implemented (merge_correction_residuals).
//
// Streaming API decodes from istream or io::Source (buffered).
// Block-per-packet streaming is available via WavPackDemuxer
// (intermediate/demuxer.hpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/io/source.hpp"

#include <istream>
#include <span>

namespace flakepp::intermediate::wavpack {

[[nodiscard]] encode::AudioBuffer decode(
    std::span<const u8> data,
    std::span<const u8> correction = {});

[[nodiscard]] encode::AudioBuffer decode_block(
    std::span<const u8> block);

[[nodiscard]] encode::AudioBuffer probe(std::span<const u8> data);

// Streaming entry points. `correction` may carry .wvc payload
// for hybrid streams; leaving it empty decodes lossy only.
// istream convenience overload. The CLI uses the Source form below;
// this one stays as public API for callers that already hold a stream.
[[nodiscard]] encode::AudioBuffer decode_stream(
std::istream& in,
    std::span<const u8> correction = {});

// Source-based streaming entry. Used by `decode` for .wv inputs
// (with optional .wvc correction).
[[nodiscard]] encode::AudioBuffer decode_stream(
flakepp::io::Source& src,
    std::span<const u8> correction = {});

} // namespace flakepp::intermediate::wavpack