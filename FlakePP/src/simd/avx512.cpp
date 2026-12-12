// Flake++ — avx512.cpp
// AVX-512-векторизованные версии примитивов.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/simd.hpp"
#include "flakepp/core.hpp"
#include "flakepp/simd_internal.hpp"

#include <algorithm>
#include <immintrin.h>

namespace flakepp::simd::detail {

void compute_residual_avx512(std::span<const i32> samples,
                             std::span<const i32> coeffs,
                             int shift,
                             std::span<i32> residual) {
    const int order = static_cast<int>(coeffs.size());
    const std::size_t n = std::min(samples.size(), residual.size());

    if (shift < 0 ||
        needs_scalar_fallback(samples, coeffs, order)) {
        compute_residual_scalar_fallback(samples, coeffs, shift, residual);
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

} // namespace flakepp::simd::detail

// FLAKEPP_PATCH:avx512_clean

