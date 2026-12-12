// Flake++ — decode.hpp
// Public FLAC frame decoder API. Shared by verification, recompression
// and external tools.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <span>
#include <vector>

namespace flakepp::decode {

struct Frame {
    std::vector<i32> samples;
    int channels = 0;
    int bits_per_sample = 0;
    int block_size = 0;
};

// Decoded native FLAC stream, ready for verification, WAV output
// or hybrid correction. STREAMINFO fields are already populated;
// `stored_md5` is all zeros when the encoder omitted it.
struct DecodedStream {
    std::vector<i32> samples;
    int channels = 0;
    int bits_per_sample = 0;
    int sample_rate = 0;
    u64 total_samples = 0;
    std::size_t frames_seen = 0;
    std::array<u8, 16> stored_md5{};
    bool has_md5 = false;

    // Diagnostics: number of trailing samples dropped
    // because they exceeded STREAMINFO.total_samples.
    // Non-zero only for files with an extra block appended
    // by some buggy FLAC encoders (typically 4608 zeros).
    std::size_t truncated_samples = 0;

    // samples back to their raw byte layout (little-endian,
    // ceil(bps/8) bytes per sample), matching libFLAC's
    // STREAMINFO MD5 layout. Avoids re-decoding for callers
    // that need byte-exact access (container writers, MD5
    // verification).
    [[nodiscard]] std::vector<u8> raw_bytes() const;
};

// Decode every frame in a native FLAC stream. Empty on parse
// failure; callers should check channels == 0.
DecodedStream decode_stream(std::span<const u8> native_flac);

// 0 = unlimited. Guards against malicious STREAMINFO.total_samples.
void set_max_decode_allocation_bytes(std::size_t bytes);

// decode_frame() — основная точка входа.
//
// decode_residual() and decode_subframe() are public
// primitives for external tools (verify, flacdiff, custom
// inspectors). The internal decode_frame() path does not call
// them because it walks subframes directly; they are kept for
// downstream consumers that need partial decode or single-
// subframe access.

Frame decode_frame(std::span<const u8> raw, int stream_bps);

void decode_residual(BitReader& br, std::span<i32> out,
                     int block_size, int order);

void decode_subframe(BitReader& br, std::span<i32> out,
                     int block_size, int bps);

} // namespace flakepp::decode