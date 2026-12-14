// ============================================================================
//  Unit tests for the built-in self-test engine and its synthetic corpus.
//  License: MIT
// ============================================================================
#include "cli/self_test.hpp"
#include "cli/self_test_corpus.hpp"
#include "core/parse.hpp"
#include <gtest/gtest.h>

using namespace mp3packer;
using namespace mp3packer::cli::selftest;

TEST(SelfTest, QuickDepthPasses)
{
    Config cfg;
    cfg.depth = Depth::Quick;
    cfg.seed = 42;
    cfg.fuzz_iterations = 64;
    const auto rep = run(cfg);
    for (const auto& f : rep.failures) ADD_FAILURE() << f;
    EXPECT_GT(rep.cases_passed, 0u);
    EXPECT_EQ(rep.cases_failed, 0u);
    EXPECT_EQ(rep.fuzz_failures, 0u);
    EXPECT_FALSE(rep.invariants.empty());
    for (const auto& c : rep.invariants) {
        EXPECT_NE(c.status, Check::Status::Failed) << c.name << ": " << c.detail;
    }
    EXPECT_TRUE(rep.ok());
}

TEST(SelfTest, SeedIsReproducible)
{
    Config a; a.seed = 7;
    Config b; b.seed = 7;
    const auto ra = run(a);
    const auto rb = run(b);
    EXPECT_EQ(ra.cases_total, rb.cases_total);
    EXPECT_EQ(ra.cases_passed, rb.cases_passed);
    EXPECT_EQ(ra.cases_failed, rb.cases_failed);
}

TEST(SelfTestCorpus, GeneratedFramesParseStrictly)
{
    FrameSpec s;
    s.big_values = 48; s.table = 7; s.table_b = 7; s.count1_quads = 8;
    for (u32 i = 0; i < 8; ++i) {
        s.seed = 1000 + i;
        const auto f = make_frame(s);
        ASSERT_FALSE(f.empty()) << "frame " << i << " did not fit its slot";
        core::Mp3Parser parser{};
        auto rc = parser.parse(ByteView{f});
        ASSERT_TRUE(rc.has_value()) << "frame " << i << ": "
                                    << to_string(rc.error());
        EXPECT_EQ(rc->frames.size(), 1u);
    }
}

TEST(SelfTestCorpus, IndependentGeometryMatchesCore)
{
    for (auto v : {core::MpegVersion::Mpeg1, core::MpegVersion::Mpeg2}) {
        for (u8 br = 1; br <= 14; ++br) {
            FrameSpec s;
            s.version = v; s.bitrate_idx = br;
            core::FrameHeader h{};
            h.version = v; h.layer = core::MpegLayer::Layer3;
            h.bitrate_idx = br; h.samplerate_idx = 0;
            EXPECT_EQ(frame_bytes_of(s), h.frame_bytes());
        }
    }
}

TEST(SelfTestCorpus, CrcReferencePinnedVector)
{
    const u8 zero = 0;
    EXPECT_EQ(crc16_reference(0xFFFFu, &zero, 1), 0xFD02u);
}