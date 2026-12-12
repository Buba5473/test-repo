// Flake++ — hybrid_adaptive.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/lossy/hybrid_adaptive.hpp"
#include "flakepp/entropy.hpp"

#include <algorithm>
#include <vector>

namespace flakepp::lossy::hybrid {

AdaptiveBlockPlan decide_block(std::span<const i32> original,
                               std::span<const i32> lossy,
                               const AdaptiveConfig& cfg) {
    AdaptiveBlockPlan out;
    if (cfg.target_block_bytes == 0) {
        out.lossless = true;
        return out;
    }

    const std::size_t n = std::min(original.size(), lossy.size());
    if (n == 0) {
        out.lossless = true;
        return out;
    }

    int zeroed = 0;
    {
        u32 acc = 0;
        for (std::size_t i = 0; i < n; ++i) {
            acc |= static_cast<u32>(lossy[i]);
        }
        if (acc != 0) {
            while (zeroed < 31 && ((acc >> zeroed) & 1u) == 0) {
                ++zeroed;
            }
        }
    }

    std::vector<i32> deltas(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        deltas[i] = static_cast<i32>(
            static_cast<i64>(original[i]) - static_cast<i64>(lossy[i]));
    }
    const int rp = entropy::find_rice_param_histogram(deltas);
    const u64 corr_bits = entropy::rice_cost_exact(deltas, rp);
    const std::size_t corr_bytes =
        static_cast<std::size_t>((corr_bits + 7) / 8);

    const u64 lossless_bits =
        static_cast<u64>(n) * 24ull + 64ull;
    const std::size_t lossless_bytes =
        static_cast<std::size_t>((lossless_bits + 7) / 8);

    out.zeroed_bits = zeroed;
    if (zeroed > cfg.max_zeroed_bits) {
        out.lossless = true;
        out.estimated_bytes = lossless_bytes;
        return out;
    }
    out.lossless = false;
    out.estimated_bytes = corr_bytes + 16;
    if (out.estimated_bytes > cfg.target_block_bytes) {
        out.lossless = true;
        out.estimated_bytes = lossless_bytes;
    }
    return out;
}

} // namespace flakepp::lossy::hybrid
