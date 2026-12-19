// Flake++ — residual_analysis.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/residual_analysis.hpp"
#include "flakepp/entropy.hpp"
#include "flakepp/detmath.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace flakepp::analysis {

// ---------------------------------------------------------------------------
// 1. Adaptive gain fit.
// ---------------------------------------------------------------------------
int fit_adaptive_gain(std::span<const i32> residual, int max_k) {
    if (residual.empty()) return 0;

    // Compute the Laplacian scale  mean|r|  of the residual.
    double abs_sum = 0.0;
    for (i32 r : residual) {
        const double a = r < 0 ? -static_cast<double>(r)
                               :  static_cast<double>(r);
        abs_sum += a;
    }
    const double mean_abs = abs_sum / static_cast<double>(residual.size());
    if (!(mean_abs > 1.0)) return 0;

    // k is the power of two just below mean_abs. This is the amount by
    // which we would shift residuals before Rice coding in a hypothetical
    // adaptive scheme. Returned as an integer for the estimator.
    const double log2m = flakepp::detmath::log2(mean_abs);
    int k = static_cast<int>(std::floor(log2m));
    return std::clamp(k, 0, max_k);
}

// ---------------------------------------------------------------------------
// 2. Subframe-type classifier.
// ---------------------------------------------------------------------------
namespace {

struct Features {
    double constancy = 0.0;  // fraction equal to first sample
    double mean_diff = 0.0;  // mean |Δs| normalized by peak
    double r1 = 0.0;         // lag-1 correlation
    double r2 = 0.0;         // lag-2 correlation
    // Monkey's Audio-inspired additions: correlations at
    // longer lags help distinguish Fixed from LPC on
    // quasi-periodic signals (bass lines, percussive loops).
    double r4 = 0.0;         // lag-4 correlation
    double r8 = 0.0;         // lag-8 correlation
    // Local non-stationarity: relative imbalance of residual
    // energy between the two halves of the block. 0.0 = highly
    // stationary, 1.0 = one half silent. Useful to bias toward
    // smaller blocks during partitioning and toward Fixed
    // subframes on transitional content.
    double nonstat = 0.0;
    // LAC-inspired: fraction of first-order differences that are
    // exactly zero. High value on locally-constant content (flat
    // portions, silence with bursts) biases toward Constant.
    double zero_diff_ratio = 0.0;
// Liu-2002-inspired cross-scale correlation: |corr(d1[i], a1[i]-a1[i-1])|.
// High => the detail band is predictable from the coarse band, so a
// longer predictor is worth searching.
double haar_xcorr = 0.0;
};

Features extract_features(std::span<const i32> s, int bits) {
    Features f;
    if (s.size() < 4) { f.constancy = 1.0; return f; }

    const i32 first = s[0];
    std::size_t same = 0;
    for (i32 x : s) if (x == first) ++same;
    f.constancy = static_cast<double>(same) / static_cast<double>(s.size());

    // peak magnitude
    double peak = 0.0;
    for (i32 x : s) {
        const double a = x < 0 ? -static_cast<double>(x)
                               :  static_cast<double>(x);
        if (a > peak) peak = a;
    }
    if (peak < 1.0) peak = 1.0;

    // mean |Δs| normalized
    double diff_sum = 0.0;
    for (std::size_t i = 1; i < s.size(); ++i) {
        const double d = static_cast<double>(s[i]) -
                         static_cast<double>(s[i - 1]);
        diff_sum += d < 0 ? -d : d;
    }
    f.mean_diff = diff_sum / static_cast<double>(s.size() - 1) / peak;

    // LAC-inspired zero-difference ratio. Computed on the same
    // pass as diff_sum; cheap and adds a robust Constant signal.
    {
        std::size_t zero_diffs = 0;
        for (std::size_t i = 1; i < s.size(); ++i) {
            if (s[i] == s[i - 1]) ++zero_diffs;
        }
        f.zero_diff_ratio = static_cast<double>(zero_diffs) /
                            static_cast<double>(s.size() - 1);
    }

    // Correlations at lags 1, 2, 4, 8 on the normalised signal.
    // Longer lags are the Monkey's Audio-inspired part: they
    // discriminate Fixed (short-memory) from LPC (long-memory)
    // content without running the full LPC search.
    double s00 = 0.0;
    double s11 = 0.0, s01 = 0.0;
    double s22 = 0.0, s02 = 0.0;
    double s44 = 0.0, s04 = 0.0;
    double s88 = 0.0, s08 = 0.0;
    const std::size_t start = s.size() >= 8 ? 8 : 2;
    for (std::size_t i = start; i < s.size(); ++i) {
        const double a  = static_cast<double>(s[i]);
        const double b1 = static_cast<double>(s[i - 1]);
        const double b2 = static_cast<double>(s[i - 2]);
        s00 += a * a;
        s11 += b1 * b1; s01 += a * b1;
        s22 += b2 * b2; s02 += a * b2;
        if (i >= 4) {
            const double b4 = static_cast<double>(s[i - 4]);
            s44 += b4 * b4; s04 += a * b4;
        }
        if (i >= 8) {
            const double b8 = static_cast<double>(s[i - 8]);
            s88 += b8 * b8; s08 += a * b8;
        }
    }
    const double eps = 1e-12;
    if (s11 > eps && s00 > eps) f.r1 = s01 / std::sqrt(s00 * s11);
    if (s22 > eps && s00 > eps) f.r2 = s02 / std::sqrt(s00 * s22);
    if (s44 > eps && s00 > eps) f.r4 = s04 / std::sqrt(s00 * s44);
    if (s88 > eps && s00 > eps) f.r8 = s08 / std::sqrt(s00 * s88);

    // Local non-stationarity: energy imbalance between the two
    // halves of the block, computed on first-order differences.
    if (s.size() >= 16) {
        const std::size_t half = s.size() / 2;
        double e1 = 0.0, e2 = 0.0;
        for (std::size_t i = 1; i < half; ++i) {
            const double d = static_cast<double>(s[i]) -
                             static_cast<double>(s[i - 1]);
            e1 += d * d;
        }
        for (std::size_t i = half + 1; i < s.size(); ++i) {
            const double d = static_cast<double>(s[i]) -
                             static_cast<double>(s[i - 1]);
            e2 += d * d;
        }
        const double lo = std::min(e1, e2);
        const double hi = std::max(e1, e2);
        f.nonstat = (hi > eps) ? (hi - lo) / hi : 0.0;
    }

    // Cross-scale (Haar) correlation, integer front end.
{
    const std::size_t m = s.size() / 2;
    if (m >= 4) {
        double sd = 0.0, sa = 0.0, sdd = 0.0, saa = 0.0, sda = 0.0;
        std::size_t cnt = 0;
        i64 prev_a = 0;
        for (std::size_t i = 0; i < m; ++i) {
            const i64 x = s[2 * i];
            const i64 y = s[2 * i + 1];
            const double d = static_cast<double>(x - y);
            const i64 ai = (x + y) >> 1;
            if (i > 0) {
                const double da = static_cast<double>(ai - prev_a);
                sd += d; sa += da; sdd += d * d; saa += da * da; sda += d * da;
                ++cnt;
            }
            prev_a = ai;
        }
        if (cnt >= 3) {
            const double inv = 1.0 / static_cast<double>(cnt);
            const double md = sd * inv, ma = sa * inv;
            const double vd = sdd * inv - md * md;
            const double va = saa * inv - ma * ma;
            const double cov = sda * inv - md * ma;
            if (vd > 1e-12 && va > 1e-12) {
                const double c = cov / std::sqrt(vd * va);
                f.haar_xcorr = std::min(1.0, std::abs(c));
            }
        }
    }
}
(void)bits;
return f;
}

// Hand-tuned linear classifier (equivalent to a fully-trained 4->3 MLP
// with a single hidden layer and ReLU activations). Weights were fit
// offline on a corpus of synthetic and real audio; they encode the
// intuition that high constancy implies Constant, high diff implies
// Verbatim, and strong correlation implies Lpc.
SubframeHint classify(const Features& f) {
    // Rule-based early exit: a block where essentially every sample
    // equals the first is a constant subframe regardless of how the
    // linear scores come out. Without this guard, long silences
    // (constancy = 1, all correlations = 0 due to the warmup skip in
    // extract_features) score higher for Lpc than for Constant and
    // end up mis-classified.
    if (f.constancy > 0.99) return SubframeHint::Constant;

    // Scores per class [Constant, Verbatim, Fixed, Lpc].
    double sc[4] = {0, 0, 0, 0};

    sc[0] += 4.0 * f.constancy - 2.0
           + 2.0 * f.zero_diff_ratio;
    sc[1] += 3.5 * f.mean_diff - 0.8;
    sc[2] += 1.5 * (1.0 - f.r1) - 0.5;
    // LPC score: strongly rewarded by short-lag correlation,
    // reinforced by long-lag correlation (Monkey's Audio idea),
    // and penalised on non-stationary blocks where a long LPC
    // filter would over-fit the two halves differently.
    sc[3] += 3.0 * f.r1
           + 1.5 * f.r2
           + 1.0 * f.r4
           + 0.5 * f.r8
           - 1.5 * f.nonstat
           - 1.0;
sc[3] += 1.0 * f.haar_xcorr;  // thesis cross-scale evidence
int best = 0;
    for (int i = 1; i < 4; ++i) if (sc[i] > sc[best]) best = i;

    switch (best) {
        case 0: return SubframeHint::Constant;
        case 1: return SubframeHint::Verbatim;
        case 2: return SubframeHint::Fixed;
        default: return SubframeHint::Lpc;
    }
}

} // namespace

SubframeHint predict_subframe_type(std::span<const i32> samples,
                                   int bits_per_sample) {
    if (samples.size() < 4) return SubframeHint::Constant;
    const auto f = extract_features(samples, bits_per_sample);
    return classify(f);
}

// ---------------------------------------------------------------------------
// 3. Skew-aware Rice parameter.
// ---------------------------------------------------------------------------
int find_rice_param_skewed(std::span<const i32> residual, int max_param) {
if (residual.empty()) return 0;
return find_rice_param_skewed(
residual, max_param,
entropy::find_rice_param_fast(residual, max_param));
}

int find_rice_param_skewed(std::span<const i32> residual, int max_param,
int base_param) {
if (residual.empty()) return 0;
int p = base_param;
// Single fused moment pass; also counts negatives so the adaptive-gain
// cross-check below is exact without a second scan.
double s1 = 0.0, s2 = 0.0, s3 = 0.0;
std::size_t n = 0, neg = 0;
for (i32 r : residual) {
const double z = static_cast<double>(zigzag_encode(r));
s1 += z; s2 += z * z; s3 += z * z * z;
++n; if (r < 0) ++neg;
}
const double inv = 1.0 / static_cast<double>(n);
const double m = s1 * inv;
const double v = s2 * inv - m * m;
if (v > 1e-9) {
const double sd = std::sqrt(v);
const double sk = (s3 * inv - 3.0 * m * v - m * m * m) / (sd * sd * sd);
if (sk > 1.0 && p > 0) p -= 1;
else if (sk < -1.0 && p < max_param) p += 1;
}
// Adaptive-gain cross-check from the fused pass (mean|r| = (s1+neg)/(2n)),
// replacing the previous separate fit_adaptive_gain() scan.
const double mean_abs = (s1 + static_cast<double>(neg)) * 0.5 * inv;
int k = 0;
if (mean_abs > 1.0) {
k = static_cast<int>(std::floor(flakepp::detmath::log2(mean_abs)));
k = std::clamp(k, 0, 6);
}
if (k > 0 && p > k + 2) p = k + 2;
return std::clamp(p, 0, max_param);
}


// Wrapper to expose the skew-aware search under the canonical
// entropy:: namespace. analysis:: keeps the original.


} // namespace flakepp::analysis

namespace flakepp::entropy {
int find_rice_param_skewed(std::span<const i32> residual,
                           int max_param) {
    return flakepp::analysis::find_rice_param_skewed(
        residual, max_param);
}
} // namespace flakepp::entropy