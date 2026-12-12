// Flake++ — test_halac_features.cpp
// Tests for HALAC-inspired improvements: fast Rice, entropy short-circuit,
// fast stereo mode selection, joint multi-channel partitioning, and
// parallel frame writing.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/entropy.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/stereo.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>
#include "test_util.hpp"

using flakepp::i32;

namespace {


// -------------------------------------------------------------------------
// Fast Rice matches the reference implementation.
// -------------------------------------------------------------------------
void test_fast_rice_matches_reference() {
    std::mt19937 rng(11);
    for (int trial = 0; trial < 20; ++trial) {
        std::vector<flakepp::i32> r(4096);
        const int scale = 1 << (trial % 10);
        for (auto& s : r) {
            s = static_cast<flakepp::i32>(
                static_cast<int>(rng() % (2 * scale + 1)) - scale);
        }
        const int slow = flakepp::lpc::find_optimal_rice_param(r);
        const int fast = flakepp::entropy::find_rice_param_fast(r, 14);
        // Both should be within 1 of each other.
        CHECK(std::abs(slow - fast) <= 1);
    }
}

// -------------------------------------------------------------------------
// Entropy estimate ordering: noise > sine.
// -------------------------------------------------------------------------
void test_entropy_ordering() {
    std::vector<flakepp::i32> sine(4096);
    std::vector<flakepp::i32> noise(4096);
    std::mt19937 rng(22);
    for (std::size_t i = 0; i < sine.size(); ++i) {
        const double t = static_cast<double>(i);
        sine[i] = static_cast<flakepp::i32>(
            20000.0 * std::sin(2 * 3.14159265 * 440.0 * t / 44100.0));
        noise[i] = static_cast<flakepp::i32>(rng() % 40000) - 20000;
    }
    const double e_sine  = flakepp::entropy::estimate_bits_per_sample(sine);
    const double e_noise = flakepp::entropy::estimate_bits_per_sample(noise);
    CHECK(e_noise > e_sine + 3.0);
}

// -------------------------------------------------------------------------
// Fast stereo mode selection picks mid/side for correlated signals.
// -------------------------------------------------------------------------
void test_fast_stereo_mode() {
    // R = L + noise => mid/side should win.
    const std::size_t n = 2048;
    std::vector<flakepp::i32> interleaved(n * 2);
    std::mt19937 rng(33);
    for (std::size_t i = 0; i < n; ++i) {
        const i32 l = static_cast<i32>(rng() % 20000) - 10000;
        const i32 r = l + static_cast<i32>(rng() % 100) - 50;
        interleaved[i * 2 + 0] = l;
        interleaved[i * 2 + 1] = r;
    }
    const auto m = flakepp::stereo::choose_mode_fast(interleaved, 16);
    // R = L + малый шум: side-канал почти нулевой, поэтому
    // MidSide должен победить по энтропийной оценке.
    CHECK(m == flakepp::stereo::Mode::MidSide);
}

// -------------------------------------------------------------------------
// Parallel write must produce the same bytes as sequential.
// -------------------------------------------------------------------------
void test_parallel_write_deterministic() {
    flakepp::encode::AudioBuffer audio;
    audio.channels = 1;
    audio.bits_per_sample = 16;
    audio.sample_rate = 44100;
    audio.total_frames = 16384;
    audio.samples.resize(16384);
    std::mt19937 rng(44);
    for (auto& s : audio.samples) s = static_cast<flakepp::i32>(rng() % 30000) - 15000;

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;

    cfg.threads = 1;
    const auto single = flakepp::encode::encode_buffer(audio, cfg);

    cfg.threads = 4;
    const auto multi = flakepp::encode::encode_buffer(audio, cfg);

    CHECK(single.size() == multi.size());
    CHECK(std::memcmp(single.data(), multi.data(), single.size()) == 0);
}

// -------------------------------------------------------------------------
// Multi-channel joint partitioning produces valid output.
// -------------------------------------------------------------------------
void test_multichannel_joint_partition() {
    flakepp::encode::AudioBuffer audio;
    audio.channels = 2;
    audio.bits_per_sample = 16;
    audio.sample_rate = 44100;
    audio.total_frames = 16384;
    audio.samples.resize(32768);
    std::mt19937 rng(55);
    for (std::size_t i = 0; i < 16384; ++i) {
        const i32 l = static_cast<i32>(rng() % 20000) - 10000;
        audio.samples[i * 2 + 0] = l;
        audio.samples[i * 2 + 1] = l + static_cast<i32>(rng() % 200) - 100;
    }

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    const auto out = flakepp::encode::encode_buffer(audio, cfg);
    CHECK(out.size() > 100);
    CHECK(out[0] == 'f' && out[1] == 'L' && out[2] == 'a' && out[3] == 'C');
}

} // namespace

int main() {
    std::printf("test_halac_features: running ...\n");
    test_fast_rice_matches_reference();
    test_entropy_ordering();
    test_fast_stereo_mode();
    test_parallel_write_deterministic();
    test_multichannel_joint_partition();
    if (test_util::failures() == 0) { std::printf("test_halac_features: OK\n"); return 0; }
    std::fprintf(stderr, "test_halac_features: %d failure(s)\n", test_util::failures());
    return 1;
}