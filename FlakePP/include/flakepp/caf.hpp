// Flake++ — caf.hpp
// Core Audio Format (CAF) reader / writer. PCM only (lpcm, integer).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"

#include <filesystem>
#include <span>

namespace flakepp::caf {

struct FileInfo {
    int         channels        = 0;
    int         bits_per_sample = 0;
    int         sample_rate     = 0;
    u64         total_frames    = 0;
    std::size_t pcm_offset      = 0;
    std::size_t pcm_size        = 0;   // 0 = unknown (data chunk size -1)
    bool        big_endian      = false;
    bool        signed_8bit     = true;
};

// Parse header without decoding samples. Throws FormatError on
// malformed input or a non-PCM/non-integer format.
[[nodiscard]] FileInfo parse_info(std::span<const u8> data);

encode::AudioBuffer read_caf(std::span<const u8> data);
encode::AudioBuffer read_caf(const std::filesystem::path& path);

// Writes 8/12/16/20/24-bit PCM, big-endian, signed integer.
void write_caf(const std::filesystem::path& path,
               std::span<const i32> samples,
               int channels, int bits_per_sample, int sample_rate);

} // namespace flakepp::caf
