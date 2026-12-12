// Flake++ — test_rice_optimization.cpp
// Verifies that the optimized write_rice_signed_batch() (single
// write_bits() call per residual on the fast path) produces
// bit-identical output to the reference implementation
// (write_unary + write_bits per value).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/core.hpp"

#include <cstdio>
#include <cstring>
#include <random>
#include <span>
#include <vector>
#include "test_util.hpp"

namespace {

// Reference implementation: one unary call + one suffix call per
// value. Kept here (not in production code) so the test compares
// the two paths directly.
void write_rice_slow(flakepp::BitWriter& bw,
                     std::span<const flakepp::i32> values, int param) {
    const flakepp::u32 suffix_mask = (param > 0)
        ? ((1u << param) - 1u) : 0u;
    for (flakepp::i32 v : values) {
        const flakepp::u32 z = flakepp::zigzag_encode(v);
        bw.write_unary(z >> param);
        if (param > 0) bw.write_bits(z & suffix_mask, param);
    }
}

void test_rice_bitwise_identical() {
    std::mt19937 rng(123);
    for (int trial = 0; trial < 40; ++trial) {
        const int n = 512;
        std::vector<flakepp::i32> residual(n);
        const int scale = 1 << (trial % 10);
        for (auto& r : residual) {
            r = static_cast<flakepp::i32>(
                static_cast<int>(rng() % (2 * scale + 1)) - scale);
        }
        const int param = trial % 15;

        std::vector<flakepp::u8> out_fast;
        {
            flakepp::BitWriter bw(out_fast);
            bw.write_rice_signed_batch(residual, param);
            bw.flush();
        }

        std::vector<flakepp::u8> out_slow;
        {
            flakepp::BitWriter bw(out_slow);
            write_rice_slow(bw, residual, param);
            bw.flush();
        }

        CHECK(out_fast.size() == out_slow.size());
        if (out_fast.size() == out_slow.size()) {
            CHECK(std::memcmp(out_fast.data(), out_slow.data(),
                              out_fast.size()) == 0);
        }
    }
}

// Large msbs: forces the slow-path branch inside
// write_rice_signed_batch. Output must still match the reference.
void test_rice_large_msbs() {
    std::vector<flakepp::i32> residual = {
        // A few enormous zigzag values force msbs > 31 - param.
        2000000000, -2000000000, 1500000000, -1500000000,
    };
    for (int param = 0; param <= 6; ++param) {
        std::vector<flakepp::u8> out_fast;
        {
            flakepp::BitWriter bw(out_fast);
            bw.write_rice_signed_batch(residual, param);
            bw.flush();
        }
        std::vector<flakepp::u8> out_slow;
        {
            flakepp::BitWriter bw(out_slow);
            write_rice_slow(bw, residual, param);
            bw.flush();
        }
        CHECK(out_fast.size() == out_slow.size());
        if (out_fast.size() == out_slow.size()) {
            CHECK(std::memcmp(out_fast.data(), out_slow.data(),
                              out_fast.size()) == 0);
        }
    }
}

} // namespace

int main() {
    std::printf("test_rice_optimization: running ...\n");
    test_rice_bitwise_identical();
    test_rice_large_msbs();
    if (test_util::failures() == 0) {
        std::printf("test_rice_optimization: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_rice_optimization: %d failure(s)\n",
                 test_util::failures());
    return 1;
}