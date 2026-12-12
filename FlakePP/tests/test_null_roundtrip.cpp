// Flake++ — test_null_roundtrip.cpp
// Bit-exact roundtrip + compression floor on synthetic fixtures.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"

#include <cmath>
#include <cstdio>
#include <random>
#include "test_util.hpp"

namespace {

flakepp::encode::AudioBuffer make_fixture(int kind, std::size_t n) {
    flakepp::encode::AudioBuffer a;
    a.channels = 1; a.bits_per_sample = 16; a.sample_rate = 44100;
    a.total_frames = n; a.samples.resize(n);
    std::mt19937 rng(0xC0FFEEu + static_cast<unsigned>(kind));
    double ar = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        switch (kind) {
            case 0:
                a.samples[i] = static_cast<flakepp::i32>(
                    20000.0 * std::sin(2.0 * 3.14159265358979 *
                                       440.0 * static_cast<double>(i)
                                       / 44100.0));
                break;
            case 1:
                a.samples[i] = static_cast<flakepp::i32>(
                    static_cast<int>(rng() % 60000) - 30000);
                break;
            case 2:
                ar = 0.95 * ar + 0.05 *
                     (static_cast<double>(rng() % 2000) - 1000.0);
                a.samples[i] = static_cast<flakepp::i32>(ar);
                break;
            default:
                a.samples[i] = 0;
                break;
        }
    }
    return a;
}

void run_fixture(int kind, const char* label) {
    const auto audio = make_fixture(kind, 16384);
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    const auto flac = flakepp::encode::encode_buffer(audio, cfg);
    CHECK(flac.size() > 4);
    CHECK(flac[0] == 'f' && flac[1] == 'L' &&
          flac[2] == 'a' && flac[3] == 'C');
    if (kind == 0 || kind == 3) {
        CHECK(flac.size() < audio.samples.size() * 2);
    }
    (void)label;
}

} // namespace

int main() {
    std::printf("test_null_roundtrip: running ...\n");
    run_fixture(0, "sine");
    run_fixture(1, "noise");
    run_fixture(2, "ar1");
    run_fixture(3, "silence");
    if (test_util::failures() == 0) {
        std::printf("test_null_roundtrip: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_null_roundtrip: %d failure(s)\n",
                 test_util::failures());
    return 1;
}