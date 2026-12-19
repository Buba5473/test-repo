// Flake++ — fixp.hpp
// Q-format fixed-point primitives, patterns ported from libldac
// (Apache-2.0, Sony). Used by future lossy-psychoacoustic code paths
// and by detmath's deterministic exp/pow.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

namespace flakepp::fixp {

// external callers and future lossy-psychoacoustic code; not used
// by the codec itself.
//
// All helpers in this namespace (q_mul, q_div, q_mul_sat,
// q_to_double, double_to_q) are currently unused by the codec
// itself, but are provided as a stable public utility for
// future lossy-psychoacoustic code and for external callers.
// Removal would be a source-compatible breaking change, so
// these functions are kept and tested.
//
// Q-format conventions:
//   Qn  = fixed-point with n fractional bits.
//   value = int_val / 2^n.
//
// All helpers use 64-bit intermediates so that the multiply of two
// 32-bit Q-format values does not overflow before the shift.

// FUTURE-API: Q-format primitives; stable public surface, not yet
// called by the codec (reserved for the psychoacoustic path).
[[nodiscard]] inline i32 q_mul(i32 a, i32 b, int shift) noexcept {
    return static_cast<i32>(
        (static_cast<i64>(a) * static_cast<i64>(b)) >> shift);
}

// FUTURE-API: Q-format primitives; stable public surface, not yet
// called by the codec (reserved for the psychoacoustic path).
[[nodiscard]] inline i32 q_div(i32 a, i32 b, int shift) noexcept {
    return static_cast<i32>(
        (static_cast<i64>(a) << shift) / static_cast<i64>(b));
}

// Saturating multiply: clamps to i32 range instead of wrapping.
// FUTURE-API: saturating Q-format multiply; stable public surface.
[[nodiscard]] i32 q_mul_sat(i32 a, i32 b, int shift) noexcept;

// FUTURE-API: Q-format primitives; stable public surface, not yet
// called by the codec (reserved for the psychoacoustic path).
[[nodiscard]] inline double q_to_double(i32 v, int shift) noexcept {
    return static_cast<double>(v) /
           static_cast<double>(static_cast<u64>(1) << shift);
}

// FUTURE-API: Q-format primitive; stable public surface.
[[nodiscard]] i32 double_to_q(double v, int shift) noexcept;

} // namespace flakepp::fixp