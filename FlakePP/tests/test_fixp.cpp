// Flake++ — test_fixp.cpp
// Tests for the fixp::* public surface (q_mul, q_div, q_mul_sat,
// q_to_double, double_to_q). No production code path uses these
// functions today; the tests lock their contract so external
// callers can rely on them.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/fixp.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include "test_util.hpp"

namespace {

using flakepp::i32;

void test_q_mul_basic() {
    // Qn * Qn -> Qn: (a * b) >> n
    CHECK(flakepp::fixp::q_mul(1 << 10, 1 << 10, 10) == (1 << 10));
    CHECK(flakepp::fixp::q_mul(0, 123, 15) == 0);
    CHECK(flakepp::fixp::q_mul(-(1 << 10), 1 << 10, 10) == -(1 << 10));
    // 0.5 * 0.5 = 0.25 in Q10.
    CHECK(flakepp::fixp::q_mul(1 << 9, 1 << 9, 10) == (1 << 8));
}

void test_q_div_basic() {
    // (a << n) / b in Qn.
    CHECK(flakepp::fixp::q_div(1 << 10, 1 << 10, 10) == (1 << 10));
    CHECK(flakepp::fixp::q_div(1 << 11, 1 << 10, 10) == (1 << 11));
    CHECK(flakepp::fixp::q_div(0, 123, 15) == 0);
    // 0.5 / 0.5 = 1.0 in Q10.
    CHECK(flakepp::fixp::q_div(1 << 9, 1 << 9, 10) == (1 << 10));
}

void test_q_mul_sat() {
    // No saturation: same as q_mul.
    CHECK(flakepp::fixp::q_mul_sat(1 << 10, 1 << 10, 10) == (1 << 10));
    // Saturating at i32 max.
    CHECK(flakepp::fixp::q_mul_sat(
              std::numeric_limits<i32>::max(), 1 << 10, 0)
          == std::numeric_limits<i32>::max());
    // Saturating at i32 min.
    CHECK(flakepp::fixp::q_mul_sat(
              std::numeric_limits<i32>::min(), 1 << 10, 0)
          == std::numeric_limits<i32>::min());
}

void test_q_to_double() {
    CHECK(flakepp::fixp::q_to_double(1 << 10, 10) == 1.0);
    CHECK(flakepp::fixp::q_to_double(1 << 11, 10) == 2.0);
    CHECK(flakepp::fixp::q_to_double(-(1 << 10), 10) == -1.0);
    CHECK(flakepp::fixp::q_to_double(0, 10) == 0.0);
}

void test_double_to_q() {
    CHECK(flakepp::fixp::double_to_q(1.0, 10) == (1 << 10));
    CHECK(flakepp::fixp::double_to_q(2.0, 10) == (1 << 11));
    CHECK(flakepp::fixp::double_to_q(-1.0, 10) == -(1 << 10));
    CHECK(flakepp::fixp::double_to_q(0.0, 10) == 0);
    // Rounding away from zero: 0.5 in Q1 -> 1; -0.5 in Q1 -> -1.
    CHECK(flakepp::fixp::double_to_q(0.5, 1) == 1);
    CHECK(flakepp::fixp::double_to_q(-0.5, 1) == -1);
    // Saturation at i32 extremes.
    CHECK(flakepp::fixp::double_to_q(1e10, 0)
          == std::numeric_limits<i32>::max());
    CHECK(flakepp::fixp::double_to_q(-1e10, 0)
          == std::numeric_limits<i32>::min());
}

void test_roundtrip() {
    // Qn encode/decode round-trips within half-step.
    for (int shift = 1; shift <= 15; ++shift) {
        for (double v : {0.0, 0.5, 1.0, -0.5, -1.0, 3.14, -2.71}) {
            const i32 q = flakepp::fixp::double_to_q(v, shift);
            const double back = flakepp::fixp::q_to_double(q, shift);
            const double step = 1.0 / static_cast<double>(1 << shift);
            CHECK(std::fabs(back - v) <= step * 0.6);
        }
    }
}

} // namespace

int main() {
    std::printf("test_fixp: running ...\n");
    test_q_mul_basic();
    test_q_div_basic();
    test_q_mul_sat();
    test_q_to_double();
    test_double_to_q();
    test_roundtrip();
    if (test_util::failures() == 0) {
        std::printf("test_fixp: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_fixp: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
