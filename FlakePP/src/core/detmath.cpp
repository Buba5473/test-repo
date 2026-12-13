// Flake++ — detmath.cpp
// Implementation of the platform-independent math helpers.
// Adapted from FAK codec (inteliboy/FAK-Codec, src/detmath.rs, MIT OR
// Apache-2.0).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/detmath.hpp"

#include <cmath>
#include <bit>
#include <cstdint>
#include <cstring>
#include <limits>

namespace flakepp::detmath {

namespace {

constexpr double kLn2 = 0.693147180559945309417232121458176568;
constexpr double kPi  = 3.14159265358979323846;

double ln_reduced(double m) {
    const double t = (m - 1.0) / (m + 1.0);
    const double t2 = t * t;
    double s = 1.0 / 23.0;
    double k = 21.0;
    while (k >= 1.0) {
        s = s * t2 + 1.0 / k;
        k -= 2.0;
    }
    return 2.0 * t * s;
}

double cos_kernel(double r) {
    const double r2 = r * r;
    double s = 0.0;
    double k = 9.0;
    while (k >= 1.0) {
        s = (1.0 - s) * r2 / ((2.0 * k) * (2.0 * k - 1.0));
        k -= 1.0;
    }
    return 1.0 - s;
}

double sin_kernel(double r) {
    const double r2 = r * r;
    double s = 0.0;
    double k = 8.0;
    while (k >= 1.0) {
        s = (1.0 - s) * r2 / ((2.0 * k + 1.0) * (2.0 * k));
        k -= 1.0;
    }
    return r * (1.0 - s);
}

} // namespace

int floor_log2(double x) {
    if (!(x > 0.0) || !std::isfinite(x)) return std::numeric_limits<int>::min();
    std::uint64_t bits;
    bits = std::bit_cast<std::uint64_t>(x);
    const std::int32_t exp = static_cast<std::int32_t>((bits >> 52) & 0x7FFu);
    if (exp == 0) {
        const std::uint64_t mant = bits & ((std::uint64_t{1} << 52) - 1u);
        if (mant == 0) return std::numeric_limits<int>::min();
        int top = 63;
        for (int b = 63; b >= 0; --b) {
            if ((mant >> b) & 1u) { top = b; break; }
        }
        return top - 1074;
    }
    return exp - 1023;
}

double log2(double x) {
    if (std::isnan(x) || x < 0.0) return std::nan("");
    if (x == 0.0) return -std::numeric_limits<double>::infinity();
    if (std::isinf(x)) return std::numeric_limits<double>::infinity();
    const bool subnormal = x < std::numeric_limits<double>::min();
    const double scaled = subnormal
        ? x * static_cast<double>(std::uint64_t{1} << 54)
        : x;
    const int bias = subnormal ? -54 : 0;
    std::uint64_t bits;
    bits = std::bit_cast<std::uint64_t>(scaled);
    int e = static_cast<int>((bits >> 52) & 0x7FFu) - 1023 + bias;
    std::uint64_t mant_bits =
        (bits & ((std::uint64_t{1} << 52) - 1u)) | (1023ull << 52);
    double m;
    m = std::bit_cast<double>(mant_bits);
    if (m > 1.4142135623730951) { m *= 0.5; e += 1; }
    return static_cast<double>(e) + ln_reduced(m) / kLn2;
}

double cos(double x) {
    if (!std::isfinite(x)) return std::nan("");
    constexpr double kPio2Hi = 1.570796326734125614166259765625;
    constexpr double kPio2Lo = 6.0771005065061922496343261e-11;
    const double k = std::round(x / (kPi / 2.0));
    const double r = (x - k * kPio2Hi) - k * kPio2Lo;
    const long long ki = static_cast<long long>(k);
    switch (((ki % 4) + 4) % 4) {
        case 0: return cos_kernel(r);
        case 1: return -sin_kernel(r);
        case 2: return -cos_kernel(r);
        default: return sin_kernel(r);
    }
}

double sin(double x) {
    if (!std::isfinite(x)) return std::nan("");
    // Same Cody-Waite reduction as cos(); the quadrant selector then picks
    // sin(r), cos(r), -sin(r) or -cos(r) by (k mod 4).
    constexpr double kPio2Hi = 1.570796326734125614166259765625;
    constexpr double kPio2Lo = 6.0771005065061922496343261e-11;
    const double k = std::round(x / (kPi / 2.0));
    const double r = (x - k * kPio2Hi) - k * kPio2Lo;
    const long long ki = static_cast<long long>(k);
    switch (((ki % 4) + 4) % 4) {
        case 0: return sin_kernel(r);
        case 1: return cos_kernel(r);
        case 2: return -sin_kernel(r);
        default: return -cos_kernel(r);
    }
}

namespace {

// Reduced-argument atan for |x| <= tan(pi/12) ~= 0.2679.
// Taylor series converges in ~14 terms for that range.
inline double atan_reduced(double x) {
    const double x2 = x * x;
    double term = x;
    double sum  = x;
    for (int n = 3; n < 31; n += 2) {
        term *= -x2;
        sum  += term / static_cast<double>(n);
    }
    return sum;
}

// atan over the full real line via tan(pi/12) and 1/x reductions.
inline double atan_impl(double x) {
    const bool neg = (x < 0.0);
    const double ax = neg ? -x : x;
    double r;
    if (ax > 1.0) {
        r = kPi / 2.0 - atan_reduced(1.0 / ax);
    } else if (ax > 0.267949192431122706) {
        constexpr double kSqrt3 =
            1.7320508075688772935;
        r = kPi / 6.0 + atan_reduced(
            (ax * kSqrt3 - 1.0) / (ax + kSqrt3));
    } else {
        r = atan_reduced(ax);
    }
    return neg ? -r : r;
}

} // namespace

double asin(double x) {
    if (std::isnan(x)) return x;
    if (x >= 1.0) return kPi / 2.0;
    if (x <= -1.0) return -kPi / 2.0;
    const double y = x / std::sqrt(1.0 - x * x);
    return atan_impl(y);
}

double exp(double x) {
    if (std::isnan(x)) return x;
    if (std::isinf(x)) return x > 0.0 ? x : 0.0;
    constexpr double kLn2 =
        0.693147180559945309417232121458176568;
    const double k = std::round(x / kLn2);
    const double r = x - k * kLn2;
    double sum = 1.0;
    double term = 1.0;
    for (int i = 1; i <= 14; ++i) {
        term *= r / static_cast<double>(i);
        sum += term;
    }
    return std::ldexp(sum, static_cast<int>(k));
}

double pow(double base, double exponent) {
    if (base < 0.0) return std::nan("");
    if (base == 0.0) {
        if (exponent > 0.0) return 0.0;
        if (exponent < 0.0)
            return std::numeric_limits<double>::infinity();
        return 1.0;
    }
    constexpr double kLn2 =
        0.693147180559945309417232121458176568;
    return exp(exponent * log2(base) * kLn2);
}

} // namespace flakepp::detmath