// Flake++ — partition.hpp
// Оптимальное разбиение на блоки: динамическое программирование
// (flacoutcpp) + переменный размер блока (flake).
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "core.hpp"
#include "lpc.hpp"
#include <span>
#include <vector>

namespace flakepp::partition {


// Variable-block strategy (flaccid-inspired).
enum class VbsStrategy {
    Dp,        // dynamic programming (existing)
    Greedy,    // greedy fixed-size chunks (existing)
    Peakset,   // optimal permutation for a given block-size list (flaccid)
    Gasc,      // grow block size while efficiency improves (flaccid)
    Gset,      // greedily pick most efficient from a set (flaccid)
    Chunk,     // recursive binary subdivision of the input range (flaccid)
    Extreme,   // Zhao-2007 interval DP (FLAKEPP_ENABLE_EXTREME_BLOCKSIZE)
};

// ---------- Параметры ----------
struct PartitionConfig {
    int min_block_size   = 16;
    int max_block_size   = 65535;
    int default_block_size = 4096;
    // When `allow_variable` is set, merge_blocks_variable() runs on
    // top of whichever partitioning strategy was selected by
    // `use_dp` (DP or greedy). The two flags are orthogonal.
    bool allow_variable  = false; // variable block size (flake)
    bool use_dp          = true;  // dynamic programming vs greedy
    int  effort          = 8;     // 0..12
    int  bits_per_sample = 16;    // propagated from encoder
    int  max_candidates  = 4;
    bool patience        = false;
    bool exhaustive        = false;
    // flaccid-inspired variable-block strategy and tuning.
    VbsStrategy vbs_strategy = VbsStrategy::Dp;
    int vbs_merge_threshold_bytes = 0;   // 0 disables
    int vbs_tweak_threshold_bytes = 0;   // 0 disables
    int peakset_window_millions = 26;
    std::size_t queue_size = 8192;
// Zhao-2007 A2: two-stage DP. 0 = full LPC on every candidate
// (default). K > 0 = rank all candidates with the cheap
// variance-based estimate, then run full LPC on the best K.
int dp_prefilter = 0;
// Zhao-2007 A4: gate the merged-block LPC search behind the
// cheap frame-size estimate (Method 2 pre-filter).
bool vbs_cheap_prefilter = false;
    // SRLA-inspired: peek N blocks ahead when choosing block size.
    // 0 = disabled (current behaviour).
    int lookahead_blocks = 0;
    // L3AC-inspired multi-scale temporal analysis: split
    // blocks at detected change points if it reduces total bits.
    // Off by default; enable via --multiscale.
    bool use_multiscale = false;
// Liu-2002-inspired integer Haar change-point detector. When true,
// split_at_change_points() uses detect_change_points_haar() instead of
// the floating-point variance profile. Requires use_multiscale.
bool use_haar_changepoints = false;
// Zhao-2007 A3 (Method 1): fit one LPC model on block A and
// measure how badly it predicts block B. Requires use_multiscale.
bool use_model_changepoints = false;
};

// ---------- Блок ----------
struct Block {
    std::size_t offset = 0; // смещение в сэмплах
    std::size_t length = 0; // длина в сэмплах
    u64 estimated_bits = 0; // оценка стоимости
    lpc::LpcResult lpc;     // выбранные параметры LPC
    int rice_param = 0;     // параметр Райса
    bool reused = false;    // reserved for the frame-reuse planner
};

// ---------- Результат ----------
struct PartitionResult {
    std::vector<Block> blocks;
    u64 total_bits = 0;
    bool variable_block_used = false;
};

// ---------- DP-разбиение ----------
// Optimal for n <= ~4096 * min_block_size. For larger inputs,
// positions are restricted to a stride grid (<=4096 nodes) to
// keep memory and time bounded; the bit-cost penalty is ~0.1-0.2%.
PartitionResult partition_dp(std::span<const i32> samples,
                             const PartitionConfig& cfg,
                             const lpc::SearchConfig& lpc_cfg);

// ---------- Жадное разбиение ----------
PartitionResult partition_greedy(std::span<const i32> samples,
                                 const PartitionConfig& cfg,
                                 const lpc::SearchConfig& lpc_cfg);

// flaccid-inspired strategies.
PartitionResult partition_peakset(std::span<const i32> samples,
                                  const PartitionConfig& cfg,
                                  const lpc::SearchConfig& lpc_cfg);
PartitionResult partition_gasc(std::span<const i32> samples,
                               const PartitionConfig& cfg,
                               const lpc::SearchConfig& lpc_cfg);
PartitionResult partition_gset(std::span<const i32> samples,
                               const PartitionConfig& cfg,
                               const lpc::SearchConfig& lpc_cfg);
PartitionResult partition_chunk(std::span<const i32> samples,
                                const PartitionConfig& cfg,
                                const lpc::SearchConfig& lpc_cfg);
// Zhao-2007 §5.2: cheap frame-size estimate (autocorrelation +
// Levinson-Durbin + variance Rice model). No residual scan, no
// candidate search. Used by the two-stage DP and the VBS pre-filter.
[[nodiscard]] u64 cheap_block_bits(std::span<const i32> samples,
                                   int bits_per_sample,
                                   int max_order);
// Zhao-2007 §7.1.2: extreme block-size search (interval DP over every
// breakpoint pair). Compiled only with FLAKEPP_ENABLE_EXTREME_BLOCKSIZE
// (CMake, default OFF); otherwise throws FormatError.
PartitionResult partition_extreme(std::span<const i32> samples,
                                  const PartitionConfig& cfg,
                                  const lpc::SearchConfig& lpc_cfg);
void tweak_blocks(std::span<const i32> samples,
                  PartitionResult& result,
                  const PartitionConfig& cfg,
                  const lpc::SearchConfig& lpc_cfg);

// ---------- Переменный размер блока ----------
// Объединяет соседние блоки, если это уменьшает итоговый размер.
void merge_blocks_variable(std::span<const i32> samples,
                           PartitionResult& result,
                           const PartitionConfig& cfg);

// ---------- Оценка одного блока ----------
u64 evaluate_block(std::span<const i32> samples,
                   const PartitionConfig& cfg,
                   const lpc::SearchConfig& lpc_cfg,
                   Block& out);

// ---------- Стоимость блока ----------
// Single source of truth for per-block bit cost. Includes the
// frame header, subframe header, warmup samples, Rice residual
// and the per-partition Rice parameter bytes.
u64 block_cost_lpc(const lpc::LpcResult& lpc_res,
                   int bits_per_sample);
u64 block_cost_verbatim(std::size_t n, int bits_per_sample);
u64 block_cost_constant(int bits_per_sample);

// ---------- L3AC-inspired change-point split ----------
void split_at_change_points(std::span<const i32> samples,
                            PartitionResult& result,
                            const PartitionConfig& cfg,
                            const lpc::SearchConfig& lpc_cfg);

// ---------- Мерж слишком короткого хвоста ----------
// Ensures the final block is >= min_block_size by merging
// it into its predecessor, or rebalancing the combined
// range when merging would exceed max_block_size. Idempotent:
// no-op when the tail already meets min_block_size. Called
// at the end of every partition strategy.
void postprocess_tail(std::span<const i32> samples,
                      PartitionResult& result,
                      const PartitionConfig& cfg,
                      const lpc::SearchConfig& lpc_cfg);

// ---------- Эвристики раннего выхода ----------
// Early-exit heuristic. Used by partition_gset's candidate loop;
// disabled at effort >= 10 and by patience/exhaustive.
bool early_exit_allowed(const PartitionConfig& cfg, std::size_t tested);

} // namespace flakepp::partition