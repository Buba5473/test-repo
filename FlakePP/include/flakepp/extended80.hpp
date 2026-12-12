// Flake++ — extended80.hpp
// 80-bit IEEE 754 extended precision (AIFF sample rate).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <cmath>
#include <limits>
#include <vector>

namespace flakepp::extended80 {

// Layout: 1 bit sign, 15 bits biased exponent, 64 bits mantissa.
//   value = (-1)^s * (M / 2^63) * 2^(E - 16383)
[[nodiscard]] inline double read(const u8* p) noexcept {
    const u16 sign_exp = static_cast<u16>(
        (static_cast<u16>(p[0]) << 8) | p[1]);
    const bool neg = (sign_exp & 0x8000u) != 0;
    const int  exp = sign_exp & 0x7FFFu;
    u64 mant = 0;
    for (int i = 0; i < 8; ++i) mant = (mant << 8) | p[2 + i];
    if (exp == 0 && mant == 0) return neg ? -0.0 : 0.0;
    if (exp == 0x7FFF) {
        return neg ? -std::numeric_limits<double>::infinity()
                   :  std::numeric_limits<double>::infinity();
    }
    const double m = static_cast<double>(mant) / 9223372036854775808.0;
    const double v = std::ldexp(m, exp - 16383);
    return neg ? -v : v;
}

inline void write(std::vector<u8>& out, double value) {
    u8 buf[10] = {0};
    const bool neg = std::signbit(value);
    const double av = std::fabs(value);
    if (av == 0.0) {
        out.insert(out.end(), buf, buf + 10);
        return;
    }
    int exp2 = 0;
    const double mant = std::frexp(av, &exp2);
    const double scaled = mant * 18446744073709551616.0;
    u64 M = (scaled >= 18446744073709551616.0)
        ? 18446744073709551615ull
        : static_cast<u64>(scaled);
    const int E = exp2 + 16382;
    const u16 sign_exp = static_cast<u16>(
        (neg ? 0x8000u : 0u) | (static_cast<u16>(E) & 0x7FFFu));
    buf[0] = static_cast<u8>((sign_exp >> 8) & 0xFFu);
    buf[1] = static_cast<u8>( sign_exp        & 0xFFu);
    for (int i = 0; i < 8; ++i) {
        buf[2 + i] = static_cast<u8>((M >> (56 - i * 8)) & 0xFFu);
    }
    out.insert(out.end(), buf, buf + 10);
}

} // namespace flakepp::extended80
