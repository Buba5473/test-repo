// Regression tests for the consolidated patch. License: MIT.
#include "core/bit_reservoir.hpp"
#include "core/frame_packer.hpp"
#include "core/mpeg_tables.hpp"
#include "core/parse.hpp"
#include "cli/dir_processor.hpp"
#include "cli/i18n.hpp"
#include <gtest/gtest.h>
#include <vector>
using namespace mp3packer;
using namespace mp3packer::core;

TEST(Mp3Patch, ArenaViewOverflowSafe) {
    FrameArena a;
    ArenaRef bad{0xFFFFFFF0u, 0x20u};   // offset+count wraps on 32-bit
    EXPECT_TRUE(a.big_values_view(bad).empty());
    EXPECT_TRUE(a.count1_view(bad).empty());
    EXPECT_TRUE(a.scalefac_bits_view(bad).empty());
}

TEST(Mp3Patch, ExcludeSuffixFilter) {
    auto f = mp3packer::cli::filters::exclude_suffix(".optimized.mp3");
    EXPECT_FALSE(f("song.optimized.mp3", 10));
    EXPECT_FALSE(f("song.OPTIMIZED.MP3", 10));
    EXPECT_TRUE (f("song.mp3", 10));
}

TEST(Mp3Patch, TrfDegradesInsteadOfThrow) {
    namespace i = mp3packer::cli::i18n;
    i::set_language(i::Lang::English);
    EXPECT_NO_THROW((void)i::trf(i::Str::MsgAnalysisFrames,
                                 std::string_view{"not-a-number"}));
}

TEST(Mp3Patch, MinimizeReservoirDrainsEveryFrame) {
    ReservoirConfig cfg;
    cfg.minimize_reservoir = true;
    BitReservoirSolver s{cfg};
    std::vector<FrameInput> in(3);
    for (auto& f : in) {
        f.main_data_bits = BitCount{100};
        f.slot_bits      = BitCount{1200};
    }
    auto rc = s.solve(std::span<const FrameInput>{in});
    ASSERT_TRUE(rc.has_value());
    for (const auto& o : *rc) EXPECT_EQ(o.reservoir_after_bits.value, 0u);
}

TEST(Mp3Patch, ScalefactorLayoutLongScfsi) {
    FrameHeader h{};
    h.version = MpegVersion::Mpeg1;
    GranuleChannelSideInfo gc{};
    gc.scalefac_compress = 5;
    auto full = detail::scalefactor_layout(gc, h, 0, 0);
    ASSERT_TRUE(full.has_value());
    EXPECT_EQ(full->total, 22u);
    EXPECT_EQ(full->count, 22u);
    auto inh = detail::scalefactor_layout(gc, h, 1, 0x0Fu);
    ASSERT_TRUE(inh.has_value());
    EXPECT_EQ(inh->count, 1u);
    EXPECT_EQ(inh->dest[0], 21u);
}

TEST(Mp3Patch, OutOfMemoryErrorCodeExists) {
    EXPECT_EQ(to_string(ReservoirError::OutOfMemory), "out of memory");
}

TEST(Mp3Patch, FrameBytesGuardArbitraryKbps) {
    (void)mpeg_tables::frame_bytes(MpegVersion::Mpeg1, 44100, 0xFFFFFFFFu, false);
    SUCCEED();
}
