// ============================================================================
//  Exhaustive SIMD verification: every available ISA agrees with scalar.
//  ---------------------------------------------------------------------------
//  For every non-empty Huffman table (linbits tables included) and
//  every available ISA level, compute_region_cost must return the
//  same value as the scalar reference. Any mismatch indicates a
//  kernel bug (wrong gather offset, linbits extraction, range
//  check, etc.). Escape-magnitude coverage (values >= max_x) lives
//  in test_simd_linbits.cpp; this test uses small magnitudes.
//
//  force_isa() is a no-op in Release builds; the test skips there.
//
//  License: MIT
// ============================================================================

#include "core/huffman.hpp"
#include "simd/dispatch.hpp"
#include "simd/huffman_dispatch.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <random>
#include <vector>

using namespace mp3packer;
using namespace mp3packer::core;
using namespace mp3packer::simd;

namespace {

std::vector<QuantPair>
gen_pairs(std::size_t n, std::uint32_t seed, int range)
{
    std::mt19937 rng{seed};
    std::uniform_int_distribution<int> dist{-range, range};
    std::vector<QuantPair> v;
    v.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        v.push_back(QuantPair{
            static_cast<std::int16_t>(dist(rng)),
            static_cast<std::int16_t>(dist(rng))});
    }
    return v;
}

} // anonymous namespace

TEST(SimdExhaustive, AllIsasAgreeOnCost)
{
#ifdef NDEBUG
    GTEST_SKIP() << "force_isa is a no-op in Release";
#else
    const auto pairs_small = gen_pairs(20,  42, 5);
    const auto pairs_large = gen_pairs(120, 43, 5);

    // Snapshot real capability BEFORE any force_isa() call:
    // force_isa(Scalar) makes has_isa(Sse41/Avx2/Avx512) return
    // false for the rest of the test, causing the loop to skip
    // every ISA. Capability must be checked up front.
    const bool real_has_sse41  = has_isa(Isa::Sse41);
    const bool real_has_avx2   = has_isa(Isa::Avx2);
    const bool real_has_avx512 = has_isa(Isa::Avx512);

for (const auto& pairs : {pairs_small, pairs_large}) {
        // Reference: force Scalar.
        testing::force_isa(Isa::Scalar);
        std::vector<std::pair<std::uint8_t, std::size_t>> ref;
        for (std::uint8_t t = 0; t < 32; ++t) {
            const auto& table = get_huffman_table(t);
            if (table.encode.empty()) continue;
                        ref.emplace_back(t,
                dispatch::compute_region_cost(pairs, table));
        }

        for (auto [isa, available] : {
            std::pair{Isa::Sse41,  real_has_sse41},
            std::pair{Isa::Avx2,   real_has_avx2},
            std::pair{Isa::Avx512, real_has_avx512}}) {
            if (!available) continue;
            testing::force_isa(isa);
            for (const auto& [t, expected] : ref) {
                const auto got = dispatch::compute_region_cost(
                    pairs, get_huffman_table(t));
                EXPECT_EQ(got, expected)
                    << "isa=" << isa_name(isa)
                    << " table=" << static_cast<int>(t)
                    << " n=" << pairs.size();
            }
        }
    }
    testing::clear_force();
#endif
}