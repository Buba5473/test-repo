// Flake++ — extreme_blocksize.cpp
// Zhao-2007 §7.1.2: globally-optimal breakpoint set via interval DP.
// Compiled only with FLAKEPP_ENABLE_EXTREME_BLOCKSIZE (CMake, default OFF).
// The #else branch below provides the throwing fallback.
//
// the includes stay OUTSIDE the #ifdef so
// this translation unit is never empty (-Wpedantic forbids empty TUs, and
// CI builds with -Werror). Same layout as src/simd/neon.cpp.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/partition.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/entropy.hpp"
#include <algorithm>
#include <limits>
#include <vector>
#ifdef FLAKEPP_ENABLE_EXTREME_BLOCKSIZE
namespace flakepp::partition {
PartitionResult partition_extreme(std::span<const i32> samples,
                                  const PartitionConfig& cfg,
                                  const lpc::SearchConfig& lpc_cfg) {
    PartitionResult result;
    const std::size_t n = samples.size();
    if (n == 0) return result;
    const std::size_t min_sz =
        std::max<std::size_t>(16, static_cast<std::size_t>(cfg.min_block_size));
    const std::size_t max_sz =
        std::max<std::size_t>(min_sz, static_cast<std::size_t>(cfg.max_block_size));
    // Grid of breakpoints; cap K so the O(K^2) matrix stays bounded.
    constexpr std::size_t kMaxNodes = 1024;
    std::size_t stride = min_sz;
    if (n / stride + 1 > kMaxNodes) stride = n / (kMaxNodes - 1) + 1;
    std::vector<std::size_t> nodes;
    for (std::size_t off = 0; off < n; off += stride) nodes.push_back(off);
    if (nodes.empty() || nodes.back() != n) nodes.push_back(n);
    const std::size_t K = nodes.size();
    if (K < 2) {
        Block b; b.offset = 0; b.length = n;
        b.estimated_bits = evaluate_block(samples, cfg, lpc_cfg, b);
        result.blocks.push_back(std::move(b));
        result.total_bits = result.blocks.front().estimated_bits;
        return result;
    }
    const std::size_t max_span = std::max<std::size_t>(1, max_sz / stride);
    constexpr u64 kInf = std::numeric_limits<u64>::max() / 4;
    std::vector<u64> bits(K * K, kInf);
    std::vector<i64> bp(K * K, -1);
    auto at = [&](std::size_t i, std::size_t j) { return i * K + j; };
    lpc::SearchConfig ecfg = lpc_cfg;
    if (ecfg.max_candidates > 4) ecfg.max_candidates = 4;
    ecfg.patience = false; ecfg.exhaustive = false; ecfg.use_dds = false;
    for (std::size_t span = 1; span < K; ++span) {
        for (std::size_t i = 0; i + span < K; ++i) {
            const std::size_t j = i + span;
            const std::size_t len = nodes[j] - nodes[i];
            u64 best = kInf; i64 best_t = -1;
            if (span <= max_span) {
                Block tmp;
                best = evaluate_block(samples.subspan(nodes[i], len),
                                      cfg, ecfg, tmp);
            }
            for (std::size_t t = i + 1; t < j; ++t) {
                const u64 l = bits[at(i, t)], r = bits[at(t, j)];
                if (l >= kInf || r >= kInf) continue;
                const u64 s = l + r;
                if (s < best) { best = s; best_t = static_cast<i64>(t); }
            }
            bits[at(i, j)] = best;
            bp[at(i, j)] = best_t;
        }
    }
    if (bits[at(0, K - 1)] >= kInf) {
        return partition_greedy(samples, cfg, lpc_cfg);
    }
    // Backtrace the breakpoint list (thesis fig. 7.1b).
    std::vector<std::size_t> list{0, K - 1};
    for (std::size_t p = 0; p + 1 < list.size();) {
        const i64 t = bp[at(list[p], list[p + 1])];
        if (t < 0) { ++p; continue; }
        list.insert(list.begin() + static_cast<std::ptrdiff_t>(p + 1),
                    static_cast<std::size_t>(t));
    }
    for (std::size_t p = 0; p + 1 < list.size(); ++p) {
        Block b;
        b.offset = nodes[list[p]];
        b.length = nodes[list[p + 1]] - b.offset;
        b.estimated_bits = evaluate_block(
            samples.subspan(b.offset, b.length), cfg, lpc_cfg, b);
        result.blocks.push_back(std::move(b));
    }
    result.variable_block_used = true;
    for (const auto& b : result.blocks) result.total_bits += b.estimated_bits;
    postprocess_tail(samples, result, cfg, lpc_cfg);
    return result;
}
} // namespace flakepp::partition
#else
namespace flakepp::partition {
PartitionResult partition_extreme(std::span<const i32>,
const PartitionConfig&,
const lpc::SearchConfig&) {
throw FlakeError(
"partition_extreme: extreme block-size search is disabled in this "
"build; rebuild with -DFLAKEPP_ENABLE_EXTREME_BLOCKSIZE=ON "
"(Zhao-2007 interval DP; hours of CPU per minute of audio)",
ErrorCode::Unsupported);
}
} // namespace flakepp::partition
#endif
