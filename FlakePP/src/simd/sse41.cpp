// Flake++ — sse41.cpp
// SSE4.1-векторизованные версии примитивов.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Файл компилируется с -msse4.1 (или /arch:SSE4.1 в MSVC).
// Заголовки <smmintrin.h> и <emmintrin.h> доступны всегда.

#include "flakepp/simd.hpp"
#include "flakepp/core.hpp"
#include "flakepp/simd_internal.hpp"

#include <algorithm>
#include <emmintrin.h>
#include <smmintrin.h>

namespace flakepp::simd::detail {

// ---------------------------------------------------------------------------
// compute_residual_sse41
// ---------------------------------------------------------------------------
//
// Векторизация по выходным позициям: 4 выхода за итерацию.
// Для каждого выхода residual[i] = samples[i] - (sum_j coeffs[j]*samples[i-j-1]) >> shift.
//
// Внутренняя сумма накапливается в 32-битных регистрах. Для 16-битного
// аудио с типичными LPC-коэффициентами этого достаточно; ниже стоит
// runtime-проверка, которая при риске переполнения откатывается на
// скалярный 64-битный путь (актуально для 24-битного аудио).
// 64-bit widening path: 2 outputs per iteration (SSE4.1 PMULDQ/PADDQ).
// Used when 32-bit accumulation would overflow — typically 24-bit
// material with high-order predictors. Replaces the scalar fallback.
void compute_residual_wide_sse41(std::span<const i32> samples,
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
    for (; i + 2 <= n; i += 2) {
        __m128i acc = _mm_setzero_si128();
        for (int j = 0; j < order; ++j) {
            const __m128i c =
                _mm_set1_epi32(coeffs[static_cast<std::size_t>(j)]);
            const __m128i s = _mm_loadl_epi64(
                reinterpret_cast<const __m128i*>(
                    samples.data() + i - static_cast<std::size_t>(j) - 1));
            acc = _mm_add_epi64(acc, _mm_mul_epi32(c, _mm_cvtepi32_epi64(s)));
        }
        alignas(16) i64 sums[2];
        _mm_store_si128(reinterpret_cast<__m128i*>(sums), acc);
        for (std::size_t k = 0; k < 2; ++k) {
            residual[i + k] = static_cast<i32>(
                static_cast<i64>(samples[i + k]) - (sums[k] >> shift));
        }
    }
    compute_residual_tail(samples, coeffs, shift, residual, i);
}


void compute_residual_sse41(std::span<const i32> samples,
                            std::span<const i32> coeffs,
                            int shift,
                            std::span<i32> residual) {
    const int order = static_cast<int>(coeffs.size());
    const std::size_t n = std::min(samples.size(), residual.size());

    // Проверка безопасности 32-битного накопления:
    //   sum_j |coeffs[j]| * |samples[i-j-1]| <= order * max|coeff| * max|sample|.
    // Если эта оценка превышает INT32_MAX/2, используем скалярный путь.
    // Это защищает от переполнения при 24-битном аудио и больших коэф.
if (shift < 0) {
        compute_residual_scalar_fallback(samples, coeffs, shift, residual);
        return;
    }
    if (needs_scalar_fallback(samples, coeffs, order, shift)) {
        compute_residual_wide_sse41(samples, coeffs, shift, residual);
        return;
    }
    const std::size_t warmup = std::min<std::size_t>(
        static_cast<std::size_t>(std::max(order, 0)), n);

    for (std::size_t i = 0; i < warmup; ++i) residual[i] = 0;

    const __m128i shift_v = _mm_cvtsi32_si128(shift);

    std::size_t i = warmup;
    for (; i + 4 <= n; i += 4) {
        __m128i acc = _mm_setzero_si128();

        for (int j = 0; j < order; ++j) {
            const __m128i c = _mm_set1_epi32(
                coeffs[static_cast<std::size_t>(j)]);
            const __m128i s = _mm_loadu_si128(
                reinterpret_cast<const __m128i*>(
                    samples.data() + i - static_cast<std::size_t>(j) - 1));
            acc = _mm_add_epi32(acc, _mm_mullo_epi32(c, s));
        }

        if (shift > 0) {
            acc = _mm_sra_epi32(acc, shift_v);
        }

        const __m128i orig = _mm_loadu_si128(
            reinterpret_cast<const __m128i*>(samples.data() + i));
        const __m128i res = _mm_sub_epi32(orig, acc);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(residual.data() + i), res);
    }

    ::flakepp::simd::detail::compute_residual_tail(
        samples, coeffs, shift, residual, i);
}

void autocorrelation_sse41(std::span<const i32> s, std::span<double> a, int m) {
detail::autocorrelation_lagwise(s, a, m);
}
} // namespace flakepp::simd::detail