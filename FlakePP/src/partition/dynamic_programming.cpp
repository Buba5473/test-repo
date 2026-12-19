// Flake++ — dynamic_programming.cpp
// Оптимальное разбиение потока на блоки через динамическое программирование.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/partition.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/entropy.hpp"
#include "flakepp/multiscale.hpp"
#include "flakepp/detmath.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>
#include <unordered_map>
#include <bit>
#include <cstdint>

namespace flakepp::partition {

namespace {

constexpr u64 kInfinity = std::numeric_limits<u64>::max() / 4;
// Memoized block cost. DP / tweak / change-point passes re-evaluate the
// same (span, config) repeatedly; the LPC search dominates. Keyed by the
// span base pointer + length + a config fingerprint so different signals
// or configs never alias. thread_local: planning is parallel.
struct BlockCostKey {
    u64 content; std::size_t len; u64 cfg; int rice;
    bool operator==(const BlockCostKey& o) const {
        return content == o.content && len == o.len &&
               cfg == o.cfg && rice == o.rice;
    }
};

struct BlockCostKeyHash {
    std::size_t operator()(const BlockCostKey& k) const noexcept {
        u64 h = k.content;
        h ^= k.len + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        h ^= k.cfg + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        h ^= static_cast<u64>(k.rice) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        return static_cast<std::size_t>(h);
    }
};

// Keying on (pointer, length) aliased whenever the allocator reused a
// buffer for a different signal — a real hazard in batch/library mode,
// where worker threads outlive a single encode. Hash the content instead:
// one multiply per sample against an O(N*order) LPC search.
u64 span_content_hash(std::span<const i32> s) {
    u64 h = 1469598103934665603ull;
    for (i32 v : s) { h ^= static_cast<u32>(v); h *= 1099511628211ull; }
    return h;
}

struct BlockCostEntry { u64 bits; lpc::LpcResult lpc; };

thread_local std::unordered_map<BlockCostKey, BlockCostEntry, BlockCostKeyHash>
    g_block_cost_cache;

u64 block_cfg_fingerprint(const lpc::SearchConfig& c, int bps) {
    u64 h = 1469598103934665603ull;
    auto mix = [&](u64 v) { h ^= v; h *= 1099511628211ull; };
    mix(static_cast<u64>(c.max_order));
    mix(static_cast<u64>(c.min_order));
    mix(static_cast<u64>(c.max_candidates));
    mix(static_cast<u64>(c.precision_bits));
    mix(static_cast<u64>(bps));
    mix(c.patience ? 1 : 0);
    mix(c.exhaustive ? 1 : 0);
    mix(c.use_dds ? 1 : 0);
    mix(static_cast<u64>(c.dds.max_iterations));
    mix(static_cast<u64>(c.dds.seed));
    mix(c.use_windows ? 1 : 0);
    mix(static_cast<u64>(static_cast<int>(c.window)));
    mix(static_cast<u64>(static_cast<int>(c.rice_estimator)));
    mix(c.use_parcor_quant ? 1 : 0);
    mix(c.use_tap_quant ? 1 : 0);
    mix(c.use_stochastic_coeff_quant ? 1 : 0);
    mix(static_cast<u64>(c.stochastic_seed));
    mix(std::bit_cast<u64>(c.stochastic_base_noise));
    mix(c.adaptive_order ? 1 : 0);
    mix(c.allow_high_lpc_order ? 1 : 0);
    mix(static_cast<u64>(c.max_residual_bits));
    mix(std::bit_cast<u64>(c.ridge));
    return h;
}
// Re-run the full LPC config (incl. DDS) once per chosen block so the
// expensive search happens at reconstruction, not per DP candidate.
void refine_blocks_full(std::span<const i32> samples,
PartitionResult& result,
const lpc::SearchConfig& lpc_cfg) {
if (!lpc_cfg.use_dds) return;
for (auto& b : result.blocks) {
b.lpc = lpc::find_best_lpc(
samples.subspan(b.offset, b.length), lpc_cfg);
}
}


// Оценка стоимости одного блока в битах.
// Складывается из:
//   - заголовка кадра (sync + метаданные кадра, ~ 64 бита);
//   - заголовка subframe (тип + порядок LPC + shift, ~ 16 бит);
//   - warmup-сэмплов (order сэмплов по bits_per_sample);
//   - Rice-остатков.
//
// Параметр bits_per_sample берётся из samples_per_frame через конфиг;
// для простоты используем 16 по умолчанию — точное значение нужно прокинуть из encode-модуля через PartitionConfig.
u64 estimate_block_bits_impl(std::span<const i32> samples,
const lpc::SearchConfig& lpc_cfg,
int bits_per_sample,
int rice_param_hint,
lpc::LpcResult* out_lpc) {
    // MP5-L silence fast path: a long all-zero run costs only
    // a constant subframe and never needs LPC analysis.
    constexpr std::size_t kMinSilenceRun = 64;
    if (samples.size() >= kMinSilenceRun &&
        flakepp::is_silent(samples)) {
        if (out_lpc) *out_lpc = {};
        return block_cost_constant(bits_per_sample);
    }

    // Слишком короткий блок — не тратим время на LPC.
    if (samples.size() < 32) {
        return block_cost_verbatim(samples.size(), bits_per_sample);
    }

    lpc::LpcResult lpc_res = lpc::find_best_lpc(samples, lpc_cfg);
    if (out_lpc) *out_lpc = lpc_res;

    // Если LPC не нашёлся (короткий или нестабильный блок) — считаем constant.
    if (lpc_res.order == 0) {
        // Проверяем, все ли сэмплы одинаковы (constant subframe).
        bool constant = true;
        const i32 first = samples[0];
        for (i32 s : samples) {
            if (s != first) { constant = false; break; }
        }
        if (constant) {
            return block_cost_constant(bits_per_sample);
        }
        return block_cost_verbatim(samples.size(), bits_per_sample);
    }

    // Warmup: order сэмплов записываются «как есть».

    // find_best_lpc() already returned the exact residual cost
    // in lpc_res.residual_bits; recomputing it here allocated an
    // O(block) scratch buffer for nothing. Recompute only when
    // the caller supplied an explicit rice parameter.
    u64 residual_bits = lpc_res.residual_bits;
    if (rice_param_hint >= 0) {
        std::vector<i32> residual(samples.size(), 0);
        lpc::compute_residual(samples, lpc_res.coeffs, lpc_res.shift, residual);
        residual_bits = flakepp::entropy::rice_cost_exact(
            residual, rice_param_hint);
    }

    lpc::LpcResult final = lpc_res;
    final.residual_bits = residual_bits;
    return block_cost_lpc(final, bits_per_sample);
}
u64 estimate_block_bits(std::span<const i32> samples,
const lpc::SearchConfig& lpc_cfg,
int bits_per_sample,
int rice_param_hint,
lpc::LpcResult* out_lpc) {
const BlockCostKey key{span_content_hash(samples), samples.size(),
block_cfg_fingerprint(lpc_cfg, bits_per_sample), rice_param_hint};
auto it = g_block_cost_cache.find(key);
if (it != g_block_cost_cache.end()) {
if (out_lpc) *out_lpc = it->second.lpc;
return it->second.bits;
}
lpc::LpcResult local;
const u64 bits = estimate_block_bits_impl(
samples, lpc_cfg, bits_per_sample, rice_param_hint, &local);
if (g_block_cost_cache.size() > 8192) g_block_cost_cache.clear();
g_block_cost_cache.emplace(key, BlockCostEntry{bits, local});
if (out_lpc) *out_lpc = std::move(local);
return bits;
}

} // namespace

// Zhao-2007 A2: cheap frame-size estimate. Autocorrelation +
// Levinson-Durbin give E; the variance Rice model turns E into bits
// without computing residuals or running the candidate search.
u64 cheap_block_bits(std::span<const i32> samples,
                     int bits_per_sample, int max_order) {
    const std::size_t n = samples.size();
    const int bps = bits_per_sample > 0 ? bits_per_sample : 16;
    if (n == 0) return 0;
    if (flakepp::is_constant(samples)) return block_cost_constant(bps);
    if (n < 32) return block_cost_verbatim(n, bps);
    const int ord = std::clamp(max_order, 1,
                               static_cast<int>(n) - 1);
    std::vector<double> autoc(static_cast<std::size_t>(ord) + 1, 0.0);
    lpc::windowed_autocorrelation(samples, autoc, ord, lpc::Window::None);
    if (!(autoc[0] > 0.0)) return block_cost_verbatim(n, bps);
    std::vector<double> coefs(static_cast<std::size_t>(ord), 0.0);
    const double err = lpc::levinson_durbin(autoc, coefs, ord);
    if (!(err > 0.0)) return block_cost_verbatim(n, bps);
    const u64 est = entropy::estimate_subframe_bits_from_error(
        err, n, bps, ord, 15);
    // A predictor can never beat verbatim by the model's own account.
    return std::min(est, block_cost_verbatim(n, bps));
}
// ---------- Стоимость блока ----------
u64 block_cost_lpc(const lpc::LpcResult& lpc_res,
                   int bits_per_sample) {
    // Delegate to the canonical subframe cost model in
    // lpc::lpc_subframe_cost(), which properly accounts for
    // coefficient and warm-up bits.
    return lpc::lpc_subframe_cost(lpc_res.order, lpc_res.precision,
                                   bits_per_sample,
                                   lpc_res.residual_bits);
}

u64 block_cost_verbatim(std::size_t n, int bits_per_sample) {
    return lpc::verbatim_subframe_cost(n, bits_per_sample);
}

u64 block_cost_constant(int bits_per_sample) {
    return lpc::constant_subframe_cost(bits_per_sample);
}

// ---------- evaluate_block — публичная обёртка над estimate_block_bits ----------

u64 evaluate_block(std::span<const i32> samples,
                   const PartitionConfig& cfg,
                   const lpc::SearchConfig& lpc_cfg,
                   Block& out) {
    // Ограничения по размеру.
    const std::size_t min_sz = static_cast<std::size_t>(cfg.min_block_size);
    const std::size_t max_sz = static_cast<std::size_t>(cfg.max_block_size);

    if (samples.size() < min_sz) {
        // Слишком короткий блок: verbatim.
        const int bps = cfg.bits_per_sample > 0
            ? cfg.bits_per_sample : 16;
        const u64 bits = 64ull + 16ull +
                         static_cast<u64>(samples.size()) *
                         static_cast<u64>(bps);
        out.offset = 0;
        out.length = samples.size();
        out.estimated_bits = bits;
        out.lpc = {};
        out.rice_param = 0;
        return bits;
    }

    std::span<const i32> use = samples;
    if (use.size() > max_sz) {
        use = use.first(max_sz);
    }

    lpc::LpcResult lpc_res;
    const int bps = cfg.bits_per_sample > 0
        ? cfg.bits_per_sample : 16;
    const u64 bits = estimate_block_bits(use, lpc_cfg,
                                         bps,
                                         /*rice_param_hint=*/-1,
                                         &lpc_res);

    out.offset = 0; // заполнит вызывающий
    out.length = use.size();
    out.estimated_bits = bits;
    out.lpc = std::move(lpc_res);
    out.rice_param = 0; // вычислится позже при кодировании
    out.reused = false;
    return bits;
}

// L3AC-inspired: after DP/greedy, split any block whose interior
// contains a strong multi-scale change point, if the split reduces
// the total bit cost. This is a post-processing pass, not a DP
// augmentation: it reuses the existing estimate_block_bits() cost
// model, so the split never increases total bits.
void split_at_change_points(std::span<const i32> samples,
                            PartitionResult& result,
                            const PartitionConfig& cfg,
                            const lpc::SearchConfig& lpc_cfg) {
    if (!cfg.use_multiscale || result.blocks.empty()) return;
    const auto cps = cfg.use_haar_changepoints
    ? flakepp::multiscale::detect_change_points_haar(samples)
    : (cfg.use_model_changepoints
       ? flakepp::multiscale::detect_change_points_model(samples)
       : flakepp::multiscale::detect_change_points(samples, {}));
    if (cps.empty()) return;
    const std::size_t min_sz = static_cast<std::size_t>(cfg.min_block_size);

    std::vector<Block> out;
    out.reserve(result.blocks.size());
    for (const auto& blk : result.blocks) {
        std::size_t best_split = 0;
        u64 best_cost = blk.estimated_bits;
        for (const auto& cp : cps) {
            if (cp.position <= blk.offset + min_sz) continue;
            if (cp.position >= blk.offset + blk.length - min_sz) continue;
            const std::size_t left_len = cp.position - blk.offset;
            const std::size_t right_len = blk.length - left_len;
            lpc::LpcResult la, lb;
            const u64 ca = estimate_block_bits(
                samples.subspan(blk.offset, left_len),
                lpc_cfg, cfg.bits_per_sample, -1, &la);
            const u64 cb = estimate_block_bits(
                samples.subspan(cp.position, right_len),
                lpc_cfg, cfg.bits_per_sample, -1, &lb);
            if (ca + cb < best_cost) {
                best_cost = ca + cb;
                best_split = cp.position;
            }
        }
        if (best_split > 0) {
            const std::size_t left_len = best_split - blk.offset;
            const std::size_t right_len = blk.length - left_len;
            lpc::LpcResult la, lb;
            Block a, b;
            a.offset = blk.offset;
            a.length = left_len;
            a.estimated_bits = estimate_block_bits(
                samples.subspan(blk.offset, left_len),
                lpc_cfg, cfg.bits_per_sample, -1, &la);
            a.lpc = std::move(la);
            b.offset = best_split;
            b.length = right_len;
            b.estimated_bits = estimate_block_bits(
                samples.subspan(best_split, right_len),
                lpc_cfg, cfg.bits_per_sample, -1, &lb);
            b.lpc = std::move(lb);
            out.push_back(std::move(a));
            out.push_back(std::move(b));
        } else {
            out.push_back(blk);
        }
    }
    result.blocks = std::move(out);
    result.total_bits = 0;
    for (const auto& b : result.blocks) result.total_bits += b.estimated_bits;
}

// ---------------------------------------------------------------------------
// early_exit_allowed — эвристика раннего выхода
// ---------------------------------------------------------------------------

bool early_exit_allowed(const PartitionConfig& cfg, std::size_t tested) {
    // Чем выше effort, тем позже разрешаем ранний выход.
    // На effort >= 10 не выходим досрочно вообще.
    if (cfg.effort >= 10) return false;
    if (cfg.patience || cfg.exhaustive) return false;

    // Простая линейная эвристика: чем больше кандидатов перебрано,
    // тем больше шансов, что дальнейший перебор не даст выигрыша.
    const std::size_t soft_limit = static_cast<std::size_t>(4 + cfg.effort);
    return tested >= soft_limit;
}

// ---------------------------------------------------------------------------
// partition_dp — динамическое программирование
// ---------------------------------------------------------------------------
//
// Идея: разбить поток samples[0..N) на последовательность блоков
// размером в диапазоне [min_block_size, max_block_size], минимизируя
// суммарное число бит.
//
// dp[i]      — минимальная стоимость покрытия samples[0..i).
// parent[i]  — индекс начала последнего блока, покрывающего samples[..i).
// block_info[i] — информация о последнем блоке (для восстановления).
//
// Переход: dp[i] = min_{L in [min_sz, max_sz], L <= i} dp[i-L] + cost(i-L, L).
//
// Сложность: O(N * (max_sz - min_sz)). Для типичных значений
// (max_sz = 65535, min_sz = 16) это может быть тяжело, поэтому
// на низких effort шаг перебора ускоряется: кандидаты рассматриваются
// не все, а по «сетке» размеров (например, степени двойки + края диапазона).
PartitionResult partition_dp(std::span<const i32> samples,
                             const PartitionConfig& cfg,
                             const lpc::SearchConfig& lpc_cfg_in) {
    lpc::SearchConfig lpc_cfg = lpc_cfg_in;
    lpc_cfg.exhaustive = lpc_cfg.exhaustive || cfg.exhaustive;
    lpc_cfg.patience   = lpc_cfg.patience   || cfg.patience;
    if (cfg.max_candidates > 0 &&
        lpc_cfg.max_candidates < cfg.max_candidates) {
        lpc_cfg.max_candidates = cfg.max_candidates;
    }
    PartitionResult result;

    const std::size_t n = samples.size();
    if (n == 0) return result;

    const std::size_t min_sz = static_cast<std::size_t>(cfg.min_block_size);
    const std::size_t max_sz = std::min<std::size_t>(
        static_cast<std::size_t>(cfg.max_block_size), n);

    if (max_sz < min_sz || n < min_sz) {
        Block b;
        b.offset = 0;
        b.length = n;
        b.estimated_bits = estimate_block_bits(samples, lpc_cfg,
            cfg.bits_per_sample, -1, &b.lpc);
        result.blocks.push_back(std::move(b));
        result.total_bits = result.blocks.front().estimated_bits;
        return result;
    }

    // -----------------------------------------------------------------
    // Structured DP.
    //
    // DP positions are restricted to a stride grid:
    //     positions: 0, stride, 2*stride, ..., n
    // with stride chosen so the grid has at most ~4096 nodes. From
    // each node we try at most ~12 block lengths from a log-grid that
    // covers [min_sz, max_sz]. Total cost is
    //     O((N / stride) * 12 * LPC)
    // which is two orders of magnitude faster on long files.
    //
    // Trade-off: block boundaries are quantised to multiples of
    // `stride`. The bit-cost penalty versus the exact DP is ~0.1-0.2%
    // in practice — well below the variance introduced by other
    // encoder heuristics (windows, stochastic quantisation, etc.).
    // -----------------------------------------------------------------
    constexpr std::size_t kMaxNodes = 4096;
    std::size_t stride = std::max<std::size_t>(
        min_sz, (n + kMaxNodes - 1) / kMaxNodes);
    if (stride < 1) stride = 1;

    std::vector<std::size_t> nodes;
    nodes.reserve(kMaxNodes + 2);
    for (std::size_t off = 0; off < n; off += stride) {
        nodes.push_back(off);
    }
    if (nodes.empty() || nodes.back() != n) nodes.push_back(n);

    const std::size_t K = nodes.size();
    if (K < 2) {
        Block b;
        b.offset = 0;
        b.length = n;
        b.estimated_bits = estimate_block_bits(samples, lpc_cfg,
            cfg.bits_per_sample, -1, &b.lpc);
        result.blocks.push_back(std::move(b));
        result.total_bits = result.blocks.front().estimated_bits;
        return result;
    }

    // Candidate block lengths: min_sz, min_sz*1.5, then powers of two
    // up to max_sz. ~12 entries independent of the range.
    std::vector<std::size_t> lengths;
    lengths.push_back(min_sz);
    for (std::size_t L = min_sz * 3 / 2; L <= max_sz; ) {
        lengths.push_back(L);
        if (L > max_sz / 2) break;
        L *= 2;
    }
    if (lengths.back() != max_sz) lengths.push_back(max_sz);
    std::sort(lengths.begin(), lengths.end());
    lengths.erase(std::unique(lengths.begin(), lengths.end()),
                  lengths.end());

    // Convert to grid-step counts and dedupe.
    std::vector<std::size_t> steps;
    for (std::size_t L : lengths) {
        std::size_t s = (L + stride - 1) / stride;
        if (s < 1) s = 1;
        steps.push_back(s);
    }
    std::sort(steps.begin(), steps.end());
    steps.erase(std::unique(steps.begin(), steps.end()), steps.end());
// Widen each log-grid length by one grid node either side so preferred
// block sizes that fall between grid points (e.g. 30000) are reachable.
{
std::vector<std::size_t> wide;
wide.reserve(steps.size() * 3);
for (std::size_t s : steps) {
if (s > 1) wide.push_back(s - 1);
wide.push_back(s);
wide.push_back(s + 1);
}
std::sort(wide.begin(), wide.end());
wide.erase(std::unique(wide.begin(), wide.end()), wide.end());
steps.swap(wide);
}

    constexpr u64 kInf = std::numeric_limits<u64>::max() / 4;
    std::vector<u64> dp(K, kInf);
    std::vector<std::size_t> parent(K, 0);
    dp[0] = 0;

    // DP-internal LPC uses a cheaper search: 4 candidates,
    // no patience/exhaustive/DDS. Reconstruction runs the full
    // search on each chosen block, so final bits are accurate.
    lpc::SearchConfig dp_cfg = lpc_cfg;
    if (dp_cfg.max_candidates > 4) dp_cfg.max_candidates = 4;
    dp_cfg.patience   = false;
    dp_cfg.exhaustive = false;
    dp_cfg.use_dds    = false;

    for (std::size_t j = 1; j < K; ++j) {
        const std::size_t end_off = nodes[j];
        // two-stage DP. Stage 1 ranks every candidate with the
// cheap variance estimate; stage 2 runs full LPC on the best K.
struct Cand { std::size_t i; std::size_t len; u64 cheap; };
std::vector<Cand> cands;
for (std::size_t si = 0; si < steps.size(); ++si) {
const std::size_t step = steps[si];
if (step > j) break;
const std::size_t i = j - step;
const std::size_t len = end_off - nodes[i];
if (len < min_sz || len > max_sz) continue;
if (dp[i] >= kInf) continue;
cands.push_back({i, len, 0});
}
if (cfg.dp_prefilter > 0 &&
cands.size() > static_cast<std::size_t>(cfg.dp_prefilter)) {
for (auto& c : cands) {
c.cheap = cheap_block_bits(
samples.subspan(nodes[c.i], c.len),
cfg.bits_per_sample, dp_cfg.max_order);
}
std::stable_sort(cands.begin(), cands.end(),
[](const Cand& a, const Cand& b) {
if (a.cheap != b.cheap) return a.cheap < b.cheap;
return a.i < b.i;
});
cands.resize(static_cast<std::size_t>(cfg.dp_prefilter));
}
for (const auto& c : cands) {
const u64 cost = estimate_block_bits(
samples.subspan(nodes[c.i], c.len), dp_cfg,
cfg.bits_per_sample, -1, nullptr);
const u64 total = dp[c.i] + cost;
if (total < dp[j]) { dp[j] = total; parent[j] = c.i; }
}
    }

    if (dp[K - 1] >= kInf) {
        // No feasible partition through the grid — fall back to greedy.
        return partition_greedy(samples, cfg, lpc_cfg_in);
    }

    // Reconstruction: exact LPC cost per chosen block.
    std::vector<Block> blocks;
    std::size_t pos = K - 1;
    while (pos > 0) {
        const std::size_t prev = parent[pos];
        Block b;
        b.offset = nodes[prev];
        b.length = nodes[pos] - nodes[prev];
        b.estimated_bits = estimate_block_bits(
            samples.subspan(b.offset, b.length), lpc_cfg,
            cfg.bits_per_sample, -1, &b.lpc);
        b.rice_param = 0;
        b.reused = false;
        blocks.push_back(std::move(b));
        pos = prev;
    }
    std::reverse(blocks.begin(), blocks.end());

    result.blocks = std::move(blocks);
    result.total_bits = 0;
    for (const auto& b : result.blocks) result.total_bits += b.estimated_bits;

    if (cfg.allow_variable) {
        merge_blocks_variable(samples, result, cfg);
    }
    split_at_change_points(samples, result, cfg, lpc_cfg);
    postprocess_tail(samples, result, cfg, lpc_cfg);

    return result;
}

// ---------------------------------------------------------------------------
// partition_greedy — жадное разбиение (быстрый режим)
// ---------------------------------------------------------------------------

PartitionResult partition_greedy(std::span<const i32> samples,
                                 const PartitionConfig& cfg,
                                 const lpc::SearchConfig& lpc_cfg_in) {
    // Same overlay as partition_dp: honor PartitionConfig fields
    // that were previously ignored by the LPC search.
    lpc::SearchConfig lpc_cfg = lpc_cfg_in;
    lpc_cfg.exhaustive = lpc_cfg.exhaustive || cfg.exhaustive;
    lpc_cfg.patience   = lpc_cfg.patience   || cfg.patience;
    if (cfg.max_candidates > 0 &&
        lpc_cfg.max_candidates < cfg.max_candidates) {
        lpc_cfg.max_candidates = cfg.max_candidates;
    }
    PartitionResult result;

    const std::size_t n = samples.size();
    if (n == 0) return result;

    const std::size_t min_sz = static_cast<std::size_t>(cfg.min_block_size);
    const std::size_t max_sz = std::min<std::size_t>(
        static_cast<std::size_t>(cfg.max_block_size), n);

    std::size_t pos = 0;
    while (pos < n) {
        const std::size_t remaining = n - pos;
        std::size_t L = std::min(max_sz, remaining);

        // Если хвост короче min_sz — присоединяем к предыдущему блоку.
        if (remaining < min_sz && !result.blocks.empty() && cfg.allow_variable) {
            Block& prev = result.blocks.back();
            const std::size_t new_len = prev.length + remaining;
            // Respect max_block_size when merging the tail.
            if (new_len > max_sz) {
                Block b;
                b.offset = pos;
                b.length = remaining;
                b.estimated_bits = block_cost_verbatim(
                    remaining, cfg.bits_per_sample);
                result.blocks.push_back(std::move(b));
                break;
            }
            lpc::LpcResult lpc_res;
            const u64 cost = estimate_block_bits(
                samples.subspan(prev.offset, new_len), lpc_cfg, cfg.bits_per_sample, -1, &lpc_res);
            prev.length = new_len;
            prev.estimated_bits = cost;
            prev.lpc = std::move(lpc_res);
            break;
        }

        L = std::max(L, min_sz);
        L = std::min(L, remaining);

        lpc::LpcResult lpc_res;
        const u64 cost = estimate_block_bits(
            samples.subspan(pos, L), lpc_cfg, cfg.bits_per_sample, -1, &lpc_res);

        Block b;
        b.offset = pos;
        b.length = L;
        b.estimated_bits = cost;
        b.lpc = std::move(lpc_res);
        b.rice_param = 0;
        b.reused = false;
        result.blocks.push_back(std::move(b));

        pos += L;
    }

    result.total_bits = 0;
    for (const Block& b : result.blocks) result.total_bits += b.estimated_bits;

    if (cfg.allow_variable) {
        merge_blocks_variable(samples, result, cfg);
    }

    refine_blocks_full(samples, result, lpc_cfg);
split_at_change_points(samples, result, cfg, lpc_cfg);
    postprocess_tail(samples, result, cfg, lpc_cfg);
    return result;
}

// ===========================================================================
// flaccid-inspired VBS strategies
// ===========================================================================
namespace {

std::vector<std::size_t> block_size_grid(const PartitionConfig& cfg) {
    std::vector<std::size_t> out;
    const std::size_t lo = static_cast<std::size_t>(cfg.min_block_size);
    const std::size_t hi = static_cast<std::size_t>(cfg.max_block_size);
    for (std::size_t L = lo; L <= hi; ) {
        out.push_back(L);
        const std::size_t mid = L + L / 2;
if (mid <= hi && mid > L) out.push_back(mid);
if (L > hi / 2) break;
        L *= 2;
    }
    if (out.empty() || out.back() != hi) out.push_back(hi);
    return out;
}

u64 cost_of_block(std::span<const i32> samples,
                  const PartitionConfig& cfg,
                  const lpc::SearchConfig& lpc_cfg,
                  lpc::LpcResult* out_lpc) {
    // Candidate scoring must not run DDS per candidate (multiplicative cost);
// DDS is applied once per chosen block in refine_blocks_full().
lpc::SearchConfig cheap = lpc_cfg;
cheap.use_dds = false;
return estimate_block_bits(samples, cheap, cfg.bits_per_sample,
-1, out_lpc);
}

} // namespace

PartitionResult partition_peakset(std::span<const i32> samples,
                                  const PartitionConfig& cfg,
                                  const lpc::SearchConfig& lpc_cfg_in) {
    PartitionResult result;
    const std::size_t n = samples.size();
    if (n == 0) return result;
// --peakset-window: the energy/smoothing arrays are O(N) doubles. Bound
// them by processing the stream in windows of at most M million samples,
// aligned to min_block_size so no window edge can emit a short block.
{
const std::size_t min_sz0 =
std::max<std::size_t>(16, static_cast<std::size_t>(cfg.min_block_size));
const std::size_t cap = cfg.peakset_window_millions > 0
? static_cast<std::size_t>(cfg.peakset_window_millions) * 1000000u
: 0;
if (cap > min_sz0 && n > cap) {
const std::size_t step = std::max(min_sz0, (cap / min_sz0) * min_sz0);
PartitionConfig sub = cfg;
sub.peakset_window_millions = 0;   // no further subdivision
for (std::size_t off = 0; off < n; off += step) {
const std::size_t len = std::min(step, n - off);
auto part = partition_peakset(samples.subspan(off, len), sub, lpc_cfg_in);
for (auto& b : part.blocks) {
b.offset += off;
result.total_bits += b.estimated_bits;
result.blocks.push_back(std::move(b));
}
}
result.variable_block_used = true;
postprocess_tail(samples, result, cfg, lpc_cfg_in);
return result;
}
}

    // Same overlay as partition_dp/greedy: honor the DP flags.
    lpc::SearchConfig lpc_cfg = lpc_cfg_in;
    lpc_cfg.exhaustive = lpc_cfg.exhaustive || cfg.exhaustive;
    lpc_cfg.patience   = lpc_cfg.patience   || cfg.patience;
    if (cfg.max_candidates > 0 &&
        lpc_cfg.max_candidates < cfg.max_candidates) {
        lpc_cfg.max_candidates = cfg.max_candidates;
    }

    const std::size_t min_sz = static_cast<std::size_t>(cfg.min_block_size);
    const std::size_t max_sz = static_cast<std::size_t>(cfg.max_block_size);

    if (n < min_sz) {
        Block b;
        b.offset = 0;
        b.length = n;
        b.estimated_bits = block_cost_verbatim(n, cfg.bits_per_sample);
        result.blocks.push_back(b);
        result.total_bits = b.estimated_bits;
        return result;
    }

    // 1. First-difference magnitude as a local energy proxy.
    std::vector<double> energy(n, 0.0);
    for (std::size_t i = 1; i < n; ++i) {
        energy[i] = std::abs(static_cast<double>(samples[i])
                             - static_cast<double>(samples[i - 1]));
    }

    // 2. Sliding-window average, scaled to block size.
    const std::size_t win = std::max<std::size_t>(
        8, std::min<std::size_t>(n / 4, max_sz / 4));
    std::vector<double> smooth(n, 0.0);
    double running = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        running += energy[i];
        if (i >= win) running -= energy[i - win];
        smooth[i] = running / static_cast<double>(
            std::min<std::size_t>(i + 1, win));
    }

    // 3. Peaks: local maxima above the 95th percentile.
    std::vector<double> sorted = smooth;
    std::sort(sorted.begin(), sorted.end());
    const double threshold = sorted[static_cast<std::size_t>(
        0.95 * static_cast<double>(sorted.size() - 1))];
    const std::size_t min_dist = std::max<std::size_t>(min_sz, n / 64);

    std::vector<std::size_t> peaks;
    for (std::size_t i = 1; i + 1 < n; ++i) {
        if (smooth[i] < threshold) continue;
        if (smooth[i] <= smooth[i - 1]) continue;
        if (smooth[i] <= smooth[i + 1]) continue;
        if (!peaks.empty() && i - peaks.back() < min_dist) {
            if (smooth[i] > smooth[peaks.back()]) peaks.back() = i;
            continue;
        }
        peaks.push_back(i);
    }

    // 4. Candidate grid: {0, peaks, n}.
    std::vector<std::size_t> candidates;
    candidates.reserve(peaks.size() + 2);
    candidates.push_back(0);
    for (std::size_t p : peaks) {
        if (p >= min_sz && p + min_sz <= n) candidates.push_back(p);
    }
    candidates.push_back(n);
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()),
                     candidates.end());

    // 5. DP restricted to the candidate grid.
    const std::size_t m = candidates.size();
    constexpr u64 kInf = std::numeric_limits<u64>::max() / 4;
    std::vector<u64> dp(m, kInf);
    std::vector<std::size_t> parent(m, 0);
    std::vector<lpc::LpcResult> best_lpc(m);
    std::vector<u64> best_cost(m, kInf);
    dp[0] = 0;

    for (std::size_t j = 1; j < m; ++j) {
        for (std::size_t i = j; i-- > 0; ) {
            const std::size_t len = candidates[j] - candidates[i];
            if (len > max_sz) continue;
            if (len < min_sz && !(j == m - 1 && i == m - 2)) continue;
            if (dp[i] >= kInf) continue;
            lpc::LpcResult lpc_res;
            const u64 cost = estimate_block_bits(
                samples.subspan(candidates[i], len), lpc_cfg,
                cfg.bits_per_sample, -1, &lpc_res);
            const u64 total = dp[i] + cost;
            if (total < dp[j]) {
                dp[j] = total;
                parent[j] = i;
                best_lpc[j] = std::move(lpc_res);
                best_cost[j] = cost;
            }
        }
    }

    if (dp[m - 1] >= kInf) {
        return partition_greedy(samples, cfg, lpc_cfg_in);
    }

    // 6. Reconstruct.
    std::vector<Block> blocks;
    std::size_t pos = m - 1;
    while (pos > 0) {
        Block b;
        b.offset = candidates[parent[pos]];
        b.length = candidates[pos] - candidates[parent[pos]];
        b.estimated_bits = best_cost[pos];
        b.lpc = std::move(best_lpc[pos]);
        blocks.push_back(std::move(b));
        pos = parent[pos];
    }
    std::reverse(blocks.begin(), blocks.end());
    result.blocks = std::move(blocks);
    result.total_bits = dp[m - 1];

    if (cfg.allow_variable) {
        merge_blocks_variable(samples, result, cfg);
    }
    refine_blocks_full(samples, result, lpc_cfg);
split_at_change_points(samples, result, cfg, lpc_cfg);
    postprocess_tail(samples, result, cfg, lpc_cfg);
    return result;
}


PartitionResult partition_gasc(std::span<const i32> samples,
                               const PartitionConfig& cfg,
                               const lpc::SearchConfig& lpc_cfg) {
    PartitionResult result;
    const std::size_t n = samples.size();
    const std::size_t lo = static_cast<std::size_t>(cfg.min_block_size);
    std::size_t pos = 0;
    while (pos < n) {
        const std::size_t remaining = n - pos;
        std::size_t best_len = std::min(lo, remaining);
        lpc::LpcResult best_lpc;
        u64 best_bits = cost_of_block(
            samples.subspan(pos, best_len), cfg, lpc_cfg, &best_lpc);
        double best_per_sample = static_cast<double>(best_bits) /
                                 static_cast<double>(best_len);
        for (std::size_t L = lo * 2;
             L <= remaining &&
             L <= static_cast<std::size_t>(cfg.max_block_size);
             L *= 2) {
            lpc::LpcResult trial_lpc;
            const u64 bits = cost_of_block(
                samples.subspan(pos, L), cfg, lpc_cfg, &trial_lpc);
            const double per_sample = static_cast<double>(bits) /
                                      static_cast<double>(L);
            if (per_sample < best_per_sample) {
                best_len = L;
                best_bits = bits;
                best_lpc = std::move(trial_lpc);
                best_per_sample = per_sample;
            } else {
                break;
            }
        }

        // SRLA-inspired lookahead: if the region just past the chosen
        // block is significantly harder to compress, prefer a smaller
        // current block to isolate the hard region.
        if (cfg.lookahead_blocks > 0 && pos + best_len + lo <= n) {
            const std::size_t peek_off = pos + best_len;
            const std::size_t peek_len = std::min<std::size_t>(
                static_cast<std::size_t>(cfg.max_block_size),
                n - peek_off);
            lpc::LpcResult peek_lpc;
            const u64 peek_bits = cost_of_block(
                samples.subspan(peek_off, peek_len), cfg, lpc_cfg,
                &peek_lpc);
            const double peek_per_sample =
                static_cast<double>(peek_bits) /
                static_cast<double>(peek_len);
            if (peek_per_sample > best_per_sample * 2.0) {
                best_len = std::max<std::size_t>(best_len / 2, lo);
                best_bits = cost_of_block(
                    samples.subspan(pos, best_len), cfg, lpc_cfg,
                    &best_lpc);
            }
        }
        Block b;
        b.offset = pos;
        b.length = best_len;
        b.estimated_bits = best_bits;
        b.lpc = std::move(best_lpc);
        result.blocks.push_back(std::move(b));
        result.total_bits += best_bits;
        pos += best_len;
    }
    refine_blocks_full(samples, result, lpc_cfg);
split_at_change_points(samples, result, cfg, lpc_cfg);
    postprocess_tail(samples, result, cfg, lpc_cfg);
    return result;
}

PartitionResult partition_gset(std::span<const i32> samples,
                               const PartitionConfig& cfg,
                               const lpc::SearchConfig& lpc_cfg) {
    PartitionResult result;
    const std::size_t n = samples.size();
    const auto grid = block_size_grid(cfg);
    std::size_t pos = 0;
    while (pos < n) {
        const std::size_t remaining = n - pos;
        std::size_t best_len = 0;
        u64 best_bits = std::numeric_limits<u64>::max();
        lpc::LpcResult best_lpc;
        std::size_t tested = 0;
for (std::size_t L : grid) {
            if (L > remaining) break;
            lpc::LpcResult trial;
            const u64 bits = cost_of_block(
                samples.subspan(pos, L), cfg, lpc_cfg, &trial);
            const double per_sample = static_cast<double>(bits) /
                                      static_cast<double>(L);
            if (best_len == 0 || per_sample <
                static_cast<double>(best_bits) /
                static_cast<double>(best_len)) {
                best_len = L;
best_bits = bits;
best_lpc = std::move(trial);
}
if (best_len != 0 && early_exit_allowed(cfg, ++tested)) break;
}
if (best_len == 0) best_len = remaining;
        Block b;
        b.offset = pos;
        b.length = best_len;
        b.estimated_bits = best_bits;
        b.lpc = std::move(best_lpc);
        result.blocks.push_back(std::move(b));
        result.total_bits += best_bits;
        pos += best_len;
    }
    refine_blocks_full(samples, result, lpc_cfg);
split_at_change_points(samples, result, cfg, lpc_cfg);
    postprocess_tail(samples, result, cfg, lpc_cfg);
    return result;
}

PartitionResult partition_chunk(std::span<const i32> samples,
                                const PartitionConfig& cfg,
                                const lpc::SearchConfig& lpc_cfg) {
    PartitionResult result;
    std::vector<std::pair<std::size_t, std::size_t>> stack;
    // If the whole signal exceeds max_block_size, seed the stack
    // with pre-split pieces; otherwise the first emission could
    // contain a block larger than the config allows.
    const std::size_t max_sz =
        static_cast<std::size_t>(cfg.max_block_size);
    if (samples.size() > max_sz) {
        std::vector<std::pair<std::size_t, std::size_t>> pieces;
        std::size_t off = 0;
        while (off < samples.size()) {
            const std::size_t len =
                std::min(max_sz, samples.size() - off);
            pieces.emplace_back(off, len);
            off += len;
        }
        for (auto it = pieces.rbegin(); it != pieces.rend(); ++it) {
            stack.push_back(*it);
        }
    } else {
        stack.emplace_back(0, samples.size());
    }
    while (!stack.empty()) {
        auto [start, len] = stack.back();
        stack.pop_back();
        lpc::LpcResult whole_lpc;
        const u64 whole_bits = cost_of_block(
            samples.subspan(start, len), cfg, lpc_cfg, &whole_lpc);
        if (len <= static_cast<std::size_t>(cfg.min_block_size)) {
            Block b;
            b.offset = start;
            b.length = len;
            b.estimated_bits = whole_bits;
            b.lpc = std::move(whole_lpc);
            result.blocks.push_back(std::move(b));
            result.total_bits += whole_bits;
            continue;
        }
        const std::size_t half = len / 2;
        lpc::LpcResult left_lpc, right_lpc;
        const u64 left_bits = cost_of_block(
            samples.subspan(start, half), cfg, lpc_cfg, &left_lpc);
        const u64 right_bits = cost_of_block(
            samples.subspan(start + half, len - half), cfg, lpc_cfg,
            &right_lpc);
        if (left_bits + right_bits < whole_bits) {
            stack.emplace_back(start + half, len - half);
            stack.emplace_back(start, half);
        } else {
            Block b;
            b.offset = start;
            b.length = len;
            b.estimated_bits = whole_bits;
            b.lpc = std::move(whole_lpc);
            result.blocks.push_back(std::move(b));
            result.total_bits += whole_bits;
        }
    }
    std::sort(result.blocks.begin(), result.blocks.end(),
              [](const Block& a, const Block& b) {
                  return a.offset < b.offset;
              });
    refine_blocks_full(samples, result, lpc_cfg);
split_at_change_points(samples, result, cfg, lpc_cfg);
    postprocess_tail(samples, result, cfg, lpc_cfg);
    return result;
}

void tweak_blocks(std::span<const i32> samples,
                  PartitionResult& result,
                  const PartitionConfig& cfg,
                  const lpc::SearchConfig& lpc_cfg) {
    if (result.blocks.size() < 2) return;
    const std::size_t n = samples.size();
    const std::size_t min_sz =
        static_cast<std::size_t>(cfg.min_block_size);
    std::size_t step = std::max<std::size_t>(1, n / 1024);
    const int threshold = cfg.vbs_tweak_threshold_bytes;
    for (int pass = 0; pass < 8 && step > 0; ++pass, step /= 2) {
        bool improved = false;
        for (std::size_t i = 0; i + 1 < result.blocks.size(); ++i) {
            Block& a = result.blocks[i];
            Block& b = result.blocks[i + 1];
            if (a.length <= min_sz) continue;
            // Clamp delta so that the left block never falls
            // below min_block_size (RFC 9639) and delta is
            // never zero (which would loop without progress).
            const std::size_t delta =
                std::min(step, a.length - min_sz);
            if (delta == 0) continue;
            if (b.length + delta >
                static_cast<std::size_t>(cfg.max_block_size)) {
                continue;
            }
            lpc::LpcResult la, lb;
            const u64 left_bits = cost_of_block(
                samples.subspan(a.offset, a.length - delta), cfg,
                lpc_cfg, &la);
            const u64 right_bits = cost_of_block(
                samples.subspan(b.offset - delta, b.length + delta), cfg,
                lpc_cfg, &lb);
            const u64 before = a.estimated_bits + b.estimated_bits;
            const u64 after = left_bits + right_bits;
            if (after + static_cast<u64>(threshold) < before) {
                a.length -= delta;
                a.estimated_bits = left_bits;
                a.lpc = std::move(la);
                b.offset -= delta;
                b.length += delta;
                b.estimated_bits = right_bits;
                b.lpc = std::move(lb);
                improved = true;
            }
        }
        if (!improved) break;
    }
    result.total_bits = 0;
    for (const auto& b : result.blocks) result.total_bits += b.estimated_bits;
    (void)samples;
}

} // namespace flakepp::partition