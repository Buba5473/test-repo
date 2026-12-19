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
const std::size_t warmup = detail::zero_warmup(residual, order, n);
std::size_t i = warmup;
// 64-bit arithmetic shift with AVX-512F only and no stack spill:
// logical shift, then OR a sign-fill (top `shift` bits) into the
// negative lanes. The sign mask comes from VPCMPGTQ against zero;
// the fill is a masked broadcast of ~0ull << (64 - shift).
const __m512i zero512 = _mm512_setzero_si512();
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
__m512i pred = acc;
if (shift > 0) {
const __m512i logical = _mm512_srli_epi64(acc, shift);
const __mmask8 neg =
_mm512_cmpgt_epi64_mask(zero512, acc);
const long long fillv = static_cast<long long>(
~0ull << (64 - shift));
pred = _mm512_or_si512(
logical, _mm512_maskz_set1_epi64(neg, fillv));
}
const __m512i orig = _mm512_cvtepi32_epi64(
_mm256_loadu_si256(
reinterpret_cast<const __m256i*>(samples.data() + i)));
const __m512i diff = _mm512_sub_epi64(orig, pred);
// cvtepi64_epi32 yields __m256i: store 8 x i32 directly.
_mm256_storeu_si256(
reinterpret_cast<__m256i*>(residual.data() + i),
_mm512_cvtepi64_epi32(diff));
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

    const std::size_t warmup = detail::zero_warmup(residual, order, n);

    const __m128i shift_v = _mm_cvtsi32_si128(shift);

    std::size_t i = warmup;
    // Two independent 16-wide output blocks per iteration (bit-exact:
            // each output keeps its own j-ordered sum).
            for (; i + 32 <= n; i += 32) {
                __m512i acc0 = _mm512_setzero_si512();
                __m512i acc1 = _mm512_setzero_si512();
                for (int j = 0; j < order; ++j) {
                    const __m512i c = _mm512_set1_epi32(coeffs[static_cast<std::size_t>(j)]);
                    const __m512i s0 = _mm512_loadu_si512(
                        reinterpret_cast<const void*>(
                            samples.data() + i - static_cast<std::size_t>(j) - 1));
                    const __m512i s1 = _mm512_loadu_si512(
                        reinterpret_cast<const void*>(
                            samples.data() + i + 16 - static_cast<std::size_t>(j) - 1));
                    acc0 = _mm512_add_epi32(acc0, _mm512_mullo_epi32(c, s0));
                    acc1 = _mm512_add_epi32(acc1, _mm512_mullo_epi32(c, s1));
                }
                if (shift > 0) {
                    acc0 = _mm512_sra_epi32(acc0, shift_v);
                    acc1 = _mm512_sra_epi32(acc1, shift_v);
                }
                const __m512i orig0 = _mm512_loadu_si512(
                    reinterpret_cast<const void*>(samples.data() + i));
                const __m512i orig1 = _mm512_loadu_si512(
                    reinterpret_cast<const void*>(samples.data() + i + 16));
                _mm512_storeu_si512(reinterpret_cast<void*>(residual.data() + i),
                                    _mm512_sub_epi32(orig0, acc0));
                _mm512_storeu_si512(reinterpret_cast<void*>(residual.data() + i + 16),
                                    _mm512_sub_epi32(orig1, acc1));
            }
            for (; i + 16 <= n; i += 16) {
                __m512i acc = _mm512_setzero_si512();
                for (int j = 0; j < order; ++j) {
                    const __m512i c = _mm512_set1_epi32(coeffs[static_cast<std::size_t>(j)]);
                    const __m512i s = _mm512_loadu_si512(
                        reinterpret_cast<const void*>(
                            samples.data() + i - static_cast<std::size_t>(j) - 1));
                    acc = _mm512_add_epi32(acc, _mm512_mullo_epi32(c, s));
                }
                if (shift > 0) acc = _mm512_sra_epi32(acc, shift_v);
                const __m512i orig = _mm512_loadu_si512(
                    reinterpret_cast<const void*>(samples.data() + i));
                _mm512_storeu_si512(reinterpret_cast<void*>(residual.data() + i),
                                    _mm512_sub_epi32(orig, acc));
            }

    ::flakepp::simd::detail::compute_residual_tail(
        samples, coeffs, shift, residual, i);
}

void autocorrelation_avx512(std::span<const i32> s, std::span<double> a, int m) {
detail::autocorrelation_lagwise(s, a, m);
}
} // namespace flakepp::simd::detail

