// Flake++ — test_entropy.cpp
// Verifies that the optimized find_rice_param_histogram() returns exactly the same parameter as the
// reference implementation (full 32-bin scan, full k-sweep).
// Also exercises find_rice_param_fast() and rice_cost_exact().
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/core.hpp"
#include "flakepp/entropy.hpp"
#include "test_util.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <span>
#include <vector>

namespace {

using flakepp::i32;

// ---------------------------------------------------------------------------
// Reference implementation: full 32-bin scan, full k-sweep. Identical to
// the pre-v2 find_rice_param_histogram().
// ---------------------------------------------------------------------------
int find_rice_param_histogram_reference(std::span<const i32> residual,
                                        int max_param) {
    if (residual.empty()) return 0;

    constexpr int kBins = 32;
    std::array<flakepp::u64, kBins> hist_count{};
    std::array<flakepp::u64, kBins> hist_sum{};

    for (i32 r : residual) {
        const flakepp::u32 z = flakepp::zigzag_encode(r);
        const int b = std::min(flakepp::bit_width(z), kBins - 1);
        hist_count[static_cast<std::size_t>(b)] += 1;
        hist_sum[static_cast<std::size_t>(b)]   +=
            static_cast<flakepp::u64>(z);
    }

    auto approx_bits = [&](int k) -> flakepp::u64 {
        flakepp::u64 total = 0;
        const flakepp::u64 inc = 1ull + static_cast<flakepp::u64>(k);
        for (int b = 0; b < kBins; ++b) {
            const flakepp::u64 n = hist_count[static_cast<std::size_t>(b)];
            if (n == 0) continue;
            if (b <= k) {
                total += n * inc;
            } else {
                total += (hist_sum[static_cast<std::size_t>(b)] >> k)
                       + n * inc;
            }
        }
        return total;
    };

    int best_k = 0;
    flakepp::u64 best_bits = approx_bits(0);
    for (int k = 1; k <= max_param; ++k) {
        const flakepp::u64 b = approx_bits(k);
        if (b < best_bits) { best_bits = b; best_k = k; }
    }
    return best_k;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

std::vector<i32> uniform_residuals(std::size_t n, unsigned scale,
                                   unsigned seed) {
    std::mt19937 rng(seed);
    std::vector<i32> out(n);
    const unsigned bound = 2u * scale + 1u;
    for (auto& r : out) {
        const unsigned u = rng() % bound;
        r = static_cast<i32>(
            static_cast<int>(u) - static_cast<int>(scale));
    }
    return out;
}

void check_histogram_matches(std::span<const i32> residual,
                             int max_param,
                             const char* label) {
    const int got = flakepp::entropy::find_rice_param_histogram(
        residual, max_param);
    const int ref = find_rice_param_histogram_reference(
        residual, max_param);
    if (got != ref) {
        std::fprintf(stderr,
                     "FAIL %s: max_param=%d, optimized=%d, reference=%d\n",
                     label, max_param, got, ref);
        ++test_util::failures();
    }
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Empty and degenerate inputs
// ---------------------------------------------------------------------------
void test_empty_and_degenerate() {
    // Empty residual: both return 0.
    std::vector<i32> empty;
    check_histogram_matches(empty, 14, "empty");

    // Single zero.
    std::vector<i32> single_zero = {0};
    check_histogram_matches(single_zero, 14, "single-zero");

    // All zeros: no information; both must return 0.
    std::vector<i32> all_zero(4096, 0);
    for (int mp : {0, 1, 7, 14}) {
        check_histogram_matches(all_zero, mp, "all-zero");
    }

    // One non-zero value surrounded by zeros.
    std::vector<i32> sparse(1024, 0);
    sparse[512] = 12345;
    for (int mp : {0, 1, 7, 14}) {
        check_histogram_matches(sparse, mp, "sparse");
    }
}

// ---------------------------------------------------------------------------
// 2. Uniform distributions across the full bit-width range
// ---------------------------------------------------------------------------
void test_uniform_distributions() {
    for (unsigned scale = 1u; scale <= (1u << 20); scale <<= 2) {
        const auto r = uniform_residuals(2048, scale,
                                         0xC0FFEEu ^ scale);
        for (int mp : {0, 1, 3, 7, 14}) {
            check_histogram_matches(r, mp, "uniform");
        }
    }
}

// ---------------------------------------------------------------------------
// 3. Extreme values exercise the largest bins
// ---------------------------------------------------------------------------
void test_extreme_values() {
    std::vector<i32> r = {
        0,
        1, -1,
        32767, -32768,
        std::numeric_limits<i32>::max(),
        -std::numeric_limits<i32>::max(),
        std::numeric_limits<i32>::min(),
        1000000000, -1000000000,
    };
    for (int mp = 0; mp <= 14; ++mp) {
        check_histogram_matches(r, mp, "extreme");
    }
}

// ---------------------------------------------------------------------------
// 4. Sparse histogram: bins {0, 5, 10} only, so max_bin == 10 and the
//    optimized implementation skips empty bins. Results must agree.
// ---------------------------------------------------------------------------
void test_sparse_bins() {
    std::vector<i32> r;
    // Bin 0: zigzag == 0 -> r == 0.
    r.push_back(0);
    for (int i = 0; i < 64; ++i) r.push_back(0);
    // Bin 5: zigzag == 30 or 31 -> r == -16 or 15.
    r.push_back(-16);
    r.push_back(15);
    // Bin 10: zigzag == 512 -> r == 256.
    for (int i = 0; i < 32; ++i) r.push_back(256);
    for (int mp = 0; mp <= 14; ++mp) {
        check_histogram_matches(r, mp, "sparse-bins");
    }
}

// ---------------------------------------------------------------------------
// 5. Realistic distribution: AR(1) signal, LPC-style residual
// ---------------------------------------------------------------------------
void test_ar1_residual() {
    std::mt19937 rng(0xDEADBEEFu);
    std::normal_distribution<double> noise(0.0, 1.0);
    const std::size_t n = 4096;
    std::vector<i32> signal(n);
    double x = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        x = 0.95 * x + noise(rng);
        const double scaled = std::clamp(x * 1000.0, -1.0e6, 1.0e6);
        signal[i] = static_cast<i32>(scaled);
    }
    std::vector<i32> residual(n - 1);
    for (std::size_t i = 1; i < n; ++i) {
        residual[i - 1] = signal[i] - signal[i - 1];
    }
    for (int mp : {0, 1, 7, 14}) {
        check_histogram_matches(residual, mp, "ar1-residual");
    }
}

// ---------------------------------------------------------------------------
// 6. Random fuzz across sizes, scales, and max_param values
// ---------------------------------------------------------------------------
void test_fuzz() {
    std::mt19937 rng(0xBAADF00Du);
    for (int trial = 0; trial < 200; ++trial) {
        const std::size_t n = 1u + static_cast<std::size_t>(rng() % 2048);
        const int bit_limit = 1 + static_cast<int>(rng() % 30);
        const unsigned scale_u = (1u << bit_limit) - 1u;

        std::vector<i32> r(n);
        const unsigned bound = 2u * scale_u + 1u;
        for (auto& v : r) {
            const unsigned u = rng() % bound;
            v = static_cast<i32>(
                static_cast<int>(u) - static_cast<int>(scale_u));
        }
        const int max_param = static_cast<int>(rng() % 15);
        check_histogram_matches(r, max_param, "fuzz");
    }
}

// ---------------------------------------------------------------------------
// 7. Sanity checks on related functions
// ---------------------------------------------------------------------------
void test_related_sanity() {
    auto r = uniform_residuals(1024, 500, 42u);

    // find_rice_param_fast must stay in [0, max_param].
    for (int mp : {0, 1, 7, 14}) {
        const int p = flakepp::entropy::find_rice_param_fast(r, mp);
        CHECK(p >= 0 && p <= mp);
    }

    // rice_cost_exact on zeros: cost == N * (1 + p), strictly increasing.
    std::vector<i32> zeros(64, 0);
    flakepp::u64 prev = 0;
    for (int p = 0; p <= 14; ++p) {
        const flakepp::u64 c =
            flakepp::entropy::rice_cost_exact(zeros, p);
        CHECK(c == static_cast<flakepp::u64>(zeros.size()) *
                    (1u + static_cast<flakepp::u64>(p)));
        if (p > 0) CHECK(c > prev);
        prev = c;
    }

    // rice_cost_exact for a single |r| == 1: zigzag == 2,
    // cost = (2 >> p) + 1 + p.
    std::vector<i32> one = {1};
    CHECK(flakepp::entropy::rice_cost_exact(one, 0) == 3u);  // 2+1+0
    CHECK(flakepp::entropy::rice_cost_exact(one, 1) == 3u);  // 1+1+1
    CHECK(flakepp::entropy::rice_cost_exact(one, 2) == 3u);  // 0+1+2
    CHECK(flakepp::entropy::rice_cost_exact(one, 3) == 4u);  // 0+1+3
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------
void test_recursive_drift_limited() {
    flakepp::entropy::RecursiveRiceState st;
    std::vector<flakepp::i32> quiet(2048, 1);
    const int kq =
        flakepp::entropy::find_rice_param_recursive_stateful(quiet, st);
    std::vector<flakepp::i32> loud(2048);
    for (std::size_t i = 0; i < loud.size(); ++i)
        loud[i] = static_cast<flakepp::i32>((i % 2) ? -2000000 : 2000000);
    const int kl =
        flakepp::entropy::find_rice_param_recursive_stateful(loud, st);
    const int delta = (kl > kq) ? (kl - kq) : (kq - kl);
    CHECK(delta <= 2);
}
int main() {
    std::printf("test_entropy: running ...\n");

    test_empty_and_degenerate();
    test_uniform_distributions();
    test_extreme_values();
    test_sparse_bins();
    test_ar1_residual();
    test_fuzz();
    test_related_sanity();
test_recursive_drift_limited();

    if (test_util::failures() == 0) {
        std::printf("test_entropy: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_entropy: %d failure(s)\n",
                 test_util::failures());
    return 1;
}