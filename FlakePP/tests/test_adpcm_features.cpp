// Flake++ — test_adpcm_features.cpp
// Tests for ADPCM-inspired lossy improvements.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/lossy.hpp"
#include "flakepp/lossy/vad.hpp"
#include "flakepp/lossy/psychoacoustic.hpp"
#include "flakepp/entropy.hpp"

#include <cmath>
#include <cstdio>
#include <random>
#include <vector>
#include "test_util.hpp"

namespace {

using flakepp::i32;

void test_stepsize_monotone() {
    double prev = -1.0;
    for (double var = 1.0; var < 1e8; var *= 4.0) {
        const int k = flakepp::lossy::stepsize_for_energy(var, 16, 5);
        CHECK(k >= 0 && k <= 15);
        CHECK(static_cast<double>(k) >= prev);
        prev = static_cast<double>(k);
    }
    for (int q = 0; q <= 10; ++q) {
        const int a = flakepp::lossy::stepsize_for_energy(1000.0, 16, q);
        const int b = flakepp::lossy::stepsize_for_energy(1000.0, 16, q + 1);
        CHECK(a >= b);
    }
}

void test_local_min_variance() {
    std::vector<i32> r(1024);
    for (std::size_t i = 0; i < 512; ++i) r[i] = 1000;
    for (std::size_t i = 512; i < 1024; ++i) r[i] = 1;
    const double v25 = flakepp::lossy::local_min_variance(r, 64, 0.25);
    const double v75 = flakepp::lossy::local_min_variance(r, 64, 0.75);
    CHECK(v25 <= v75);
    CHECK(v25 < 10000.0);
}

void test_shaping_state_carry() {
    std::vector<i32> full(256);
    std::mt19937 rng(42);
    for (auto& v : full) v = static_cast<i32>(rng() % 2000) - 1000;

    std::vector<i32> a(full.begin(), full.begin() + 128);
    std::vector<i32> b(full.begin() + 128, full.end());
    std::vector<i32> c = full;
    std::vector<i32> d = full;

    flakepp::lossy::quantize_with_shaping(c, 2, true);
    auto s = flakepp::lossy::quantize_with_shaping_ex(a, 2, true, {});
    s = flakepp::lossy::quantize_with_shaping_ex(b, 2, true, s);
    (void)s;

    bool match = true;
    for (std::size_t i = 0; i < 128; ++i) {
        if (a[i] != c[i]) { match = false; break; }
    }
    for (std::size_t i = 0; i < 128; ++i) {
        if (b[i] != d[128 + i]) { match = false; break; }
    }
    CHECK(match);
}

void test_shaping_ex_matches_plain() {
    std::vector<i32> a = {1, 2, 3, 4, 5, -6, -7, 8, 9};
    std::vector<i32> b = a;
    flakepp::lossy::quantize_with_shaping(a, 2, true);
    (void)flakepp::lossy::quantize_with_shaping_ex(b, 2, true, {});
    CHECK(a == b);
}

void test_shaping_no_op_for_zero_k() {
    std::vector<i32> a = {1, 2, 3, 4, 5, -6, -7, 8};
    std::vector<i32> b = a;
    flakepp::lossy::quantize_with_shaping(a, 0, true);
    CHECK(a == b);
}

void test_adaptive_entropy() {
    std::vector<i32> sine(4096);
    std::vector<i32> noise(4096);
    std::mt19937 rng(7);
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = static_cast<i32>(
            20000.0 * std::sin(2.0 * 3.14159 * 440.0 *
                               static_cast<double>(i) / 44100.0));
        noise[i] = static_cast<i32>(rng() % 40000) - 20000;
    }
    const double e_sine = flakepp::entropy::estimate_bits_adaptive(sine);
    const double e_noise = flakepp::entropy::estimate_bits_adaptive(noise);
    CHECK(e_noise > e_sine + 2.0);
    CHECK(e_sine >= 0.0 && e_sine <= 17.0);
    CHECK(e_noise >= 0.0 && e_noise <= 17.0);
}


void test_spectral_profile() {
    std::vector<i32> low(1024);
    for (std::size_t i = 0; i < low.size(); ++i) {
        low[i] = static_cast<i32>(1000.0 * std::sin(
            2.0 * 3.14159265358979 * 100.0 * static_cast<double>(i)
            / 44100.0));
    }
    const auto pl = flakepp::lossy::analyze_spectrum(low);
    CHECK(pl.total_energy > 0.0);
    CHECK(pl.centroid < 0.25);

    std::vector<i32> high(1024);
    std::mt19937 rng(42);
    for (auto& v : high) v = static_cast<i32>(rng() % 20000) - 10000;
    const auto ph = flakepp::lossy::analyze_spectrum(high);
    CHECK(ph.total_energy > 0.0);
    CHECK(ph.centroid > pl.centroid);
}

void test_perceptual_complexity_ordering() {
    const std::size_t n = 4096;
    std::vector<i32> low(n), high(n);
    for (std::size_t i = 0; i < n; ++i) {
        low[i] = static_cast<i32>(10000.0 * std::sin(
            2.0 * 3.14159265358979 * 100.0 * static_cast<double>(i)
            / 44100.0));
        high[i] = static_cast<i32>(10000.0 * std::sin(
            2.0 * 3.14159265358979 * 15000.0 * static_cast<double>(i)
            / 44100.0));
    }
    const double c_low = flakepp::lossy::local_perceptual_complexity(
        low, 256, 0.5);
    const double c_high = flakepp::lossy::local_perceptual_complexity(
        high, 256, 0.5);
    CHECK(c_high > c_low);
}

void test_spectral_weighting_changes_depth() {
    const std::size_t n = 4096;
    std::vector<i32> low(n), high(n);
    for (std::size_t i = 0; i < n; ++i) {
        low[i] = static_cast<i32>(20000.0 * std::sin(
            2.0 * 3.14159265358979 * 80.0 * static_cast<double>(i)
            / 44100.0));
        high[i] = static_cast<i32>(20000.0 * std::sin(
            2.0 * 3.14159265358979 * 12000.0 * static_cast<double>(i)
            / 44100.0));
    }
    flakepp::lpc::LpcResult lpc;
    flakepp::lossy::Config base;
    base.use_spectral_weighting = false;
    flakepp::lossy::Config weighted;
    weighted.use_spectral_weighting = true;
    weighted.spectral_strength = 1.0;

    // Low-frequency content: spectral weighting is non-decreasing.
    const int k_low_base = flakepp::lossy::decide_wasted_bits(
        low, lpc, 16, base);
    const int k_low_weighted = flakepp::lossy::decide_wasted_bits(
        low, lpc, 16, weighted);
    CHECK(k_low_weighted >= k_low_base);

    // High-frequency content: spectral weighting is non-increasing.
    const int k_high_base = flakepp::lossy::decide_wasted_bits(
        high, lpc, 16, base);
    const int k_high_weighted = flakepp::lossy::decide_wasted_bits(
        high, lpc, 16, weighted);
    CHECK(k_high_weighted <= k_high_base);
}


void test_rice_estimator_modes() {
// Sparse + transient residual: mean-based (fast) and histogram genuinely
// disagree here, unlike uniform noise where all estimators coincide.
std::vector<i32> r(4096, 0);
std::mt19937 rng(123);
for (std::size_t i = 0; i < r.size(); i += 97)
r[i] = static_cast<i32>(rng() % 2000000) - 1000000;
const int p_hist = flakepp::entropy::find_rice_param_histogram(r);
const int p_fast = flakepp::entropy::find_rice_param_fast(r);
const int p_adapt = flakepp::entropy::find_rice_param_adaptive(r);
CHECK(p_hist >= 0 && p_hist <= 14);
CHECK(p_fast >= 0 && p_fast <= 14);
CHECK(p_adapt >= 0 && p_adapt <= 14);
const auto c_hist = flakepp::entropy::rice_cost_exact(r, p_hist);
const auto c_fast = flakepp::entropy::rice_cost_exact(r, p_fast);
const auto c_adapt = flakepp::entropy::rice_cost_exact(r, p_adapt);
// Histogram must not be worse than the mean-based estimate on heavy tails.
CHECK(c_hist <= c_fast);
CHECK(c_hist <= c_adapt + c_adapt / 10);
// On this heavy-tailed signal the estimators must actually differ.
CHECK(p_hist != p_fast);
// AR(1)-like stationary residual: all estimators stay near-optimal.
std::vector<i32> ar(4096);
double x = 0.0;
for (auto& v : ar) { x = 0.95 * x + 0.05 * (static_cast<double>(rng() % 2000) - 1000.0); v = static_cast<i32>(x); }
std::vector<i32> res(ar.size() - 1);
for (std::size_t i = 1; i < ar.size(); ++i) res[i - 1] = ar[i] - ar[i - 1];
const int q_hist = flakepp::entropy::find_rice_param_histogram(res);
const int q_fast = flakepp::entropy::find_rice_param_fast(res);
const auto cq_h = flakepp::entropy::rice_cost_exact(res, q_hist);
const auto cq_f = flakepp::entropy::rice_cost_exact(res, q_fast);
const auto cq_min = std::min(cq_h, cq_f);
CHECK(std::max(cq_h, cq_f) <= cq_min + cq_min / 10);
}


void test_exhaustive_k_steps_down_only() {
    std::vector<i32> sine(2048);
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = static_cast<i32>(20000.0 * std::sin(
            2.0 * 3.14159265358979 * 100.0 * static_cast<double>(i)
            / 44100.0));
    }
    flakepp::lpc::LpcResult lpc;
    flakepp::lossy::Config base;
    base.quality = 5;
    base.exhaustive_k = false;

    flakepp::lossy::Config ref;
    ref.quality = 5;
    ref.exhaustive_k = true;

    const int k_base = flakepp::lossy::decide_wasted_bits(
        sine, lpc, 16, base);
    const int k_ref = flakepp::lossy::decide_wasted_bits(
        sine, lpc, 16, ref);
    // Refinement only steps down (higher quality, more bits).
    CHECK(k_ref <= k_base);
    CHECK(k_ref >= 0);
    CHECK(k_ref <= 15);
}



void test_vad_silence() {
    std::vector<flakepp::i32> silence(2048, 0);
    const auto p = flakepp::lossy::vad::analyze(silence, 16, 44100);
    CHECK(p.is_silent);
    CHECK(p.content == flakepp::lossy::vad::Content::Silence);
    CHECK(flakepp::lossy::vad::k_adjustment(p, 5) > 0);
}

void test_vad_speech() {
    const std::size_t n = 4096;
    std::vector<flakepp::i32> s(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i);
        const double v =
            0.4 * std::sin(2.0 * 3.14159265358979 * 440.0 * t / 44100.0) +
            0.3 * std::sin(2.0 * 3.14159265358979 * 1200.0 * t / 44100.0) +
            0.2 * std::sin(2.0 * 3.14159265358979 * 2400.0 * t / 44100.0);
        s[i] = static_cast<flakepp::i32>(v * 20000.0);
    }
    const auto p = flakepp::lossy::vad::analyze(s, 16, 44100);
    CHECK(!p.is_silent);
    CHECK(p.content == flakepp::lossy::vad::Content::Speech);
    CHECK(flakepp::lossy::vad::k_adjustment(p, 5) <= 0);
}

void test_vad_music() {
    const std::size_t n = 4096;
    std::vector<flakepp::i32> s(n);
    std::mt19937 rng(42);
    for (auto& v : s) {
        v = static_cast<flakepp::i32>(rng() % 40000) - 20000;
    }
    const auto p = flakepp::lossy::vad::analyze(s, 16, 44100);
    CHECK(!p.is_silent);
    CHECK(p.content == flakepp::lossy::vad::Content::Music);
    CHECK(flakepp::lossy::vad::k_adjustment(p, 5) >= 0);
}

void test_vad_k_adjustment() {
    using flakepp::lossy::vad::Content;
    using flakepp::lossy::vad::Profile;
    Profile p;

    p.content = Content::Silence;
    CHECK(flakepp::lossy::vad::k_adjustment(p, 5) > 0);

    p.content = Content::Speech;
    CHECK(flakepp::lossy::vad::k_adjustment(p, 5) < 0);

    p.content = Content::Music;
    CHECK(flakepp::lossy::vad::k_adjustment(p, 5) >= 0);

    p.content = Content::Unknown;
    CHECK(flakepp::lossy::vad::k_adjustment(p, 5) == 0);
}

void test_vad_integration_speech() {
    // Speech-like signal: VAD reduces k (more conservative).
    const std::size_t n = 4096;
    std::vector<flakepp::i32> s(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i);
        s[i] = static_cast<flakepp::i32>(
            0.5 * std::sin(2.0 * 3.14159265 * 440.0 * t / 44100.0)
            * 20000.0);
    }
    flakepp::lpc::LpcResult lpc;
    flakepp::lossy::Config base;
    base.quality = 5;
    base.use_vad_gate = false;

    flakepp::lossy::Config vad;
    vad.quality = 5;
    vad.use_vad_gate = true;

    const int k_base = flakepp::lossy::decide_wasted_bits(s, lpc, 16, base);
    const int k_vad  = flakepp::lossy::decide_wasted_bits(s, lpc, 16, vad);
    CHECK(k_vad <= k_base);
}

void test_apply_noise_shaping_public_api() {
    // appply_noise_shaping() is a public primitive that the codec
    // itself never calls (quantize_with_shaping is the fused path).
    // This test revives it by exercising it end-to-end: after
    // quantisation the samples should be in the expected magnitude
    // range for the chosen k.
    std::vector<flakepp::i32> samples(1024);
    std::mt19937 rng(42);
    for (auto& v : samples) {
        v = static_cast<flakepp::i32>(rng() % 20000) - 10000;
    }
    flakepp::lossy::Config cfg;
    cfg.fixed = true;
    cfg.fixed_bits = 2;
    cfg.noise_shaping = true;

    flakepp::lossy::apply_noise_shaping(samples, 16, cfg);

    // Values are divided by 2^k (rounded) so they fall well below
    // the original peak. Loose limit accommodates shaping feedback.
    for (auto s : samples) {
        CHECK(s >= -3000 && s <= 3000);
    }
}

void test_smr_cap_monotone() {
    // With a single tonal masker, the spreading function
    // attenuates upward masking more steeply than lower
    // frequencies, so the SMR cap should not permit *more*
    // zeroing for a high masker than for a low one.
    auto make_tone = [](double freq) {
        std::vector<flakepp::i32> s(2048);
        for (std::size_t i = 0; i < s.size(); ++i) {
            s[i] = static_cast<flakepp::i32>(
                20000.0 * std::sin(2.0 * 3.14159265358979 * freq
                                   * static_cast<double>(i) / 44100.0));
        }
        return s;
    };
    flakepp::lpc::LpcResult lpc;
    const int k_low  = flakepp::lossy::psycho::smr_cap(
        make_tone(200.0),  lpc, 16, 44100);
    const int k_high = flakepp::lossy::psycho::smr_cap(
        make_tone(8000.0), lpc, 16, 44100);
    CHECK(k_low  >= 0 && k_low  <= 15);
    CHECK(k_high >= 0 && k_high <= 15);
    CHECK(k_low >= k_high);
}

void test_multiscale_psycho_is_conservative() {
    // Multi-scale cap never permits more zeroing than
    // single-scale (it takes the per-band maximum of PSDs,
    // which lowers the SMR budget).
    std::vector<flakepp::i32> s(2048);
    for (std::size_t i = 0; i < s.size(); ++i) {
        s[i] = static_cast<flakepp::i32>(
            20000.0 * std::sin(2.0 * 3.14159265358979 * 440.0
                               * static_cast<double>(i) / 44100.0));
    }
    flakepp::lpc::LpcResult lpc;
    const int k_single = flakepp::lossy::psycho::smr_cap(
        s, lpc, 16, 44100, /*use_multiscale=*/false);
    const int k_multi = flakepp::lossy::psycho::smr_cap(
        s, lpc, 16, 44100, /*use_multiscale=*/true);
    CHECK(k_multi <= k_single);
    CHECK(k_multi >= 0 && k_multi <= 15);
}

void test_banded_lsb_is_conservative() {
    std::vector<flakepp::i32> s(2048);
    for (std::size_t i = 0; i < s.size(); ++i) {
        s[i] = static_cast<flakepp::i32>(
            15000.0 * std::sin(2.0 * 3.14159265358979 * 1000.0
                               * static_cast<double>(i) / 44100.0));
    }
    flakepp::lpc::LpcResult lpc;
    flakepp::lossy::Config base;
    base.quality = 5;
    flakepp::lossy::Config banded = base;
    banded.use_banded_lsb = true;
    const int k_base = flakepp::lossy::decide_wasted_bits(
        s, lpc, 16, base);
    const int k_banded = flakepp::lossy::decide_wasted_bits(
        s, lpc, 16, banded);
    CHECK(k_banded <= k_base);
    CHECK(k_banded >= 0 && k_banded <= 15);
}

} // namespace

int main() {
    std::printf("test_adpcm_features: running ...\n");
    test_stepsize_monotone();
    test_local_min_variance();
    test_shaping_state_carry();
    test_shaping_ex_matches_plain();
    test_shaping_no_op_for_zero_k();
    test_adaptive_entropy();
    test_spectral_profile();
    test_perceptual_complexity_ordering();
    test_spectral_weighting_changes_depth();
    test_rice_estimator_modes();
    test_exhaustive_k_steps_down_only();
    test_vad_silence();
    test_vad_speech();
    test_vad_music();
    test_vad_k_adjustment();
    test_vad_integration_speech();
    test_apply_noise_shaping_public_api();
    test_smr_cap_monotone();
    test_multiscale_psycho_is_conservative();
    test_banded_lsb_is_conservative();
    if (test_util::failures() == 0) {
        std::printf("test_adpcm_features: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_adpcm_features: %d failure(s)\n",
                 test_util::failures());
    return 1;
}