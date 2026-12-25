// mp3packercpp — Huffman / reservoir boundary tests + LUT oracle.
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <vector>
#include "core/huffman.hpp"
#include "core/bit_reservoir.hpp"
using namespace mp3packer;
using namespace mp3packer::core;

TEST(HuffmanBounds, TableAndCountGuards) {
    std::array<u8, 64> buf{};
    BitReader r{std::span<const u8>{buf}};
    EXPECT_FALSE(decode_big_values(r, 32, 4).has_value());
    EXPECT_FALSE(decode_big_values(r, 0, 289).has_value());
    auto zero = decode_big_values(r, 7, 0);
    ASSERT_TRUE(zero.has_value());
    EXPECT_TRUE(zero->empty());
    std::vector<QuantPair> big(289);
    EXPECT_EQ(compute_region_cost_scalar(big, get_huffman_table(7)),
              kImpossibleCost);
    BitWriter w{std::span<u8>{buf}};
    EXPECT_FALSE(encode_big_values(w, 33, {}).has_value());
}

TEST(HuffmanCostLut, MatchesBitCost) {
    for (u8 t = 0; t < 32; ++t) {
        const auto& tbl = get_huffman_table(t);
        if (tbl.encode.empty()) continue;
        const auto* lut = huffman_cost_lut(tbl);
        ASSERT_NE(lut, nullptr) << "table " << int(t);
        const u32 ext = huffman_ext_max(tbl.linbits);
        for (i16 x = -20; x <= 20; ++x) {
            for (i16 y = -20; y <= 20; ++y) {
                QuantPair p{x, y};
                const auto ref = bit_cost(tbl, p);
                const u32 ax = p.abs_x(), ay = p.abs_y();
                std::size_t got = kImpossibleCost;
                if (ax <= tbl.max_x + ext && ay <= tbl.max_y + ext) {
                    const u32 cx = std::min<u32>(ax, tbl.max_x);
                    const u32 cy = std::min<u32>(ay, tbl.max_y);
                    const u8 c = (*lut)[(cx << 4) | cy];
                    if (c != 0) got = c;
                }
                ASSERT_EQ(got, ref) << "t=" << int(t)
                                    << " x=" << x << " y=" << y;
            }
        }
    }
}

TEST(Reservoir, MaxBorrow511Bytes) {
    std::vector<FrameInput> in(2);
    in[0].main_data_bits = BitCount{0};
    in[0].slot_bits      = BitCount{8 * 600};
    in[1].main_data_bits = BitCount{8 * 100 + 4088};
    in[1].slot_bits      = BitCount{8 * 100};
    BitReservoirSolver s;
    ASSERT_TRUE(s.can_satisfy(in));
    auto out = s.solve(in);
    ASSERT_TRUE(out.has_value());
    EXPECT_EQ((*out)[1].borrowed_bits.value, 4088u);
    in[1].main_data_bits.value += 8;   // 512 bytes: over the 9-bit field
    EXPECT_FALSE(BitReservoirSolver{}.can_satisfy(in));
}

// Regression: large synthetic slots must not trip OverflowDetected
// (the per-frame bound belongs to the diagnostic prefix sums only).
TEST(Reservoir, LargeSyntheticSlotSolves) {
std::vector<FrameInput> in(2);
in[0].main_data_bits = BitCount{0};
in[0].slot_bits      = BitCount{8 * 2000};   // > kMaxFrameBytes * 8
in[1].main_data_bits = BitCount{8 * 600};
in[1].slot_bits      = BitCount{8 * 100};
BitReservoirSolver s;
auto out = s.solve(in);
ASSERT_TRUE(out.has_value());
EXPECT_EQ((*out)[1].borrowed_bits.value, 8u * 500u);
}