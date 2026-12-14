// Tests for --max-frames, --dry-run modifier, --recompress, empty "=value".
#include "args_test_util.hpp"
#include <gtest/gtest.h>
using namespace mp3packer::cli::args;
using mp3packer::cli::args::testutil::parse;

TEST(CliArgsExtra, MaxFramesParsed) {
    auto r = parse({"mp3packer", "--max-frames", "1000", "in.mp3"});
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.options.max_frames, 1000u);
}
TEST(CliArgsExtra, MaxFramesZeroAllowed) {
    auto r = parse({"mp3packer", "--max-frames", "0", "in.mp3"});
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.options.max_frames, 0u);
}
TEST(CliArgsExtra, MaxFramesInvalidRejected) {
    EXPECT_FALSE(parse({"mp3packer", "--max-frames", "abc", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"mp3packer", "--max-frames", "12x", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"mp3packer", "--max-frames", "in.mp3"}).ok);
}
TEST(CliArgsExtra, DryRunAloneIsEstimate) {
    auto r = parse({"mp3packer", "--dry-run", "in.mp3"});
    ASSERT_TRUE(r.ok);
    EXPECT_TRUE(r.options.dry_run);
    EXPECT_EQ(r.options.mode, CliMode::Estimate);
}
TEST(CliArgsExtra, DryRunKeepsExplicitMode) {
    auto r = parse({"mp3packer", "--cbr", "192", "--dry-run", "in.mp3"});
    ASSERT_TRUE(r.ok);
    EXPECT_TRUE(r.options.dry_run);
    EXPECT_EQ(r.options.mode, CliMode::Cbr);
    auto r2 = parse({"mp3packer", "--dry-run", "--optimize", "in.mp3"});
    ASSERT_TRUE(r2.ok);
    EXPECT_EQ(r2.options.mode, CliMode::Optimize);
}
TEST(CliArgsExtra, RecompressMode) {
    auto r = parse({"mp3packer", "--recompress", "in.mp3"});
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.options.mode, CliMode::Recompress);
}
TEST(CliArgsExtra, EmptyEqualsValueRejected) {
    EXPECT_FALSE(parse({"mp3packer", "--vbr-header=", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"mp3packer", "--lang=", "in.mp3"}).ok);
}

TEST(CliArgsExtra, SeekTocRejectsNaNAndInf) {
    EXPECT_FALSE(parse({"mp3packer", "--seek-toc", "nan", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"mp3packer", "--seek-toc", "inf", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"mp3packer", "--seek-toc", "-nan", "in.mp3"}).ok);
    EXPECT_TRUE(parse({"mp3packer", "--seek-toc", "0.5", "in.mp3"}).ok);
}

TEST(CliArgsExtra, RepairImpliesTolerateBadFrames) {
    auto r = parse({"mp3packer", "--repair", "in.mp3"});
    ASSERT_TRUE(r.ok);
    EXPECT_TRUE(r.options.repair);
    EXPECT_TRUE(r.options.tolerate_bad_frames);
}

TEST(CliArgsExtra, AliasesNormalise) {
    auto a = parse({"mp3packer", "--threads", "4", "in.mp3"});
    ASSERT_TRUE(a.ok);
    EXPECT_EQ(a.options.jobs, 4u);
    auto b = parse({"mp3packer", "--skip-bad-frames", "in.mp3"});
    ASSERT_TRUE(b.ok);
    EXPECT_TRUE(b.options.tolerate_bad_frames);
    auto c = parse({"mp3packer", "-t", "in.mp3"});
    ASSERT_TRUE(c.ok);
    EXPECT_EQ(c.options.mode, CliMode::Estimate);
}