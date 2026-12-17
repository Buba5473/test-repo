// Flake++ — entropy.hpp
// Fast entropy and Rice parameter estimation. HALAC-inspired, adapted to
// the FLAC bitstream (Rice coding only).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include <span>

namespace flakepp::entropy {

// Estimate bits-per-sample from first-order differences. Fast O(N)
// heuristic used to decide whether LPC search is worth attempting.
// Returns a value in roughly [0, bits_per_sample].
double estimate_bits_per_sample(std::span<const i32> samples);

// ADPCM-inspired adaptive entropy estimate. Splits the signal
// into `window`-sample chunks, estimates each with the
// first-order model, and returns the median. More robust than
// the global estimate on content with quiet and loud passages.
double estimate_bits_adaptive(std::span<const i32> samples,
                              int window = 64);

// Single-pass Rice parameter search. Evaluates every candidate in
// [0, max_param] using a compact histogram; total work is O(N + K)
// where K = 128 bucket evaluations, vs. O(3N) for the naive scan.
// Gaussian entropy estimate: 0.5 * log2(2*pi*e*sigma^2).
// O(N) pass over the residual; much cheaper than the histogram
// Rice search. Used as a cheap pre-filter for LPC candidates.
double estimate_gaussian_bits_per_sample(std::span<const i32> residual);

int find_rice_param_fast(std::span<const i32> residual,
                         int max_param = 14);

// LAC-inspired adaptive Rice parameter search. Uses a stateful
// model with bias from local mean and large/zero rates; falls
// back to a local exact search around the stabilized estimate.
// Stateful adaptive estimator. The main path uses
// find_rice_param_histogram() + find_rice_param_skewed().
int find_rice_param_adaptive(std::span<const i32> residual,
                             int max_param = 14);

// Histogram-based Rice parameter search. Builds a bounded
// histogram of zigzag-encoded residuals (32 bit-width bins) and
// evaluates an approximate Rice cost for every candidate k in
// O(B) per k. Total O(N + max_param * B), independent of N for
// the parameter sweep. More accurate than mean-based estimation
// on heavy-tailed residual distributions.
int find_rice_param_histogram(std::span<const i32> residual,
                              int max_param = 14);

// Exact Rice-coded cost of `residual` at parameter `rice_param`:
//   sum((zigzag(r) >> p) + 1 + p).
// Single source of truth for the Rice bit count.
u64 rice_cost_exact(std::span<const i32> residual, int rice_param);


// SRLA-inspired Recursive Golomb-Rice: a stateful k that updates every
// `update_interval` samples based on the running mean. Cheaper than a
// histogram sweep on stationary content; the caller can thread the
// state across blocks for continuity.
struct RecursiveRiceState {
    int current_k       = 4;
    int update_interval = 32;
};

int find_rice_param_recursive(std::span<const i32> residual,
                              int max_param = 14,
                              int min_param = 0);

// Stateful variant that carries `state.current_k` across
// calls. The codec's own pick_rice_param() uses the stateless
// find_rice_param_recursive(), which re-initialises the state per
// candidate; the stateful form is what external streaming callers
// should use when they want continuity across blocks.
int find_rice_param_recursive_stateful(std::span<const i32> residual,
                                       RecursiveRiceState& state,
                                       int max_param = 14,
                                       int min_param = 0);

// Skew-aware Rice parameter. Historically declared only in
// residual_analysis.hpp (as analysis::find_rice_param_skewed)
// even though the other five find_rice_param_* variants live
// here. This wrapper re-exports it in the canonical namespace;
// analysis:: retains its copy for source compatibility.
int find_rice_param_skewed(std::span<const i32> residual,
                            int max_param = 14);

// Zhao-2007 §5.2: optimal Rice parameter from the residual variance.
// m* = log2(ln2 * sqrt(sigma2/2)), rounded to nearest integer.
// FLAC's zigzag code is exactly one bit longer than the thesis's
// explicit-sign-bit form for EVERY residual, so the argmin over m is
// identical and the formula transfers unchanged.
[[nodiscard]] int rice_param_from_variance(double error, std::size_t n,
                                           int max_param = 14);
[[nodiscard]] int find_rice_param_variance(std::span<const i32> residual,
                                           int max_param = 14);
// Zhao-2007 eq. 5.5, calibrated for FLAC zigzag: E(Rice) = m + 3.82
// (thesis table 5.1 gives m + 2.82 for the sign-bit form).
[[nodiscard]] u64 estimate_subframe_bits_from_error(
    double error, std::size_t n, int bits_per_sample,
    int order, int precision, int partitions = 1);
} // namespace flakepp::entropy