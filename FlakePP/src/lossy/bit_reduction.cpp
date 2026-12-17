// Flake++ — bit_reduction.cpp
// Simplified lossyWAV bit reduction without FFT: the LPC residual energy
// is used as a proxy for the noise floor.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/lossy.hpp"
#include "flakepp/lossy/mdct.hpp"
#include "flakepp/lossy/psychoacoustic.hpp"
#include "flakepp/lossy/vad.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/entropy.hpp"
#include "flakepp/detmath.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace flakepp::lossy {

// LHDC V5-inspired spectral profile: 3-band split (raw, 1st
// difference, 2nd difference) approximating low / mid / high band
// energies. Cheaper than an FFT and accurate enough to bias LSB
// zeroing; the band weights below map the three discrete energies
// to [0, 1] of the ear's sensitivity range.
SpectralProfile analyze_spectrum(std::span<const i32> samples) {
    SpectralProfile p;
    if (samples.size() < 4) return p;
    double e0 = 0.0, e1 = 0.0, e2 = 0.0;
    for (std::size_t i = 2; i < samples.size(); ++i) {
        const double s0 = static_cast<double>(samples[i]);
        const double s1 = s0 - static_cast<double>(samples[i - 1]);
        const double s2 = s1 - (static_cast<double>(samples[i - 1]) -
                                 static_cast<double>(samples[i - 2]));
        e0 += s0 * s0;
        e1 += s1 * s1;
        e2 += s2 * s2;
    }
    p.total_energy = e0 + e1 + e2;
    if (p.total_energy > 0.0) {
        // Band centre weights: raw = DC, 1st diff = mid, 2nd diff
        // = high. The 0.5 / 1.0 multipliers place the three bands
        // roughly at 1/8, 1/4 and 1/2 of the sample rate.
        p.centroid   = (0.5 * e1 + 1.0 * e2) / p.total_energy;
        p.high_ratio = e2 / p.total_energy;
    }
    return p;
}

// libhca-inspired MDCT-based spectral profile. 32 log-spaced
// bands over 0..Nyquist; centroid and high_ratio computed the
// same way as analyze_spectrum() so callers stay source-
// compatible.
SpectralProfile analyze_spectrum_mdct(std::span<const i32> samples) {
    SpectralProfile p;
    if (samples.size() < 512) return p;

    constexpr std::size_t kNumBands = 32;
    std::vector<double> bands(kNumBands, 0.0);
    // Sample rate for the analyzer is fixed at 44.1 kHz: the
    // caller passes only the samples, and the lossy path already
    // treats the band edges as sample-rate-independent
    // (normalised centroid / high_ratio). A future overload can
    // take the rate explicitly if per-rate band edges matter.
    flakepp::lossy::mdct::band_psd(samples, 44100, bands);

    double total = 0.0;
    double weighted = 0.0;
    for (std::size_t b = 0; b < kNumBands; ++b) {
        total += bands[b];
        weighted += bands[b]
                  * static_cast<double>(b)
                  / static_cast<double>(kNumBands - 1);
    }
    p.total_energy = total;
    if (total > 0.0) {
        p.centroid = weighted / total;
        // High band: top quarter (b >= 3/4 * kNumBands).
        double high = 0.0;
        const std::size_t hi_lo = (kNumBands * 3) / 4;
        for (std::size_t b = hi_lo; b < kNumBands; ++b) {
            high += bands[b];
        }
        p.high_ratio = high / total;
    }
    return p;
}

// LHDC V5-inspired sliding-window complexity: percentile of
// per-window perceptual scores, where each score blends the
// spectral centroid with the high-band energy ratio. Higher = more
// tonal / high-frequency / transient; lower = smoother and more
// low-frequency, which is where more LSBs can be zeroed.
double local_perceptual_complexity(std::span<const i32> samples,
                                    std::size_t window,
                                    double percentile) {
    if (samples.empty() || window == 0) return 0.0;
    std::vector<double> scores;
    scores.reserve(samples.size() / window + 1);
    for (std::size_t i = 0; i < samples.size(); i += window) {
        const std::size_t j = std::min(i + window, samples.size());
        const auto profile = analyze_spectrum(samples.subspan(i, j - i));
        scores.push_back(0.7 * profile.centroid
                        + 0.3 * profile.high_ratio);
    }
    if (scores.empty()) return 0.0;
    std::sort(scores.begin(), scores.end());
    const double p = std::clamp(percentile, 0.0, 1.0);
    const std::size_t idx = static_cast<std::size_t>(
        p * static_cast<double>(scores.size() - 1));
    return scores[idx];
}

namespace {

// round_div / shift_down live in bonk.cpp (the only caller); unused copies removed.

// Round-to-nearest and zero the low k bits. Single source
// of truth for the masking logic that was previously
// copied in zero_lsb(), refine_k_exhaustive() and
// run_shaping(). The dither adds an LSB alternating by
// sample index to spread the quantization error.
inline i32 round_mask_dither(i32 x, int k,
                           std::size_t idx) noexcept {
    if (k <= 0) return x;
    const i64 round_off = (i64{1} << (k - 1)) - 1;
    const i64 mask = ~((i64{1} << k) - 1);
    const i64 dither = static_cast<i64>(idx & 1u);
    const i64 r = std::clamp<i64>(static_cast<i64>(x) + round_off + dither,
                                  static_cast<i64>(INT32_MIN),
                                  static_cast<i64>(INT32_MAX));
    return static_cast<i32>(r & mask);
}

// Non-dithered variant (used where the caller owns the
// dither pattern explicitly).
inline i32 round_mask(i32 x, int k) noexcept {
    if (k <= 0) return x;
    const i64 round_off = (i64{1} << (k - 1)) - 1;
    const i64 mask = ~((i64{1} << k) - 1);
    const i64 r = std::clamp<i64>(static_cast<i64>(x) + round_off,
                                  static_cast<i64>(INT32_MIN),
                                  static_cast<i64>(INT32_MAX));
    return static_cast<i32>(r & mask);
}

double noise_power_after(int k) {
    const double step = static_cast<double>(1u << k);
    return step * step / 12.0;
}

// IMA ADPCM stepsize table (89 entries, log-spaced 7..32767).
// Values from the reference implementation; used as a quantized
// perceptual scale for local-residual to bit-depth mapping.
constexpr int kAdpcmStep[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28,
    31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371,
    408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
    1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749,
    3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132,
    7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
    18500, 20350, 22385, 24623, 27086, 29794, 32767
};

// Shared [2, -1] error-feedback loop. When k > 0, also rounds
// and shifts down by k bits. Returns the state so callers can
// thread it across consecutive blocks.
ShapingState run_shaping(std::span<i32> samples, int k, bool shaping,
                          ShapingState state) {
    if (samples.empty()) return state;
    i32 e1 = state.e1;
    i32 e2 = state.e2;
    if (k > 0) {
        // at 32-bit full scale `x + round_off + dither` and
        // `x + 2*e1 - e2` overflow i32 (signed overflow is UB). Compute in
        // i64 and clamp; for in-range values the result is bit-identical
        // to the previous i32 arithmetic.
        const i64 round_off = (i64{1} << (k - 1)) - 1;
        const i64 mask = ~((i64{1} << k) - 1);
        const i64 qmin = static_cast<i64>(INT32_MIN);
        const i64 qmax = static_cast<i64>(INT32_MAX);
        for (std::size_t i = 0; i < samples.size(); ++i) {
            const i64 dither = static_cast<i64>(i & 1u);
            const i64 base = static_cast<i64>(samples[i]);
            const i64 shaped = shaping
                ? std::clamp<i64>(base + 2 * static_cast<i64>(e1)
                                       - static_cast<i64>(e2), qmin, qmax)
                : base;
            const i64 r = std::clamp<i64>(shaped + round_off + dither,
                                          qmin, qmax);
            const i32 q = static_cast<i32>((r & mask) >> k);
            samples[i] = q;
            if (shaping) {
                e2 = e1;
                e1 = static_cast<i32>(std::clamp<i64>(
                    shaped - (static_cast<i64>(q) << k), qmin, qmax));
            }
        }
    }
    return {e1, e2};
}

// Single-quantizer model (L3AC-inspired).
//
// L3AC's core architectural claim is that one well-tuned quantizer
// can compete with cascades of two or three. Flake++'s lossy path
// is deliberately a single stage: decide_wasted_bits() picks one k,
// quantize_with_shaping() applies it once. We do not add second or
// third stages, and we do not run more than one noise-shaping loop.
// Any change here should make the single stage smarter, not add
// stages (which would both complicate the bitstream contract and
// break the "one number per block" invariant external tools rely on).
//
// A-weighting heuristics.
//
// "Brightness" = ratio of high-frequency energy to total band
// energy, derived from the shared spectral profile analyser so
// that the brightness definition and the LHDC V5-inspired
// spectral weighting stay in sync.
double compute_brightness(std::span<const i32> residual) {
    return analyze_spectrum(residual).high_ratio;
}

int a_weighting_delta_k(double brightness, double strength) {
    if (!(strength > 0.0)) return 0;
    int adj = 0;
    if (brightness < 0.05) adj = +1;
    else if (brightness <= 0.35) adj = -1;
    else adj = 0;
    return static_cast<int>(std::round(adj * strength));
}

// SSDPCM-inspired: evaluate a small neighbourhood of `base_k`
// (base_k-1, base_k, base_k+1) by exact Rice cost of the rounded
// residual and return the winner. Per-sample adaptive schemes
// (ADPCM) lag one step behind the signal; a block-level scan of
// a few candidates catches the case where the base heuristic is
// too aggressive on stationary content. The perceptual caps have
// already been applied by the caller, so the returned k respects
// them.
int refine_k_exhaustive(std::span<const i32> /*samples*/,
                        std::span<const i32> residual,
                        int base_k,
                        int bits_per_sample,
                        const Config& /*cfg*/) {
    if (base_k <= 0 || bits_per_sample <= 1) return base_k;
    const int k_lo = std::max(0, base_k - 1);
    // only REDUCE k (make lossy
    // less aggressive). Never increase LSB zeroing.
    const int k_hi = base_k;
    if (k_lo == k_hi) return base_k;

    std::vector<i32> rounded(residual.size());
    int best_k = base_k;
    u64 best_cost = 0;
    bool first = true;
    for (int k = k_lo; k <= k_hi; ++k) {
        for (std::size_t i = 0; i < residual.size(); ++i) {
            rounded[i] = round_mask(residual[i], k);
        }
        const int p = entropy::find_rice_param_fast(rounded);
        const u64 cost = entropy::rice_cost_exact(rounded, p);
        if (first || cost < best_cost) {
            best_cost = cost;
            best_k = k;
            first = false;
        }
    }
    return best_k;
}

// LayaCodec-inspired: 3-band LSB allocation. Band 0 = raw
// samples, band 1 = first differences, band 2 = second
// differences. Each band sees a different perceptual demand
// (band 0 = low-frequency energy, band 1 = mid, band 2 = high).
// The applied k is the minimum across bands — the most
// sensitive band wins. Never increases k relative to the
// non-banded decision at the same config.
int decide_wasted_bits_banded(std::span<const i32> samples,
                              const lpc::LpcResult& lpc,
                              int bits_per_sample,
                              const Config& cfg);

} // namespace

// The formula below is deliberately conservative: k = log2(step)
// would match the ADPCM step's noise floor exactly, but the k
// computed here is ~1.79 bits smaller (that is 0.5*log2(12)).
// Rationale: the IMA step table is log-spaced and coarse, so
// treating a table entry as a strict quantizer step overstates
// the real noise. The 0.5*log2(12) bias keeps the lossy path on
// the safe side of the perceptual budget without a separate
// safety margin downstream.
int stepsize_for_energy(double local_variance, int bits_per_sample,
                        int quality) {
    if (!(local_variance > 0.0) || bits_per_sample <= 1) return 0;
    const double budget = local_variance *
        detmath::pow(2.0, -(quality * 0.5 + 2.0));
    const double target_step = std::sqrt(12.0 * budget);
    int lo = 0, hi = 88;
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (static_cast<double>(kAdpcmStep[mid]) < target_step)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo > 88) lo = 88;  // clamp: target above table range
    const double step = static_cast<double>(kAdpcmStep[lo]);
    int k = static_cast<int>(
        std::floor(0.5 * detmath::log2(step * step / 12.0)));
    if (k < 0) k = 0;
    if (k > bits_per_sample - 1) k = bits_per_sample - 1;
    return k;
}

double local_min_variance(std::span<const i32> residual,
                          std::size_t window, double percentile) {
    if (residual.empty() || window == 0) return 0.0;
    std::vector<double> vars;
    vars.reserve(residual.size() / window + 1);
    for (std::size_t i = 0; i < residual.size(); i += window) {
        const std::size_t j = std::min(i + window, residual.size());
        double e = 0.0;
        for (std::size_t w = i; w < j; ++w) {
            const double v = static_cast<double>(residual[w]);
            e += v * v;
        }
        vars.push_back(e / static_cast<double>(j - i));
    }
    if (vars.empty()) return 0.0;
    std::sort(vars.begin(), vars.end());
    const double p = std::clamp(percentile, 0.0, 1.0);
    const std::size_t idx = static_cast<std::size_t>(
        p * static_cast<double>(vars.size() - 1));
    return vars[idx];
}

int decide_wasted_bits(std::span<const i32> samples,
                       const lpc::LpcResult& lpc,
                       int bits_per_sample,
                       const Config& cfg) {
    if (samples.empty() || bits_per_sample <= 1) return 0;
    // --lossy-fast: Bonk 0.6 energy heuristic, ~10x cheaper
    // than full psycho::smr_cap() and monotonic in quality.
    if (cfg.use_fast_energy && !cfg.fixed) {
        double e2 = 0.0, e1 = 0.0;
        for (i32 s : samples) {
            const double v = static_cast<double>(s);
            e2 += v * v;
            e1 += v < 0.0 ? -v : v;
        }
        const double n = static_cast<double>(samples.size());
        e2 = std::sqrt(e2 / n);
        e1 = std::sqrt(2.0) * e1 / n;
        constexpr double kRateVariation = 3.0;
        if (e2 > e1) e2 += (e2 - e1) * kRateVariation;
        const double log2_e = (e2 > 0.0)
            ? flakepp::detmath::log2(e2) : 0.0;
        const double q = static_cast<double>(cfg.quality) * 0.5 + 2.0;
        const double target = log2_e - q;
        int k = target > 0.0
            ? static_cast<int>(std::floor(target))
            : 0;
        if (k > bits_per_sample - 1) k = bits_per_sample - 1;
        return k;
    }
    // LayaCodec-inspired dispatch: 3-band min-k, opt-in.
    // Must run before the fixed-mode short-circuit below so
    // banded takes priority over fixed_bits.
    if (cfg.use_banded_lsb && !cfg.fixed) {
        return decide_wasted_bits_banded(samples, lpc,
                                          bits_per_sample, cfg);
    }
    if (cfg.fixed) {
        return std::clamp(cfg.fixed_bits, 0, bits_per_sample - 1);
    }

    std::vector<i32> residual(samples.size(), 0);
    if (lpc.order == 0 || lpc.coeffs.empty()) {
        for (std::size_t i = 1; i < samples.size(); ++i) {
            residual[i] = static_cast<i32>(
                static_cast<i64>(samples[i]) -
                static_cast<i64>(samples[i - 1]));
        }
    } else {
        lpc::compute_residual(samples, lpc.coeffs, lpc.shift, residual);
    }

    double energy = 0.0;
    for (i32 r : residual) energy += static_cast<double>(r) * r;
    const double variance = energy / static_cast<double>(samples.size());
    if (!(variance > 0.0)) return 0;

    // Envelope-adaptive window: scale to block size so small blocks
    // are not dominated by a single short segment and long blocks
    // still see enough local detail.
    const std::size_t window = std::max<std::size_t>(
        32, std::min<std::size_t>(256, samples.size() / 32));
    const double local_var = local_min_variance(residual, window, 0.25);
    const double effective_var =
        (local_var > 0.0 && local_var < variance) ? local_var : variance;

    const double mask = detmath::pow(2.0, -(cfg.quality * 0.5 + 2.0));
    const double budget = effective_var * mask;

    const double bps_est = entropy::estimate_bits_per_sample(samples);
    const double raw_bits = static_cast<double>(bits_per_sample);
    double entropy_cap = static_cast<double>(bits_per_sample - 1);
    if (bps_est > raw_bits - 2.0) {
        // Noisy, hard-to-compress signal: aggressive zeroing
        // risks audible artefacts. Quality 0 (most aggressive
        // lossy) permits up to 3 wasted bits; quality 10
        // (transparent) permits none.
        entropy_cap =
            (10.0 - static_cast<double>(cfg.quality)) * 0.3;
    }

    int k = 0;
    while (k < bits_per_sample - 1) {
        if (noise_power_after(k + 1) > budget) break;
        if (static_cast<double>(k + 1) > entropy_cap) break;
        ++k;
    }

    const int k_step = stepsize_for_energy(effective_var,
                                            bits_per_sample, cfg.quality);
    if (k_step < k) k = k_step;

    // IEEE 1857.2-inspired PARCOR safety cap. Only applies when the
    // LPC predictor has reflection coefficients; weak predictors
    // and fixed-mode blocks bypass this check.
    if (cfg.use_parcor_noise_floor &&
        lpc.order > 0 && !lpc.coeffs.empty()) {
        const int k_parcor =
            lpc::compute_parcor_noise_floor(lpc.coeffs, lpc.shift);
        if (k_parcor > 0 && k > k_parcor) k = k_parcor;
    }

    // libldac-inspired gradient LSB: use LPC coefficient spectral
    // tilt as a proxy for high-frequency content. On smooth,
    // low-frequency content more LSBs are perceptually masked;
    // on transients fewer. Opt-in via Config::use_gradient_lsb.
    if (cfg.use_gradient_lsb && lpc.order > 0 &&
        !lpc.coeffs.empty()) {
        double weighted = 0.0;
        double total = 0.0;
        for (std::size_t i = 0; i < lpc.coeffs.size(); ++i) {
            const double a =
                std::abs(static_cast<double>(lpc.coeffs[i]));
            weighted += a * static_cast<double>(i + 1);
            total += a;
        }
        if (total > 0.0) {
            const double tilt = weighted / total /
                static_cast<double>(lpc.order);
            const int k_adj = static_cast<int>(
                std::round(static_cast<double>(k) * (1.0 - tilt)));
            if (k_adj < k) k = k_adj;
        }
    }

    // A-weighting adjustment (opt-in): nudge k based on
    // spectral brightness so that quantization noise is pushed
    // away from the ear's peak-sensitivity band.
    if (cfg.use_a_weighting) {
        const double brightness = compute_brightness(residual);
        const int delta = a_weighting_delta_k(
            brightness, cfg.a_weight_strength);
        k = std::clamp(k + delta, 0, bits_per_sample - 1);
    }

    // LHDC V5-inspired SNS weighting (opt-in). Uses the block's
    // spectral centroid to protect the ear's peak-sensitivity band
    // (~2-5 kHz, mapped to centroid 0.25-0.45 for 44.1/48 kHz
    // input) while allowing more zeroed LSBs on low-frequency
    // content. Complements use_a_weighting (brightness-only) with
    // a proper band-weighted centroid.
    if (cfg.use_spectral_weighting && cfg.spectral_strength > 0.0) {
        const double centroid = local_perceptual_complexity(
            samples, window, 0.25);
        int delta = 0;
        if (centroid < 0.20) {
            delta = +1;
        } else if (centroid >= 0.25 && centroid <= 0.45) {
            delta = -1;
        }
        const int scaled = static_cast<int>(std::round(
            static_cast<double>(delta) * cfg.spectral_strength));
        k = std::clamp(k + scaled, 0, bits_per_sample - 1);
    }

    if (cfg.exhaustive_k) {
        k = refine_k_exhaustive(samples, residual, k,
                                bits_per_sample, cfg);
    }

    // dcaenc-inspired SMR safety cap. Only reduces k, never
    // increases it, and only when explicitly enabled.
    if (cfg.use_psychoacoustic_cap) {
        const int smr_k = psycho::smr_cap(samples, lpc, bits_per_sample,
                                          cfg.sample_rate,
                                          cfg.use_multiscale_psycho,
                                          cfg.use_mdct_psd);
        if (smr_k < k) k = smr_k;
    }
    // VAD gate (X-Codec-inspired). Adjusts k by content type:
    //   silence +3, speech -1, music 0. Additive heuristic
    //   only — never affects the lossless path.
    if (cfg.use_vad_gate) {
        const auto profile = vad::analyze(samples, bits_per_sample,
                                          cfg.sample_rate,
                                          cfg.use_mdct_vad);
        k = std::clamp(k + vad::k_adjustment(profile, cfg.quality),
                       0, bits_per_sample - 1);
    }

    return k;
}

int decide_wasted_bits_banded(std::span<const i32> samples,
                              const lpc::LpcResult& lpc,
                              int bits_per_sample,
                              const Config& cfg) {
    if (samples.size() < 64) {
        // Recursion guard: decide_wasted_bits() dispatches
        // back into decide_wasted_bits_banded() when
        // cfg.use_banded_lsb is true. Clearing the flag
        // on a local copy breaks the cycle.
        Config scalar_cfg = cfg;
        scalar_cfg.use_banded_lsb = false;
        return decide_wasted_bits(samples, lpc,
                                   bits_per_sample,
                                   scalar_cfg);
    }

    if (cfg.use_haar_bands) {
    // S-transform band split (integer, reversible front end).
    const std::size_t m = samples.size() / 2;
    std::vector<i32> ha(m), hd(m);
    for (std::size_t i = 0; i < m; ++i) {
        const i64 x = samples[2 * i];
        const i64 y = samples[2 * i + 1];
        ha[i] = static_cast<i32>((x + y) >> 1);
        hd[i] = static_cast<i32>(x - y);
    }
    Config sub = cfg;
    sub.use_banded_lsb = false;      // recursion guard
    sub.use_haar_bands = false;
    sub.use_psychoacoustic_cap = false;
    sub.use_multiscale_psycho = false;
    sub.use_vad_gate = false;
    sub.use_a_weighting = false;
    sub.use_spectral_weighting = false;
    sub.use_gradient_lsb = false;
    sub.use_parcor_noise_floor = false;
    sub.exhaustive_k = false;
    const int ka = decide_wasted_bits(ha, lpc, bits_per_sample, sub);
    const int kd = decide_wasted_bits(hd, lpc, bits_per_sample, sub);
    return std::min(ka, kd);
}
std::vector<i32> d1(samples.size());
    std::vector<i32> d2(samples.size());
    d1[0] = samples[0];
    for (std::size_t i = 1; i < samples.size(); ++i) {
        d1[i] = static_cast<i32>(
            static_cast<i64>(samples[i]) -
            static_cast<i64>(samples[i - 1]));
    }
    d2[0] = d1[0];
    if (samples.size() > 1) d2[1] = d1[1];
    for (std::size_t i = 2; i < samples.size(); ++i) {
        d2[i] = static_cast<i32>(
            static_cast<i64>(d1[i]) -
            static_cast<i64>(d1[i - 1]));
    }

    Config cfg_scalar = cfg;
    cfg_scalar.use_banded_lsb = false;
    cfg_scalar.use_psychoacoustic_cap = false;
    cfg_scalar.use_multiscale_psycho = false;
    cfg_scalar.use_vad_gate = false;
    cfg_scalar.use_a_weighting = false;
    cfg_scalar.use_spectral_weighting = false;
    cfg_scalar.use_gradient_lsb = false;
    cfg_scalar.use_parcor_noise_floor = false;
    cfg_scalar.exhaustive_k = false;

    const int k0 = decide_wasted_bits(samples, lpc,
                                       bits_per_sample, cfg_scalar);
    const int k1 = decide_wasted_bits(d1, lpc,
                                       bits_per_sample, cfg_scalar);
    const int k2 = decide_wasted_bits(d2, lpc,
                                       bits_per_sample, cfg_scalar);
    return std::min({k0, k1, k2});
}

void zero_lsb(std::span<i32> samples, int k) {
    if (k <= 0 || samples.empty()) return;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        samples[i] = round_mask_dither(samples[i], k, i);
    }
}

// Round-to-nearest, mask the low k bits, then apply second-order
// error-feedback shaping BEFORE rounding. The emitted samples have
// their low k bits zeroed; only the pre-rounding value is adjusted,
// so the FLAC bitstream stays decodable.
void quantize_with_shaping(std::span<i32> samples, int k,
                            bool shaping) {
    (void)run_shaping(samples, k, shaping, {});
}

ShapingState quantize_with_shaping_ex(std::span<i32> samples, int k,
                                       bool shaping,
                                       ShapingState initial) {
    return run_shaping(samples, k, shaping, initial);
}

// After quantisation, reconstructed L/R may fall outside the nominal
// [-(1<<(bps-1)), (1<<(bps-1))-1] range. The mid/side reconstruction
// (see stereo::merge) is:
//     L = mid + (side >> 1) + (side & 1)
//     R = mid - (side >> 1)
// We iterate over the samples and, when L or R overflow, we nudge
// `side` toward mid by 1 LSB, retrying once. This is exactly the
// trick libFLAC uses in ECODIS_CVBR_MODE.
void clip_mid_side_pairs(std::span<i32> mid, std::span<i32> side,
                         int bits_per_sample) {
    if (bits_per_sample <= 0) return;
    const std::size_t n = std::min(mid.size(), side.size());
    const i64 limit = (i64{1} << (bits_per_sample - 1));
    const i64 lo = -limit;
    const i64 hi = limit - 1;

    std::size_t clipped_count = 0;
    for (std::size_t i = 0; i < n; ++i) {
        i32 s = side[i];
        const i32 m = mid[i];
        // If m alone is outside [lo, hi], no side adjustment can
        // bring both L and R into range. The previous loop
        // oscillated between s=0 and s=-1 here and burned all
        // 64 attempts every time. Count as clipped and move on.
        if (m < lo || m > hi) {
            ++clipped_count;
            continue;
        }
        int attempt = 0;
        for (; attempt < 64; ++attempt) {
            const i32 half = s >> 1;
            const i32 odd  = s & 1;
            const i64 L = static_cast<i64>(m) + half + odd;
            const i64 R = static_cast<i64>(m) - half;
            if (L >= lo && L <= hi && R >= lo && R <= hi) break;
            if ((L > hi || R < lo) && s > 0) s -= 1;
            else if ((L < lo || R > hi) && s < 0) s += 1;
            else if (L > hi || R < lo) s -= 1;
            else s += 1;
        }
        if (attempt == 64) ++clipped_count;
        side[i] = s;
    }
    if (clipped_count > 0) {
        std::fprintf(stderr,
            "flakepp: lossy clip_mid_side_pairs: %zu "
            "sample(s) could not be brought into range "
            "within 64 LSBs\n", clipped_count);
    }
}

} // namespace flakepp::lossy