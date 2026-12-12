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

} // namespace flakepp::multiscale
