// Flake++ — mdct.cpp
// libhca-inspired MDCT. See mdct.hpp for the rationale.
//
// Fast path: fold the 512-sample Hann-windowed MDCT into a 256-point
// DCT-IV and evaluate it with a 512-point complex FFT — O(N log N)
// instead of the previous O(N^2) direct sum.
//
// Derivation (M = kFrameSize/2 = 256, N = 2M = kFrameSize = 512):
//   X[k] = sum_n w[n] cos[(pi/M)(n + 1/2 + M/2)(k + 1/2)]
// The basis f(j) = cos[(pi/M)(j+1/2)(k+1/2)] obeys
//   f(-1-j) = f(j),  f(2M-1-j) = -f(j),  f(j+2M) = -f(j)
// which folds the sum onto j in [0, M):
//   y[j] = -w[3M/2-1-j] - w[3M/2+j]        (0   <= j < M/2)
//   y[j] =  w[j-M/2]    - w[3M/2-1-j]      (M/2 <= j < M)
//   X[k] = sum_j y[j] cos[(pi/M)(j+1/2)(k+1/2)]      (DCT-IV)
// With v[j] = y[j] exp(-i pi j/(2M)) zero-padded to 2M and
// V = FFT_{2M}(v) (negative exponent), conj(V[k]) equals
// sum_j y[j] exp(+i pi j (2k+1)/(2M)), hence
//   X[k] = Re(V[k]) cos(t_k) + Im(V[k]) sin(t_k),
//   t_k  = pi (k + 1/2) / (2M).
// Equivalence with the direct sum is locked by tests/test_roadmap.cpp.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/lossy/mdct.hpp"
#include <algorithm>
#include <cmath>
#include <vector>

namespace flakepp::lossy::mdct {
namespace {
constexpr double kPi = 3.14159265358979323846;

// Hann window: 0.5 - 0.5*cos(2*pi*i/(N-1)).
inline double hann(std::size_t i, std::size_t n) {
    if (n <= 1) return 1.0;
    return 0.5 * (1.0 - std::cos(2.0 * kPi * static_cast<double>(i)
                                 / static_cast<double>(n - 1)));
}

// Fixed-size FFT plan. Built once per process (thread-safe static
// init); twiddles are precomputed so no trig runs per frame.
class MdctPlan {
public:
    static const MdctPlan& get() {
        static const MdctPlan plan;
        return plan;
    }

    [[nodiscard]] std::vector<double>
    transform(const std::vector<double>& folded) const {
        std::vector<double> re(n_, 0.0), im(n_, 0.0);
        for (std::size_t j = 0; j < folded.size(); ++j) {
            re[j] = folded[j] * pre_r_[j];
            im[j] = folded[j] * pre_i_[j];
        }
        fft(re, im);
        std::vector<double> out(folded.size());
        for (std::size_t k = 0; k < folded.size(); ++k) {
            out[k] = re[k] * post_r_[k] + im[k] * post_i_[k];
        }
        return out;
    }

private:
    MdctPlan() : n_(kFrameSize) {
        const std::size_t m = kFrameSize / 2;
        std::size_t bits = 0;
        while ((std::size_t{1} << bits) < n_) ++bits;
        rev_.resize(n_);
        for (std::size_t i = 0; i < n_; ++i) {
            std::size_t r = 0;
            for (std::size_t b = 0; b < bits; ++b) {
                if (i & (std::size_t{1} << b)) {
                    r |= std::size_t{1} << (bits - 1 - b);
                }
            }
            rev_[i] = r;
        }
        twr_.resize(n_ / 2);
        twi_.resize(n_ / 2);
        for (std::size_t k = 0; k < n_ / 2; ++k) {
            const double a = -2.0 * kPi * static_cast<double>(k)
                             / static_cast<double>(n_);
            twr_[k] = std::cos(a);
            twi_[k] = std::sin(a);
        }
        pre_r_.resize(m);
        pre_i_.resize(m);
        post_r_.resize(m);
        post_i_.resize(m);
        const double denom = static_cast<double>(2 * m);
        for (std::size_t j = 0; j < m; ++j) {
            const double a = kPi * static_cast<double>(j) / denom;
            pre_r_[j] = std::cos(a);
            pre_i_[j] = -std::sin(a);
            const double t = kPi * (static_cast<double>(j) + 0.5) / denom;
            post_r_[j] = std::cos(t);
            post_i_[j] = std::sin(t);
        }
    }

    void fft(std::vector<double>& re, std::vector<double>& im) const {
        for (std::size_t i = 0; i < n_; ++i) {
            const std::size_t j = rev_[i];
            if (i < j) {
                std::swap(re[i], re[j]);
                std::swap(im[i], im[j]);
            }
        }
        for (std::size_t len = 2; len <= n_; len <<= 1) {
            const std::size_t half = len >> 1;
            const std::size_t step = n_ / len;
            for (std::size_t i = 0; i < n_; i += len) {
                for (std::size_t k = 0; k < half; ++k) {
                    const std::size_t tw = k * step;
                    const double wr = twr_[tw], wi = twi_[tw];
                    const std::size_t a = i + k, b = a + half;
                    const double vr = re[b] * wr - im[b] * wi;
                    const double vi = re[b] * wi + im[b] * wr;
                    re[b] = re[a] - vr;
                    im[b] = im[a] - vi;
                    re[a] += vr;
                    im[a] += vi;
                }
            }
        }
    }

    std::size_t n_;
    std::vector<std::size_t> rev_;
    std::vector<double> twr_, twi_;
    std::vector<double> pre_r_, pre_i_, post_r_, post_i_;
};
} // namespace

std::vector<double> transform(std::span<const i32> samples) {
    if (samples.size() < kFrameSize) return {};
    constexpr std::size_t m = kFrameSize / 2;
    constexpr std::size_t q = 3 * m / 2;

    std::vector<double> w(kFrameSize);
    for (std::size_t i = 0; i < kFrameSize; ++i) {
        w[i] = static_cast<double>(samples[i]) * hann(i, kFrameSize);
    }
    std::vector<double> y(m);
    for (std::size_t j = 0; j < m / 2; ++j) {
        y[j] = -w[q - 1 - j] - w[q + j];
    }
    for (std::size_t j = m / 2; j < m; ++j) {
        y[j] = w[j - m / 2] - w[q - 1 - j];
    }
    return MdctPlan::get().transform(y);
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
    for (auto& v : mag_sq) v *= inv_frames;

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
        for (std::size_t k = bin_lo; k <= bin_hi; ++k) sum += mag_sq[k];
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
