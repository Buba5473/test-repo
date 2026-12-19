// Flake++ — wav_writer.hpp
// WAV writer for the decode command.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <filesystem>
#include <ostream>
#include <span>

namespace flakepp::decode {

struct WavWriteOptions {
    int channels        = 2;
    int bits_per_sample = 16;
    int sample_rate     = 44100;
u32 channel_mask    = 0; // WAVEFORMATEXTENSIBLE
};

// Write an interleaved stream to a RIFF/WAVE file.
// 8/16/24/32-bit PCM uses the plain fmt chunk; other depths use
// WAVE_FORMAT_EXTENSIBLE with an explicit validBitsPerSample, so
// 12- and 20-bit streams round-trip losslessly.
void write_wav(const std::filesystem::path& path,
               std::span<const i32> samples,
               const WavWriteOptions& opts,
               std::span<const u8> wave_head = {},
               std::span<const u8> wave_tail = {});

// Same, but to an already-open stream.
void write_wav(std::ostream& os,
               std::span<const i32> samples,
               const WavWriteOptions& opts,
               std::span<const u8> wave_head = {},
               std::span<const u8> wave_tail = {});

} // namespace flakepp::decode