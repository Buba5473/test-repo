// Flake++ — fixp.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/fixp.hpp"

#include <limits>

namespace flakepp::fixp {

// Unused by the codec; retained for external
// callers and future psychoacoustic paths.
i32 q_mul_sat(i32 a, i32 b, int shift) noexcept {
    const i64 p = static_cast<i64>(a) * static_cast<i64>(b);
    const i64 shifted = p >> shift;
    if (shifted > static_cast<i64>(std::numeric_limits<i32>::max())) {
        return std::numeric_limits<i32>::max();
    }
    if (shifted < static_cast<i64>(std::numeric_limits<i32>::min())) {
        return std::numeric_limits<i32>::min();
    }
    return static_cast<i32>(shifted);
}

i32 double_to_q(double v, int shift) noexcept {
    const double scale =
        static_cast<double>(static_cast<u64>(1) << shift);
    const double scaled = v * scale;
    if (scaled >= 2147483647.0)   return 2147483647;
    if (scaled <= -2147483648.0)  return -2147483648;
    return static_cast<i32>(scaled >= 0.0 ? scaled + 0.5 : scaled - 0.5);
}

} // namespace flakepp::fixp