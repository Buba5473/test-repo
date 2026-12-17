// Flake++ — avx512.cpp
// AVX-512-векторизованные версии примитивов.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/simd.hpp"
#include "flakepp/core.hpp"
#include "flakepp/simd_internal.hpp"

#include <algorithm>
#include <immintrin.h>

namespace flakepp::simd::detail {

// 64-bit widening path: 8 outputs per iteration (AVX-512F VPMULDQ).
// Only F is required — no DQ/CD, matching the runtime detection.
void compute_residual_wide_avx512(std::span<const i32> samples,
                                  std::span<const i32> coeffs,
                                  int shift,
                                  std::span<i32> residual) {
    if (shift < 0 || shift > 31) {
        compute_residual_scalar_fallback(samples, coeffs, shift, residual);
        return;
    }
    const int order = static_cast<int>(coeffs.size());
    const std::size_t n = std::min(samples.size(), residual.size());
    const std::size_t warmup = std::min<std::size_t>(
        static_cast<std::size_t>(std::max(order, 0)), n);
    for (std::size_t i = 0; i < warmup; ++i) residual[i] = 0;
    std::size_t i = warmup;
    for (; i + 8 <= n; i += 8) {
        __m512i acc = _mm512_setzero_si512();
        for (int j = 0; j < order; ++j) {
            const __m512i c =
                _mm512_set1_epi32(coeffs[static_cast<std::size_t>(j)]);
            const __m256i s = _mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(
                    samples.data() + i - static_cast<std::size_t>(j) - 1));
            acc = _mm512_add_epi64(
                acc, _mm512_mul_epi32(c, _mm512_cvtepi32_epi64(s)));
        }
        alignas(64) i64 sums[8];
        _mm512_storeu_si512(reinterpret_cast<void*>(sums), acc);
        for (std::size_t k = 0; k < 8; ++k) {
            residual[i + k] = static_cast<i32>(
                static_cast<i64>(samples[i + k]) - (sums[k] >> shift));
        }
    }
    compute_residual_tail(samples, coeffs, shift, residual, i);
}


void compute_residual_avx512(std::span<const i32> samples,
                             std::span<const i32> coeffs,
                             int shift,
                             std::span<i32> residual) {
    const int order = static_cast<int>(coeffs.size());
    const std::size_t n = std::min(samples.size(), residual.size());

if (shift < 0) {
        compute_residual_scalar_fallback(samples, coeffs, shift, residual);
        return;
    }
    if (needs_scalar_fallback(samples, coeffs, order, shift)) {
        compute_residual_wide_avx512(samples, coeffs, shift, residual);
        return;
    }

    const std::size_t warmup = std::min<std::size_t>(
        static_cast<std::size_t>(std::max(order, 0)), n);
    for (std::size_t i = 0; i < warmup; ++i) residual[i] = 0;

    const __m128i shift_v = _mm_cvtsi32_si128(shift);

    std::size_t i = warmup;
    for (; i + 16 <= n; i += 16) {
        __m512i acc = _mm512_setzero_si512();
        for (int j = 0; j < order; ++j) {
            const __m512i c = _mm512_set1_epi32(
                coeffs[static_cast<std::size_t>(j)]);
            const __m512i s = _mm512_loadu_si512(
                reinterpret_cast<const void*>(
                    samples.data() + i - static_cast<std::size_t>(j) - 1));
            acc = _mm512_add_epi32(acc, _mm512_mullo_epi32(c, s));
        }
        if (shift > 0) {
            acc = _mm512_sra_epi32(acc, shift_v);
        }
        const __m512i orig = _mm512_loadu_si512(
            reinterpret_cast<const void*>(samples.data() + i));
        const __m512i res = _mm512_sub_epi32(orig, acc);
        _mm512_storeu_si512(reinterpret_cast<void*>(residual.data() + i), res);
    }

    ::flakepp::simd::detail::compute_residual_tail(
        samples, coeffs, shift, residual, i);
}

void autocorrelation_avx512(std::span<const i32> s, std::span<double> a, int m) {
detail::autocorrelation_lagwise(s, a, m);
}
} // namespace flakepp::simd::detail

