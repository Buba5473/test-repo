// Flake++ — intermediate/tak_decode.hpp
// TAK audio codec — partial decoder (types 0/1 raw, errors on LPC).
// Full LPC port needs the RMS-adaptive predictor cascade from
// FFmpeg libavcodec/takdec.c. Files that require it raise a clear
// FormatError.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include <span>

namespace flakepp::intermediate::tak_decode {

[[nodiscard]] encode::AudioBuffer decode_audio(std::span<const u8> data,
                                                std::size_t audio_start,
                                                int channels,
                                                int bits_per_sample,
                                                int sample_rate,
                                                u64 total_samples);


// FLAKEPP_REFACTOR:tak_stateful_hpp
// Stateful TAK frame decoder: one TAK frame (sync 0xA0FF) per call.
// LpcPredictor is re-configured per frame (matches the reference
// TAK stream contract: each frame carries its own predictor spec),
// but the object is not reallocated — reduces peak working memory
// from O(file) to O(frame).
class TakFrameDecoder {
public:
    TakFrameDecoder();
    ~TakFrameDecoder();
    TakFrameDecoder(const TakFrameDecoder&) = delete;
    TakFrameDecoder& operator=(const TakFrameDecoder&) = delete;

    void configure(int channels, int bits_per_sample, int sample_rate);
    encode::AudioBuffer decode_frame(std::span<const u8> frame);
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace flakepp::intermediate::tak_decode
