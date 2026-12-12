// Flake++ — replaygain.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/replaygain.hpp"

#include <algorithm>
#include <cmath>
#ifndef M_PI
#  define M_PI 3.14159265358979323846
#endif

namespace flakepp::replaygain {

namespace {

// Simplified EBU R128 loudness: K-weighting + gated integration.
// The full standard (BS.1770-4) uses a two-stage biquad filter and a
// 400 ms sliding window. For encoding-side analysis a 100 ms block with
// the standard K-weighting coefficients is sufficient and ~50x cheaper
// than a full libebur128 call.
//
// Coefficients for the two-stage K-weighting filter (48 kHz reference):
//   Stage 1 (shelving):  high-shelf +4 dB @ 1681 Hz
//   Stage 2 (high-pass): 38 Hz
// These are the standard BS.1770-4 coefficients.

struct Biquad {
    double b0, b1, b2, a1, a2;
    double z1 = 0.0, z2 = 0.0;

    double process(double x) {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

Biquad make_shelf(double fs) {
    // Stage 1 K-weighting shelf (+4 dB @ 1681 Hz), standard 48k coeffs
    // rescaled for arbitrary fs via bilinear transform.
    const double f0 = 1681.974450955533;
    const double G  = 3.999843853973347;
    const double Q  = 0.7071752369554196;
    const double K  = std::tan(M_PI * f0 / fs);
    const double Vh = std::pow(10.0, G / 20.0);
    const double Vb = std::pow(Vh, 0.4996667741545416);
    const double a0 = 1.0 + K / Q + K * K;
    Biquad b;
    b.b0 = (Vh + Vb * K / Q + K * K) / a0;
    b.b1 = 2.0 * (K * K - Vh) / a0;
    b.b2 = (Vh - Vb * K / Q + K * K) / a0;
    b.a1 = 2.0 * (K * K - 1.0) / a0;
    b.a2 = (1.0 - K / Q + K * K) / a0;
    return b;
}

Biquad make_highpass(double fs) {
    const double f0 = 38.13547087602444;
    const double Q  = 0.5003270373238773;
    const double K  = std::tan(M_PI * f0 / fs);
    const double a0 = 1.0 + K / Q + K * K;
    Biquad b;
    b.b0 = 1.0;
    b.b1 = -2.0;
    b.b2 = 1.0;
    b.a1 = 2.0 * (K * K - 1.0) / a0;
    b.a2 = (1.0 - K / Q + K * K) / a0;
    return b;
}

// Full-scale reference: 16-bit → 32768.0, 24-bit → 8388608.0.
double full_scale(int bits) {
    return std::pow(2.0, static_cast<double>(bits - 1));
}

} // namespace

TrackGain analyze(std::span<const i32> samples,
                  int channels,
                  int bits_per_sample,
                  int sample_rate,
                  double target_loudness) {
    TrackGain out;
    if (samples.empty() || channels < 1 || sample_rate < 1000)
        return out;

    const double fs = static_cast<double>(sample_rate);
    const double scale = 1.0 / full_scale(bits_per_sample);

    // Peak (before filtering).
    double peak = 0.0;
    for (i32 s : samples) {
        const double v = std::abs(static_cast<double>(s) * scale);
        if (v > peak) peak = v;
    }
    out.track_peak = peak;

    // K-weighting filter (per channel).
    std::vector<Biquad> shelf(static_cast<std::size_t>(channels));
    std::vector<Biquad> hp(static_cast<std::size_t>(channels));
    for (int c = 0; c < channels; ++c) {
        shelf[static_cast<std::size_t>(c)] = make_shelf(fs);
        hp[static_cast<std::size_t>(c)] = make_highpass(fs);
    }

    // 100 ms blocks → gated mean square.
    const std::size_t block = static_cast<std::size_t>(fs * 0.1);
    const std::size_t total_frames = samples.size() / static_cast<std::size_t>(channels);
    if (block == 0 || total_frames < block)
        return out;

    std::vector<double> block_powers;
    block_powers.reserve(total_frames / block + 1);

    double sum_sq = 0.0;
    std::size_t in_block = 0;
    std::size_t frame = 0;
    for (std::size_t i = 0; i < samples.size(); i += static_cast<std::size_t>(channels)) {
        double frame_energy = 0.0;
        for (int c = 0; c < channels; ++c) {
            double x = static_cast<double>(samples[i + static_cast<std::size_t>(c)]) * scale;
            x = shelf[static_cast<std::size_t>(c)].process(x);
            x = hp[static_cast<std::size_t>(c)].process(x);
            frame_energy += x * x;
        }
        sum_sq += frame_energy;
        ++in_block;
        ++frame;
        if (in_block == block || frame == total_frames) {
            block_powers.push_back(sum_sq / static_cast<double>(in_block));
            sum_sq = 0.0;
            in_block = 0;
        }
    }

    if (block_powers.empty()) return out;

    // Gating: absolute gate at -70 LUFS, relative gate at mean - 10 dB.
    const double abs_gate = std::pow(10.0, (-70.0 + 0.691) / 10.0);
    std::vector<double> gated;
    double ungated_sum = 0.0;
    for (double p : block_powers) {
        if (p > abs_gate) { gated.push_back(p); ungated_sum += p; }
    }
    if (gated.empty()) return out;
    const double ungated_mean = ungated_sum / static_cast<double>(gated.size());
    const double rel_gate = ungated_mean * std::pow(10.0, -10.0 / 10.0);

    double gated_sum = 0.0;
    std::size_t gated_n = 0;
    for (double p : gated) {
        if (p > rel_gate) { gated_sum += p; ++gated_n; }
    }
    if (gated_n == 0) return out;
    const double mean_sq = gated_sum / static_cast<double>(gated_n);
    const double loudness = -0.691 + 10.0 * std::log10(mean_sq);

    // ReplayGain 2.0: gain = target - measured.
    out.track_gain_db = target_loudness - loudness;
    return out;
}

TrackGain combine_album(const std::vector<TrackGain>& tracks) {
    TrackGain out;
    if (tracks.empty()) return out;
    double peak = 0.0;
    double sum_gain = 0.0;
    for (const auto& t : tracks) {
        if (t.track_peak > peak) peak = t.track_peak;
        sum_gain += t.track_gain_db;
    }
    out.album_peak = peak;
    out.album_gain_db = sum_gain / static_cast<double>(tracks.size());
    out.has_album = true;
    return out;
}

std::vector<std::pair<std::string, std::string>>
render_tags(const TrackGain& gain) {
    std::vector<std::pair<std::string, std::string>> tags;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.2f dB", gain.track_gain_db);
    tags.emplace_back("REPLAYGAIN_TRACK_GAIN", buf);
    std::snprintf(buf, sizeof(buf), "%.6f", gain.track_peak);
    tags.emplace_back("REPLAYGAIN_TRACK_PEAK", buf);
    if (gain.has_album) {
        std::snprintf(buf, sizeof(buf), "%.2f dB", gain.album_gain_db);
        tags.emplace_back("REPLAYGAIN_ALBUM_GAIN", buf);
        std::snprintf(buf, sizeof(buf), "%.6f", gain.album_peak);
        tags.emplace_back("REPLAYGAIN_ALBUM_PEAK", buf);
    }
    return tags;
}

} // namespace flakepp::replaygain
