// Flake++ — mdct.cpp
// libhca-inspired MDCT. See mdct.hpp for the rationale.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/lossy/mdct.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace flakepp::lossy::mdct {

namespace {

// Precomputed MDCT basis, keyed by frame size. Thread-safe; the
// basis for 512 is ~0.5 MiB and is computed once per process.
class BasisCache {
public:
    const std::vector<std::vector<double>>& get(std::size_t n) {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = cache_.find(n);
        if (it != cache_.end()) return it->second;
        const std::size_t half = n / 2;
        std::vector<std::vector<double>> basis(
            half, std::vector<double>(n, 0.0));
        constexpr double kPi = 3.14159265358979323846;
        for (std::size_t k = 0; k < half; ++k) {
            for (std::size_t j = 0; j < n; ++j) {
                const double phase = kPi / (2.0 * static_cast<double>(n))
                    * (2.0 * static_cast<double>(j) + 1.0
                       + static_cast<double>(n) / 2.0)
                    * (2.0 * static_cast<double>(k) + 1.0);
                basis[k][j] = std::cos(phase);
            }
        }
        auto [it2, ok] = cache_.emplace(n, std::move(basis));
        (void)ok;
        return it2->second;
    }

private:
    std::mutex mtx_;
    std::unordered_map<std::size_t,
                       std::vector<std::vector<double>>> cache_;
};

BasisCache& basis_cache() {
    static BasisCache cache;
    return cache;
}

// Hann window: 0.5 - 0.5*cos(2*pi*i/(N-1)).
inline double hann(std::size_t i, std::size_t n) {
    constexpr double kPi = 3.14159265358979323846;
    if (n <= 1) return 1.0;
    return 0.5 * (1.0 - std::cos(
        2.0 * kPi * static_cast<double>(i)
        / static_cast<double>(n - 1)));
}

} // namespace

std::vector<double> transform(std::span<const i32> samples) {
    if (samples.size() < kFrameSize) return {};
    const auto& basis = basis_cache().get(kFrameSize);
    std::vector<double> windowed(kFrameSize, 0.0);
    for (std::size_t i = 0; i < kFrameSize; ++i) {
        windowed[i] = static_cast<double>(samples[i]) * hann(i, kFrameSize);
    }
    std::vector<double> out(kFrameSize / 2, 0.0);
    for (std::size_t k = 0; k < kFrameSize / 2; ++k) {
        double sum = 0.0;
        for (std::size_t j = 0; j < kFrameSize; ++j) {
            sum += windowed[j] * basis[k][j];
        }
        out[k] = sum;
    }
    return out;
}

void band_psd(std::span<const i32> samples,
              int sample_rate,
              std::span<double> out_bands) {
    if (out_bands.empty() || samples.size() < kFrameSize) return;
    const std::size_t n_bins = kFrameSize / 2;
    std::vector<double> mag_sq(n_bins, 0.0);
    std::size_t n_frames = 0;
    for (std::size_t start = 0; start + kFrameSize <= samples.size();
         start += kHopSize) {
        auto spec = transform(samples.subspan(start, kFrameSize));
        if (spec.empty()) continue;
        for (std::size_t k = 0; k < n_bins; ++k) {
            mag_sq[k] += spec[k] * spec[k];
        }
        ++n_frames;
    }
    if (n_frames == 0) return;
    const double inv_frames = 1.0 / static_cast<double>(n_frames);
    for (auto& m : mag_sq) m *= inv_frames;

    const double nyq = static_cast<double>(std::max(1, sample_rate)) / 2.0;
    const std::size_t n_bands = out_bands.size();
    for (std::size_t b = 0; b < n_bands; ++b) {
        const double f_lo = nyq * static_cast<double>(b)
                          / static_cast<double>(n_bands);
        const double f_hi = nyq * static_cast<double>(b + 1)
                          / static_cast<double>(n_bands);
        const std::size_t bin_lo = std::max<std::size_t>(
            1, static_cast<std::size_t>(f_lo / nyq * n_bins));
        const std::size_t bin_hi = std::min<std::size_t>(
            n_bins - 1, static_cast<std::size_t>(f_hi / nyq * n_bins));
        double sum = 0.0;
        for (std::size_t k = bin_lo; k <= bin_hi; ++k) {
            sum += mag_sq[k];
        }
        out_bands[b] = sum;
    }
}

double spectral_flatness(std::span<const i32> samples) {
    if (samples.size() < kFrameSize) return 1.0;
    constexpr double kEps = 1e-30;
    double sum_flat = 0.0;
    std::size_t n_frames = 0;
    for (std::size_t start = 0; start + kFrameSize <= samples.size();
         start += kHopSize) {
        auto spec = transform(samples.subspan(start, kFrameSize));
        if (spec.empty()) continue;
        double arith = 0.0;
        double log_sum = 0.0;
        for (double v : spec) {
            const double p = v * v + kEps;
            arith += p;
            log_sum += std::log(p);
        }
        const double n = static_cast<double>(spec.size());
        const double gm = std::exp(log_sum / n);
        const double am = arith / n;
        sum_flat += gm / (am + kEps);
        ++n_frames;
    }
    if (n_frames == 0) return 1.0;
    return sum_flat / static_cast<double>(n_frames);
}

} // namespace flakepp::lossy::mdct
