// Flake++ — hybrid_adaptive.hpp
// LC3plus-inspired per-block adaptive lossless/high-resolution
// switching for the lossy path.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once


#include "flakepp/core.hpp"
#include "flakepp/lossy/hybrid.hpp"

#include <span>

namespace flakepp::lossy::hybrid {

struct AdaptiveConfig {
    // Target output bytes per block. 0 = always lossless.
    std::size_t target_block_bytes = 0;
    // Maximum LSBs that may be zeroed before falling back to lossless.
    int max_zeroed_bits = 4;
};

struct AdaptiveBlockPlan {
    bool lossless = true;
    int zeroed_bits = 0;
    std::size_t estimated_bytes = 0;
};

// API-HOOK: hybrid adaptive per-block lossless fallback decision
[[nodiscard]] AdaptiveBlockPlan decide_block(
    std::span<const i32> original,
    std::span<const i32> lossy,
    const AdaptiveConfig& cfg);

} // namespace flakepp::lossy::hybrid
