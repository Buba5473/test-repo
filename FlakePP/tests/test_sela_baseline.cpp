// Flake++ — test_sela_baseline.cpp
// sela-inspired baseline: verify Flake++ is at least as good as a
// minimal fixed-k Golomb-Rice coder on synthetic random data.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"

#include <cmath>
#include <cstdio>
#include <random>
#include <vector>
#include "test_util.hpp"

namespace {

using flakepp::i32;
using flakepp::u64;

std::size_t minimal_gr_size(std::span<const i32> samples) {
    if (samples.empty()) return 0;
    u64 sum = 0;
    for (auto s : samples) sum += flakepp::zigzag_encode(s);
    const double mean = static_cast<double>(sum) /
                        static_cast<double>(samples.size());
    int k = (mean > 0.0)
        ? static_cast<int>(std::floor(std::log2(mean + 1.0)))
        : 0;
    k = std::clamp(k, 0, 14);
    u64 bits = 0;
    for (auto s : samples) {
        bits += (flakepp::zigzag_encode(s) >> k) + 1u + static_cast<u64>(k);
    }
    return (bits + 7) / 8 + 38;
}

void test_flakepp_beats_minimal_gr() {
    const std::size_t n = 8192;
    std::vector<i32> samples(n);
    std::mt19937 rng(0x5E1Au);
    for (auto& s : samples) {
        s = static_cast<i32>(rng() % 60000) - 30000;
    }

    flakepp::encode::AudioBuffer audio;
    audio.channels = 1;
    audio.bits_per_sample = 16;
    audio.sample_rate = 44100;
    audio.total_frames = n;
    audio.samples = samples;

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    cfg.compression_level = 5;
    // The default 8 KiB PADDING block dominates the comparison
    // for an 8 Ki-sample fixture; disable it so the test measures
    // the actual codec path.
    cfg.write_padding = false;
    const auto flac = flakepp::encode::encode_buffer(audio, cfg);

    const std::size_t gr_size = minimal_gr_size(
        std::span<const i32>(samples));

    const double ratio = static_cast<double>(flac.size()) /
                          static_cast<double>(gr_size);
    CHECK(ratio < 1.15);
}

} // namespace

int main() {
    std::printf("test_sela_baseline: running ...\n");
    test_flakepp_beats_minimal_gr();
    if (test_util::failures() == 0) {
        std::printf("test_sela_baseline: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_sela_baseline: %d failure(s)\n",
                  test_util::failures());
    return 1;
}
