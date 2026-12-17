// Flake++ — scalar.cpp
// Эталонные скалярные реализации всех SIMD-примитивов.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/simd.hpp"
#include "flakepp/simd_internal.hpp"
#include "flakepp/core.hpp"

#include <algorithm>
#include <cmath>

namespace flakepp::simd::scalar {

// ---------------------------------------------------------------------------
// compute_residual
// ---------------------------------------------------------------------------
//
// residual[i] = samples[i] - (sum_j coeffs[j] * samples[i-j-1]) >> shift
//
// Для i < order остаток не определён (warmup) — обнуляем.
void compute_residual(std::span<const i32> samples,
                      std::span<const i32> coeffs,
                      int shift,
                      std::span<i32> residual) {
    const int order = static_cast<int>(coeffs.size());
    const std::size_t n = std::min(samples.size(), residual.size());
    const std::size_t warmup = std::min<std::size_t>(
        static_cast<std::size_t>(std::max(order, 0)), n);

    for (std::size_t i = 0; i < warmup; ++i) residual[i] = 0;

    // Single source of truth for the 64-bit accumulation loop; also
    // called directly by the SIMD kernels to finish their tails.
    detail::compute_residual_tail(samples, coeffs, shift, residual,
                                   warmup);
}

// ---------------------------------------------------------------------------
// restore_signal
// ---------------------------------------------------------------------------
void restore_signal(std::span<const i32> residual,
                    std::span<const i32> coeffs,
                    int shift,
                    std::span<i32> samples) {
    const int order = static_cast<int>(coeffs.size());
    const std::size_t n = std::min(residual.size(), samples.size());
    const std::size_t warmup = std::min<std::size_t>(
        static_cast<std::size_t>(std::max(order, 0)), n);

    for (std::size_t i = 0; i < warmup; ++i) samples[i] = residual[i];

    for (std::size_t i = warmup; i < n; ++i) {
        i64 sum = 0;
        for (int j = 0; j < order; ++j) {
            sum += static_cast<i64>(coeffs[static_cast<std::size_t>(j)]) *
                   static_cast<i64>(samples[i - static_cast<std::size_t>(j) - 1]);
        }
        const i64 pred = (shift > 0) ? (sum >> shift)
                      : (shift < 0) ? (sum * (i64{1} << static_cast<unsigned>(-shift))) // mul-shift
                      : sum;
        samples[i] = static_cast<i32>(
            static_cast<i64>(residual[i]) + pred);
    }
}

// ---------------------------------------------------------------------------
// autocorrelation
// ---------------------------------------------------------------------------
void autocorrelation(std::span<const i32> samples,
 std::span<double> autoc,
 int max_order){
 detail::autocorrelation_lagwise(samples,autoc,max_order);
}


} // namespace flakepp::simd::scalar