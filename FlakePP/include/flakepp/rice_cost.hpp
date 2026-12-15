// Flake++ — rice_cost.hpp
// Exact Rice cost with prefix sums, unescaped (FLAC-compatible).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <array>
#include <span>
#include <utility>
#include <vector>

namespace flakepp::entropy {

class PrefixRiceCostTable {
public:
    explicit PrefixRiceCostTable(std::span<const i32> residual);

    [[nodiscard]] u64 range_bits(std::size_t start, std::size_t end,
                                 int k) const noexcept;

    [[nodiscard]] std::pair<int, u64> best_k(std::size_t start,
                                             std::size_t end) const noexcept;

    [[nodiscard]] std::pair<std::vector<int>, u64>
    best_partitioned_ks_and_bits(std::size_t len,
                                 std::size_t first_short) const;

    // Best (ks, bits) for a specific partition count. Used by
    // joint stereo partition-order selection.
    [[nodiscard]] std::pair<std::vector<int>, u64>
    best_ks_for_order(std::size_t len, std::size_t first_short,
                      std::size_t parts) const;

private:
    static constexpr int kMaxK = 14;
    // u32 prefix halves memory: 15 * (N+1) * 4 bytes instead of
    // 15 * (N+1) * 8. For a 65535-sample block the saving is
    // ~4 MB per channel, which matters when encoding stereo in
    // parallel. If a single bin sum exceeds UINT32_MAX (very
    // high-entropy 24-bit material with high Rice parameters),
    // we set overflow_[k] and fall back to on-the-fly computation
    // in range_bits() for that k only. The public API is unchanged.
    std::array<std::vector<u32>, kMaxK + 1> prefix_;
    std::size_t size_ = 0;
    std::array<bool, kMaxK + 1> overflow_{};
    std::span<const i32> residual_;
};

// Joint stereo partition result: both channels share one
// partition order. Chosen to minimize combined bit cost.
struct SharedPartitionResult {
    int order = 0;
    u64 bits_a = 0;
    u64 bits_b = 0;
    std::vector<int> ks_a;
    std::vector<int> ks_b;
    [[nodiscard]] u64 total() const noexcept {
        return bits_a + bits_b;
    }
};

// Find the shared partition_order minimizing combined bit cost.
// Both channels use the same partition_order (decoder-friendly).
// NOTE: this can only increase or equal file size.
SharedPartitionResult best_shared_partition(
    std::span<const i32> res_a, std::span<const i32> res_b,
    int block_size, int order_a, int order_b,
    int max_partition_order);

} // namespace flakepp::entropy