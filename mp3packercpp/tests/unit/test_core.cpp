// mp3packercpp — core regression tests
#include <gtest/gtest.h>
#include <cstring>
#include "core/ape_tag.hpp"
#include "core/bit_reservoir.hpp"
#include "core/huffman.hpp"
#include "core/frame_packer.hpp"
#include "core/vbr_cbr.hpp"
#include "simd/huffman_dispatch.hpp"
using namespace mp3packer;
using namespace mp3packer::core;

TEST(ApeTag, TotalSizeIncludesFooterNotHeader) {
    std::vector<u8> buf(96, 0);
    const usize off = 32;
    u8* p = buf.data() + off;
    std::memcpy(p, "APETAGEX", 8);
    p[10] = 0x07; p[11] = 0xD0;   // version 2000
    p[15] = 43;                   // size = 11 item bytes + 32 footer
    p[19] = 1;                    // one item
    auto rc = read_ape_footer(ByteView{buf}, off);
    ASSERT_TRUE(rc.has_value() && rc->has_value());
    EXPECT_EQ((*rc)->total_size(), 43u);
}
TEST(BitIo, ReadClampsOverwideRequest) {
    std::array<u8, 4> b{0xFF, 0xFF, 0xFF, 0xFF};
    BitReader r{std::span<const u8>{b}};
    EXPECT_EQ(r.read(64), 0xFFFFFFFFu);
    EXPECT_TRUE(r.ok());
}
TEST(Reservoir, FeasiblePlanSolves) {
    std::vector<FrameInput> in(3);
    in[0].main_data_bits = BitCount{100}; in[0].slot_bits = BitCount{1200};
    in[1].main_data_bits = BitCount{500}; in[1].slot_bits = BitCount{1200};
    in[2].main_data_bits = BitCount{900}; in[2].slot_bits = BitCount{400};
    BitReservoirSolver s;
    EXPECT_TRUE(s.can_satisfy(in));
    auto out = s.solve(in);
    ASSERT_TRUE(out.has_value());
    EXPECT_EQ((*out)[2].borrowed_bits.value % 8u, 0u);
}
TEST(Huffman, SimdMatchesScalar) {
    const auto& t = get_huffman_table(7);
    std::vector<QuantPair> pairs;
    for (int i = 0; i < 64; ++i)
        pairs.push_back(QuantPair{static_cast<i16>(i % 5),
                                  static_cast<i16>((i / 5) % 5)});
    EXPECT_EQ(simd::dispatch::compute_region_cost(pairs, t),
              compute_region_cost_scalar(pairs, t));
}
TEST(Geometry, ReferenceFrameSize) {
    FrameHeader h{};
    h.version = MpegVersion::Mpeg1; h.layer = MpegLayer::Layer3;
    h.bitrate_idx = 9; h.samplerate_idx = 0; h.mode = ChannelMode::Stereo;
    EXPECT_EQ(h.frame_bytes(), 417u);
}
TEST(Classify, CbrVsVbr) {
    std::array<u32, 16> hist{};
    hist[9] = 100;
    EXPECT_EQ(detail::classify_mode(hist, 100).mode, BitrateMode::CBR);
    hist[10] = 50;
    EXPECT_EQ(detail::classify_mode(hist, 150).mode, BitrateMode::VBR);
}