// Flake++ — multiscale.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/multiscale.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace flakepp::multiscale {

namespace {

std::vector<std::size_t> default_scales(std::size_t n) {
    std::vector<std::size_t> s;
    std::size_t w = 16;
    while (w <= n / 4) {
        s.push_back(w);
        w *= 4;
    }
    if (s.empty()) s.push_back(16);
    return s;
}

} // namespace

std::vector<double> analyze(std::span<const i32> samples,
                            std::span<const std::size_t> scales_in) {
    std::vector<double> profile(samples.size(), 0.0);
    if (samples.size() < 8) return profile;
    const auto scales = scales_in.empty()
        ? default_scales(samples.size())
        : std::vector<std::size_t>(scales_in.begin(), scales_in.end());

    const std::size_t n = samples.size();
    for (std::size_t scale : scales) {
        if (scale < 4 || scale > n) continue;
        std::vector<double> var(n, 0.0);
        double sum = 0.0, sum2 = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            const double v = static_cast<double>(samples[i]);
            sum += v; sum2 += v * v;
            if (i >= scale) {
                const double old = static_cast<double>(samples[i - scale]);
                sum -= old; sum2 -= old * old;
            }
            if (i + 1 >= scale) {
                const double cnt = static_cast<double>(scale);
                const double m = sum / cnt;
                var[i] = std::max(0.0, sum2 / cnt - m * m);
            }
        }
        double max_v = 0.0;
        for (double v : var) if (v > max_v) max_v = v;
        if (max_v > 0.0) {
            const double inv = 1.0 / std::sqrt(max_v);
            for (std::size_t i = 0; i < n; ++i) {
                profile[i] += std::sqrt(var[i]) * inv;
            }
        }
    }
    double max_p = 0.0;
    for (double v : profile) if (v > max_p) max_p = v;
    if (max_p > 0.0) {
        const double inv = 1.0 / max_p;
        for (double& v : profile) v *= inv;
    }
    return profile;
}

std::vector<ChangePoint> detect_change_points(
    std::span<const i32> samples,
    std::span<const std::size_t> scales,
    double threshold) {
    const auto profile = analyze(samples, scales);
    std::vector<ChangePoint> out;
    if (profile.size() < 2) return out;
    const std::size_t min_dist = std::max<std::size_t>(
        32, profile.size() / 64);

    for (std::size_t i = 1; i + 1 < profile.size(); ++i) {
        if (profile[i] < threshold) continue;
        if (profile[i] <= profile[i - 1] ||
            profile[i] <= profile[i + 1]) continue;
        if (!out.empty() && i - out.back().position < min_dist) {
            if (profile[i] > out.back().strength) {
                out.back() = {i, profile[i]};
            }
            continue;
        }
        out.push_back({i, profile[i]});
    }
    return out;
}

} // namespace flakepp::multiscale
