// Flake++ — pcm_stream.hpp
// Chunked PCM reader (WAV/RF64/BW64 and AIFF/AIFC).
// Callers get frames in blocks, so the encoder's peak working
// memory is O(block_size * channels * 4 bytes) instead of
// O(total_samples * channels * 4 bytes).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/io/source.hpp"

#include <filesystem>
#include <istream>
#include <memory>
#include <span>

namespace flakepp::pcm {

struct StreamInfo {
    int  channels        = 0;
    int  bits_per_sample = 0;
    int  sample_rate     = 0;
    u64  total_frames    = 0;
    bool is_aiff         = false;
};

class StreamReader {
public:
    virtual ~StreamReader() = default;
    [[nodiscard]] virtual StreamInfo info() const noexcept = 0;
    // Fills `out` with up to `frames` interleaved i32 samples.
    // Returns the number of frames actually read (0 = EOF).
    virtual std::size_t read_frames(std::span<i32> out,
                                    std::size_t frames) = 0;
};

// Auto-detect container from the first 4 bytes.
std::unique_ptr<StreamReader> open(const std::filesystem::path& path);

std::unique_ptr<StreamReader> open_wav(const std::filesystem::path& path);
std::unique_ptr<StreamReader> open_aiff(const std::filesystem::path& path);

// StreamReader. Used by intermediate decoders that must be
// eager (M4A/WV/APE/WMA) before they can be streamed.
std::unique_ptr<StreamReader> open_memory_pcm(
    const encode::AudioBuffer& buf);

// The stream must remain valid for the reader's lifetime.
std::unique_ptr<StreamReader> open(std::istream& in);

// seekable source (memory-backed or file-backed). Non-seekable
// sources should be drained via io::drain() and passed as a
// memory source.
std::unique_ptr<StreamReader> open(flakepp::io::Source& src);

} // namespace flakepp::pcm
