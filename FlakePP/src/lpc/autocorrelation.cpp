// Flake++ — autocorrelation.cpp
// Автокорреляция входного сигнала для оценки LPC-коэффициентов.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/lpc.hpp"
#include "flakepp/detmath.hpp"
#include "flakepp/simd.hpp"

#include <algorithm>
#include <cmath>

namespace flakepp::lpc {

// autoc[k] = sum_{i=k}^{N-1} samples[i] * samples[i-k], для k = 0..max_order.
//
// Используется двойная точность для накопления — при 24-битных сэмплах
// и длине блока до 65535 сумма произведений может достигать 2^63, но
// double (53-битная мантисса) даёт достаточную точность для оценки
// коэффициентов Левинсона-Дурбина без катастрофической потери значимости.
//
// Замечание: без оконной функции (прямоугольное окно), как в референсном
// FLAC. Реализация делегируется в SIMD-диспетчер, чтобы не дублировать
// скалярный и векторные пути.
void autocorrelation(std::span<const i32> samples,
                     std::span<double> autoc,
                     int max_order) {
    simd::autocorrelation(samples, autoc, max_order);
}

namespace {

double window_value(Window kind, std::size_t n, std::size_t i) {
    constexpr double kPi = 3.14159265358979323846;
    if (n <= 1) return 1.0;
    const double nm1 = static_cast<double>(n - 1);
    const double x = static_cast<double>(i);
    switch (kind) {
        case Window::None:
            return 1.0;
        case Window::Hann:
            return 0.5 - 0.5 * detmath::cos(2.0 * kPi * x / nm1);
        case Window::Tukey50: {
            constexpr double alpha = 0.5;
            const double edge = std::floor(alpha * nm1 / 2.0);
            if (edge < 1.0) return 1.0;
            if (x < edge) {
                return 0.5 * (1.0 + detmath::cos(kPi * (x / edge - 1.0)));
            }
            if (x > nm1 - edge) {
                return 0.5 * (1.0 +
                    detmath::cos(kPi * ((x - (nm1 - edge)) / edge)));
            }
            return 1.0;
        }
        case Window::Sin:
            // Sine-tapered window: sin(pi*i/(n-1)); 0 at both edges, 1 in
            // the middle. A cheap alternative to Hann for the LPC analysis
            // (adapted from ALA, aikiriao/ALA, GPLv3+).
            return detmath::sin(kPi * x / nm1);
    }
    return 1.0;
}

} // namespace

void windowed_autocorrelation(std::span<const i32> samples,
                              std::span<double> autoc_out,
                              int max_order,
                              Window kind) {
    if (kind == Window::None) {
        simd::autocorrelation(samples, autoc_out, max_order);
        return;
    }
    const std::size_t n = samples.size();
    const int k_max = std::min<int>(max_order, static_cast<int>(n) - 1);
    std::fill(autoc_out.begin(), autoc_out.end(), 0.0);
    if (n == 0 || max_order < 0) return;
    std::vector<double> w(n);
    for (std::size_t i = 0; i < n; ++i) {
        w[i] = static_cast<double>(samples[i]) * window_value(kind, n, i);
    }
    std::vector<double> acc(static_cast<std::size_t>(k_max) + 1, -0.0);
    const std::size_t head =
        std::min<std::size_t>(static_cast<std::size_t>(k_max), n);
    for (std::size_t i = 0; i < head; ++i) {
        for (int lag = 0; lag <= static_cast<int>(i); ++lag) {
            acc[static_cast<std::size_t>(k_max - lag)] +=
                w[i] * w[i - static_cast<std::size_t>(lag)];
        }
    }
    for (std::size_t i = static_cast<std::size_t>(k_max); i < n; ++i) {
        const double x = w[i];
        const std::size_t base = i - static_cast<std::size_t>(k_max);
        for (int m = 0; m <= k_max; ++m) {
            acc[static_cast<std::size_t>(m)] +=
                x * w[base + static_cast<std::size_t>(m)];
        }
    }
    for (int k = 0; k <= k_max; ++k) {
        autoc_out[static_cast<std::size_t>(k)] =
            acc[static_cast<std::size_t>(k_max - k)];
    }
}

} // namespace flakepp::lpc