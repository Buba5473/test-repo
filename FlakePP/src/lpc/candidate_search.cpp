// Flake++ — candidate_search.cpp
// Ранжирование кандидатов LPC, квантование коэффициентов, выбор лучшего,
// вычисление остатков и оценка битовой стоимости.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/lpc.hpp"
#include "flakepp/simd.hpp"
#include "flakepp/detmath.hpp"
#include "flakepp/entropy.hpp"
#include "flakepp/residual_analysis.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <random>
#include <span>
#include <utility>
#include <vector>

namespace flakepp::lpc {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kE  = 2.71828182845904523536;

inline double gaussian_bits_per_sample(double error, double inv_n) noexcept {
    if (!(error > 0.0)) return 0.0;
    const double variance = error * inv_n;
    if (!(variance > 0.0)) return 0.0;
    return 0.5 * flakepp::detmath::log2(2.0 * kPi * kE * variance);
}

u64 zigzag_sum(std::span<const i32> residual) noexcept {
    u64 s = 0;
    for (i32 r : residual) {
        s += static_cast<u64>(zigzag_encode(r));
    }
    return s;
}

// Fixed-predictor presets plus a WaxFlow-inspired extension
// (colespringer/waxflow): WavPack's 'wider search through
// cascades of decorrelation' idea, adapted to FLAC's single-
// stage fixed-predictor primitive. The last four entries do
// NOT coincide with any fixed order 0..4 (verified in
// tests/test_lpc.cpp::test_waxflow_fir_presets), so they add
// genuinely new candidates without duplicating existing code.
constexpr std::array<std::array<i32, 4>, 11> kFirPresets = {{
    {{ 3, -1,  0,  0 }},   // 0.75*s[n-1] - 0.25*s[n-2]
    {{ 2, -1,  0,  0 }},   // 1.00*s[n-1] - 0.50*s[n-2]
    {{ 4, -6,  4, -1 }},   // third-difference / 8
    // WaxFlow-inspired:
    {{ 1,  1,  0,  0 }},   // 2-tap low-pass / 2
    {{ 1,  0,  1,  0 }},   // lag-2 comb / 2
    {{ 1,  2,  1,  0 }},   // smoothed 3-tap / 4
    {{ 1,  3,  3,  1 }},   // smoothed 4-tap / 8
    // short predictors in the spirit of Liu (2002) §5.1.2 —
    // a brute-force grid search over small a,b,c coefficients. The
    // averaged level-1 solution (a~-0.56, b~-0.25) maps to a 1.5/-0.5
    // extrapolator in the sample domain. Regenerate with
    // tools/train_fir_presets.py on a real corpus.
    {{ 3, -1,  0,  0 }},   // 1.50*s[n-1] - 0.50*s[n-2]
    {{ 5, -2,  0,  0 }},   // 1.25*s[n-1] - 0.50*s[n-2]
    {{ 2,  1, -1,  0 }},   // 0.50, 0.25, -0.25
    {{ 3,  0, -1,  0 }},   // 0.75, 0.00, -0.25 (lag-3 comb)
}};
constexpr int kFirShifts[11] = { 2, 1, 3, 1, 1, 2, 3, 1, 2, 2, 2 };
constexpr int kFirOrders[11] = { 2, 2, 4, 2, 3, 3, 4, 2, 2, 3, 3 };

thread_local std::vector<i32>    g_scratch_residual;
thread_local std::vector<double> g_scratch_coeffs_d;
thread_local std::vector<double> g_scratch_autoc;

inline std::span<i32> scratch_residual(std::size_t n) {
    if (g_scratch_residual.size() < n) g_scratch_residual.resize(n);
    return std::span<i32>(g_scratch_residual.data(), n);
}

inline std::span<double> scratch_coeffs_d(std::size_t n) {
    if (g_scratch_coeffs_d.size() < n) g_scratch_coeffs_d.resize(n);
    return std::span<double>(g_scratch_coeffs_d.data(), n);
}

inline std::span<double> scratch_autoc(std::size_t n) {
    if (g_scratch_autoc.size() < n) g_scratch_autoc.resize(n);
    return std::span<double>(g_scratch_autoc.data(), n);
}

namespace {

// Dispatch Rice parameter estimation based on the configured mode.
// Kept as a free function so both rank_candidates() and
// find_best_lpc_dds() share the same selection logic.
int pick_rice_param(std::span<const i32> residual,
                    SearchConfig::RiceEstimator mode) {
    switch (mode) {
        case SearchConfig::RiceEstimator::Fast:
            return entropy::find_rice_param_fast(residual);
        case SearchConfig::RiceEstimator::Histogram:
            return entropy::find_rice_param_histogram(residual);
        case SearchConfig::RiceEstimator::Adaptive:
            // ALAC-inspired stateful running-mean estimator.
            return entropy::find_rice_param_adaptive(residual);
        case SearchConfig::RiceEstimator::Recursive:
return entropy::find_rice_param_recursive(residual);
case SearchConfig::RiceEstimator::Variance:
return entropy::find_rice_param_variance(residual);
        case SearchConfig::RiceEstimator::Skewed:
        default: {
            const int p = entropy::find_rice_param_histogram(residual);
            // Reuse the histogram estimate as the base so the skewed refinement
// does not redo a mean-based search (single moment pass instead).
const int pr = analysis::find_rice_param_skewed(residual, 14, p);
            if (pr != p && entropy::rice_cost_exact(residual, pr) <
                          entropy::rice_cost_exact(residual, p)) {
                return pr;
            }
            return p;
        }
    }
}

} // namespace


// Shared candidate evaluation used by rank_candidates() and
// find_best_lpc_dds(). Both need the same pipeline:
// Levinson-Durbin → coefficient quantisation → residual computation
// → skew-refined Rice parameter → full subframe cost.
struct EvaluatedCandidate {
    LpcResult lpc;
    double error = 0.0;
    u64 total_cost = 0;
    bool valid = false;
};

EvaluatedCandidate evaluate_lpc_candidate(
    std::span<const i32> samples,
    std::span<const double> autoc,
    int ord, int prec,
    int sample_bits,
    std::span<double> coeffs_d_scratch,
    std::span<i32> residual_scratch, bool use_parcor = false,
    bool use_stochastic = false,
    double stochastic_base_noise = 0.5,
    unsigned stochastic_seed = 0xC0FFEEu,
    bool use_tap = false,
    SearchConfig::RiceEstimator rice_est =
        SearchConfig::RiceEstimator::Skewed) {
    EvaluatedCandidate out;
    if (ord < 1 ||
        static_cast<std::size_t>(ord) > coeffs_d_scratch.size()) {
        return out;
    }
    std::fill(coeffs_d_scratch.begin(),
              coeffs_d_scratch.begin() + ord, 0.0);
    const double err = levinson_durbin(
        autoc,
        coeffs_d_scratch.first(static_cast<std::size_t>(ord)), ord);
    if (!(err > 0.0)) return out;

    out.error = err;
    out.lpc.order = ord;
    out.lpc.precision = prec;
    out.lpc.coeffs.resize(static_cast<std::size_t>(ord));
    const std::span<const double> coeffs_ord =
    coeffs_d_scratch.first(static_cast<std::size_t>(ord));
    if (use_parcor) {
        quantize_coeffs_parcor(coeffs_ord, out.lpc.coeffs, prec,
                                out.lpc.shift);
    } else if (use_tap) {
        quantize_coeffs_tap(coeffs_ord, out.lpc.coeffs,
                            prec, out.lpc.shift);
    } else if (use_stochastic) {
        quantize_coeffs_stochastic(
            coeffs_ord, out.lpc.coeffs, prec, out.lpc.shift,
            stochastic_base_noise, stochastic_seed);
    } else {
        quantize_coeffs(coeffs_ord, out.lpc.coeffs, prec, out.lpc.shift);
    }
    if (rice_est == SearchConfig::RiceEstimator::Variance) {
// LD-error path. E is already the sum of squared
// residuals, so neither compute_residual() nor the Rice scan
// is needed to rank this candidate.
out.lpc.residual_bits =
    entropy::estimate_subframe_bits_from_error(
        err, samples.size(), sample_bits, ord, prec) -
    lpc_subframe_cost(ord, prec, sample_bits, 0);
} else {
compute_residual(samples, out.lpc.coeffs, out.lpc.shift,
residual_scratch);
const int p = pick_rice_param(residual_scratch, rice_est);
out.lpc.residual_bits = entropy::rice_cost_exact(residual_scratch, p);
}
    out.total_cost = lpc_subframe_cost(ord, prec, sample_bits,
                                        out.lpc.residual_bits);
    out.valid = true;
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// compute_residual — публичная обёртка
// ---------------------------------------------------------------------------

void compute_residual(std::span<const i32> samples,
                      std::span<const i32> coeffs,
                      int shift,
                      std::span<i32> residual) {
    simd::compute_residual(samples, coeffs, shift, residual);
}

// ---------------------------------------------------------------------------
// residual_fits_i32 / fixed_residual_fits_i32
//
// Cheap analytic bound first (sum|c| * max|s|), exact per-sample scan only
// when the bound is inconclusive. Keeps the common path O(order + N).
// ---------------------------------------------------------------------------
bool residual_fits_i32(std::span<const i32> samples,
                       std::span<const i32> coeffs,
                       int shift) {
    const std::size_t order = coeffs.size();
    const std::size_t n = samples.size();
    if (order == 0 || n <= order) return true;
    if (shift < 0 || shift > 31) return false;
    i64 abs_c = 0;
    for (i32 c : coeffs) abs_c += abs_i64(c);
    i64 max_s = 0;
    for (i32 s : samples) max_s = std::max(max_s, abs_i64(s));
    const i64 prod = abs_c * max_s;
    const i64 pred_bound = prod >> shift;
    if (prod <= static_cast<i64>(INT32_MAX) &&
        pred_bound + max_s <= static_cast<i64>(INT32_MAX)) {
        return true;
    }
    for (std::size_t i = order; i < n; ++i) {
        i64 sum = 0;
        for (std::size_t j = 0; j < order; ++j) {
            sum += static_cast<i64>(coeffs[j]) *
                   static_cast<i64>(samples[i - j - 1]);
        }
        const i64 r = static_cast<i64>(samples[i]) - (sum >> shift);
        if (r < static_cast<i64>(INT32_MIN) ||
            r > static_cast<i64>(INT32_MAX)) {
            return false;
        }
    }
    return true;
}

bool fixed_residual_fits_i32(std::span<const i32> samples, int order) {
    const std::size_t n = samples.size();
    if (order <= 0 || n <= static_cast<std::size_t>(order)) return true;
    i64 max_s = 0;
    for (i32 s : samples) max_s = std::max(max_s, abs_i64(s));
    // Worst-case fixed-predictor gain is 16 (order 4: 4+6+4+1).
    if (17 * max_s <= static_cast<i64>(INT32_MAX)) return true;
    for (std::size_t i = static_cast<std::size_t>(order); i < n; ++i) {
        const i64 r = static_cast<i64>(samples[i]) -
                      fixed_predictor(samples, i, order);
        if (r < static_cast<i64>(INT32_MIN) ||
            r > static_cast<i64>(INT32_MAX)) {
            return false;
        }
    }
    return true;
}


// ---------------------------------------------------------------------------
// find_optimal_rice_param
// ---------------------------------------------------------------------------

int find_optimal_rice_param(std::span<const i32> residual) {
    if (residual.empty()) return 0;

    const u64 sum = zigzag_sum(residual);
    const double mean = static_cast<double>(sum) /
                        static_cast<double>(residual.size());

    int p = 0;
    if (mean > 0.0) {
        p = static_cast<int>(std::floor(flakepp::detmath::log2(mean) + 0.5));
    }
    p = std::clamp(p, 0, flac::max_rice_param);

    auto bits_for = [&](int param) -> u64 {
        return entropy::rice_cost_exact(residual, param);
    };

    u64 best_bits = bits_for(p);
    for (int delta : {-1, +1}) {
        const int q = p + delta;
        if (q < 0 || q > flac::max_rice_param) continue;
        const u64 q_bits = bits_for(q);
        if (q_bits < best_bits) {
            best_bits = q_bits;
            p = q;
        }
    }

    return p;
}

// ===========================================================================
// PARCOR helpers (IEEE 1857.2-inspired, ported from
// omarbr6/lossless-audio-compression).
// ===========================================================================

namespace {

// LPC (FLAC prediction form) -> reflection coefficients (step-down).
void lpc_to_reflection(std::span<const double> c, std::span<double> rc) {
    const std::size_t p = c.size();
    if (p == 0 || rc.size() < p) return;
    std::vector<double> a(c.begin(), c.end());
    for (int m = static_cast<int>(p); m >= 1; --m) {
        const std::size_t m1 = static_cast<std::size_t>(m - 1);
        const double k = a[m1];
        rc[m1] = k;
        if (m == 1) break;
        const double denom = 1.0 - k * k;
        if (std::abs(denom) < 1e-15) {
            for (std::size_t i = static_cast<std::size_t>(m); i < p; ++i) {
                rc[i] = 0.0;
            }
            return;
        }
        std::vector<double> a_prev(m1);
        for (std::size_t i = 0; i < m1; ++i) {
            a_prev[i] = (a[i] + k * a[m1 - 1 - i]) / denom;
        }
        a = std::move(a_prev);
    }
}

// Reflection coefficients -> LPC (step-up).
void reflection_to_lpc(std::span<const double> rc, std::span<double> c) {
    const std::size_t p = rc.size();
    if (p == 0 || c.size() < p) return;
    std::vector<double> a;
    a.reserve(p);
    for (std::size_t m = 1; m <= p; ++m) {
        const double k = rc[m - 1];
        std::vector<double> a_new(m);
        a_new[m - 1] = k;
        for (std::size_t i = 0; i + 1 < m; ++i) {
            a_new[i] = a[i] - k * a[m - 2 - i];
        }
        a = std::move(a_new);
    }
    for (std::size_t i = 0; i < p; ++i) c[i] = a[i];
}

} // namespace

// ===========================================================================
// block_size_for_rate (IEEE 1857.2-inspired)
// ===========================================================================
int block_size_for_rate(int sample_rate) {
    if (sample_rate <= 0) return 4096;
    const u64 target =
        static_cast<u64>(sample_rate) * 30u / 1000u;
    // Uses core.hpp's round_up_pow2() (single source of truth).
    u64 bs = std::max<u64>(256u, flakepp::round_up_pow2(target));
    if (bs > 256 && (bs - target) > (target - bs / 2)) bs /= 2;
    if (bs > 8192) bs = 8192;
    return static_cast<int>(bs);
}

// ===========================================================================
// quantize_coeffs_parcor (IEEE 1857.2-inspired)
// ===========================================================================
void quantize_coeffs_parcor(std::span<const double> coeffs,
                             std::span<i32> out,
                             int precision_bits,
                             int& shift) {
    const std::size_t n = coeffs.size();
    if (n == 0 || out.size() < n || precision_bits <= 0) {
        shift = 0;
        for (std::size_t i = 0; i < n && i < out.size(); ++i) out[i] = 0;
        return;
    }
    precision_bits = std::clamp(precision_bits, 5, 15);

    std::vector<double> rc(n);
    lpc_to_reflection(coeffs, rc);

    constexpr double kHalfPi = 3.14159265358979323846 / 2.0;
    const double scale_max =
        static_cast<double>((1u << (precision_bits - 1)) - 1u);
    for (std::size_t i = 0; i < n; ++i) {
        const double k = std::clamp(rc[i], -1.0, 1.0);
        const double j = flakepp::detmath::asin(k) / kHalfPi;
        const double js = std::clamp(j * scale_max, -scale_max, scale_max);
        const int jq = static_cast<int>(std::lround(js));
        const double jd = static_cast<double>(jq) / scale_max;
        rc[i] = flakepp::detmath::sin(jd * kHalfPi);
    }

    std::vector<double> c_quant(n);
    reflection_to_lpc(rc, c_quant);

    double max_abs = 0.0;
    for (double v : c_quant) {
        const double a = std::abs(v);
        if (a > max_abs) max_abs = a;
    }
    if (!(max_abs > 0.0)) {
        shift = 0;
        for (std::size_t i = 0; i < n; ++i) out[i] = 0;
        return;
    }
    const double limit =
        static_cast<double>((1u << (precision_bits - 1)) - 1u);
    shift = 0;
    while (shift < 15 &&
           max_abs * static_cast<double>(1u << (shift + 1)) <= limit) {
        ++shift;
    }
    const double scale = static_cast<double>(1u << shift);
    for (std::size_t i = 0; i < n; ++i) {
        out[i] = static_cast<i32>(std::lround(c_quant[i] * scale));
    }
}

// ===========================================================================
// PARCOR noise floor (IEEE 1857.2-inspired, adriaromero)
// ===========================================================================
//
// For each reflection coefficient k_j, the LPC stage j "buries"
// about log2(1 / (1 - k_j^2)) bits of the input signal under
// prediction noise. Summing over stages gives the number of LSBs
// that can be safely zeroed before zeroing becomes audible. This
// is the LSB_data.m formula, without the per-stage +0.5 safety
// bias (variance provides the second half of the bound).
int estimate_parcor_noise_floor(std::span<const double> reflection,
                                 int max_bits) {
    if (max_bits <= 0) return 0;
    double sum = 0.0;
    for (double k : reflection) {
        // Clamp away from ±1 to avoid log2(0) / infinity.
        const double kc = std::clamp(k, -0.999, 0.999);
        const double denom = 1.0 - kc * kc;
        if (denom <= 1e-6) continue;
        const double term = flakepp::detmath::log2(1.0 / denom);
        sum += std::min(term, 8.0);
        if (sum >= static_cast<double>(max_bits)) return max_bits;
    }
    return static_cast<int>(std::floor(sum));
}

int compute_parcor_noise_floor(std::span<const i32> coeffs, int shift) {
    if (coeffs.empty()) return 0;
    const int s = shift > 0 ? shift : 0;
    const double scale = static_cast<double>(1u << s);
    std::vector<double> c(coeffs.size());
    for (std::size_t i = 0; i < coeffs.size(); ++i) {
        c[i] = static_cast<double>(coeffs[i]) / scale;
    }
    std::vector<double> rc(coeffs.size(), 0.0);
    lpc_to_reflection(c, rc);
    return estimate_parcor_noise_floor(rc);
}

// ---------------------------------------------------------------------------
// quantize_coeffs
// ---------------------------------------------------------------------------

void quantize_coeffs(std::span<const double> coeffs,
                     std::span<i32> out,
                     int precision_bits,
                     int& shift) {
    const std::size_t n = coeffs.size();
    if (n == 0 || out.size() < n || precision_bits <= 0) {
        shift = 0;
        for (std::size_t i = 0; i < n && i < out.size(); ++i) out[i] = 0;
        return;
    }
    // RFC 9639 §9.2.6: usable precision is 5..15.
    precision_bits = std::clamp(precision_bits, 5, 15);

    double max_abs = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double a = std::abs(coeffs[i]);
        if (a > max_abs) max_abs = a;
    }

    if (!(max_abs > 0.0)) {
        shift = 0;
        std::fill(out.begin(),
                  out.begin() + static_cast<std::ptrdiff_t>(n), 0);
        return;
    }

    const double limit =
        static_cast<double>((1u << (precision_bits - 1)) - 1u);
    shift = 0;
    while (shift < 15 &&
           max_abs * static_cast<double>(1u << (shift + 1)) <= limit) {
        ++shift;
    }

    // Error feedback: each coefficient's rounding error is carried into
    // the next, reducing quantization noise vs. rounding each independently.
    const double scale = static_cast<double>(1u << shift);
    const double qmin = static_cast<double>(-(1ll << (precision_bits - 1)));
    const double qmax = static_cast<double>((1ll << (precision_bits - 1)) - 1);
    double error = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double v = coeffs[i] * scale + error;
        const double q = std::round(std::clamp(v, qmin, qmax));
        error = v - q;
        out[i] = static_cast<i32>(q);
    }
}


// Stochastic coefficient quantization (QAT-inspired).
//
// Adds uniform jitter in [-base_noise/2, +base_noise/2] to each scaled
// coefficient before rounding. Unlike deterministic error feedback,
// this spreads quantization noise across all coefficients uniformly
// instead of accumulating it onto the last one. Decoder-side identical:
// the FLAC stream stores i32 coefficients, not the original doubles.
void quantize_coeffs_stochastic(std::span<const double> coeffs,
                                 std::span<i32> out,
                                 int precision_bits,
                                 int& shift,
                                 double base_noise,
                                 unsigned seed) {
    const std::size_t n = coeffs.size();
    if (n == 0 || out.size() < n || precision_bits <= 0) {
        shift = 0;
        for (std::size_t i = 0; i < n && i < out.size(); ++i) out[i] = 0;
        return;
    }
    precision_bits = std::clamp(precision_bits, 5, 15);
    double max_abs = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double a = std::abs(coeffs[i]);
        if (a > max_abs) max_abs = a;
    }
    if (!(max_abs > 0.0)) {
        shift = 0;
        std::fill(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(n), 0);
        return;
    }
    const double limit = static_cast<double>((1u << (precision_bits - 1)) - 1u);
    shift = 0;
    while (shift < 15 &&
           max_abs * static_cast<double>(1u << (shift + 1)) <= limit) {
        ++shift;
    }
    const double scale = static_cast<double>(1u << shift);
    const double qmin = static_cast<double>(-(1ll << (precision_bits - 1)));
    const double qmax = static_cast<double>((1ll << (precision_bits - 1)) - 1);
    std::minstd_rand rng(seed);
    constexpr double kRngMax =
        static_cast<double>(std::minstd_rand::max());
    for (std::size_t i = 0; i < n; ++i) {
        const double u = static_cast<double>(rng()) / kRngMax;
        const double jitter = (u - 0.5) * base_noise;
        const double v = coeffs[i] * scale + jitter;
        out[i] = static_cast<i32>(std::round(std::clamp(v, qmin, qmax)));
    }
}

// Bonk-inspired tap-weighted rounding. Step for coefficient
// i is sqrt(i+1) times the uniform grid — later taps get
// coarser precision. Weight is baked into the stored i32
// value; decoder reconstructs the same integer.
void quantize_coeffs_tap(std::span<const double> coeffs,
                          std::span<i32> out,
                          int precision_bits,
                          int& shift) {
    const std::size_t n = coeffs.size();
    if (n == 0 || out.size() < n || precision_bits <= 0) {
        shift = 0;
        for (std::size_t i = 0; i < n && i < out.size(); ++i) out[i] = 0;
        return;
    }
    precision_bits = std::clamp(precision_bits, 5, 15);
    double max_abs = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double a = std::abs(coeffs[i]);
        if (a > max_abs) max_abs = a;
    }
    if (!(max_abs > 0.0)) {
        shift = 0;
        std::fill(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(n), 0);
        return;
    }
    const double limit =
        static_cast<double>((1u << (precision_bits - 1)) - 1u);
    shift = 0;
    while (shift < 15 &&
           max_abs * static_cast<double>(1u << (shift + 1)) <= limit) {
        ++shift;
    }
    const double scale = static_cast<double>(1u << shift);
    const double qmin = static_cast<double>(-(1ll << (precision_bits - 1)));
    const double qmax = static_cast<double>((1ll << (precision_bits - 1)) - 1);
    for (std::size_t i = 0; i < n; ++i) {
        // std::sqrt is IEEE-754 correctly rounded -> deterministic across
// platforms; no detmath wrapper needed (unlike sin/cos/log).
const double w = std::sqrt(static_cast<double>(i + 1));
        const double v = coeffs[i] * scale / w;
        out[i] = static_cast<i32>(
            std::round(std::clamp(v, qmin, qmax)));
    }
}
// ---------------------------------------------------------------------------
// rank_candidates
// ---------------------------------------------------------------------------

std::vector<LpcCandidate> rank_candidates(std::span<const i32> samples,
                                          const SearchConfig& cfg) {
    std::vector<LpcCandidate> result;

    const std::size_t n = samples.size();
    if (n < 32 || cfg.max_order < cfg.min_order) return result;

    const int bps = cfg.bits_per_sample > 0
        ? cfg.bits_per_sample : 16;
    const auto hint = analysis::predict_subframe_type(samples, bps);
    if (hint == analysis::SubframeHint::Constant ||
        hint == analysis::SubframeHint::Verbatim) {
        return result;
    }

    // Extended LPC order (up to 16) is allowed on 16-bit input
    // when the caller opts in (SearchConfig::allow_high_lpc_order);
    // the encoder enables this at effort >= 10. RFC 9639 permits
    // up to 32, but numerical stability in Levinson-Durbin caps
    // the practical bound at 16.
    int order_cap = (cfg.bits_per_sample <= 17)
        ? flac::max_lpc_order_16bit
        : flac::max_lpc_order_24bit;
    if (cfg.allow_high_lpc_order && cfg.bits_per_sample <= 17) {
        order_cap = flac::max_lpc_order_16bit_high;
    }
    const int min_order = std::max(1, cfg.min_order);
    const int max_order = std::min<int>(
        cfg.max_order,
        std::min<int>(order_cap, static_cast<int>(n) - 1));

    if (max_order < min_order) return result;

    struct AutocEntry { std::vector<double> data; };
    std::vector<AutocEntry> autocorrs;

    // Build the set of windows to try. None is always the base
    // case; use_windows adds the two classical tapers; window
    // adds a specific taper (deduped against the use_windows set,
    // so --windows --lpc-window tukey50 produces no duplicate).
    std::vector<Window> windows_to_try = { Window::None };
    if (cfg.use_windows) {
        windows_to_try.push_back(Window::Tukey50);
        windows_to_try.push_back(Window::Hann);
    }
    if (cfg.window != Window::None &&
        std::find(windows_to_try.begin(), windows_to_try.end(),
                  cfg.window) == windows_to_try.end()) {
        windows_to_try.push_back(cfg.window);
    }
    autocorrs.reserve(windows_to_try.size());

    auto push_autoc = [&](Window kind) {
        AutocEntry e;
        e.data.resize(static_cast<std::size_t>(max_order) + 1, 0.0);
        windowed_autocorrelation(samples, e.data, max_order, kind);
        if (cfg.ridge > 0.0) e.data[0] += cfg.ridge;
        if (e.data[0] > 0.0) autocorrs.push_back(std::move(e));
    };
    for (Window w : windows_to_try) {
        push_autoc(w);
    }
    if (autocorrs.empty()) return result;

    const double inv_n = 1.0 / static_cast<double>(n);

    struct Scored {
        int order;
        double error;
        double bps;
        std::size_t window_idx;
    };
    std::vector<Scored> scored;
    scored.reserve(
        static_cast<std::size_t>(max_order - min_order + 1) *
        autocorrs.size());

    auto coeffs_d = scratch_coeffs_d(
        static_cast<std::size_t>(max_order));

    for (std::size_t wi = 0; wi < autocorrs.size(); ++wi) {
        const auto& autoc_w = autocorrs[wi].data;
        for (int ord = min_order; ord <= max_order; ++ord) {
            std::fill(coeffs_d.begin(),
                      coeffs_d.begin() + static_cast<std::ptrdiff_t>(ord),
                      0.0);
            const double err = levinson_durbin(autoc_w, coeffs_d, ord);
            if (!(err > 0.0)) continue;
            const double bps_v = gaussian_bits_per_sample(err, inv_n);
            scored.push_back({ord, err, bps_v, wi});
        }
    }

    if (scored.empty()) return result;

    std::sort(scored.begin(), scored.end(),
              [](const Scored& a, const Scored& b) noexcept {
                  if (a.bps != b.bps) return a.bps < b.bps;
if (a.window_idx != b.window_idx) return a.window_idx < b.window_idx;
return a.order < b.order;
              });

    int take = cfg.max_candidates;
    // Adaptive order trims the candidate list to 3, but an
    // explicit exhaustive / patience request must override the
    // trim: without this guard, presets like "best"
    // (exhaustive=true) silently evaluated only 3 candidates
    // even though max_candidates was 32.
    if (cfg.adaptive_order && !cfg.exhaustive && !cfg.patience) {
        if (scored.size() > 3) {
            scored.resize(3);
        }
    }
    if (cfg.exhaustive) take = static_cast<int>(scored.size());
    take = std::clamp(take, 1, static_cast<int>(scored.size()));

    auto residual = scratch_residual(n);
    for (int i = 0; i < take; ++i) {
        const auto& sc = scored[static_cast<std::size_t>(i)];
        const int ord = sc.order;
        const auto& autoc_w = autocorrs[sc.window_idx].data;
        const int prec = cfg.precision_bits > 0
            ? std::min(cfg.precision_bits,
                       qlp_precision_for(samples.size(),
                                         cfg.bits_per_sample))
            : qlp_precision_for(samples.size(), cfg.bits_per_sample);
        auto ec = evaluate_lpc_candidate(
            samples, autoc_w, ord, prec, cfg.bits_per_sample,
            coeffs_d, residual,
            /*use_parcor=*/cfg.use_parcor_quant,
            /*use_stochastic=*/cfg.use_stochastic_coeff_quant,
            cfg.stochastic_base_noise, cfg.stochastic_seed,
            cfg.use_tap_quant,
            cfg.rice_estimator);
        if (!ec.valid) continue;

        LpcCandidate cand;
        cand.order = ord;
        cand.coeffs = std::move(ec.lpc.coeffs);
        cand.shift = ec.lpc.shift;
        cand.error = ec.error;
        cand.precision = ec.lpc.precision;
        cand.estimated_bits = ec.lpc.residual_bits;
        cand.rank_cost = ec.total_cost;
        if (cfg.use_dds) {
            cand.autoc = autoc_w;
        }
        {
            const int g = analysis::fit_adaptive_gain(residual, 6);
            if (g > 0 && cand.rank_cost > static_cast<u64>(g)) {
                cand.rank_cost -= static_cast<u64>(g);
            }
        }
        result.push_back(std::move(cand));
    }

    for (int ford = 1; ford <= std::min(4, max_order); ++ford) {
        LpcCandidate cand;
        cand.order = ford;
        cand.is_fixed = true;
        cand.precision = 0;
        cand.coeffs.clear();
        cand.shift = 0;
        cand.error = 0.0;
        for (std::size_t i = static_cast<std::size_t>(ford);
             i < n; ++i) {
            const i64 pred = fixed_predictor(samples, i, ford);
            residual[i] = static_cast<i32>(
                static_cast<i64>(samples[i]) - pred);
        }
        for (std::size_t i = 0;
             i < static_cast<std::size_t>(ford); ++i) {
            residual[i] = 0;
        }
        const int rp = entropy::find_rice_param_histogram(residual);
        cand.estimated_bits = entropy::rice_cost_exact(residual, rp);
        cand.rank_cost = 8ull
            + static_cast<u64>(ford) *
              static_cast<u64>(cfg.bits_per_sample > 0
                                   ? cfg.bits_per_sample : 16)
            + cand.estimated_bits;
        result.push_back(std::move(cand));
    }

    for (std::size_t fi = 0; fi < kFirPresets.size(); ++fi) {
        const int ord = kFirOrders[fi];
        if (ord > max_order) continue;
        LpcCandidate cand;
        cand.order = ord;
        cand.shift = kFirShifts[fi];
        cand.precision = 5;
        cand.coeffs.assign(kFirPresets[fi].begin(),
                           kFirPresets[fi].begin() + ord);
        cand.error = 0.0;
        compute_residual(samples, cand.coeffs, cand.shift, residual);
        const int rp = entropy::find_rice_param_histogram(residual);
        cand.estimated_bits = entropy::rice_cost_exact(residual, rp);
        cand.rank_cost = lpc_subframe_cost(ord, 5,
            cfg.bits_per_sample, cand.estimated_bits);
        result.push_back(std::move(cand));
    }

    return result;
}
// ---------------------------------------------------------------------------
// qlp_precision_for
// ---------------------------------------------------------------------------

int qlp_precision_for(std::size_t block_size, int bits_per_sample) {
    constexpr int kMin = 5;
    constexpr int kMax = 15;
    const int bs = static_cast<int>(block_size);

    int p;
    if (bits_per_sample < 16) {
        p = std::max(kMin, 2 + bits_per_sample / 2);
    } else if (bits_per_sample == 16) {
        if      (bs <= 192)  p = 7;
        else if (bs <= 384)  p = 8;
        else if (bs <= 576)  p = 9;
        else if (bs <= 1152) p = 10;
        else if (bs <= 2304) p = 11;
        else if (bs <= 4608) p = 12;
        else                 p = 13;
    } else {
        if      (bs <= 384)  p = kMax - 2;
        else if (bs <= 1152) p = kMax - 1;
        else                 p = kMax;
    }
    return std::clamp(p, kMin, kMax);
}

// ---------------------------------------------------------------------------
// lpc_order_for_effort
// ---------------------------------------------------------------------------

LpcOrderCap lpc_order_cap_for(int bits_per_sample,
                               int effort) noexcept {
    LpcOrderCap c;
    c.max_order = flac::max_lpc_order_16bit;
    if (bits_per_sample > 16) {
        c.max_order = flac::max_lpc_order_24bit;
    } else if (effort >= 10) {
        c.max_order = flac::max_lpc_order_16bit_high;
        c.allow_high = true;
    }
    return c;
}

int lpc_order_for_effort(int effort) {
    if (effort <= 3) return 4;
    if (effort <= 4) return 8;
    // Tuned for flac -5 parity (WaxFlow reference):
    // a 10th-order predictor with 8 candidates beats
    // libFLAC's default -5 search on real-world audio.
    if (effort <= 6) return 10;
    if (effort <= 9) return 12;
    return 16;
}

// ---------------------------------------------------------------------------
// find_best_lpc_heuristic
// ---------------------------------------------------------------------------

static LpcResult find_best_lpc_heuristic(
    std::span<const i32> samples, const SearchConfig& cfg) {
    LpcResult res;

    if (samples.size() < 32) {
        res.order = 0;
        return res;
    }

    {
        const double entropy =
            flakepp::entropy::estimate_bits_per_sample(samples);
        const double adaptive =
            flakepp::entropy::estimate_bits_adaptive(samples);
        const double gaussian =
            flakepp::entropy::estimate_gaussian_bits_per_sample(samples);
        double max_val = 0.0;
        for (i32 s : samples) {
            const double a = s < 0 ? -static_cast<double>(s)
                                   :  static_cast<double>(s);
            if (a > max_val) max_val = a;
        }
        const double raw_bits = (max_val > 0.0)
            ? flakepp::detmath::log2(max_val) + 1.0 : 1.0;
        if (raw_bits > 4.0 &&
            (entropy > raw_bits - 1.5 ||
             adaptive > raw_bits - 1.5 ||
             gaussian > raw_bits - 1.5)) {
            res.order = 0;
            return res;
        }
    }

    auto candidates = rank_candidates(samples, cfg);
    if (candidates.empty()) {
        res.order = 0;
        return res;
    }

    // Sort by rank_cost *before* applying cfg.max_candidates.
    // rank_candidates() appends fixed and FIR candidates after
    // LPC ones; without sorting, a small max_candidates would
    // never look at the fixed/FIR candidates and could miss
    // the cheapest predictor on transient blocks.
    std::sort(candidates.begin(), candidates.end(),
              [](const LpcCandidate& a, const LpcCandidate& b) {
                  if (a.rank_cost != b.rank_cost) return a.rank_cost < b.rank_cost;
if (a.is_fixed != b.is_fixed) return a.is_fixed < b.is_fixed;
return a.order < b.order;
              });

    const LpcCandidate* best = &candidates.front();
    u64 best_rank = best->rank_cost;

    const int limit = cfg.patience
                        ? static_cast<int>(candidates.size())
                        : std::min<int>(
                              cfg.max_candidates,
                              static_cast<int>(candidates.size()));

    for (int i = 1; i < limit; ++i) {
        if (candidates[static_cast<std::size_t>(i)].rank_cost
                < best_rank) {
            best = &candidates[static_cast<std::size_t>(i)];
            best_rank = best->rank_cost;
        }
    }

    {
        const int sb = (cfg.bits_per_sample > 0)
            ? cfg.bits_per_sample : 16;
        const u64 verbatim =
            verbatim_subframe_cost(samples.size(), sb);
        if (best_rank >= verbatim) {
            res.order = 0;
            return res;
        }
    }

    if (cfg.max_residual_bits > 0 &&
        best->estimated_bits > static_cast<u64>(cfg.max_residual_bits) *
                    static_cast<u64>(samples.size())) {
        res.order = 0;
        return res;
    }

    res.order = best->order;
    res.coeffs = best->coeffs;
    res.shift = best->shift;
    res.precision = best->precision;
    res.residual_bits = best->estimated_bits;
    res.is_fixed = best->is_fixed;
    res.autoc = best->autoc;
    return res;
}

// ---------------------------------------------------------------------------
// estimate_channel_bits_with_lpc
// ---------------------------------------------------------------------------

u64 estimate_channel_bits_with_lpc(std::span<const i32> channel, int bits,
                                    const SearchConfig& cfg_in,
                                    LpcResult* out) {
    SearchConfig cfg = cfg_in;
    cfg.bits_per_sample = bits;
    if (out) { out->order = 0; out->coeffs.clear(); }
    if (channel.empty()) return 0;
    if (flakepp::is_constant(channel)) return static_cast<u64>(bits + 8);

    LpcResult lpc_res = find_best_lpc(channel, cfg);
    u64 bits_est;
    if (lpc_res.order == 0) {
        bits_est = verbatim_subframe_cost(channel.size(), bits);
    } else if (lpc_res.is_fixed) {
        bits_est = 8ull
            + static_cast<u64>(lpc_res.order) *
              static_cast<u64>(bits)
            + lpc_res.residual_bits;
    } else {
        bits_est = lpc_subframe_cost(lpc_res.order, lpc_res.precision,
                                     bits, lpc_res.residual_bits);
    }
    if (out) *out = std::move(lpc_res);
    return bits_est;
}

u64 estimate_channel_bits(std::span<const i32> channel, int bits,
                          const SearchConfig& cfg) {
    return estimate_channel_bits_with_lpc(channel, bits, cfg, nullptr);
}

// ---------------------------------------------------------------------------
// fixed_predictor
// ---------------------------------------------------------------------------

i64 fixed_predictor(std::span<const i32> samples,
                     std::size_t i, int order) noexcept {
    switch (order) {
        case 0: return 0;
        case 1: return static_cast<i64>(samples[i - 1]);
        case 2: return 2 * static_cast<i64>(samples[i - 1])
                     - static_cast<i64>(samples[i - 2]);
        case 3: return 3 * static_cast<i64>(samples[i - 1])
                     - 3 * static_cast<i64>(samples[i - 2])
                     + static_cast<i64>(samples[i - 3]);
        case 4: return 4 * static_cast<i64>(samples[i - 1])
                     - 6 * static_cast<i64>(samples[i - 2])
                     + 4 * static_cast<i64>(samples[i - 3])
                     - static_cast<i64>(samples[i - 4]);
        default: return 0;
    }
}

// ===========================================================================
// SAC-inspired subframe cost model.
// ===========================================================================

u64 lpc_subframe_cost(int order, int precision, int sample_bits,
                       u64 residual_bits) {
    if (order <= 0) return residual_bits;
    constexpr u64 kHeader = 8 + 4 + 5;
    const u64 coeffs = static_cast<u64>(order) *
                       static_cast<u64>(precision > 0 ? precision : 15);
    const u64 warmup = static_cast<u64>(order) *
                       static_cast<u64>(sample_bits > 0 ? sample_bits : 16);
    return kHeader + coeffs + warmup + residual_bits;
}

u64 verbatim_subframe_cost(std::size_t n, int sample_bits) {
    constexpr u64 kHeader = 8;
    return kHeader + static_cast<u64>(n) *
                     static_cast<u64>(sample_bits > 0 ? sample_bits : 16);
}

u64 constant_subframe_cost(int sample_bits) {
    constexpr u64 kHeader = 8;
    return kHeader + static_cast<u64>(sample_bits > 0 ? sample_bits : 16);
}

// ===========================================================================
// find_best_lpc
// ===========================================================================

LpcResult find_best_lpc(std::span<const i32> samples,
                        const SearchConfig& cfg) {
    if (cfg.use_dds && cfg.dds.max_iterations > 0) {
        return find_best_lpc_dds(samples, cfg, cfg.dds);
    }
    return find_best_lpc_heuristic(samples, cfg);
}

// ===========================================================================
// DDS search
// ===========================================================================

LpcResult find_best_lpc_dds(std::span<const i32> samples,
                             const SearchConfig& cfg,
                             const DdsConfig& dds) {
    if (dds.max_iterations <= 0) {
        return find_best_lpc_heuristic(samples, cfg);
    }
    if (samples.size() < 32) {
        LpcResult res;
        res.order = 0;
        return res;
    }

    LpcResult best = find_best_lpc_heuristic(samples, cfg);
    if (best.order == 0) return best;

    const int sample_bits = cfg.bits_per_sample > 0
                                ? cfg.bits_per_sample : 16;
    const int prec_cap = std::clamp(cfg.precision_bits, 5, 15);
    // honour the same bit-depth cap as rank_candidates.
    const int order_cap = (cfg.bits_per_sample <= 17)
        ? (cfg.allow_high_lpc_order ? flac::max_lpc_order_16bit_high
                                    : flac::max_lpc_order_16bit)
        : flac::max_lpc_order_24bit;
    const int max_order = std::min<int>(
        std::min<int>(std::max({best.order, cfg.max_order, 1}),
                      order_cap),
        static_cast<int>(samples.size()) - 1);
    const int min_order = std::max(1, cfg.min_order);
    if (max_order < min_order) return best;

    // Reuse the winning candidate's cached autocorrelation (filled by
    // rank_candidates when cfg.use_dds is on); recompute only when it is
    // missing (fixed / FIR winner) or too short (cfg.max_order above the
    // heuristic's clamp).
    std::span<double> autoc;
    if (best.autoc.size() >= static_cast<std::size_t>(max_order) + 1) {
        autoc = std::span<double>(best.autoc).first(
            static_cast<std::size_t>(max_order) + 1);
    } else {
        autoc = scratch_autoc(static_cast<std::size_t>(max_order) + 1);
        windowed_autocorrelation(samples, autoc, max_order, cfg.window);
        if (cfg.ridge > 0.0) autoc[0] += cfg.ridge;
    }
    if (!(autoc[0] > 0.0)) return best;

    auto residual = scratch_residual(samples.size());
    auto coeffs_d = scratch_coeffs_d(static_cast<std::size_t>(max_order));

    auto eval = [&](int ord, int prec) -> std::pair<u64, LpcResult> {
        if (ord < min_order || ord > max_order ||
            prec < 5 || prec > prec_cap) {
            return { std::numeric_limits<u64>::max(), LpcResult{} };
        }
        auto ec = evaluate_lpc_candidate(
            samples, autoc, ord, prec, sample_bits, coeffs_d, residual,
            cfg.use_parcor_quant, cfg.use_stochastic_coeff_quant,
            cfg.stochastic_base_noise, cfg.stochastic_seed,
            cfg.use_tap_quant,
            cfg.rice_estimator);
        if (!ec.valid) {
            return { std::numeric_limits<u64>::max(), LpcResult{} };
        }
        return { ec.total_cost, std::move(ec.lpc) };
    };

    struct Pt { int order; int precision; };
    Pt cur { best.order,
             std::clamp(best.precision > 0 ? best.precision : 12,
                        5, prec_cap) };
    auto [cur_cost, cur_res] = eval(cur.order, cur.precision);
    if (cur_cost == std::numeric_limits<u64>::max()) return best;
    best = std::move(cur_res);

    std::mt19937 rng(dds.seed);
    std::uniform_real_distribution<double> unif(-1.0, 1.0);

    const int order_range = std::max(1, max_order - min_order);
    const int prec_range = 10;

    for (int it = 0; it < dds.max_iterations; ++it) {
        const double step = 0.25 *
            (1.0 - static_cast<double>(it) /
                   static_cast<double>(dds.max_iterations));
        int new_order = static_cast<int>(std::round(
            cur.order + step * order_range * unif(rng)));
        int new_prec = static_cast<int>(std::round(
            cur.precision + step * prec_range * unif(rng)));
        new_order = std::clamp(new_order, min_order, max_order);
        new_prec = std::clamp(new_prec, 5, prec_cap);
        if (new_order == cur.order && new_prec == cur.precision) continue;

        auto [cost, res] = eval(new_order, new_prec);
        if (cost == std::numeric_limits<u64>::max()) continue;
        if (cost < cur_cost) {
            cur_cost = cost;
            cur = { new_order, new_prec };
            best = std::move(res);
        }
    }
    if (cfg.max_residual_bits > 0 &&
        best.residual_bits > static_cast<u64>(cfg.max_residual_bits) *
                static_cast<u64>(samples.size())) {
        best.order = 0;
        best.coeffs.clear();
        best.residual_bits = 0;
    }
    return best;
}
} // namespace flakepp::lpc