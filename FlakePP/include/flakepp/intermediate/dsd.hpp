// Flake++ — intermediate/dsd.hpp
// Native DSD (DSF / DFF) decoder. DSD is 1-bit PDM; this module
// decimates the 1-bit stream to PCM (lossless w.r.t. the DSD data:
// every DSD bit is consumed; the PCM view is a filtered projection).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include <span>
namespace flakepp::intermediate::dsd {
enum class Container { Unknown, Dsf, Dff };
[[nodiscard]] Container detect_container(std::span<const u8> head);

// Decimation ratio and FIR length of the DSD->PCM projection. Exposed
// so demuxers can compute exact per-block frame counts instead of
// guessing (DsfDemuxer used to report pts == 0 for every packet).
[[nodiscard]] int decimation_for_rate(u32 dsd_rate_hz) noexcept;
[[nodiscard]] int fir_taps_for_decimation(int decim) noexcept;
[[nodiscard]] encode::AudioBuffer decode(std::span<const u8> data);

// Header-only probe: reads DSF/DFF chunk headers, returns
// channels / sample_rate / total_frames without decimating
// the 1-bit stream. Works on the first ~128 bytes of a well-
// formed file; callers may pass a partial buffer.
[[nodiscard]] encode::AudioBuffer probe(std::span<const u8> data);

// Stateful DSF block decoder: one DSF 'data' block per call.
// Emits only newly-decoded PCM frames on each call.
//
// FIR history is carried across blocks via DsdFirState; each
// call decimates only newly-arrived samples (O(block)).
class DsfBlockDecoder {
public:
    DsfBlockDecoder();
    ~DsfBlockDecoder();
    DsfBlockDecoder(const DsfBlockDecoder&) = delete;
    DsfBlockDecoder& operator=(const DsfBlockDecoder&) = delete;

    void configure(int channels, int block_size, u32 sampling_freq);
    encode::AudioBuffer decode_block(std::span<const u8> block);
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace flakepp::intermediate::dsd