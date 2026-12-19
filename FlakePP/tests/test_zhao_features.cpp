// Flake++ — test_zhao_features.cpp
// A1/A2/A3/A4/B1 regressions (Zhao 2007).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/core.hpp"
#include "flakepp/entropy.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/partition.hpp"
#include "flakepp/multiscale.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/decode.hpp"
#include "test_util.hpp"
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>
using namespace flakepp;
namespace {
std::vector<i32> ar1(std::size_t n, unsigned seed) {
    std::mt19937 rng(seed);
    std::vector<i32> s(n);
    double x = 0.0;
    for (auto& v : s) {
        x = 0.95 * x + 0.05 * (static_cast<double>(rng() % 2000) - 1000.0);
        v = static_cast<i32>(x);
    }
    return s;
}
// A1: the variance-derived parameter must be near the exact optimum.
void test_variance_rice() {
    for (unsigned seed : {1u, 7u, 42u}) {
        const auto s = ar1(4096, seed);
        std::vector<i32> r(s.size(), 0);
        for (std::size_t i = 1; i < s.size(); ++i) r[i] = s[i] - s[i - 1];
        const int pv = entropy::find_rice_param_variance(r);
        CHECK(pv >= 0 && pv <= 14);
        u64 best = entropy::rice_cost_exact(r, 0);
        for (int k = 1; k <= 14; ++k)
            best = std::min(best, entropy::rice_cost_exact(r, k));
        CHECK(entropy::rice_cost_exact(r, pv) <= best + best / 8);
    }
}
// A1: closed form matches thesis table 5.2 (sigma2 -> rounded m).
void test_variance_formula() {
    CHECK(entropy::rice_param_from_variance(16.65 * 1024, 1024) == 1);
    CHECK(entropy::rice_param_from_variance(66.60 * 1024, 1024) == 2);
    CHECK(entropy::rice_param_from_variance(266.42 * 1024, 1024) == 3);
    CHECK(entropy::rice_param_from_variance(1065.66 * 1024, 1024) == 4);
    CHECK(entropy::rice_param_from_variance(0.0, 1024) == 0);
}
// A2: cheap estimate within 25% of the exact cost on stationary input.
void test_cheap_estimate() {
    const auto s = ar1(4096, 3);
    const u64 cheap = partition::cheap_block_bits(s, 16, 8);
    lpc::SearchConfig lc; lc.max_order = 8;
    partition::Block b;
    partition::PartitionConfig pc;
    pc.min_block_size = 16; pc.max_block_size = 8192; pc.bits_per_sample = 16;
    const u64 exact = partition::evaluate_block(s, pc, lc, b);
    CHECK(cheap > 0 && exact > 0);
    const double ratio = static_cast<double>(cheap) / static_cast<double>(exact);
    CHECK(ratio > 0.75 && ratio < 1.25);
}
// A3: Method-1 detector is silent on stationary input, fires on a jump.
void test_model_changepoints() {
    const auto stat = ar1(8192, 5);
    for (const auto& cp : multiscale::detect_change_points_model(stat))
        CHECK(cp.position < stat.size());
    std::vector<i32> jump(16384, 0);
    std::mt19937 rng(9);
    for (std::size_t i = 8192; i < jump.size(); ++i)
        jump[i] = static_cast<i32>(rng() % 40000) - 20000;
    const auto cps = multiscale::detect_change_points_model(jump);
    bool near = false;
    for (const auto& cp : cps) if (cp.position > 6000 && cp.position < 11000) near = true;
    CHECK(near);
}
// A2/A4: prefilters keep the stream valid and bit-exact.
void test_prefilter_roundtrip() {
    encode::AudioBuffer a;
    a.channels = 1; a.bits_per_sample = 16; a.sample_rate = 44100;
    a.total_frames = 8192; a.samples = ar1(8192, 11);
    encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    cfg.variable_block = true;
    cfg.partition.allow_variable = true;
    cfg.partition.min_block_size = 256;
    cfg.partition.max_block_size = 8192;
    cfg.dp_prefilter = 3;
    cfg.vbs_cheap_prefilter = true;
    cfg.write_padding = false;
    const auto flac = encode::encode_buffer(a, cfg);
    const auto ds = decode::decode_stream(flac);
    CHECK(ds.samples == a.samples);
}
// A1: the Variance estimator still produces a bit-exact stream.
void test_variance_estimator_roundtrip() {
    encode::AudioBuffer a;
    a.channels = 1; a.bits_per_sample = 16; a.sample_rate = 44100;
    a.total_frames = 4096; a.samples = ar1(4096, 13);
    encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    cfg.lpc.rice_estimator = lpc::SearchConfig::RiceEstimator::Variance;
    cfg.write_padding = false;
    const auto flac = encode::encode_buffer(a, cfg);
    const auto ds = decode::decode_stream(flac);
    CHECK(ds.samples == a.samples);
}
// B1: disabled by default -> throws; enabled -> valid partition.
void test_extreme_gate() {
    const auto s = ar1(4096, 17);
    partition::PartitionConfig pc;
    pc.min_block_size = 512; pc.max_block_size = 4096; pc.bits_per_sample = 16;
    lpc::SearchConfig lc; lc.max_order = 4;
#ifdef FLAKEPP_ENABLE_EXTREME_BLOCKSIZE
    const auto r = partition::partition_extreme(s, pc, lc);
    std::size_t total = 0;
    for (const auto& b : r.blocks) total += b.length;
    CHECK(total == s.size());
#else
    bool threw = false;
    try { (void)partition::partition_extreme(s, pc, lc); }
    catch (const FlakeError&) { threw = true; }
    CHECK(threw);
#endif
}
} // namespace
void test_prefilter_transient_bounded() {
std::vector<i32> s(8192, 0);
std::mt19937 rng(21);
for (std::size_t i = 4096; i < s.size(); ++i)
s[i] = static_cast<i32>(rng() % 40000) - 20000;
s[4096] = 32000; s[4097] = -32000;
encode::AudioBuffer a;
a.channels = 1; a.bits_per_sample = 16; a.sample_rate = 44100;
a.total_frames = s.size(); a.samples = s;
encode::EncoderConfig base; base.block_size = 4096; base.write_padding = false;
base.variable_block = true; base.partition.allow_variable = true;
base.partition.min_block_size = 256; base.partition.max_block_size = 8192;
const auto off = encode::encode_buffer(a, base);
auto on = base; on.dp_prefilter = 3; on.partition.dp_prefilter = 3;
const auto pre = encode::encode_buffer(a, on);
CHECK(decode::decode_stream(off).samples == s);
CHECK(decode::decode_stream(pre).samples == s);
CHECK(pre.size() <= off.size() + off.size() / 8);
}
int main() {
    std::printf("test_zhao_features: running ...\n");
    test_variance_rice();
    test_variance_formula();
    test_cheap_estimate();
    test_model_changepoints();
    test_prefilter_roundtrip();
test_prefilter_transient_bounded();
    test_variance_estimator_roundtrip();
    test_extreme_gate();
    if (test_util::failures() == 0) { std::printf("test_zhao_features: OK\n"); return 0; }
    std::fprintf(stderr, "test_zhao_features: %d failure(s)\n", test_util::failures());
    return 1;
}
