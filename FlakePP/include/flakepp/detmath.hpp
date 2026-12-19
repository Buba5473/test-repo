// Flake++ — detmath.hpp
// Platform-independent cos/log2/floor_log2 for encoder decisions.
//
// std::cos/std::log2 are not required to be correctly rounded and differ in
// the last bits between platforms (glibc, Apple libm, MSVC). Every encoder
// decision derived from them (LPC coefficient quantization, precision
// selection, Rice parameter estimation) can therefore differ by one between
// builds. These functions use only + - * / and integer bit manipulation
// (required to be correctly rounded by IEEE-754), so the same input gives the
// same output on every platform.
//
// Adapted from FAK codec (inteliboy/FAK-Codec, src/detmath.rs, MIT OR
// Apache-2.0), rewritten in C++23.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Functions here are safe to call from the lossy path:
// they give bit-identical results on every platform and
// SIMD level, unlike std::cos/log2. LC3plus separates
// fixed_point and floating_point trees for the same
// reason; Flake++ keeps a single, marked namespace.
namespace flakepp::detmath {

// floor(log2(x)) for finite x > 0, computed exactly from
// the IEEE-754 exponent. Returns INT32_MIN for x <= 0 or non-finite
// x. Not currently used by the codec; retained as a
// deterministic primitive for external callers.
// FUTURE-API: deterministic floor(log2); stable public surface,
// not called by the codec today.
int floor_log2(double x);

// Deterministic log2. Special cases match std::log2.
double log2(double x);

// Deterministic cos for finite x (NaN for non-finite).
double sin(double x);

double cos(double x);

// Deterministic arcsin for finite x in [-1, 1]. Used by
// PARCOR coefficient quantization (--parcor); bit-identical
// across platforms.
double asin(double x);

// Deterministic exp (range reduction + 14-term Taylor
// series) and pow(base, exponent) via exp(exponent * ln(base)).
// Only used internally by each other; exposed as deterministic
// replacements for std::exp/std::pow in external code that needs
// bit-identical results across platforms.
double exp(double x);
double pow(double base, double exponent);

} // namespace flakepp::detmath