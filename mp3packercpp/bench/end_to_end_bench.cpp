// ============================================================================
//  Benchmark: end-to-end optimizer pipeline (empty / garbage input).
//  ---------------------------------------------------------------------------
//  Не измеряет реальную оптимизацию (для этого нужен корпус), но
//  фиксирует baseline overhead пустого запуска.
//
//  License: MIT
// ============================================================================

#include "core/optimizer.hpp"

#include <benchmark/benchmark.h>

#include <array>
#include <cstdint>
#include "cli/self_test_corpus.hpp"

using namespace mp3packer::core;

static void BM_OptimizeGarbage(benchmark::State& state) {
    std::array<std::uint8_t, 64> junk{};
    for (auto& b : junk) b = 0xAA;

    for (auto _ : state) {
        Mp3Optimizer opt{};
        auto r = opt.optimize(ByteView{junk});
        benchmark::DoNotOptimize(r);
    }
}

BENCHMARK(BM_OptimizeGarbage);
// ---------------------------------------------------------------------------
//  Real work: a synthetic but structurally valid MPEG-1 Layer III stream.
//  The garbage benchmark above only measures rejection overhead; this one
//  exercises parse -> recompress -> reservoir -> pack end to end.
// ---------------------------------------------------------------------------
#include <vector>

namespace {
std::vector<std::uint8_t> make_valid_stream(std::size_t frames) {
    // A header-only stream is NOT parseable: the benchmark would time the
    // rejection path. Build real frames through the self-test corpus so
    // parse -> recompress -> reservoir -> pack is what gets measured.
    namespace st = mp3packer::cli::selftest;
    st::FrameSpec base;
    base.big_values = 48; base.table = 7; base.table_b = 7;
    base.count1_quads = 8;
    std::vector<st::FrameSpec> specs(frames, base);
    for (std::size_t i = 0; i < frames; ++i)
        specs[i].seed = 1000u + static_cast<std::uint32_t>(i) * 7919u;
    return st::make_stream(specs);
}
}  // anonymous namespace

static void BM_OptimizeValidStream(benchmark::State& state) {
    const auto bytes = make_valid_stream(
        static_cast<std::size_t>(state.range(0)));
    for (auto _ : state) {
        Mp3Optimizer opt{};
        auto r = opt.optimize(ByteView{bytes});
        if (!r.has_value()) {
            state.SkipWithError("optimize failed on the valid stream");
            return;
        }
        benchmark::DoNotOptimize(r->output.data());
    }
    state.SetBytesProcessed(
        state.iterations() * static_cast<std::int64_t>(bytes.size()));
}
BENCHMARK(BM_OptimizeValidStream)->Arg(64)->Arg(512)->Arg(4096);