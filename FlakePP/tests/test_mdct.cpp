// Flake++ — test_mdct.cpp
// Tests for the libhca-inspired MDCT analyzer and WaxFlow-inspired
// tonality factor / extended FIR presets.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/lossy/mdct.hpp"
#include "flakepp/lossy.hpp"
#include "flakepp/lossy/psychoacoustic.hpp"
#include "flakepp/lpc.hpp"

#include <cmath>
#include <cstdio>
#include <random>
#include <vector>
#include "test_util.hpp"

namespace {

using flakepp::i32;

std::vector<i32> make_sine(double freq, std::size_t n, double amp,
                           unsigned seed) {
    std::vector<i32> s(n);
    for (std::size_t i = 0; i < n; ++i) {
        s[i] = static_cast<i32>(amp * std::sin(
            2.0 * 3.14159265358979 * freq
            * static_cast<double>(i) / 44100.0));
    }
    (void)seed;
    return s;
}

std::vector<i32> make_noise(std::size_t n, unsigned seed) {
    std::mt19937 rng(seed);
    std::vector<i32> s(n);
    for (auto& v : s) {
        v = static_cast<i32>(rng() % 40000) - 20000;
    }
    return s;
}

void test_mdct_tone_peak() {
    // A 1 kHz tone should concentrate its power in the bin
    // corresponding to 1 kHz. The MDCT bin width is fs/2/N = 43 Hz
    // for N = 512 at fs = 44100, so the 1 kHz peak lands around bin
    // 23 (1000 / 43).
    const auto s = make_sine(1000.0, 4096, 20000.0, 1);
    const auto spec = flakepp::lossy::mdct::transform(
        std::span<const i32>(s.data(), flakepp::lossy::mdct::kFrameSize));
    CHECK(spec.size() == flakepp::lossy::mdct::kFrameSize / 2);

    std::size_t peak = 0;
    for (std::size_t i = 1; i < spec.size(); ++i) {
        if (std::abs(spec[i]) > std::abs(spec[peak])) peak = i;
    }
    const double bin_hz = 44100.0
        / static_cast<double>(flakepp::lossy::mdct::kFrameSize);
    const double peak_hz = static_cast<double>(peak) * bin_hz;
    CHECK(peak_hz > 800.0 && peak_hz < 1200.0);
}

void test_mdct_flatness() {
    // White noise should have higher flatness than a pure tone.
    const auto tone  = make_sine(1000.0, 8192, 20000.0, 2);
    const auto noise = make_noise(8192, 3);
    const double flat_tone  = flakepp::lossy::mdct::spectral_flatness(tone);
    const double flat_noise = flakepp::lossy::mdct::spectral_flatness(noise);
    CHECK(flat_noise > flat_tone);
    CHECK(flat_tone  >= 0.0 && flat_tone  <= 1.5);
    CHECK(flat_noise >= 0.0 && flat_noise <= 1.5);
}

void test_analyze_spectrum_mdct_ordering() {
    // Low-frequency tone should have lower centroid and lower
    // high_ratio than a high-frequency tone.
    const auto low  = make_sine(200.0, 4096, 20000.0, 4);
    const auto high = make_sine(15000.0, 4096, 20000.0, 5);
    const auto pl = flakepp::lossy::analyze_spectrum_mdct(low);
    const auto ph = flakepp::lossy::analyze_spectrum_mdct(high);
    CHECK(pl.total_energy > 0.0);
    CHECK(ph.total_energy > 0.0);
    CHECK(ph.centroid > pl.centroid);
    CHECK(ph.high_ratio > pl.high_ratio);
}

void test_smr_cap_mdct_opt_in() {
    // MDCT PSD must never crash and must respect the [0, bps-1]
    // bound. Not asserting a strict inequality: the tonality factor
    // can relax the cap, and MDCT vs LPC PSD magnitudes differ.
    const auto s = make_sine(1000.0, 4096, 20000.0, 6);
    flakepp::lpc::LpcResult lpc;
    const int k_lpc  = flakepp::lossy::psycho::smr_cap(
        s, lpc, 16, 44100, false, false);
    const int k_mdct = flakepp::lossy::psycho::smr_cap(
        s, lpc, 16, 44100, false, true);
    CHECK(k_lpc  >= 0 && k_lpc  <= 15);
    CHECK(k_mdct >= 0 && k_mdct <= 15);
}

void test_waxflow_fir_presets() {
    // Real invariant: no extended preset in candidate_search.cpp
    // is numerically identical to a fixed predictor 1..4 once
    // both are normalised to real coefficients (c / 2^shift).
    // This is what keeps the extra candidates from being wasted.
    // The earlier version of this test used
    //     CHECK(wo == fo || wo != fo);
    // which is true for any pair and never exercised the
    // invariant. The preset list below mirrors
    // rank_candidates()'s kFirPresets; keep them in sync when
    // adding new entries there.
    struct Preset {
        int order;
        int shift;
        i32 c[4];
    };
    constexpr Preset kExtended[] = {
        {2, 1, {1, 1, 0, 0}},
        {3, 1, {1, 0, 1, 0}},
        {3, 2, {1, 2, 1, 0}},
        {4, 3, {1, 3, 3, 1}},
    };
    constexpr Preset kFixed[] = {
        {1, 0, {1,  0,  0,  0}},
        {2, 0, {2, -1,  0,  0}},
        {3, 0, {3, -3,  1,  0}},
        {4, 0, {4, -6,  4, -1}},
    };
    auto to_real = [](const Preset& pr, int i) {
        return static_cast<double>(pr.c[i])
             / static_cast<double>(1ull << pr.shift);
    };
    for (const auto& ext : kExtended) {
        for (const auto& fx : kFixed) {
            if (ext.order != fx.order) continue;
            bool identical = true;
            for (int i = 0; i < ext.order; ++i) {
                if (std::fabs(to_real(ext, i)
                              - to_real(fx, i)) > 1e-12) {
                    identical = false;
                    break;
                }
            }
            CHECK(!identical);
        }
    }
}

void test_fir_candidate_count() {
    // With the extended presets, rank_candidates must still produce
    // a valid ordering; the exact count depends on block size, so
    // just verify the winner is well-formed.
    std::vector<i32> s = make_sine(440.0, 1024, 15000.0, 7);
    flakepp::lpc::SearchConfig cfg;
    cfg.max_order = 8;
    cfg.max_candidates = 16;
    cfg.bits_per_sample = 16;
    const auto cands = flakepp::lpc::rank_candidates(s, cfg);
    CHECK(!cands.empty());
    for (const auto& c : cands) {
        CHECK(c.order >= 1 || c.is_fixed);
        CHECK(c.rank_cost > 0);
    }
}

} // namespace

int main() {
    std::printf("test_mdct: running ...\n");
    test_mdct_tone_peak();
    test_mdct_flatness();
    test_analyze_spectrum_mdct_ordering();
    test_smr_cap_mdct_opt_in();
    test_waxflow_fir_presets();
    test_fir_candidate_count();
    if (test_util::failures() == 0) {
        std::printf("test_mdct: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_mdct: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
