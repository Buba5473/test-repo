// ============================================================================
//  Benchmark: Huffman cost estimation across ISAs.
//  ---------------------------------------------------------------------------
//  License: MIT
// ============================================================================

#include "core/huffman.hpp"
#include "simd/huffman_dispatch.hpp"

#include <benchmark/benchmark.h>

#include <cstdint>
#include <vector>

using namespace mp3packer::core;

namespace {

std::vector<QuantPair> make_pairs(std::size_t n) {
    std::vector<QuantPair> pairs(n);
    for (std::size_t i = 0; i < n; ++i) {
        pairs[i] = QuantPair{
            static_cast<std::int16_t>(i % 5),
            static_cast<std::int16_t>((i / 5) % 5)};
    }
    return pairs;
}

// Escape-heavy pairs: |x|,|y| >= max_x so linbits extraction is exercised.
std::vector<QuantPair> make_escape_pairs(std::size_t n) {
    std::vector<QuantPair> pairs(n);
    for (std::size_t i = 0; i < n; ++i) {
        pairs[i] = QuantPair{
            static_cast<std::int16_t>(15 + (i % 17)),
            static_cast<std::int16_t>(15 + ((i / 17) % 17))};
    }
    return pairs;
}
} // anonymous namespace

static void BM_ComputeRegionCost(benchmark::State& state) {
    const auto n = static_cast<std::size_t>(state.range(0));
    const auto pairs = make_pairs(n);
    const auto& t = get_huffman_table(7);

    for (auto _ : state) {
        auto c = simd::dispatch::compute_region_cost(
            std::span<const QuantPair>{pairs}, t);
        benchmark::DoNotOptimize(c);
    }
    state.SetItemsProcessed(state.iterations()
                            * static_cast<std::int64_t>(n));
}

BENCHMARK(BM_ComputeRegionCost)
    ->Arg(8)->Arg(10)->Arg(12)->Arg(16)->Arg(32)->Arg(128)->Arg(288);

// ---------------------------------------------------------------------------
//  Batch path: the recompressor's hot loop (brute_force). Sweeps the pair
//  counts that straddle the AVX-512 (16) and AVX2 (8) vector widths. The
//  table count is CLAMPED to the active ISA's batch capacity: passing more
//  would make the dispatcher refuse the call, and the benchmark would time
//  the guard instead of the kernel.
// ---------------------------------------------------------------------------
static void BM_ComputeRegionCostBatch(benchmark::State& state) {
    const auto n = static_cast<std::size_t>(state.range(0));
    const auto m = std::min<std::size_t>(
        static_cast<std::size_t>(state.range(1)),
        simd::max_tables_per_batch(simd::detect_isa()));
    if (m == 0) { state.SkipWithError("no batch capacity"); return; }
    const auto pairs = make_pairs(n);
    std::vector<const HuffmanTable*> tables;
    for (std::size_t k = 0; k < m; ++k)
        tables.push_back(&get_huffman_table(static_cast<std::uint8_t>(k)));
    std::vector<std::size_t> costs(m, 0);
    for (auto _ : state) {
        auto best = simd::dispatch::compute_region_cost_batch(
            std::span<const QuantPair>{pairs},
            std::span<const HuffmanTable*>{tables},
            std::span<std::size_t>{costs});
        benchmark::DoNotOptimize(best);
        benchmark::DoNotOptimize(costs.data());
    }
    state.SetItemsProcessed(state.iterations()
        * static_cast<std::int64_t>(n * m));
}
BENCHMARK(BM_ComputeRegionCostBatch)
    ->Args({8, 8})->Args({10, 8})->Args({16, 8})->Args({96, 8})->Args({288, 8});
// ---------------------------------------------------------------------------
//  Linbits tables (16..31) use the SIMD kernels with escape-cost
//  extraction (see huffman_dispatch.hpp). Benchmarking only table 7
//  would hide the escape-path cost, so table 16 is measured too.
// ---------------------------------------------------------------------------
static void BM_ComputeRegionCostLinbits(benchmark::State& state) {
    const auto n = static_cast<std::size_t>(state.range(0));
    const auto pairs = make_escape_pairs(n);
const auto& t = get_huffman_table(16);   // linbits = 1
    for (auto _ : state) {
        auto c = simd::dispatch::compute_region_cost(
            std::span<const QuantPair>{pairs}, t);
        benchmark::DoNotOptimize(c);
    }
    state.SetItemsProcessed(state.iterations()
        * static_cast<std::int64_t>(n));
}
BENCHMARK(BM_ComputeRegionCostLinbits)->Arg(32)->Arg(128)->Arg(288);