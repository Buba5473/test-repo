// Flake++ — replaygain.cpp
// ReplayGain 2.0 / EBU R128 analysis.
//
// BS.1770-4 conformance:
//   * K-weighting: stage-1 shelving (+4 dB @ 1682 Hz) + stage-2 RLB
//     high-pass (38 Hz), bilinear-rescaled to the actual sample rate.
//   * Gating blocks of 400 ms advanced by 100 ms (75 % overlap), with
//     the absolute gate at -70 LUFS and the relative gate 10 dB below
//     the ungated mean.
//   * True peak measured on a 4x oversampled signal (polyphase
//     windowed-sinc interpolator), not on the sample grid.
//
// All transcendental calls go through flakepp::detmath so the tags are
// bit-identical across platforms and libm implementations.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/replaygain.hpp"
#include "flakepp/detmath.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#ifndef M_PI
#  define M_PI 3.14159265358979323846
#endif

namespace flakepp::replaygain {
namespace {
constexpr double kLog2Of10 = 3.32192809488736234787;

struct Biquad {
    double b0 = 0.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;
    double process(double x) {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

Biquad make_shelf(double fs) {
    const double f0 = 1681.974450955533;
    const double G  = 3.999843853973347;
    const double Q  = 0.7071752369554196;
    const double ang = M_PI * f0 / fs;
    const double K  = flakepp::detmath::sin(ang)
                      / flakepp::detmath::cos(ang);
    const double Vh = flakepp::detmath::pow(10.0, G / 20.0);
    const double Vb = flakepp::detmath::pow(Vh, 0.4996667741545416);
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
    const double ang = M_PI * f0 / fs;
    const double K  = flakepp::detmath::sin(ang)
                      / flakepp::detmath::cos(ang);
    const double a0 = 1.0 + K / Q + K * K;
    Biquad b;
    b.b0 = 1.0;
    b.b1 = -2.0;
    b.b2 = 1.0;
    b.a1 = 2.0 * (K * K - 1.0) / a0;
    b.a2 = (1.0 - K / Q + K * K) / a0;
    return b;
}

double full_scale(int bits) { return std::ldexp(1.0, bits - 1); }

// True-peak interpolator: 4x oversampling, 48-tap Blackman-Harris
// windowed sinc split into 4 polyphase branches (12 taps each).
// The prototype's DC gain is ~4, compensating the 4x upsample.
constexpr int kOversample = 4;
constexpr int kTapsPerPhase = 12;

struct TruePeakFilter {
    double h[kOversample * kTapsPerPhase] = {};
    TruePeakFilter() {
        constexpr int n = kOversample * kTapsPerPhase;
        const double centre = static_cast<double>(n - 1) / 2.0;
        for (int i = 0; i < n; ++i) {
            const double t = static_cast<double>(i) - centre;
            const double u = t / static_cast<double>(kOversample);
            double sinc = 1.0;
            if (std::fabs(u) > 1e-12) {
                const double a = M_PI * u;
                sinc = flakepp::detmath::sin(a) / a;
            }
            const double x = static_cast<double>(i)
                             / static_cast<double>(n - 1);
            const double w = 0.35875
                - 0.48829 * flakepp::detmath::cos(2.0 * M_PI * x)
                + 0.14128 * flakepp::detmath::cos(4.0 * M_PI * x)
                - 0.01168 * flakepp::detmath::cos(6.0 * M_PI * x);
            h[static_cast<std::size_t>(i)] = sinc * w;
        }
    }
};

const TruePeakFilter& tp_filter() {
    static const TruePeakFilter f;
    return f;
}

double true_peak(std::span<const i32> samples, int channels, double scale) {
    const auto& f = tp_filter();
    const std::size_t ch = static_cast<std::size_t>(channels);
    const std::size_t frames = samples.size() / ch;
    double peak = 0.0;
    std::vector<double> hist(static_cast<std::size_t>(kTapsPerPhase), 0.0);
    for (std::size_t c = 0; c < ch; ++c) {
        std::fill(hist.begin(), hist.end(), 0.0);
        for (std::size_t i = 0; i < frames; ++i) {
            for (std::size_t k = hist.size() - 1; k > 0; --k) {
                hist[k] = hist[k - 1];
            }
            hist[0] = static_cast<double>(samples[i * ch + c]) * scale;
            for (int p = 0; p < kOversample; ++p) {
                double acc = 0.0;
                for (int k = 0; k < kTapsPerPhase; ++k) {
                    acc += hist[static_cast<std::size_t>(k)]
                           * f.h[static_cast<std::size_t>(
                               k * kOversample + p)];
                }
                const double a = std::fabs(acc);
                if (a > peak) peak = a;
            }
        }
    }
    return peak;
}
} // namespace

TrackGain analyze(std::span<const i32> samples,
                  int channels,
                  int bits_per_sample,
                  int sample_rate,
                  double target_loudness) {
    TrackGain out;
    if (samples.empty() || channels < 1 || sample_rate < 1000) return out;

    const double fs = static_cast<double>(sample_rate);
    const double scale = 1.0 / full_scale(bits_per_sample);
    const std::size_t ch = static_cast<std::size_t>(channels);
    const std::size_t total_frames = samples.size() / ch;

    // True peak on the unweighted signal (ITU-R BS.1770-4 Annex 2).
    out.track_peak = true_peak(samples, channels, scale);
    {
        double sample_peak = 0.0;
        for (i32 s : samples) {
            const double v = std::fabs(static_cast<double>(s) * scale);
            if (v > sample_peak) sample_peak = v;
        }
        if (out.track_peak < sample_peak) out.track_peak = sample_peak;
    }

    // BS.1770-4: 400 ms gating blocks advanced by 100 ms.
    const std::size_t block = static_cast<std::size_t>(fs * 0.4);
    const std::size_t hop   = static_cast<std::size_t>(fs * 0.1);
    if (block == 0 || hop == 0 || total_frames < block) return out;

    std::vector<Biquad> shelf(ch), hp(ch);
    for (std::size_t c = 0; c < ch; ++c) {
        shelf[c] = make_shelf(fs);
        hp[c]    = make_highpass(fs);
    }

    // Ring buffer of per-frame energies: O(block) memory, O(N) time.
    std::vector<double> ring(block, 0.0);
    double running = 0.0;
    std::size_t pos = 0;
    std::vector<double> block_powers;
    block_powers.reserve(total_frames / hop + 1);

    for (std::size_t i = 0; i < total_frames; ++i) {
        double energy = 0.0;
        for (std::size_t c = 0; c < ch; ++c) {
            double x = static_cast<double>(samples[i * ch + c]) * scale;
            x = shelf[c].process(x);
            x = hp[c].process(x);
            energy += x * x;
        }
        running -= ring[pos];
        ring[pos] = energy;
        running += energy;
        pos = (pos + 1) % block;
        if (i + 1 >= block && ((i + 1 - block) % hop) == 0) {
            block_powers.push_back(
                std::max(0.0, running / static_cast<double>(block)));
        }
    }
    if (block_powers.empty()) return out;

    const double abs_gate =
        flakepp::detmath::pow(10.0, (-70.0 + 0.691) / 10.0);
    std::vector<double> gated;
    double ungated_sum = 0.0;
    for (double p : block_powers) {
        if (p > abs_gate) {
            gated.push_back(p);
            ungated_sum += p;
        }
    }
    if (gated.empty()) return out;

    const double ungated_mean =
        ungated_sum / static_cast<double>(gated.size());
    const double rel_gate =
        ungated_mean * flakepp::detmath::pow(10.0, -10.0 / 10.0);
    double gated_sum = 0.0;
    std::size_t gated_n = 0;
    for (double p : gated) {
        if (p > rel_gate) {
            gated_sum += p;
            ++gated_n;
        }
    }
    if (gated_n == 0) return out;

    const double mean_sq = gated_sum / static_cast<double>(gated_n);
    const double loudness =
        -0.691 + 10.0 * flakepp::detmath::log2(mean_sq) / kLog2Of10;
    out.track_gain_db = target_loudness - loudness;
    out.gated_energy  = gated_sum;
    out.gated_blocks  = static_cast<u64>(gated_n);
    return out;
}

TrackGain combine_album(const std::vector<TrackGain>& tracks) {
    TrackGain out;
    if (tracks.empty()) return out;
    double peak = 0.0, energy = 0.0;
    u64 blocks = 0;
    for (const auto& t : tracks) {
        peak = std::max(peak, t.track_peak);
        energy += t.gated_energy;
        blocks += t.gated_blocks;
    }
    out.album_peak = peak;
    if (blocks > 0 && energy > 0.0) {
        const double loudness = -0.691
            + 10.0 * flakepp::detmath::log2(
                  energy / static_cast<double>(blocks)) / kLog2Of10;
        out.album_gain_db = -18.0 - loudness;
    } else {
        double sum = 0.0;
        for (const auto& t : tracks) sum += t.track_gain_db;
        out.album_gain_db = sum / static_cast<double>(tracks.size());
    }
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
