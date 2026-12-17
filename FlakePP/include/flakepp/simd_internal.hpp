// Flake++ — simd_internal.hpp
// Internal helpers shared by the per-ISA SIMD implementations.
// NOT part of the public API — included only from src/simd/*.cpp.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/simd.hpp"
#include "flakepp/core.hpp"

#include <algorithm>
#include <array>
#include <span>

namespace flakepp::simd::detail {

// Check whether 32-bit accumulation in the SIMD residual path would
// overflow. If true, callers must switch to a 64-bit widening kernel
// (compute_residual_wide_*) or to compute_residual_scalar_fallback().
[[nodiscard]] inline bool needs_scalar_fallback(
    std::span<const i32> samples,
    std::span<const i32> coeffs,
    int order,
    int shift) noexcept {
    if (order <= 0) return false;
    // fallback-shift: the SIMD kernels accumulate in 32-bit lanes and then
    // subtract the prediction in 32-bit. BOTH the pre-shift accumulation
    // and the final residual must fit i32, otherwise the vector path wraps
    // where the scalar 64-bit path does not (breaking cross-ISA identity).
    if (shift < 0 || shift > 31) return true;
    i64 abs_c_sum = 0;
    for (i32 c : coeffs) {
        const i64 a = (c < 0) ? -static_cast<i64>(c) : static_cast<i64>(c);
        abs_c_sum += a;
    }
    i64 max_s = 0;
    for (i32 s : samples) {
        const i64 a = (s < 0) ? -static_cast<i64>(s) : static_cast<i64>(s);
        if (a > max_s) max_s = a;
    }
    constexpr i64 kI32Max = 0x7FFFFFFFll;
    if (abs_c_sum != 0 &&
max_s > 0x7FFFFFFFll / abs_c_sum) return true; // i64 overflow guard
const i64 prod = abs_c_sum * max_s;
    if (prod > kI32Max) return true;
    return ((prod >> shift) + max_s) > kI32Max;
}

// Scalar 64-bit fallback for compute_residual when SIMD would overflow.
inline void compute_residual_scalar_fallback(
    std::span<const i32> samples,
    std::span<const i32> coeffs,
    int shift,
    std::span<i32> residual) {
    // Delegate to the canonical scalar kernel: single source of truth
    // for the 64-bit accumulation loop.
    ::flakepp::simd::scalar::compute_residual(samples, coeffs,
                                               shift, residual);
}


// Shared tail loop for compute_residual. The four per-ISA implementations
// end their vector loop early and fall through to a scalar remainder of
// 0..N samples. Centralised here to avoid four verbatim copies of the
// same 64-bit accumulation code.
inline void compute_residual_tail(
    std::span<const i32> samples,
    std::span<const i32> coeffs,
    int shift,
    std::span<i32> residual,
    std::size_t start) {
    const int order = static_cast<int>(coeffs.size());
    const std::size_t n = std::min(samples.size(), residual.size());
    for (std::size_t i = start; i < n; ++i) {
        i64 sum = 0;
        for (int j = 0; j < order; ++j) {
            sum += static_cast<i64>(coeffs[static_cast<std::size_t>(j)]) *
                   static_cast<i64>(
                       samples[i - static_cast<std::size_t>(j) - 1]);
        }
        // C++20 defines signed left shift; multiply keeps intent explicit
// and matches the decoder's reconstruction.
        const i64 pred = (shift > 0)
            ? (sum >> shift)
            : (shift < 0)
                ? (sum * (i64{1} << static_cast<unsigned>(-shift)))
                : sum;
        residual[i] = static_cast<i32>(
            static_cast<i64>(samples[i]) - pred);
    }
}

// Lag-vectorized autocorrelation. Each lag accumulates i in ascending
// order (head terms first, then the main loop) -> bit-identical to the
// k-outer scalar reference. The inner j-loop is a fixed-width SLP target:
// scalar TU is compiled with -fno-vectorize, ISA TUs auto-vectorize it.
// Single source of truth for every dispatch level.
inline void autocorrelation_lagwise(std::span<const i32> s,
std::span<double> autoc, int max_order) {
const std::size_t n = s.size();
const int k_max = std::min(max_order, static_cast<int>(n) - 1);
std::fill(autoc.begin(), autoc.end(), 0.0);
if (n == 0 || max_order < 0) return;
constexpr int W = 8;
for (int k0 = 0; k0 <= k_max; k0 += W) {
const int w = std::min(W, k_max - k0 + 1);
std::array<double, W> acc{};
for (int i = k0; i < k0 + w - 1 && i < static_cast<int>(n); ++i) {
const double x = static_cast<double>(s[static_cast<std::size_t>(i)]);
for (int j = 0; j <= i - k0; ++j)
acc[static_cast<std::size_t>(j)] +=
x * static_cast<double>(s[static_cast<std::size_t>(i - (k0 + j))]);
}
for (std::size_t i = static_cast<std::size_t>(k0 + w - 1); i < n; ++i) {
const double x = static_cast<double>(s[i]);
for (int j = 0; j < w; ++j)
acc[static_cast<std::size_t>(j)] +=
x * static_cast<double>(s[i - static_cast<std::size_t>(k0 + j)]);
}
for (int j = 0; j < w; ++j)
autoc[static_cast<std::size_t>(k0 + j)] = acc[static_cast<std::size_t>(j)];
}
}
} // namespace flakepp::simd::detail