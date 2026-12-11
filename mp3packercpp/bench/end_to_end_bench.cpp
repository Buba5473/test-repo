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
    FrameHeader h{};
    h.version        = MpegVersion::Mpeg1;
    h.layer          = MpegLayer::Layer3;
    h.bitrate_idx    = 9;   // 128 kbps
    h.samplerate_idx = 0;   // 44100 Hz
    h.mode           = ChannelMode::Stereo;
    const std::size_t sz = h.frame_bytes();
    const std::uint32_t w = h.to_u32();
    std::vector<std::uint8_t> out;
    out.reserve(frames * sz);
    for (std::size_t i = 0; i < frames; ++i) {
        const std::size_t base = out.size();
        out.resize(base + sz, 0);
        out[base + 0] = static_cast<std::uint8_t>(w >> 24);
        out[base + 1] = static_cast<std::uint8_t>(w >> 16);
        out[base + 2] = static_cast<std::uint8_t>(w >>  8);
        out[base + 3] = static_cast<std::uint8_t>(w);
    }
    return out;
}
}  // anonymous namespace

static void BM_OptimizeValidStream(benchmark::State& state) {
    const auto bytes = make_valid_stream(
        static_cast<std::size_t>(state.range(0)));
    for (auto _ : state) {
        Mp3Optimizer opt{};
        auto r = opt.optimize(ByteView{bytes});
        benchmark::DoNotOptimize(r);
    }
    state.SetBytesProcessed(
        state.iterations() * static_cast<std::int64_t>(bytes.size()));
}
BENCHMARK(BM_OptimizeValidStream)->Arg(64)->Arg(512)->Arg(4096);