// ============================================================================
//  Benchmark: ISA detection latency (should be ~1 load after warm-up).
//  ---------------------------------------------------------------------------
//  License: MIT
// ============================================================================

#include "simd/dispatch.hpp"

#include <benchmark/benchmark.h>

using namespace mp3packer::simd;

static void BM_DetectIsa(benchmark::State& state) {
    for (auto _ : state) {
        benchmark::DoNotOptimize(detect_isa());
        benchmark::ClobberMemory();
    }
}

static void BM_QueryCpuFeatures(benchmark::State& state) {
    for (auto _ : state) {
        benchmark::DoNotOptimize(query_cpu_features());
    }
}

BENCHMARK(BM_DetectIsa);
BENCHMARK(BM_QueryCpuFeatures);