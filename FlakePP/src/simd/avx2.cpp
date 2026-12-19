// Flake++ — avx2.cpp
// AVX2-векторизованные версии примитивов.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Файл компилируется с -mavx2 -mfma -mbmi -mbmi2 (см. SimdDispatch.cmake).

#include "flakepp/simd.hpp"
#include "flakepp/core.hpp"
#include "flakepp/simd_internal.hpp"

#include <algorithm>
#include <immintrin.h>

namespace flakepp::simd::detail {

// ---------------------------------------------------------------------------
// compute_residual_avx2
// ---------------------------------------------------------------------------
//
// Векторизация по выходным позициям: 8 выходов за итерацию.
// Семантика идентична scalar::compute_residual — 32-битное накопление
// с теми же оговорками (см. sse41.cpp).
// 64-bit widening path: 4 outputs per iteration (AVX2 VPMULDQ/VPADDQ).
void compute_residual_wide_avx2(std::span<const i32> samples,
                                std::span<const i32> coeffs,
                                int shift,
                                std::span<i32> residual) {
    if (shift < 0 || shift > 31) {
        compute_residual_scalar_fallback(samples, coeffs, shift, residual);
        return;
    }
    const int order = static_cast<int>(coeffs.size());
    const std::size_t n = std::min(samples.size(), residual.size());
    const std::size_t warmup = detail::zero_warmup(residual, order, n);
    std::size_t i = warmup;
    for (; i + 4 <= n; i += 4) {
        __m256i acc = _mm256_setzero_si256();
        for (int j = 0; j < order; ++j) {
            const __m256i c =
                _mm256_set1_epi32(coeffs[static_cast<std::size_t>(j)]);
            const __m128i s = _mm_loadu_si128(
                reinterpret_cast<const __m128i*>(
                    samples.data() + i - static_cast<std::size_t>(j) - 1));
            acc = _mm256_add_epi64(
                acc, _mm256_mul_epi32(c, _mm256_cvtepi32_epi64(s)));
        }
        alignas(32) i64 sums[4];
        _mm256_store_si256(reinterpret_cast<__m256i*>(sums), acc);
        for (std::size_t k = 0; k < 4; ++k) {
            residual[i + k] = static_cast<i32>(
                static_cast<i64>(samples[i + k]) - (sums[k] >> shift));
        }
    }
    compute_residual_tail(samples, coeffs, shift, residual, i);
}


void compute_residual_avx2(std::span<const i32> samples,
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
        compute_residual_wide_avx2(samples, coeffs, shift, residual);
        return;
    }
    const std::size_t warmup = detail::zero_warmup(residual, order, n);

    const __m128i shift_v = _mm_cvtsi32_si128(shift);

    std::size_t i = warmup;
    // Two independent 8-wide output blocks per iteration. Each output
            // keeps its own j-ordered sum, so results are bit-identical to the
            // single-block loop; the two chains interleave to hide add latency.
            for (; i + 16 <= n; i += 16) {
                __m256i acc0 = _mm256_setzero_si256();
                __m256i acc1 = _mm256_setzero_si256();
                for (int j = 0; j < order; ++j) {
                    const __m256i c = _mm256_set1_epi32(coeffs[static_cast<std::size_t>(j)]);
                    const __m256i s0 = _mm256_loadu_si256(
                        reinterpret_cast<const __m256i*>(
                            samples.data() + i - static_cast<std::size_t>(j) - 1));
                    const __m256i s1 = _mm256_loadu_si256(
                        reinterpret_cast<const __m256i*>(
                            samples.data() + i + 8 - static_cast<std::size_t>(j) - 1));
                    acc0 = _mm256_add_epi32(acc0, _mm256_mullo_epi32(c, s0));
                    acc1 = _mm256_add_epi32(acc1, _mm256_mullo_epi32(c, s1));
                }
                if (shift > 0) {
                    acc0 = _mm256_sra_epi32(acc0, shift_v);
                    acc1 = _mm256_sra_epi32(acc1, shift_v);
                }
                const __m256i orig0 = _mm256_loadu_si256(
                    reinterpret_cast<const __m256i*>(samples.data() + i));
                const __m256i orig1 = _mm256_loadu_si256(
                    reinterpret_cast<const __m256i*>(samples.data() + i + 8));
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(residual.data() + i),
                                    _mm256_sub_epi32(orig0, acc0));
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(residual.data() + i + 8),
                                    _mm256_sub_epi32(orig1, acc1));
            }
            for (; i + 8 <= n; i += 8) {
                __m256i acc = _mm256_setzero_si256();
                for (int j = 0; j < order; ++j) {
                    const __m256i c = _mm256_set1_epi32(coeffs[static_cast<std::size_t>(j)]);
                    const __m256i s = _mm256_loadu_si256(
                        reinterpret_cast<const __m256i*>(
                            samples.data() + i - static_cast<std::size_t>(j) - 1));
                    acc = _mm256_add_epi32(acc, _mm256_mullo_epi32(c, s));
                }
                if (shift > 0) acc = _mm256_sra_epi32(acc, shift_v);
                const __m256i orig = _mm256_loadu_si256(
                    reinterpret_cast<const __m256i*>(samples.data() + i));
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(residual.data() + i),
                                    _mm256_sub_epi32(orig, acc));
            }

    ::flakepp::simd::detail::compute_residual_tail(
        samples, coeffs, shift, residual, i);
}

void autocorrelation_avx2(std::span<const i32> s, std::span<double> a, int m) {
detail::autocorrelation_lagwise(s, a, m);
}
} // namespace flakepp::simd::detail