// Flake++ — aiff.hpp
// AIFF / AIFC reader and writer (big-endian PCM).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"

#include <filesystem>
#include <span>

namespace flakepp::aiff {

struct FileInfo {
    int         channels        = 0;
    int         bits_per_sample = 0;
    int         sample_rate     = 0;
    u64         total_frames    = 0;
    std::size_t pcm_offset      = 0;
    std::size_t pcm_size        = 0;
    bool        is_aifc         = false;
};

// Parse header without decoding samples. Throws FormatError on
// malformed input.
[[nodiscard]] FileInfo parse_info(std::span<const u8> data);

encode::AudioBuffer read_aiff(std::span<const u8> data);
encode::AudioBuffer read_aiff(const std::filesystem::path& path);

// Only 8/16/24-bit PCM is supported (matches the WAV writer).
void write_aiff(const std::filesystem::path& path,
                std::span<const i32> samples,
                int channels, int bits_per_sample, int sample_rate);

} // namespace flakepp::aiff
