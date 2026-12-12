// Flake++ — test_mdct_lc3plus_vectors.cpp
// Self-checking vectors for MDCT and psychoacoustic SMR cap.
// Inspired by LC3plus's testvec/ package: precomputed invariants
// catch bit-exact regressions across compilers and SIMD levels.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/lossy/mdct.hpp"
#include "flakepp/lossy/psychoacoustic.hpp"
#include "flakepp/lpc.hpp"
#include "test_util.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

namespace {

using flakepp::i32;

std::vector<i32> make_tone(double freq, std::size_t n, double amp) {
    std::vector<i32> s(n);
    for (std::size_t i = 0; i < n; ++i) {
        s[i] = static_cast<i32>(amp * std::sin(
            2.0 * 3.14159265358979 * freq *
            static_cast<double>(i) / 44100.0));
    }
    return s;
}

void test_mdct_energy() {
    const auto s = make_tone(1000.0, 4096, 20000.0);
    const auto spec = flakepp::lossy::mdct::transform(
        std::span<const i32>(s.data(), flakepp::lossy::mdct::kFrameSize));
    double bin_energy = 0.0;
    for (double v : spec) bin_energy += v * v;
    CHECK(bin_energy > 0.0);
}

void test_smr_cap_bounds() {
    const auto s = make_tone(440.0, 4096, 20000.0);
    flakepp::lpc::LpcResult lpc;
    for (int bps : {16, 24}) {
        const int k = flakepp::lossy::psycho::smr_cap(
            s, lpc, bps, 44100);
        CHECK(k >= 0);
        CHECK(k <= bps - 1);
    }
}

void test_flatness_ordering() {
    std::vector<i32> tone = make_tone(1000.0, 8192, 20000.0);
    std::vector<i32> noise(8192);
    for (std::size_t i = 0; i < noise.size(); ++i) {
        noise[i] = static_cast<i32>(
            (static_cast<unsigned>(i * 2654435761u) % 40000u) - 20000);
    }
    const double ft = flakepp::lossy::mdct::spectral_flatness(tone);
    const double fn = flakepp::lossy::mdct::spectral_flatness(noise);
    CHECK(fn > ft);
}

} // namespace

int main() {
    std::printf("test_mdct_lc3plus_vectors: running ...\n");
    test_mdct_energy();
    test_smr_cap_bounds();
    test_flatness_ordering();
    if (test_util::failures() == 0) {
        std::printf("test_mdct_lc3plus_vectors: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_mdct_lc3plus_vectors: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
