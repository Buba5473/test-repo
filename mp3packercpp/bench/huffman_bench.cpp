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

BENCHMARK(BM_ComputeRegionCost)->Arg(32)->Arg(128)->Arg(288);
// ---------------------------------------------------------------------------
//  Linbits tables (16..31) use the SIMD kernels with escape-cost
//  extraction (see huffman_dispatch.hpp). Benchmarking only table 7
//  would hide the escape-path cost, so table 16 is measured too.
// ---------------------------------------------------------------------------
static void BM_ComputeRegionCostLinbits(benchmark::State& state) {
    const auto n = static_cast<std::size_t>(state.range(0));
    const auto pairs = make_pairs(n);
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