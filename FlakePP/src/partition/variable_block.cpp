// Flake++ — variable_block.cpp
// Переменный размер блока: объединение соседних блоков, если это
// уменьшает суммарную битовую стоимость.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/partition.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/entropy.hpp"

#include <algorithm>
#include <vector>

namespace flakepp::partition {

namespace {

// Стоимость объединённого блока [a.offset, b.offset + b.length).
// Возвращает kInfinity, если объединённый блок выходит за max_block_size.
u64 merged_cost(std::span<const i32> samples,
                const Block& a,
                const Block& b,
                const PartitionConfig& cfg,
                const lpc::SearchConfig& lpc_cfg,
                lpc::LpcResult* out_lpc) {
    const std::size_t merged_len = (b.offset + b.length) - a.offset;

    if (merged_len > static_cast<std::size_t>(cfg.max_block_size)) {
        return std::numeric_limits<u64>::max() / 4;
    }
    if (merged_len < static_cast<std::size_t>(cfg.min_block_size)) {
return std::numeric_limits<u64>::max() / 4;
}
if (cfg.vbs_cheap_prefilter) {
// Method-2 pre-filter. All three costs use the SAME
// cheap model so the comparison is internally consistent; a
// 12.5% margin absorbs the ~4% model error (thesis fig. 5.6).
const int ord = lpc_cfg.max_order > 0 ? lpc_cfg.max_order : 12;
const int bps = cfg.bits_per_sample > 0 ? cfg.bits_per_sample : 16;
const u64 ca = cheap_block_bits(
    samples.subspan(a.offset, a.length), bps, ord);
const u64 cb = cheap_block_bits(
    samples.subspan(b.offset, b.length), bps, ord);
const u64 cm = cheap_block_bits(
    samples.subspan(a.offset, merged_len), bps, ord);
const u64 sep = ca + cb;
if (cm > sep + (sep >> 3)) {
    return std::numeric_limits<u64>::max() / 4;
}
}
lpc::LpcResult lpc_res = lpc::find_best_lpc(
        samples.subspan(a.offset, merged_len), lpc_cfg);

    if (out_lpc) *out_lpc = lpc_res;

    const int bps = cfg.bits_per_sample > 0 ? cfg.bits_per_sample : 16;

    if (lpc_res.order == 0) {
        return block_cost_verbatim(merged_len, bps);
    }
    return block_cost_lpc(lpc_res, bps);
}

} // namespace

// ---------------------------------------------------------------------------
// postprocess_tail
// ---------------------------------------------------------------------------
void postprocess_tail(std::span<const i32> samples,
                      PartitionResult& result,
                      const PartitionConfig& cfg,
                      const lpc::SearchConfig& lpc_cfg) {
    if (result.blocks.empty()) return;
    const std::size_t min_sz =
        static_cast<std::size_t>(cfg.min_block_size);
    const std::size_t max_sz =
        static_cast<std::size_t>(cfg.max_block_size);
    if (min_sz == 0 || max_sz < min_sz) return;

    Block& tail = result.blocks.back();
    if (tail.length >= min_sz) return;
    if (result.blocks.size() < 2) return;

    Block& prev = result.blocks[result.blocks.size() - 2];
    const std::size_t combined = prev.length + tail.length;
    const int bps = cfg.bits_per_sample > 0
        ? cfg.bits_per_sample : 16;

    auto recompute = [&](Block& b) {
        b.lpc = lpc::find_best_lpc(
            samples.subspan(b.offset, b.length), lpc_cfg);
        if (b.lpc.order == 0) {
            b.estimated_bits = block_cost_verbatim(b.length, bps);
        } else {
            b.estimated_bits = block_cost_lpc(b.lpc, bps);
        }
        b.rice_param = 0;
    };

    if (combined <= max_sz) {
        Block merged;
        merged.offset = prev.offset;
        merged.length = combined;
        merged.reused = prev.reused && tail.reused;
        recompute(merged);
        result.blocks.pop_back();
        result.blocks.back() = std::move(merged);
    } else {
        const std::size_t new_tail_len = (combined + 1) / 2;
        const std::size_t new_prev_len = combined - new_tail_len;
        if (new_prev_len < min_sz || new_tail_len < min_sz) return;
        if (new_prev_len > max_sz || new_tail_len > max_sz) return;

        Block new_prev;
        new_prev.offset = prev.offset;
        new_prev.length = new_prev_len;
        new_prev.reused = prev.reused;
        recompute(new_prev);

        Block new_tail;
        new_tail.offset = prev.offset + new_prev_len;
        new_tail.length = new_tail_len;
        new_tail.reused = tail.reused;
        recompute(new_tail);

        result.blocks.pop_back();
        result.blocks.back() = std::move(new_prev);
        result.blocks.push_back(std::move(new_tail));
    }

    result.total_bits = 0;
    for (const auto& b : result.blocks)
        result.total_bits += b.estimated_bits;
}

// ---------------------------------------------------------------------------
// merge_blocks_variable
// ---------------------------------------------------------------------------
//
// Идея: пройти по списку блоков и для каждой пары соседей проверить,
// не станет ли суммарная стоимость меньше, если их объединить.
// Если да — объединяем и повторяем проход, пока есть улучшения
// (или пока не исчерпан бюджет итераций).
//
// Это жадный алгоритм слияния, аналогичный тому, что был в flake.
// В отличие от DP-разбиения, он не гарантирует глобальный оптимум,
// но работает значительно быстрее и часто даёт почти такой же результат.
void merge_blocks_variable(std::span<const i32> samples,
                           PartitionResult& result,
                           const PartitionConfig& cfg) {
    if (result.blocks.size() < 2) return;

    // Собираем lpc_cfg из PartitionConfig, чтобы слияние использовало
    // те же ограничения на LPC, что и основной поиск.
    lpc::SearchConfig lpc_cfg;
    lpc_cfg.max_order       = 12;
    lpc_cfg.max_candidates  = (cfg.max_candidates > 0)
                                ? cfg.max_candidates : 8;
    lpc_cfg.precision_bits  = 15;
    lpc_cfg.patience        = cfg.patience;
    lpc_cfg.bits_per_sample = (cfg.bits_per_sample > 0)
                                ? cfg.bits_per_sample : 16;

    // Максимальное число проходов — чтобы не зациклиться.
    const int max_passes = std::max(1, cfg.effort / 2 + 1);

    for (int pass = 0; pass < max_passes; ++pass) {
        bool any_merged = false;

        std::vector<Block> out;
        out.reserve(result.blocks.size());

        std::size_t i = 0;
        while (i < result.blocks.size()) {
            if (i + 1 >= result.blocks.size()) {
                out.push_back(std::move(result.blocks[i]));
                ++i;
                continue;
            }

            const Block& a = result.blocks[i];
            const Block& b = result.blocks[i + 1];

            // Стоимость раздельного хранения.
            const u64 separate_bits = a.estimated_bits + b.estimated_bits;

            // Стоимость объединённого блока.
            lpc::LpcResult merged_lpc;
            const u64 merged_bits = merged_cost(samples, a, b, cfg,
                                                lpc_cfg,
                                                &merged_lpc);

            if (merged_bits < separate_bits) {
                Block m;
                m.offset = a.offset;
                m.length = (b.offset + b.length) - a.offset;
                m.estimated_bits = merged_bits;
                m.lpc = std::move(merged_lpc);
                m.rice_param = 0;
                m.reused = a.reused && b.reused;
                out.push_back(std::move(m));
                i += 2; // пропускаем оба исходных блока
                any_merged = true;
            } else {
                out.push_back(std::move(result.blocks[i]));
                ++i;
            }
        }

        result.blocks = std::move(out);

        if (!any_merged) break;
    }

    // Пересчитываем итоговую стоимость и флаг использования VBS.
    result.total_bits = 0;
    for (const Block& b : result.blocks) result.total_bits += b.estimated_bits;

    result.variable_block_used = true;
}

} // namespace flakepp::partition