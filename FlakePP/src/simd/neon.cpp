// Flake++ — neon.cpp
// ARM NEON residual kernel. NEON is baseline on AArch64, so no runtime
// feature probe is needed; the level exists for API symmetry with x86.
// Accumulation is 64-bit (VMLAL.S32), so 24-bit material never needs
// the scalar overflow fallback that the x86 32-bit lanes require.
// On non-ARM targets this translation unit is intentionally empty.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/simd.hpp"
#include "flakepp/core.hpp"
#include "flakepp/simd_internal.hpp"
#include <algorithm>

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>

namespace flakepp::simd::detail {

void compute_residual_neon(std::span<const i32> samples,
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

    const int64x2_t sh = vdupq_n_s64(-static_cast<int64_t>(shift));
    std::size_t i = warmup;
    for (; i + 2 <= n; i += 2) {
        int64x2_t acc = vdupq_n_s64(0);
        for (int j = 0; j < order; ++j) {
            const int32x2_t c =
                vdup_n_s32(coeffs[static_cast<std::size_t>(j)]);
            const int32x2_t s = vld1_s32(
                samples.data() + i - static_cast<std::size_t>(j) - 1);
            acc = vmlal_s32(acc, c, s);
        }
        const int64x2_t pred = vshlq_s64(acc, sh);
        const int64x2_t orig = vmovl_s32(vld1_s32(samples.data() + i));
        vst1_s32(residual.data() + i, vmovn_s64(vsubq_s64(orig, pred)));
    }
    compute_residual_tail(samples, coeffs, shift, residual, i);
}

void autocorrelation_neon(std::span<const i32> s, std::span<double> a, int m) {
detail::autocorrelation_lagwise(s, a, m);
}
} // namespace flakepp::simd::detail
#endif
