// Flake++ — entropy.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/detmath.hpp"
#include "flakepp/entropy.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace flakepp::entropy {

double estimate_bits_per_sample(std::span<const i32> samples) {
    if (samples.size() < 2) return 16.0;
    double sum_log = 0.0;
    for (std::size_t i = 1; i < samples.size(); ++i) {
        const i64 d = static_cast<i64>(samples[i]) -
                      static_cast<i64>(samples[i - 1]);
        const u64 a = static_cast<u64>(d < 0 ? -d : d);
        sum_log += (a == 0) ? 0.0 : flakepp::detmath::log2(static_cast<double>(a));
    }
    const double inv = 1.0 / static_cast<double>(samples.size() - 1);
    // Laplacian entropy proxy: E[log2|d|] + log2(2e) ~ E[log2|d|] + 2.44.
    return sum_log * inv + 2.44;
}

double estimate_bits_adaptive(std::span<const i32> samples,
                              int window) {
    if (samples.size() < 2) return 16.0;
    const std::size_t w = static_cast<std::size_t>(
        std::max(8, window));
    std::vector<double> est;
    est.reserve(samples.size() / w + 1);
    for (std::size_t i = 0; i < samples.size(); i += w) {
        const std::size_t j = std::min(i + w, samples.size());
        if (j - i < 2) continue;
        est.push_back(estimate_bits_per_sample(
            samples.subspan(i, j - i)));
    }
    if (est.empty()) return estimate_bits_per_sample(samples);
    std::sort(est.begin(), est.end());
    return est[est.size() / 2];
}

double estimate_gaussian_bits_per_sample(std::span<const i32> residual) {
    if (residual.size() < 2) return 16.0;
    double sum = 0.0, sum_sq = 0.0;
    for (i32 r : residual) {
        const double v = static_cast<double>(r);
        sum    += v;
        sum_sq += v * v;
    }
    const double n    = static_cast<double>(residual.size());
    const double mean = sum / n;
    const double var  = sum_sq / n - mean * mean;
    if (!(var > 0.0)) return 0.0;
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kE  = 2.71828182845904523536;
    return 0.5 * flakepp::detmath::log2(2.0 * kPi * kE * var);
}

int find_rice_param_fast(std::span<const i32> residual, int max_param) {
    if (residual.empty()) return 0;

    // Step 1: sum of |residual|.
    u64 sum_abs = 0;
    for (i32 r : residual) {
        sum_abs += abs_u64(r);
    }
    if (sum_abs == 0) return 0;

    const u64 n = residual.size();

    // Step 2: ceil(log2(sum_abs / n)) via shifts, but scaled by
    // partition_samples (libFLAC style): find smallest k such that
    // n << k >= sum_abs, then Rice param = k (per-sample) + 1 for zigzag.
    int k = 0;
    u64 acc = n;
    while (acc < sum_abs && k < 30) {
        // `acc * 8` wraps for huge residuals; compare
        // against `sum_abs / 8` instead.
        if (acc <= sum_abs / 8u) { k += 3; acc <<= 3; }
        else                     { ++k;    acc <<= 1; }
    }
    int p = k + 1; // zigzag doubles the magnitude of every residual

    // Step 3: local neighbour check using the closed-form Rice cost.
    // Zigzag doubles every magnitude, so the exact Laplacian cost
    // is N*(param+1) + 2*sum_abs >> param.
    auto estimate = [&](int param) -> u64 {
        if (param <= 0) {
            return (sum_abs << 1) + n;
        }
        return n * static_cast<u64>(param + 1)
             + (sum_abs >> (param - 1));
    };

    p = std::clamp(p, 0, max_param);
    u64 best = estimate(p);
    for (int d : {-1, +1}) {
        const int q = p + d;
        if (q < 0 || q > max_param) continue;
        const u64 c = estimate(q);
        if (c < best) { best = c; p = q; }
    }
    return p;
}

// ---------------------------------------------------------------------------
// find_rice_param_adaptive — stateful LAC-inspired estimator
// ---------------------------------------------------------------------------
//
// LAC maintains a running estimate of the optimal Rice parameter and
// biases it based on how often zeros and "large" values occur. We
// reproduce that idea with a two-phase approach:
//   1) an O(N) pass that tracks running |residual|, exact-zero count,
//      and the count of values larger than 2^(k+2); k is refreshed
//      every 32 samples from the running mean;
//   2) a bias step: on spiky distributions (many zeros mixed with
//      many large values) the mean underestimates k, so we bump it
//      up by one. Then a local exact search polishes the result.
int find_rice_param_adaptive(std::span<const i32> residual,
                             int max_param) {
    if (residual.empty()) return 0;

    u64 running = 0;
    std::size_t count = 0;
    int large_count = 0;
    int zero_count  = 0;
    int k = 0;

    for (i32 r : residual) {
        const u32 z = zigzag_encode(r);
        running += static_cast<u64>(z);
        ++count;
        if (z == 0) ++zero_count;
        if (k + 2 < 32 && z >= (u32{1} << (k + 2))) ++large_count;
        if ((count & 31u) == 0) {
            const double mean = static_cast<double>(running) /
                                static_cast<double>(count);
            if (mean > 0.0) {
                k = static_cast<int>(
                    std::floor(flakepp::detmath::log2(mean) + 0.5));
            }
        }
    }

    const double large_ratio = static_cast<double>(large_count) /
                               static_cast<double>(count);
    const double zero_ratio  = static_cast<double>(zero_count) /
                               static_cast<double>(count);
    // Spiky distribution (zeros + large values): the mean
    // underestimates the optimal k. Bump it up by one.
    if (large_ratio > 0.01 && zero_ratio > 0.1) k += 1;

    k = std::clamp(k, 0, max_param);

    // Local exact refinement: check the two neighbours.
    auto bits_for = [&](int param) -> u64 {
        return rice_cost_exact(residual, param);
    };

    u64 best_bits = bits_for(k);
    for (int delta : {-1, +1}) {
        const int q = k + delta;
        if (q < 0 || q > max_param) continue;
        const u64 q_bits = bits_for(q);
        if (q_bits < best_bits) { best_bits = q_bits; k = q; }
    }
    return k;
}

// ---------------------------------------------------------------------------
// find_rice_param_histogram — bit-width binned Rice estimator
// ---------------------------------------------------------------------------
//
// Zigzag-encoded residuals are bucketed by their bit width. For a
// candidate k the Rice cost is:
//     bits = sum over bins b of
//         if b <= k:  n_b * (1 + k)
//         else:       (sum_b >> k) + n_b * (1 + k)
// The approximation in the else branch is exact within n_b of the
// true value (since floor-sum <= sum-of-floors + n_b). This is
// precise enough for ranking; the final encoder uses the exact
// search from lpc::find_optimal_rice_param.
//
// Optimization: track max_bin during accumulation and iterate
// approx_bits() only over [0, max_bin]. The candidate sweep is
// capped at min(max_param, max_bin): for k >= max_bin all bins
// satisfy b <= k, so the cost collapses to N*(1+k), which grows
// monotonically with k — no optimum can lie beyond max_bin.
int find_rice_param_histogram(std::span<const i32> residual,
                              int max_param) {
    if (residual.empty()) return 0;

    constexpr int kBins = 32;
    std::array<u64, kBins> hist_count{};
    std::array<u64, kBins> hist_sum{};
    int max_bin = 0;

    for (i32 r : residual) {
        const u32 z = zigzag_encode(r);
        const int b = std::min(bit_width(z), kBins - 1);
        hist_count[static_cast<std::size_t>(b)] += 1;
        hist_sum[static_cast<std::size_t>(b)]   += static_cast<u64>(z);
        if (b > max_bin) max_bin = b;
    }

    auto approx_bits = [&](int k) -> u64 {
        u64 total = 0;
        const u64 inc = 1ull + static_cast<u64>(k);
        for (int b = 0; b <= max_bin; ++b) {
            const u64 n = hist_count[static_cast<std::size_t>(b)];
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
    u64 best_bits = approx_bits(0);
    const int k_limit = std::min(max_param, max_bin);
    for (int k = 1; k <= k_limit; ++k) {
        const u64 b = approx_bits(k);
        if (b < best_bits) { best_bits = b; best_k = k; }
    }
    return best_k;
}

// ---------------------------------------------------------------------------
// rice_cost_exact: single source of truth for the Rice bit count.
// ---------------------------------------------------------------------------
u64 rice_cost_exact(std::span<const i32> residual, int rice_param) {
    const int p = std::clamp(rice_param, 0, flac::max_rice_param);
    u64 bits = 0;
    for (i32 r : residual) {
        const u32 z = zigzag_encode(r);
        bits += static_cast<u64>(z >> p) + 1u + static_cast<u64>(p);
    }
    return bits;
}


// ---------------------------------------------------------------------------
// SRLA-inspired Recursive Golomb-Rice estimator.
// Reference: aikiriao/SRLA. Parameter k updates from the running
// zigzag mean instead of a from-scratch sweep. Cheaper than
// find_rice_param_histogram() on stationary content; comparable quality
// because the running mean converges within the first update window.
// ---------------------------------------------------------------------------
int find_rice_param_recursive_stateful(std::span<const i32> residual,
                                       RecursiveRiceState& state,
                                       int max_param, int min_param) {
    if (residual.empty()) {
        return std::clamp(state.current_k, min_param, max_param);
    }
    int k = std::clamp(state.current_k, min_param, max_param);
const int entry_k = k;
    u64 total = 0;
    int count = 0;
    for (i32 r : residual) {
        total += static_cast<u64>(zigzag_encode(r));
        if (++count >= state.update_interval) {
            const double mean = static_cast<double>(total) /
                                static_cast<double>(count);
            const int nk = (mean > 0.0)
                ? static_cast<int>(std::floor(
                      flakepp::detmath::log2(mean + 1.0)))
                : min_param;
            k = std::clamp(nk, min_param, max_param);
            total = 0;
            count = 0;
        }
    }
    // Residual shorter than update_interval never reaches the
    // in-loop update; do one final pass so short blocks reflect
    // the actual data rather than the carried-over k.
    if (count > 0) {
        const double mean = static_cast<double>(total) /
                            static_cast<double>(count);
        const int nk = (mean > 0.0)
            ? static_cast<int>(std::floor(
                  flakepp::detmath::log2(mean + 1.0)))
            : min_param;
        k = std::clamp(nk, min_param, max_param);
    }
    // Per-block slew limiter: carrying state across blocks must not let k
// jump more than 2 levels on a sudden character change (quiet -> drum
// break), mirroring the lossy path's "step down at most two levels".
k = std::clamp(k, entry_k - 2, entry_k + 2);
k = std::clamp(k, min_param, max_param);
state.current_k = k;
    return k;
}

int find_rice_param_recursive(std::span<const i32> residual,
                              int max_param, int min_param) {
    RecursiveRiceState state;
    return find_rice_param_recursive_stateful(residual, state,
                                               max_param, min_param);
}

// Zhao-2007 §5.2, eq. 5.1. See entropy.hpp for the zigzag calibration.
int rice_param_from_variance(double error, std::size_t n, int max_param) {
    if (!(error > 0.0) || n == 0) return 0;
    const double sigma2 = error / static_cast<double>(n);
    if (!(sigma2 > 0.0)) return 0;
    constexpr double kLn2 = 0.69314718055994530942;
    const double m_star = flakepp::detmath::log2(kLn2)
        + 0.5 * (flakepp::detmath::log2(sigma2) - 1.0);
    const int m = static_cast<int>(std::floor(m_star + 0.5));
    return std::clamp(m, 0, max_param);
}
int find_rice_param_variance(std::span<const i32> residual, int max_param) {
    if (residual.empty()) return 0;
    double e = 0.0;
    for (i32 r : residual) {
        const double v = static_cast<double>(r);
        e += v * v;
    }
    return rice_param_from_variance(e, residual.size(), max_param);
}
u64 estimate_subframe_bits_from_error(double error, std::size_t n,
                                      int bits_per_sample,
                                      int order, int precision,
                                      int partitions) {
    const int bps = bits_per_sample > 0 ? bits_per_sample : 16;
    const int ord = order > 0 ? order : 0;
    const int prc = precision > 0 ? precision : 15;
    const int pts = partitions > 0 ? partitions : 1;
    if (n <= static_cast<std::size_t>(ord)) {
        return 8ull + static_cast<u64>(n) * static_cast<u64>(bps);
    }
    const std::size_t np = n - static_cast<std::size_t>(ord);
    const int m = rice_param_from_variance(error, np);
    constexpr double kZigzagOverhead = 3.82;   // 2.82 (thesis) + 1 (zigzag)
    const double resid = static_cast<double>(np)
        * (static_cast<double>(m) + kZigzagOverhead);
    const u64 header = 8ull + 4ull + 5ull;
    const u64 coeffs = static_cast<u64>(ord) * static_cast<u64>(prc);
    const u64 warmup = static_cast<u64>(ord) * static_cast<u64>(bps);
    const u64 parts  = 6ull + static_cast<u64>(pts) * 4ull;
    return header + coeffs + warmup + parts
         + static_cast<u64>(resid);
}
} // namespace flakepp::entropy