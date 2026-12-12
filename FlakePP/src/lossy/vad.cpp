// Flake++ — vad.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/lossy/vad.hpp"
#include "flakepp/lossy.hpp"
#include "flakepp/detmath.hpp"

#include <algorithm>
#include <cmath>

namespace flakepp::lossy::vad {

namespace {

double block_rms_dbfs(std::span<const i32> samples, int bits_per_sample) {
    if (samples.empty() || bits_per_sample <= 0) return -120.0;
    double sum_sq = 0.0;
    for (i32 s : samples) {
        const double v = static_cast<double>(s);
        sum_sq += v * v;
    }
    const double rms = std::sqrt(sum_sq / static_cast<double>(samples.size()));
    const double full_scale =
        static_cast<double>(i64{1} << (bits_per_sample - 1));
    // log10(x) == log2(x) / log2(10). Using detmath::log2
    // with a precomputed log2(10) makes the result independent
    // of the platform libm's log10 rounding.
    constexpr double kLog2Of10 =
        3.321928094887362347870319429489390176;
    return 20.0 * flakepp::detmath::log2(rms / full_scale + 1e-12)
           / kLog2Of10;
}

double zero_crossing_rate(std::span<const i32> samples) {
    if (samples.size() < 2) return 0.0;
    std::size_t zc = 0;
    for (std::size_t i = 1; i < samples.size(); ++i) {
        if ((samples[i] >= 0) != (samples[i - 1] >= 0)) ++zc;
    }
    return static_cast<double>(zc) /
           static_cast<double>(samples.size() - 1);
}

} // namespace

Profile analyze(std::span<const i32> samples,
                int bits_per_sample,
                int sample_rate,
                bool use_mdct) {
    (void)sample_rate;  // reserved for future frequency-aware thresholds
    Profile p;
    if (samples.empty() || bits_per_sample <= 0) {
        p.content = Content::Silence;
        p.is_silent = true;
        return p;
    }

    // Silence: RMS well below full scale and no perceptually
    // meaningful energy.
    const double rms_db = block_rms_dbfs(samples, bits_per_sample);
    if (rms_db < -55.0) {
        p.content = Content::Silence;
        p.is_silent = true;
        return p;
    }

    // Spectral features. Two paths share the same SpectralProfile
    // shape: the LHDC V5-inspired 3-band proxy (default) and the
    // libhca-inspired MDCT-based analyzer (opt-in). The switch
    // below is the only place VAD needs to know about MDCT.
    const auto spec = use_mdct
        ? flakepp::lossy::analyze_spectrum_mdct(samples)
        : flakepp::lossy::analyze_spectrum(samples);

    // Zero-crossing rate.
    const double zcr = zero_crossing_rate(samples);

    // Speech heuristic:
    //   - low-mid spectral centroid (formant-dominated);
    //   - low HF ratio (no percussion / cymbals);
    //   - moderate ZCR (voiced ~0.02, unvoiced up to ~0.20).
    //
    // Any deviation pushes the block toward music (broadband or
    // percussion-heavy content).
    const bool low_centroid = spec.centroid < 0.10;
    const bool low_hf       = spec.high_ratio < 0.10;
    const bool moderate_zcr = zcr > 0.005 && zcr < 0.25;

    p.speech_score = (low_centroid ? 0.4 : 0.0)
                   + (low_hf       ? 0.4 : 0.0)
                   + (moderate_zcr ? 0.2 : 0.0);
    p.music_score = 1.0 - p.speech_score;

    if (p.speech_score >= 0.9) {
        p.content = Content::Speech;
    } else {
        p.content = Content::Music;
    }
    return p;
}

int k_adjustment(const Profile& p, int quality) {
    switch (p.content) {
        case Content::Silence:
            return +3;
        case Content::Speech:
            return -1;
        case Content::Music:
            // Low quality tolerates an extra bit of zeroing;
            // high quality leaves k as the caller chose it.
            return (quality <= 4) ? +1 : 0;
        case Content::Unknown:
        default:
            return 0;
    }
}

} // namespace flakepp::lossy::vad
