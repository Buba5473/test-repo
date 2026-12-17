// Flake++ — lossy.hpp
// lossyWAV-style lossy pre-processing. Opt-in only. The default codec
// path remains bit-exact lossless.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once


#include "flakepp/core.hpp"
#include "flakepp/lpc.hpp"
#include <span>

namespace flakepp::lossy {

struct Config {
    // Bonk-inspired fast energy heuristic: ~10x cheaper
    // than the psychoacoustic cap. Off by default.
    bool use_fast_energy = false;
    int  quality = 5;         // 0..10, higher = more conservative
    bool noise_shaping = true;
    bool fixed = false;       // use fixed_bits for all blocks
    int  fixed_bits = 2;
    // IEEE 1857.2-inspired: cap zeroed LSBs by the LPC predictor's
    // noise floor estimated from reflection coefficients. Prevents
    // over-quantization on transients. Lossless path is unaffected.
    bool use_parcor_noise_floor = true;
    // libldac-inspired: use LPC coefficient spectral tilt to
    // reduce the number of zeroed LSBs on high-frequency-rich
    // content. Off by default; lossless path unchanged.
    bool use_gradient_lsb = false;
    // A-weighting (opt-in): adjust k based on the residual's
    // spectral brightness. Ear is most sensitive around 2-5 kHz;
    // very low and very high frequencies are less critical.
    bool use_a_weighting = false;
    double a_weight_strength = 0.5;  // 0.0..1.0
    // LHDC V5-inspired SNS weighting (opt-in). Uses the block's
    // spectral centroid to protect the ear's peak-sensitivity
    // band while allowing more zeroed LSBs on low-frequency
    // content. Off by default to preserve bitstreams produced
    // before this option existed.
    bool use_spectral_weighting = false;
    double spectral_strength = 0.5;  // 0.0..1.0

    // SSDPCM-inspired: exact block-level validation of the
    // heuristic k. The heuristic uses a model-based noise
    // estimate (2^k)^2 / 12, which is exact only for uniformly
    // distributed residuals. Real residuals are Laplacian and
    // the actual noise can exceed the model. When enabled,
    // decide_wasted_bits() re-measures actual quantization noise
    // and steps k down (never up) if the perceptual budget is
    // exceeded, up to two levels. Off by default.
    bool exhaustive_k = false;

    // Sample rate for the psychoacoustic model's Bark bands.
    // Lossy preprocessing is rate-agnostic: the same block can
    // be processed at 44.1/48/88.2/96 kHz and only the Bark
    // edges differ.
    int sample_rate = 44100;

    // dcaenc-inspired SMR safety cap. Off by default.
    bool use_psychoacoustic_cap = false;

    // X-Codec-inspired VAD gate. Classifies each block as
    // silence / speech / music and adjusts the LSB-zeroing
    // depth by a small delta: silence +3, speech -1, music
    // unchanged (or +1 at quality <= 4). Lossless path is
    // unaffected. Off by default; opt in via --vad-gate.
    bool use_vad_gate = false;

    // EnCodec-inspired multi-scale psychoacoustic cap. When
    // enabled, the psychoacoustic cap evaluates the masker at
    // three predictor resolutions (flat / half-order / full)
    // and takes the per-band maximum — conservative in the
    // EnCodec multi-scale-discriminator sense. Only affects
    // the lossy path with use_psychoacoustic_cap=true.
    bool use_multiscale_psycho = false;

    // LayaCodec-inspired frequency-dependent LSB allocation.
    // Splits the residual into three bands (0th / 1st / 2nd
    // difference) and takes the min k across them; the
    // perceptually most demanding band wins. Off by default.
    bool use_banded_lsb = false;
// Liu-2002-inspired Haar band split: approximation a=(x+y)>>1 vs detail
// d=x-y, min-k across the two bands. Only takes effect with
// use_banded_lsb; lossless bitstream is never affected.
bool use_haar_bands = false;

    // libhca-inspired MDCT-based PSD for the psychoacoustic
    // cap. Replaces the LPC-based PSD estimate with real MDCT
    // bins, giving 256-bin frequency resolution instead of
    // 24 Bark bands from an LPC envelope. Off by default.
    bool use_mdct_psd = false;

    // libhca-inspired MDCT-based spectral features for VAD
    // (spectral centroid / high-band ratio from real MDCT
    // bins instead of the 3-band first-difference proxy).
    // Off by default.
    bool use_mdct_vad = false;
};

// Decide how many LSBs can be zeroed for this block, in [0, bps-1].
int decide_wasted_bits(std::span<const i32> samples,
                       const lpc::LpcResult& lpc,
                       int bits_per_sample,
                       const Config& cfg);

// Round-to-nearest then clear the low k bits of every sample.
// Elementary primitive. The encoder uses
// quantize_with_shaping() for the full pipeline.
// API-EXTENSION: implemented, not called by the codec/CLI today;
// retained as a stable public extension point (zero_lsb).
void zero_lsb(std::span<i32> samples, int k);

// Stateful [2, -1] error-feedback state. Thread across
// consecutive blocks to avoid a seam in the noise envelope at
// block boundaries (ADPCM-inspired state carryover). Zero
// state = fresh block.
struct ShapingState {
    i32 e1 = 0;
    i32 e2 = 0;
};

// Combined quantisation with explicit state. Same as
// quantize_with_shaping() but threads the feedback state
// across blocks and returns the updated state.
ShapingState quantize_with_shaping_ex(std::span<i32> samples,
                                       int k,
                                       bool shaping,
                                       ShapingState initial);

// ADPCM-inspired step-depth mapping. Converts a local residual
// variance into the number of LSBs that can be zeroed, using
// the IMA ADPCM log-spaced step table as the perceptual scale.
int stepsize_for_energy(double local_variance, int bits_per_sample,
                        int quality);

// Sliding-window local variance. `percentile` in [0, 1] picks
// which quantile to return (0.25 = conservative: quiet windows
// constrain the depth).
double local_min_variance(std::span<const i32> residual,
                          std::size_t window, double percentile);

// LHDC V5-inspired spectral analysis for psychoacoustic weighting.
// Estimates the spectral envelope via a 3-band split (raw energy,
// 1st difference, 2nd difference). Cheaper than a real FFT and
// accurate enough to bias LSB zeroing on a per-block basis.
struct SpectralProfile {
    // Weighted band centroid in [0, 1]: 0 = energy concentrated
    // at DC / very low frequency, 1 = energy concentrated near
    // Nyquist. The ear's peak sensitivity (~2-5 kHz) maps to
    // roughly 0.25-0.45 for 44.1 / 48 kHz input.
    double centroid = 0.0;
    // Ratio of high-band energy to total band energy, in [0, 1].
    double high_ratio = 0.0;
    // Total band energy (for normalisation and empty-block checks).
    double total_energy = 0.0;
};

// Compute the spectral profile of a block. Empty block yields a
// zeroed profile. Uses a 3-band split (raw / 1st diff / 2nd
// diff) as a cheap proxy; see analyze_spectrum_mdct() for the
// higher-resolution variant.
SpectralProfile analyze_spectrum(std::span<const i32> samples);

// libhca-inspired MDCT-based spectral profile. Same shape as
// analyze_spectrum() but with real frequency resolution: 32
// log-spaced bands from a 512-point Hann-windowed MDCT. Used
// by the VAD gate when Config::use_mdct_vad is true. Never
// affects the lossless bitstream.
SpectralProfile analyze_spectrum_mdct(std::span<const i32> samples);

// LHDC V5-inspired sliding-window complexity: percentile of
// per-window perceptual scores (blend of centroid and high-ratio).
// Higher = more tonal / high-frequency / transient; lower = more
// suitable for aggressive LSB zeroing.
double local_perceptual_complexity(std::span<const i32> samples,
                                    std::size_t window,
                                    double percentile);

// Combined quantisation: round-to-nearest, shift down by k bits
// (so the low k bits become zero AND the effective bps drops by
// k), and (optionally) apply second-order error-feedback noise
// shaping. The encoder uses this on channels it will encode as
// wasted-bit subframes; the decoder shifts the values back left
// by k. For a zero_lsb-style operation that preserves the
// original amplitude, call zero_lsb() directly.
void quantize_with_shaping(std::span<i32> samples, int k,
                            bool shaping);

// Adaptive noise shaping (second-order error
// feedback). Not called by the codec itself (the encoder uses
// the fused quantize_with_shaping() path), but exposed as a
// public primitive for callers that need shaping without the
// full encoder pipeline. Exercised by test_apply_noise_shaping_
// public_api() in tests/test_adpcm_features.cpp.
void apply_noise_shaping(std::span<i32> samples, int bits_per_sample,
                         const Config& cfg);

// After quantisation of mid/side, adjust side values so that
// reconstructed L/R stay within the nominal bps range. This
// prevents decoder-side clipping after lossy pre-processing.
// Adjustment is at most 1-2 LSBs per sample.
// API-EXTENSION: implemented, not called by the codec/CLI today;
// retained as a stable public extension point (clip_mid_side_pairs).
void clip_mid_side_pairs(std::span<i32> mid, std::span<i32> side,
                         int bits_per_sample);

} // namespace flakepp::lossy