// Flake++ — rice_cost.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/rice_cost.hpp"

#include <algorithm>
#include <limits>

namespace flakepp::entropy {

PrefixRiceCostTable::PrefixRiceCostTable(std::span<const i32> residual) {
rebind(residual);
}

void PrefixRiceCostTable::rebind(std::span<const i32> residual) {
overflow_.fill(false);

    residual_ = residual;
    size_ = residual.size();
    for (auto& p : prefix_) p.assign(size_ + 1, 0);
    for (std::size_t i = 0; i < size_; ++i) {
        const u32 z = zigzag_encode(residual[i]);
        for (int k = 0; k <= kMaxK; ++k) {
            const u64 b = static_cast<u64>(z >> k) + 1ull
                        + static_cast<u64>(k);
            const u64 next =
                static_cast<u64>(
                    prefix_[static_cast<std::size_t>(k)][i]) + b;
            if (next > 0xFFFFFFFFull)
                overflow_[static_cast<std::size_t>(k)] = true;
            prefix_[static_cast<std::size_t>(k)][i + 1] =
                static_cast<u32>(next & 0xFFFFFFFFull);
        }
    }
}

u64 PrefixRiceCostTable::range_bits(std::size_t start, std::size_t end,
                                    int k) const noexcept {
    if (start >= end || end > size_) return 0;
    const int kc = std::clamp(k, 0, kMaxK);
    if (!overflow_[static_cast<std::size_t>(kc)]) {
        const auto& p = prefix_[static_cast<std::size_t>(kc)];
        return static_cast<u64>(p[end]) -
               static_cast<u64>(p[start]);
    }
    // Overflow fallback: compute on the fly. This path is only
    // reached for the highest-entropy blocks, where the cost of
    // recomputation is dominated by the LPC search anyway.
    u64 bits = 0;
    for (std::size_t i = start; i < end; ++i) {
        const u32 z = zigzag_encode(residual_[i]);
        bits += static_cast<u64>(z >> kc) + 1ull
              + static_cast<u64>(kc);
    }
    return bits;
}

std::pair<int, u64> PrefixRiceCostTable::best_k(
    std::size_t start, std::size_t end) const noexcept {
    if (start >= end) return {0, 0};
    int best = 0;
    u64 best_bits = std::numeric_limits<u64>::max();
    for (int k = 0; k <= kMaxK; ++k) {
        const u64 b = range_bits(start, end, k);
        if (b < best_bits) { best_bits = b; best = k; }
    }
    return {best, best_bits};
}

std::pair<std::vector<int>, u64>
PrefixRiceCostTable::best_partitioned_ks_and_bits(
    std::size_t len, std::size_t first_short) const {
    if (len == 0) return {{0}, 0};
    // `len` is the residual sample count (block_size - order), and
    // `first_short` is the predictor order. Reconstruct block_size and
    // use the RFC 9639 partition scheme:
    //   partition_samples = block_size / parts,
    //   first partition is `first_short` samples shorter than the rest.
    const std::size_t block_size = len + first_short;
    auto evaluate = [&](std::size_t parts)
        -> std::pair<std::vector<int>, u64> {
        if (parts == 0 || block_size % parts != 0) return {{}, 0};
        const std::size_t partition_samples = block_size / parts;
        if (partition_samples <= first_short) return {{}, 0};
        std::vector<int> ks;
        ks.reserve(parts);
        u64 total = 0;
        std::size_t start = 0;
        for (std::size_t p = 0; p < parts; ++p) {
            std::size_t count = partition_samples;
            if (p == 0) count -= first_short;
            if (count == 0) return {{}, 0};
            auto [k, bits] = best_k(start, start + count);
            ks.push_back(k);
            total += bits;
            start += count;
        }
        return {std::move(ks), total};
    };
    auto [best_ks, best_bits] = evaluate(1);
    if (best_ks.empty()) return {{0}, 0};
    u64 best_total = 4 + static_cast<u64>(best_ks.size()) * 4 + best_bits;
    for (std::size_t parts : {std::size_t{2}, std::size_t{4},
                              std::size_t{8}, std::size_t{16}}) {
        if (parts > block_size) continue;
        auto [ks, bits] = evaluate(parts);
        if (ks.empty()) continue;
        const u64 total = 4 + static_cast<u64>(ks.size()) * 4 + bits;
        if (total < best_total) {
            best_total = total;
            best_ks = std::move(ks);
            best_bits = bits;
        }
    }
    return {std::move(best_ks), best_bits};
}

std::pair<std::vector<int>, u64>
PrefixRiceCostTable::best_ks_for_order(
    std::size_t len, std::size_t first_short,
    std::size_t parts) const {
    if (parts == 0) return {{}, 0};
    const std::size_t block_size = len + first_short;
    if (block_size % parts != 0) return {{}, 0};
    const std::size_t partition_samples = block_size / parts;
    if (partition_samples <= first_short) return {{}, 0};
    std::vector<int> ks;
    ks.reserve(parts);
    u64 total = 0;
    std::size_t start = 0;
    for (std::size_t p = 0; p < parts; ++p) {
        std::size_t count = partition_samples;
        if (p == 0) count -= first_short;
        if (count == 0) return {{}, 0};
        auto [k, bits] = best_k(start, start + count);
        ks.push_back(k);
        total += bits;
        start += count;
    }
    return {std::move(ks), total};
}

PartitionChoice PrefixRiceCostTable::best_partition(std::size_t start,
                                                    std::size_t end,
                                                    bool allow_escape) const {
    PartitionChoice out;
    if (start >= end || end > size_) { out.bits = 4; return out; }
    const auto [k, bits] = best_k(start, end);
    out.k = k;
    out.bits = 4ull + bits;
    if (!allow_escape) return out;
    // Escape needs max bit_width_signed over the partition. The raw-bits
    // field is 5 bits wide, so 32-bit residuals cannot be escaped.
    int need = 0;
    bool any = false;
    for (std::size_t i = start; i < end; ++i) {
        const i32 r = residual_[i];
        if (r != 0) any = true;
        const int w = bit_width_signed(r);
        if (w > need) need = w;
    }
    if (!any) need = 0;              // all-zero partition: raw_bits = 0
    if (need > 31) return out;
    const u64 ebits = 4ull + 5ull +
        static_cast<u64>(end - start) * static_cast<u64>(need);
    if (ebits < out.bits) {
        out.k = kRiceEscape;
        out.raw_bits = need;
        out.bits = ebits;
    }
    return out;
}
ResidualPlan PrefixRiceCostTable::best_residual_plan(std::size_t len,
                                                     std::size_t first_short,
                                                     int max_partition_order,
                                                     bool allow_escape) const {
    ResidualPlan best;
    const std::size_t block_size = len + first_short;
    if (len == 0 || block_size == 0) {
        best.order = 0;
        best.parts.push_back(PartitionChoice{});
        best.bits = 10;
        return best;
    }
    u64 best_bits = std::numeric_limits<u64>::max();
    const int po_cap = std::clamp(max_partition_order, 0, 15);
    for (int po = 0; po <= po_cap; ++po) {
        const std::size_t parts = std::size_t{1} << po;
        if (block_size % parts != 0) continue;
        const std::size_t ps = block_size / parts;
        if (ps <= first_short) continue;
        ResidualPlan cur;
        cur.order = po;
        cur.bits = 6;                // 2 method + 4 partition order
        cur.parts.reserve(parts);
        std::size_t start = 0;
        bool ok = true;
        for (std::size_t p = 0; p < parts; ++p) {
            std::size_t count = ps;
            if (p == 0) count -= first_short;
            if (count == 0) { ok = false; break; }
            const auto pc = best_partition(start, start + count, allow_escape);
            cur.bits += pc.bits;
            cur.parts.push_back(pc);
            start += count;
            if (cur.bits >= best_bits) { ok = false; break; }  // prune
        }
        if (!ok || cur.parts.size() != parts) continue;
        if (cur.bits < best_bits) { best_bits = cur.bits; best = std::move(cur); }
    }
    if (best.parts.empty()) {
        best.order = 0;
        best.parts.push_back(best_partition(0, len, allow_escape));
        best.bits = 6 + best.parts.front().bits;
    }
    return best;
}
SharedPartitionResult best_shared_partition(
    std::span<const i32> res_a, std::span<const i32> res_b,
    int block_size, int order_a, int order_b,
    int max_partition_order) {
    SharedPartitionResult out;
    if (block_size <= 0 || order_a < 0 || order_b < 0) return out;
    const std::size_t len_a =
        static_cast<std::size_t>(block_size - order_a);
    const std::size_t len_b =
        static_cast<std::size_t>(block_size - order_b);
    if (len_a == 0 || len_b == 0) return out;
    if (res_a.size() < len_a || res_b.size() < len_b) return out;

    thread_local PrefixRiceCostTable table_a(std::span<const i32>{});
thread_local PrefixRiceCostTable table_b(std::span<const i32>{});
table_a.rebind(res_a.subspan(static_cast<std::size_t>(order_a)));
table_b.rebind(res_b.subspan(static_cast<std::size_t>(order_b)));

    u64 best_total = std::numeric_limits<u64>::max();
    for (int po = 0; po <= max_partition_order; ++po) {
        const std::size_t parts = std::size_t{1} << po;
        auto [ks_a, bits_a] = table_a.best_ks_for_order(
            len_a, static_cast<std::size_t>(order_a), parts);
        if (ks_a.empty()) continue;
        auto [ks_b, bits_b] = table_b.best_ks_for_order(
            len_b, static_cast<std::size_t>(order_b), parts);
        if (ks_b.empty()) continue;
        const u64 header = 6u + static_cast<u64>(parts) * 4u;
        const u64 total = 2 * header + bits_a + bits_b;
        if (total < best_total) {
            best_total = total;
            out.order = po;
            out.bits_a = bits_a;
            out.bits_b = bits_b;
            out.ks_a = std::move(ks_a);
            out.ks_b = std::move(ks_b);
        }
    }
    return out;
}

} // namespace flakepp::entropy