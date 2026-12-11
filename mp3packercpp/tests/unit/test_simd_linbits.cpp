// ============================================================================
//  SIMD linbits escape coverage.
//  test_simd_exhaustive uses small magnitudes (range=5) that never reach
//  max_x, so the escape path was untested.
//  Here every linbits table (16..31) is exercised with values >= max_x.
//  License: MIT
// ============================================================================
#include "core/huffman.hpp"
#include "simd/dispatch.hpp"
#include "simd/huffman_dispatch.hpp"
#include <gtest/gtest.h>
#include <cstdint>
#include <random>
#include <utility>
#include <vector>

using namespace mp3packer;
using namespace mp3packer::core;
using namespace mp3packer::simd;

namespace {
std::vector<QuantPair> escape_pairs(std::uint8_t table, std::uint32_t seed)
{
const auto& t = get_huffman_table(table);
const std::uint32_t ext = (1u << t.linbits) - 1u;
std::mt19937 rng{seed};
std::vector<QuantPair> v;
v.reserve(64);
for (int i = 0; i < 64; ++i) {
const std::uint32_t ax = t.max_x + (rng() % (ext + 1u));
const std::uint32_t ay = t.max_y + (rng() % (ext + 1u));
v.push_back(QuantPair{static_cast<std::int16_t>(ax),
static_cast<std::int16_t>(ay)});
}
return v;
}
} // anonymous namespace

TEST(SimdLinbits, EscapeCostMatchesScalarOnEveryIsa)
{
for (std::uint8_t t = 16; t < 32; ++t) {
const auto pairs = escape_pairs(t, 100u + t);
const auto& table = get_huffman_table(t);
const auto expect = compute_region_cost_scalar(pairs, table);
ASSERT_NE(expect, std::numeric_limits<std::size_t>::max());
#ifndef NDEBUG
const bool sse   = has_isa(Isa::Sse41);
const bool avx2  = has_isa(Isa::Avx2);
const bool avx512 = has_isa(Isa::Avx512);
for (const auto& [isa, ok] : {
std::pair{Isa::Scalar, true},
std::pair{Isa::Sse41,  sse},
std::pair{Isa::Avx2,   avx2},
std::pair{Isa::Avx512, avx512}}) {
if (!ok) continue;
testing::force_isa(isa);
EXPECT_EQ(dispatch::compute_region_cost(pairs, table), expect)
<< "table " << static_cast<int>(t)
<< " isa " << isa_name(isa);
}
testing::clear_force();
#else
EXPECT_EQ(dispatch::compute_region_cost(pairs, table), expect);
#endif
}
}

TEST(SimdLinbits, EscapeRoundTrip)
{
for (std::uint8_t t = 16; t < 32; ++t) {
const auto pairs = escape_pairs(t, 200u + t);
std::vector<u8> buf(pairs.size() * 8u + 16u, 0u);
BitWriter w{std::span<u8>{buf.data(), buf.size()}};
auto enc = encode_big_values(w, t, pairs);
ASSERT_TRUE(enc.has_value()) << "table " << static_cast<int>(t);
w.flush();
BitReader r{std::span<const u8>{buf.data(), w.byte_position()}};
auto dec = decode_big_values(r, t, pairs.size());
ASSERT_TRUE(dec.has_value()) << "table " << static_cast<int>(t);
ASSERT_EQ(dec->size(), pairs.size());
for (std::size_t i = 0; i < pairs.size(); ++i) {
EXPECT_EQ((*dec)[i], pairs[i]) << "table " << static_cast<int>(t)
<< " i=" << i;
}
}
}