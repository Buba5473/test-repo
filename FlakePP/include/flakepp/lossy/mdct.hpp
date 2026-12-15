// Flake++ — mdct.hpp
// MDCT (Modified DCT) for the lossy psychoacoustic / VAD path.
// Inspired by libhca (copper187/libhca): the HCA codec uses MDCT
// for real frequency resolution; Flake++ opts into the same idea
// only on the lossy path. Lossless bitstream is never affected.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once


#include "flakepp/core.hpp"

#include <span>
#include <vector>

namespace flakepp::lossy::mdct {

// Analysis frame: 512 samples, 50% overlap -> 256 MDCT bins.
// Small enough for <1 ms per-frame cost, large enough for
// usable frequency resolution at 44.1/48 kHz.
inline constexpr std::size_t kFrameSize = 512;
inline constexpr std::size_t kHopSize   = 256;

// Forward MDCT of one Hann-windowed frame. Input must be exactly
// kFrameSize samples. Output has kFrameSize/2 bins. Basis is
// precomputed once (thread-safe); repeated calls are cheap.
[[nodiscard]] std::vector<double>
transform(std::span<const i32> samples);

// Aggregate MDCT power over `out_bands.size()` linear-spaced bands
// between 0 and Nyquist. Frames overlap by 50%; power is averaged
// across frames. Empty / short input leaves out_bands untouched.
void band_psd(std::span<const i32> samples,
              int sample_rate,
              std::span<double> out_bands);

// Mean spectral flatness (geometric / arithmetic mean of power)
// over all frames. 1.0 = white noise, ~0 = pure tone. Used as a
// tonality factor by the psychoacoustic cap.
[[nodiscard]] double spectral_flatness(std::span<const i32> samples);

} // namespace flakepp::lossy::mdct