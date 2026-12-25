// ============================================================================
//  Benchmark: frame header serialization / frame size calculation.
//  ---------------------------------------------------------------------------
//  License: MIT
// ============================================================================

#include "core/frame_packer.hpp"

#include <benchmark/benchmark.h>

using namespace mp3packer::core;

static void BM_FrameBytesCalc(benchmark::State& state) {
    FrameHeader h{};
    h.version        = MpegVersion::Mpeg1;
    h.layer          = MpegLayer::Layer3;
    h.bitrate_idx    = 9;
    h.samplerate_idx = 0;
    h.mode           = ChannelMode::Stereo;

    for (auto _ : state) {
        benchmark::DoNotOptimize(h.frame_bytes());
    }
}

static void BM_HeaderRoundTrip(benchmark::State& state) {
    FrameHeader h{};
    h.version        = MpegVersion::Mpeg1;
    h.layer          = MpegLayer::Layer3;
    h.bitrate_idx    = 9;
    h.samplerate_idx = 0;
    h.mode           = ChannelMode::Stereo;

    for (auto _ : state) {
        const auto word = h.to_u32();
        auto parsed = FrameHeader::from_u32(word);
        if (!parsed.has_value()) {
            state.SkipWithError("header round-trip rejected a valid header");
            return;
        }
        benchmark::DoNotOptimize(parsed->bitrate_idx);
    }
}

BENCHMARK(BM_FrameBytesCalc);
BENCHMARK(BM_HeaderRoundTrip);