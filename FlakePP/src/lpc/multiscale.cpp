// Flake++ — multiscale.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/multiscale.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/detmath.hpp"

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

namespace {
// Shared peak picker (single source of truth for both detectors).
std::vector<ChangePoint> pick_peaks(const std::vector<double>& profile,
                                    double threshold) {
    std::vector<ChangePoint> out;
    if (profile.size() < 2) return out;
    const std::size_t min_dist = std::max<std::size_t>(32, profile.size() / 64);
    for (std::size_t i = 1; i + 1 < profile.size(); ++i) {
        if (profile[i] < threshold) continue;
        if (profile[i] <= profile[i - 1] || profile[i] <= profile[i + 1]) continue;
        if (!out.empty() && i - out.back().position < min_dist) {
            if (profile[i] > out.back().strength) out.back() = {i, profile[i]};
            continue;
        }
        out.push_back({i, profile[i]});
    }
    return out;
}
} // namespace
std::vector<double> haar_detail_energy(std::span<const i32> samples,
                                       std::size_t scale) {
    std::vector<double> profile(samples.size(), 0.0);
    if (samples.size() < 8 || scale < 2) return profile;
    std::vector<i32> a(samples.begin(), samples.end());
    std::size_t stride = 1;
    for (int level = 0; level < 3; ++level) {
        const std::size_t m = a.size() / 2;
        if (m < 4) break;
        std::vector<i32> na(m), nd(m);
        for (std::size_t i = 0; i < m; ++i) {
            const i64 x = a[2 * i];
            const i64 y = a[2 * i + 1];
            na[i] = static_cast<i32>((x + y) >> 1);
            nd[i] = static_cast<i32>(x - y);
        }
        stride *= 2;
        const std::size_t w = std::max<std::size_t>(2, scale / stride);
        std::vector<double> e(m, 0.0);
        double run = 0.0;
        for (std::size_t i = 0; i < m; ++i) {
            run += std::abs(static_cast<double>(nd[i]));
            if (i >= w) run -= std::abs(static_cast<double>(nd[i - w]));
            e[i] = run / static_cast<double>(std::min(i + 1, w));
        }
        double mx = 0.0;
        for (double v : e) if (v > mx) mx = v;
        if (mx > 0.0) {
            const double inv = 1.0 / mx;
            for (std::size_t i = 0; i < m; ++i) {
                const std::size_t lo = i * stride;
                const std::size_t hi = std::min(samples.size(), lo + stride);
                const double v = e[i] * inv;
                for (std::size_t p = lo; p < hi; ++p) profile[p] += v;
            }
        }
        a = std::move(na);
    }
    // Smooth the staircase so boundaries become strict local maxima.
    const std::size_t sw = std::max<std::size_t>(4, samples.size() / 256);
    std::vector<double> sm(samples.size(), 0.0);
    double run = 0.0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        run += profile[i];
        if (i >= sw) run -= profile[i - sw];
        sm[i] = run / static_cast<double>(std::min(i + 1, sw));
    }
    double mx = 0.0;
    for (double v : sm) if (v > mx) mx = v;
    if (mx > 0.0) { const double inv = 1.0 / mx; for (auto& v : sm) v *= inv; }
    return sm;
}
std::vector<ChangePoint> detect_change_points_haar(
    std::span<const i32> samples, double threshold) {
    return pick_peaks(haar_detail_energy(samples, 64), threshold);
}
std::vector<ChangePoint> detect_change_points(
    std::span<const i32> samples,
    std::span<const std::size_t> scales,
    double threshold) {
    return pick_peaks(analyze(samples, scales), threshold);
}


std::vector<ChangePoint> detect_change_points_model(
    std::span<const i32> samples, int max_order, double threshold) {
    const std::size_t n = samples.size();
    if (n < 256) return {};
    const int order = std::clamp(max_order, 1, 16);
    const std::size_t win = std::max<std::size_t>(
        64, std::min<std::size_t>(n / 8, 4096));
    if (n < 2 * win) return {};
    const std::size_t stride = std::max<std::size_t>(16, win / 8);
    const std::size_t lags = static_cast<std::size_t>(order) + 1;

    // Prefix sums of lagged products: pre[k][i] = sum_{t<k+i} x[t]*x[t-k].
    // One O(N*order) pass; every window autocorrelation is then O(order).
    std::vector<std::vector<double>> pre(
        lags, std::vector<double>(n + 1, 0.0));
    for (std::size_t k = 0; k < lags; ++k) {
        auto& row = pre[k];
        for (std::size_t i = k; i < n; ++i) {
            row[i + 1] = row[i]
                + static_cast<double>(samples[i])
                * static_cast<double>(samples[i - k]);
        }
        for (std::size_t i = 0; i < k && i < n; ++i) row[i + 1] = row[i];
    }
    auto autoc_of = [&](std::size_t lo, std::size_t hi,
                        std::vector<double>& out) {
        for (std::size_t k = 0; k < lags; ++k) {
            const std::size_t a = lo + k;
            out[k] = (a <= hi) ? (pre[k][hi] - pre[k][a]) : 0.0;
        }
    };
    // Apply a fixed model to a span: O(len*order), no re-fit.
    auto apply_model = [&](std::size_t lo, std::size_t hi,
                           const std::vector<double>& a) {
        double e = 0.0;
        for (std::size_t i = lo + static_cast<std::size_t>(order);
             i < hi; ++i) {
            double p = 0.0;
            for (int j = 0; j < order; ++j) {
                p += a[static_cast<std::size_t>(j)]
                   * static_cast<double>(samples[i - static_cast<std::size_t>(j) - 1]);
            }
            const double d = static_cast<double>(samples[i]) - p;
            e += d * d;
        }
        const std::size_t cnt =
            hi - lo - static_cast<std::size_t>(order);
        return cnt > 0 ? e / static_cast<double>(cnt) : 0.0;
    };

    std::vector<double> ac(lags, 0.0);
    std::vector<double> coefs(static_cast<std::size_t>(order), 0.0);
    std::vector<double> model(static_cast<std::size_t>(order), 0.0);
    std::vector<double> profile(n, 0.0);
    for (std::size_t mid = win; mid + win <= n; mid += stride) {
        autoc_of(mid - win, mid, ac);
        if (!(ac[0] > 0.0)) continue;
        if (!(lpc::levinson_durbin(ac, coefs, order) > 0.0)) continue;
        for (int j = 0; j < order; ++j) {
            model[static_cast<std::size_t>(j)] =
                -coefs[static_cast<std::size_t>(j)];
        }
        const double ea = apply_model(mid - win, mid, model);
        const double eb = apply_model(mid, mid + win, model);
        if (!(ea > 1e-9)) continue;
        const double rate = std::fabs(ea - eb) / ea;
        profile[mid] = std::min(1.0, rate);
    }
    // Smooth the sparse profile so boundaries become strict maxima.
    const std::size_t sw = std::max<std::size_t>(16, stride * 2);
    std::vector<double> sm(n, 0.0);
    double run = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        run += profile[i];
        if (i >= sw) run -= profile[i - sw];
        sm[i] = run / static_cast<double>(std::min(i + 1, sw));
    }
    double mx = 0.0;
    for (double v : sm) if (v > mx) mx = v;
    if (mx > 0.0) { const double inv = 1.0 / mx; for (auto& v : sm) v *= inv; }
    return pick_peaks(sm, threshold);
}
} // namespace flakepp::multiscale