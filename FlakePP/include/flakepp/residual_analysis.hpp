// Flake++ — residual_analysis.hpp
// Monkey's Audio-inspired residual analysis. Every function here is an
// estimator or classifier: none of them change the FLAC bitstream, so
// they are safe to use in the lossless path.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include <span>

namespace flakepp::analysis {

// estimator or classifier. None of them change the FLAC bitstream,
// so they are safe to call from external code and from future
// research paths. They are not required for the codec to function.
// ---------------------------------------------------------------------------
// 1. Adaptive linear predictor (estimation only).
// ---------------------------------------------------------------------------
//
// Fits a scalar gain 2^k that would best normalize the residual
// distribution. Returns k in [0, max_k]. Used as an input to the Rice
// estimator; never applied to the bitstream.
int fit_adaptive_gain(std::span<const i32> residual, int max_k = 4);

// ---------------------------------------------------------------------------
// 2. Subframe type classifier (feature-based, MLP-style).
// ---------------------------------------------------------------------------
//
// A compact three-layer classifier with hand-tuned weights. Extracts
// four features (constancy, mean |Δs|, lag-1 correlation, lag-2
// correlation) and returns the most likely subframe type. The encoder
// uses the result as a hint to skip expensive LPC searches.
enum class SubframeHint {
    Constant,
    Verbatim,
    Fixed,
    Lpc,
};

SubframeHint predict_subframe_type(std::span<const i32> samples,
                                   int bits_per_sample);

// ---------------------------------------------------------------------------
// 3. Skew-aware Rice parameter search.
// ---------------------------------------------------------------------------
//
// Extends the histogram-based search used by entropy::find_rice_param_fast
// with a third-moment correction: skewed zigzag distributions benefit
// from a slightly smaller parameter than the mean suggests.
int find_rice_param_skewed(std::span<const i32> residual,
                           int max_param = 14);
// Overload with a caller-supplied base parameter (e.g. the histogram
// estimate). Skips the redundant internal mean-based search; the
// moment pass and adaptive-gain cross-check still run.
int find_rice_param_skewed(std::span<const i32> residual,
int max_param, int base_param);

} // namespace flakepp::analysis