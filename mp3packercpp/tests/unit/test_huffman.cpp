// ============================================================================
//  Unit tests for Huffman coding / recompression.
//  ---------------------------------------------------------------------------
//  License: MIT
// ============================================================================

#include "core/huffman.hpp"
#include "simd/huffman_avx2.hpp"
#include "simd/huffman_avx512.hpp"
#include "simd/huffman_sse41.hpp"

#include <gtest/gtest.h>

#include <array>
#include <limits>

using namespace mp3packer::core;

TEST(Huffman, InvalidTableIndexRejected) {
    BitReader r;
    auto rc = decode_big_values(r, 255, 1);
    ASSERT_FALSE(rc.has_value());
    EXPECT_EQ(rc.error(), HuffmanError::InvalidTableIndex);
}

TEST(Huffman, EncodeDecodeRoundTripTable1) {
    constexpr std::uint8_t kTable = 1;
    const std::array<QuantPair, 4> pairs = {{
        QuantPair{0, 0},
        QuantPair{1, 1},
        QuantPair{1, 0},
        QuantPair{0, 1},
    }};

    std::array<std::uint8_t, 64> buf{};
    BitWriter w{buf};
    auto enc = encode_big_values(w, kTable, pairs);
    ASSERT_TRUE(enc.has_value());

    BitReader r{std::span<const std::uint8_t>{buf}};
    auto dec = decode_big_values(r, kTable, pairs.size());
    ASSERT_TRUE(dec.has_value());
    ASSERT_EQ(dec->size(), pairs.size());
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        EXPECT_EQ((*dec)[i], pairs[i]) << "i=" << i;
    }
}

TEST(Huffman, BitCostZeroPairIsSmall) {
    const auto& t = get_huffman_table(1);
    const auto cost = bit_cost(t, QuantPair{0, 0});
    EXPECT_GT(cost, 0u);
    EXPECT_LT(cost, 32u);
}

TEST(Huffman, BitCostOutOfRangeIsMax) {
    const auto& t = get_huffman_table(1);  // max_x=1, max_y=1
    const auto cost = bit_cost(t, QuantPair{15, 15});
    EXPECT_EQ(cost, std::numeric_limits<std::size_t>::max());
}

TEST(Huffman, RegionBoundariesLongBlockMonotonic) {
    auto regs = compute_big_values_regions(
        /*big_values*/       200,
        /*window_switching*/ false,
        /*block_type*/       0,
        /*table_select*/     1,
        /*table_select_b*/   2,
        /*table_select_c*/   3,
        /*region0_count*/    7,
        /*region1_count*/    7);

    EXPECT_EQ(regs.total_pairs, 200u);
    // count[] is std::size_t (unsigned); comparing with 0u is
    // trivially true and triggers -Wtype-limits. The meaningful
    // upper bound is kMaxBigValues == 288.
    EXPECT_LE(regs.count[0], 288u);
    EXPECT_LE(regs.count[1], 288u);
    EXPECT_EQ(regs.count[0] + regs.count[1] + regs.count[2], 200u);
    EXPECT_EQ(regs.table[0], 1u);
    EXPECT_EQ(regs.table[1], 2u);
    EXPECT_EQ(regs.table[2], 3u);
}

TEST(Huffman, RegionBoundariesShortBlockFixed) {
    auto regs = compute_big_values_regions(
        /*big_values*/       288,
        /*window_switching*/ true,
        /*block_type*/       2,
        /*table_select*/     1,
        /*table_select_b*/   2,
        /*table_select_c*/   0,
        /*region0_count*/    0,   // ignored for short blocks
        /*region1_count*/    0);

    // Short blocks: region 0 = 18 pairs (36 coefficients),
    // region 1 = 270 pairs (540 coefficients).
    EXPECT_EQ(regs.count[0], 18u);
    EXPECT_EQ(regs.count[1], 270u);
    EXPECT_EQ(regs.count[2], 0u);
}

TEST(Huffman, RegionBoundariesShortBlockCapToBigValues) {
    // big_values < 18 → all in region 0, others zero.
    auto regs = compute_big_values_regions(
        /*big_values*/       10,
        /*window_switching*/ true,
        /*block_type*/       2,
        /*table_select*/     1, /*table_select_b*/ 2, /*table_select_c*/ 0,
        /*region0_count*/    0, /*region1_count*/   0);

    EXPECT_EQ(regs.count[0] + regs.count[1] + regs.count[2], 10u);
    EXPECT_EQ(regs.count[1], 0u);
    EXPECT_EQ(regs.count[2], 0u);
}

TEST(Huffman, Count1TablesPresent) {
    // Tables A and B должны существовать и иметь непустой encode.
    const auto& a = get_huffman_table(kCount1TableA);
    const auto& b = get_huffman_table(kCount1TableB);
    EXPECT_FALSE(a.encode.empty());
    EXPECT_FALSE(b.encode.empty());
}

TEST(Huffman, RecompressorOnEmptyRegionIsNoop) {
    RecompressionConfig cfg;
    cfg.brute_force = true;
    HuffmanRecompressor recomp{cfg};

    std::array<QuantPair, 0> empty{};
    const auto res = recomp.recompress_region(
        std::span<const QuantPair>{empty}, 0);
    EXPECT_EQ(res.best_bits, 0u);
}

// -----------------------------------------------------------------
//  ISA-forwarder link smoke tests
// -----------------------------------------------------------------
//  The MP3PACKER_DEFINE_HUFFMAN_ISA_FORWARDERS macro generates
//  huffman_{decode,encode}_big_values_{sse41,avx2,avx512}. These
//  tests confirm the symbols exist and link; they invoke each
//  forwarder on an empty input, so the actual Huffman logic
//  (which is already covered by EncodeDecodeRoundTripTable1) is
//  not re-tested here.

#if MP3PACKER_HAS_SSE41_KERNELS
TEST(HuffmanIsa, Sse41ForwardersLink) {
    std::array<std::uint8_t, 32> buf{};
    BitReader r{std::span<const std::uint8_t>{buf}};
    QuantPair out0{};
    auto dec = mp3packer::simd::huffman_decode_big_values_sse41(
        r, 1, 0, std::span<QuantPair>{&out0, 0});
    EXPECT_TRUE(dec.has_value());
    EXPECT_EQ(*dec, 0u);

    BitWriter w{std::span<std::uint8_t>{buf}};
    auto enc = mp3packer::simd::huffman_encode_big_values_sse41(
        w, 1, std::span<const QuantPair>{&out0, 0});
    EXPECT_TRUE(enc.has_value());
}
#endif

#if MP3PACKER_HAS_AVX2_KERNELS
TEST(HuffmanIsa, Avx2ForwardersLink) {
    std::array<std::uint8_t, 32> buf{};
    BitReader r{std::span<const std::uint8_t>{buf}};
    QuantPair out0{};
    auto dec = mp3packer::simd::huffman_decode_big_values_avx2(
        r, 1, 0, std::span<QuantPair>{&out0, 0});
    EXPECT_TRUE(dec.has_value());
    EXPECT_EQ(*dec, 0u);

    BitWriter w{std::span<std::uint8_t>{buf}};
    auto enc = mp3packer::simd::huffman_encode_big_values_avx2(
        w, 1, std::span<const QuantPair>{&out0, 0});
    EXPECT_TRUE(enc.has_value());
}
#endif

#if MP3PACKER_HAS_AVX512_KERNELS
TEST(HuffmanIsa, Avx512ForwardersLink) {
    std::array<std::uint8_t, 32> buf{};
    BitReader r{std::span<const std::uint8_t>{buf}};
    QuantPair out0{};
    auto dec = mp3packer::simd::huffman_decode_big_values_avx512(
        r, 1, 0, std::span<QuantPair>{&out0, 0});
    EXPECT_TRUE(dec.has_value());
    EXPECT_EQ(*dec, 0u);

    BitWriter w{std::span<std::uint8_t>{buf}};
    auto enc = mp3packer::simd::huffman_encode_big_values_avx512(
        w, 1, std::span<const QuantPair>{&out0, 0});
    EXPECT_TRUE(enc.has_value());
}
#endif