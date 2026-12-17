// Flake++ — multiscale.hpp
// L3AC-inspired multi-scale temporal analysis for partition hints.
// No neural network: detects change points where local statistics
// differ across scales, so the partitioner can split blocks there.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <span>
#include <vector>

namespace flakepp::multiscale {

struct ChangePoint {
    std::size_t position = 0;  // sample index (start of new segment)
    double      strength = 0.0;  // in [0, 1]
};

// Per-sample non-stationarity profile, smoothed across scales.
std::vector<double> analyze(std::span<const i32> samples,
                            std::span<const std::size_t> scales);

// Peak-pick the profile. `threshold` is in [0, 1].
std::vector<ChangePoint> detect_change_points(
    std::span<const i32> samples,
    std::span<const std::size_t> scales,
    double threshold = 0.55);  // only the partitioner calls it; exposed for tools that want raw change-point detection.

// Integer Haar/S-transform detail-energy profile (Liu 2002, §5.1.1).
// a[i] = (s[2i]+s[2i+1])>>1, d[i] = s[2i]-s[2i+1]; three levels, sliding
// mean of |d| per level. Integer-only front end -> deterministic across
// platforms, O(N), no floating-point variance accumulation.
[[nodiscard]] std::vector<double> haar_detail_energy(
    std::span<const i32> samples, std::size_t scale = 64);
// Peak-pick the Haar profile. Same ChangePoint contract as
// detect_change_points(); opt in via PartitionConfig::use_haar_changepoints.
[[nodiscard]] std::vector<ChangePoint> detect_change_points_haar(
    std::span<const i32> samples, double threshold = 0.55);
// Zhao-2007 §6.1.1 (Method 1): fit ONE LPC model on block A and
// measure how badly it predicts block B. A boundary is reported where
//     rate = |errA - errB| / errA
// exceeds `threshold` (the thesis's judgment criterion R). Prefix
// autocorrelation sums make the whole scan O(N*order) instead of
// re-running LPC per candidate boundary.
[[nodiscard]] std::vector<ChangePoint> detect_change_points_model(
    std::span<const i32> samples,
    int max_order = 8,
    double threshold = 0.55);
} // namespace flakepp::multiscale