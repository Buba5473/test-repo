// Flake++ — psychoacoustic.cpp
// 24-band Bark-scale SMR cap with spreading function.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/lossy/psychoacoustic.hpp"
#include "flakepp/lossy/mdct.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/detmath.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace flakepp::lossy::psycho {

namespace {

// Classical 24 critical bands of the Bark scale. One band per Bark —
// the physical resolution of the cochlea's filterbank — is enough for
// a *cap* on LSB zeroing.
constexpr int kNumBands = 24;
constexpr double kBandEdgesHz[kNumBands + 1] = {
       0,  100,  200,  300,  400,  510,  630,  770,  920, 1080, 1270,
    1480, 1720, 2000, 2320, 2700, 3150, 3700, 4400, 5300, 6400, 7700,
    9500, 12000, 15500
};

// Schroeder spreading: a masker attenuates slowly upward (-2.5 dB/Bark,
// low-frequency energy masks a wide range above it) and more steeply
// downward (-6.0 dB/Bark). Symmetric -2.5/-1.5 would be physically
// backwards and under-estimate masking, leading to under-zeroing.
double spread_attenuation_db(double dz_bark) {
    if (dz_bark >  8.0 || dz_bark < -8.0) return -100.0;
    return (dz_bark >= 0.0) ? -2.5 * dz_bark : 6.0 * dz_bark;
}

// ISO-226 absolute threshold of hearing, converted from dB SPL to
// digital-sample-squared power. Digital full scale (2^(bps-1)) is
// pinned to 96 dB SPL (standard mapping). Clamped before pow():
// the raw formula reaches ~5300 dB at 48 kHz and overflows.
double ath_power(double f_hz, double full_scale_sq) {
    double f_khz = std::max(0.02, f_hz / 1000.0);
    double db = 3.64 * detmath::pow(f_khz, -0.8)
              - 6.5 * detmath::exp(-0.6 * (f_khz - 3.3) * (f_khz - 3.3))
              + 1e-3 * detmath::pow(f_khz, 4.0);
    db = std::clamp(db, -30.0, 150.0);
    return full_scale_sq * detmath::pow(10.0, (db - 96.0) / 10.0);
}

double band_center_hz(int b) {
    return std::sqrt(kBandEdgesHz[b] * kBandEdgesHz[b + 1]);
}

// Single-scale LPC-based PSD: PSD(w) = sigma^2 / |A(e^{jw})|^2,
// evaluated at 24 band centres — O(bands * order).
void single_scale_psd(std::span<const i32> residual,
                     const lpc::LpcResult& lpc,
                     int sample_rate,
                     double sigma2,
                     double out_bands[kNumBands]) {
    for (int b = 0; b < kNumBands; ++b) {
        const double f = band_center_hz(b);
        const double w = 2.0 * 3.14159265358979323846 * f
                       / static_cast<double>(sample_rate);
        double a_re = 1.0, a_im = 0.0;
        if (lpc.order > 0 && !lpc.coeffs.empty()) {
            const double scale = std::ldexp(1.0, lpc.shift);
            for (int k = 0; k < lpc.order; ++k) {
                const double c =
                    static_cast<double>(lpc.coeffs[k]) / scale;
                const double angle = -w * (k + 1);
                a_re -= c * detmath::cos(angle);
                a_im -= c * detmath::sin(angle);
            }
        }
        out_bands[b] =
            sigma2 / std::max(1e-12, a_re * a_re + a_im * a_im);
    }
}

// EnCodec-inspired: multi-resolution spectral envelope. Evaluates
// the same residual under three predictor resolutions (flat /
// half-order / full-order) and takes the per-band maximum. This
// is the conservative 'worst-case masker' stance, analogous to
// EnCodec's multi-scale discriminator: never underestimate the
// masker at any temporal/spectral resolution. Never changes the
// bitstream; only affects opt-in lossy k decision.
void multiscale_psd(std::span<const i32> residual,
                    const lpc::LpcResult& lpc,
                    int sample_rate,
                    double sigma2,
                    double out_bands[kNumBands]) {
    single_scale_psd(residual, lpc, sample_rate, sigma2, out_bands);

    double flat_psd[kNumBands];
    lpc::LpcResult flat;
    single_scale_psd(residual, flat, sample_rate, sigma2, flat_psd);
    for (int b = 0; b < kNumBands; ++b) {
        if (flat_psd[b] > out_bands[b]) out_bands[b] = flat_psd[b];
    }

    if (lpc.order >= 4) {
        lpc::LpcResult half;
        half.order  = lpc.order / 2;
        half.shift  = lpc.shift;
        half.coeffs.assign(lpc.coeffs.begin(),
                            lpc.coeffs.begin() + half.order);
        double half_psd[kNumBands];
        single_scale_psd(residual, half, sample_rate, sigma2,
                         half_psd);
        for (int b = 0; b < kNumBands; ++b) {
            if (half_psd[b] > out_bands[b]) out_bands[b] = half_psd[b];
        }
    }
}

} // namespace

int smr_cap(std::span<const i32> samples,
            const lpc::LpcResult& lpc,
            int bits_per_sample,
            int sample_rate,
            bool use_multiscale,
            bool use_mdct_psd) {
    if (samples.size() < 128 || bits_per_sample <= 1) {
        return bits_per_sample > 1 ? bits_per_sample - 1 : 0;
    }
    if (sample_rate <= 0) sample_rate = 44100;

    // 1. Residual from the caller's predictor. Falls back to first
    //    differences when no predictor exists — coarser but always valid.
    std::vector<i32> residual(samples.size(), 0);
    if (lpc.order > 0 && !lpc.coeffs.empty()) {
        lpc::compute_residual(samples, lpc.coeffs, lpc.shift, residual);
    } else {
        for (std::size_t i = 1; i < samples.size(); ++i) {
            residual[i] = samples[i] - samples[i - 1];
        }
    }

    // 2. Residual variance — the flat PSD scale factor.
    double energy = 0.0;
    for (i32 r : residual) energy += static_cast<double>(r) * r;
    const double sigma2 = energy / static_cast<double>(residual.size());
    if (!(sigma2 > 0.0)) return bits_per_sample - 1;

    // 3. PSD per band. Prediction-error spectrum:
    //        PSD(w) = sigma^2 / |A(e^{jw})|^2
    //    with A(z) = 1 - sum(a_k z^{-k}). Evaluated at 24 band centres
    //    — O(bands * order), no FFT.
    double raw_psd[kNumBands];
    if (use_mdct_psd) {
        // libhca-inspired: replace the LPC envelope with real
        // MDCT bins aggregated into the same 24 Bark bands.
        std::vector<double> mdct_bands(kNumBands, 0.0);
        flakepp::lossy::mdct::band_psd(residual, sample_rate,
                                       mdct_bands);
        double mdct_total = 0.0;
        for (double v : mdct_bands) mdct_total += v;
        // Rescale to match sigma2 of the residual so the
        // downstream SMR math stays unit-consistent.
        const double mdct_scale = (mdct_total > 0.0)
            ? sigma2 / mdct_total : 0.0;
        for (int b = 0; b < kNumBands; ++b) {
            raw_psd[b] = mdct_bands[static_cast<std::size_t>(b)]
                       * mdct_scale;
        }
    } else if (use_multiscale) {
        multiscale_psd(residual, lpc, sample_rate, sigma2, raw_psd);
    } else {
        single_scale_psd(residual, lpc, sample_rate, sigma2, raw_psd);
    }

    // 4. Spread across bands.
    double masked[kNumBands];
    for (int b = 0; b < kNumBands; ++b) {
        double sum = 0.0;
        for (int src = 0; src < kNumBands; ++src) {
            const double dz = static_cast<double>(b - src);
            const double atten_db = spread_attenuation_db(dz);
            sum += raw_psd[src] * detmath::pow(10.0, atten_db / 10.0);
        }
        masked[b] = sum;
    }

    // WaxFlow (MP3/AAC psychoacoustics) inspired tonality
    // factor: tonal content masks much better than noise. Use
    // the residual's MDCT spectral flatness as the tonality
    // proxy (1 - SFM). Scale the masker by (1 + 0.5 * tonality)
    // so strongly tonal content relaxes the SMR cap by up to
    // 50%, while pure noise keeps the cap at the current level.
    // Never lowers the cap below the ATH floor.
    //
    // Gated under use_mdct_psd: the tonality proxy relies on the
    // MDCT, so calling it without --mdct-psycho would add O(N log N)
    // per block for nothing and silently change the cap for
    // --psychoacoustic users. Opt in to both behaviours together.
    if (use_mdct_psd) {
        const double flat =
            flakepp::lossy::mdct::spectral_flatness(residual);
        const double tonality = std::clamp(1.0 - flat, 0.0, 1.0);
        const double tonality_gain = 1.0 + 0.5 * tonality;
        for (int b = 0; b < kNumBands; ++b) {
            masked[b] *= tonality_gain;
        }
    }

    // 5. ATH floor.
    const double full_scale_sq = detmath::pow(
        2.0, 2.0 * static_cast<double>(bits_per_sample - 1));
    for (int b = 0; b < kNumBands; ++b) {
        const double ath = ath_power(band_center_hz(b), full_scale_sq);
        if (masked[b] < ath) masked[b] = ath;
    }

    // 6. Largest k such that, in EVERY band, quantisation noise
    //    (2^k)^2/12 stays at least 15 dB below the masker. 15 dB is a
    //    moderate safety margin: "masked" is an average, not a per-
    //    sample bound.
    constexpr double kHeadroom = 1.0 / 31.6227766;  // 10^(-15/10)
    for (int k = bits_per_sample - 1; k >= 0; --k) {
        const double noise_power = std::ldexp(1.0, 2 * k) / 12.0;
        bool ok = true;
        for (int b = 0; b < kNumBands; ++b) {
            if (noise_power > masked[b] * kHeadroom) { ok = false; break; }
        }
        if (ok) return k;
    }
    return 0;
}

} // namespace flakepp::lossy::psycho
