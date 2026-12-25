// ============================================================================
//  Benchmark: bit reservoir solver.
//  ---------------------------------------------------------------------------
//  License: MIT
// ============================================================================

#include "core/bit_reservoir.hpp"

#include <benchmark/benchmark.h>

#include <vector>

using namespace mp3packer::core;

static void BM_SolveReservoir(benchmark::State& state) {
    const auto n = static_cast<std::size_t>(state.range(0));
    std::vector<FrameInput> in(n);
    for (auto& f : in) {
        f.main_data_bits.value = 1000;
        f.slot_bits.value      = 1100;
    }

    for (auto _ : state) {
        auto r = solve_reservoir(std::span<const FrameInput>{in});
        benchmark::DoNotOptimize(r);
    }
    state.SetItemsProcessed(state.iterations()
                            * static_cast<std::int64_t>(n));
}

// kMaxWindowFrames == 262144 (~1.9 h @ 44.1 kHz).
// solve() itself has no window limit (single O(n) sweep);
// the cap only applies to the optional prefix-sum
// computation, which is skipped above the cap.
BENCHMARK(BM_SolveReservoir)->Arg(100)->Arg(1000)->Arg(kMaxWindowFrames);
// Makes the "vectorise the surplus/need fill" and "std::expected is
// expensive" claims measurable: this is the diagnostic-only path, timed
// separately from the O(n) solve sweep.
static void BM_ComputePrefixSums(benchmark::State& state) {
    const auto n = static_cast<std::size_t>(state.range(0));
    std::vector<FrameInput> in(n);
    for (auto& f : in) {
        f.main_data_bits.value = 1000;
        f.slot_bits.value      = 1100;
    }
    ReservoirConfig cfg;
    cfg.use_threads = state.range(1) != 0;
    BitReservoirSolver solver{cfg};
    for (auto _ : state) {
        solver.compute_prefix_sums(std::span<const FrameInput>{in});
        benchmark::DoNotOptimize(solver.last_prefix_sums().surplus.data());
    }
    state.SetItemsProcessed(state.iterations()
                            * static_cast<std::int64_t>(n));
}
BENCHMARK(BM_ComputePrefixSums)
    ->Args({4096, 0})->Args({4096, 1})->Args({131072, 0})->Args({131072, 1})
    ->Args({262144, 0})->Args({262144, 1});