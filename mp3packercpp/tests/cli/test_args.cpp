// ============================================================================
//  Unit tests for the CLI argument parser.
//  ---------------------------------------------------------------------------
//  The parser was extracted from main.cpp's anonymous namespace into a
//  public module (cli/args.hpp) so that it can be unit-tested. Every
//  mode, flag, and error path is covered here.
//
//  License: MIT
// ============================================================================

#include "cli/args.hpp"
#include "args_test_util.hpp"

#include <gtest/gtest.h>

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

using namespace mp3packer::cli::args;

using mp3packer::cli::args::testutil::parse;

TEST(CliArgs, EmptyArgvFails) {
    auto r = parse({"mp3packer"});
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.error.empty());
}

TEST(CliArgs, MinimalInputSucceeds) {
    auto r = parse({"mp3packer", "input.mp3"});
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.options.input_path, fs::path{"input.mp3"});
    EXPECT_EQ(r.options.mode, CliMode::Optimize);
}

TEST(CliArgs, HelpShortCircuits) {
    auto r = parse({"mp3packer", "--help"});
    EXPECT_TRUE(r.ok);
    EXPECT_TRUE(r.options.show_help);
}

TEST(CliArgs, VersionShortCircuits) {
    auto r = parse({"mp3packer", "--version"});
    EXPECT_TRUE(r.ok);
    EXPECT_TRUE(r.options.show_version);
}

TEST(CliArgs, UnknownOptionFails) {
    auto r = parse({"mp3packer", "--nonsense"});
    EXPECT_FALSE(r.ok);
}

TEST(CliArgs, MissingValueFails) {
    auto r = parse({"mp3packer", "--cbr"});
    EXPECT_FALSE(r.ok);
}

TEST(CliArgs, ModeConflictFails) {
    auto r = parse({"mp3packer", "--cbr", "128", "--vbr", "input.mp3"});
    EXPECT_FALSE(r.ok);
}

TEST(CliArgs, CbrParsesBitrate) {
    auto r = parse({"mp3packer", "--cbr", "192", "input.mp3"});
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.options.cbr_target_kbps, 192u);
    EXPECT_EQ(r.options.mode, CliMode::Cbr);
}

TEST(CliArgs, CbrInvalidBitrateFails) {
    auto r = parse({"mp3packer", "--cbr", "999", "input.mp3"});
    EXPECT_FALSE(r.ok);
}

TEST(CliArgs, PushBackwardAndForwardConflict) {
    auto r = parse({"mp3packer", "-r", "-R", "input.mp3"});
    EXPECT_FALSE(r.ok);
}

TEST(CliArgs, JobsParsed) {
    auto r = parse({"mp3packer", "--jobs", "4", "input.mp3"});
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.options.jobs, 4u);
}

TEST(CliArgs, JobsZeroFails) {
    auto r = parse({"mp3packer", "--jobs", "0", "input.mp3"});
    EXPECT_FALSE(r.ok);
}

TEST(CliArgs, SerialSetsJobsToOne) {
    auto r = parse({"mp3packer", "--serial", "input.mp3"});
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.options.jobs, 1u);
}

TEST(CliArgs, LangParsed) {
    auto r = parse({"mp3packer", "--lang", "ru", "input.mp3"});
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.options.lang, mp3packer::cli::i18n::Lang::Russian);
}

TEST(CliArgs, LangEqualsFormParsed) {
    auto r = parse({"mp3packer", "--lang=en", "input.mp3"});
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.options.lang, mp3packer::cli::i18n::Lang::English);
}

TEST(CliArgs, LangUnknownFails) {
    auto r = parse({"mp3packer", "--lang", "zz", "input.mp3"});
    EXPECT_FALSE(r.ok);
}

TEST(CliArgs, SeekTocFraction) {
    auto r = parse({"mp3packer", "--seek-toc", "0.25", "input.mp3"});
    EXPECT_TRUE(r.ok);
    EXPECT_DOUBLE_EQ(r.options.seek_fraction, 0.25);
    EXPECT_EQ(r.options.mode, CliMode::SeekToc);
}

TEST(CliArgs, SeekTocInvalidFractionFails) {
    auto r = parse({"mp3packer", "--seek-toc", "2.0", "input.mp3"});
    EXPECT_FALSE(r.ok);
}

TEST(CliArgs, OutputPathParsed) {
    auto r = parse({"mp3packer", "-o", "out.mp3", "input.mp3"});
    EXPECT_TRUE(r.ok);
    ASSERT_TRUE(r.options.output_path.has_value());
    EXPECT_EQ(*r.options.output_path, fs::path{"out.mp3"});
}

TEST(CliArgs, UnexpectedExtraArgFails) {
    auto r = parse({"mp3packer", "a.mp3", "b.mp3"});
    EXPECT_FALSE(r.ok);
}

TEST(CliArgs, NoCrcSetsRecomputeFalse) {
    auto r = parse({"mp3packer", "--no-crc", "input.mp3"});
    EXPECT_TRUE(r.ok);
    EXPECT_FALSE(r.options.recompute_crc);
}

TEST(CliArgs, DefaultRecomputeCrcIsTrue) {
    auto r = parse({"mp3packer", "input.mp3"});
    EXPECT_TRUE(r.ok);
    EXPECT_TRUE(r.options.recompute_crc);
}

TEST(CliArgs, MinBitrateParsed) {
    auto r = parse({"mp3packer", "-b", "192", "input.mp3"});
    EXPECT_TRUE(r.ok);
    ASSERT_TRUE(r.options.min_bitrate_kbps.has_value());
    EXPECT_EQ(*r.options.min_bitrate_kbps, 192u);
}

TEST(CliArgs, AbrParsesBitrate) {
    auto r = parse({"mp3packer", "--abr", "128", "input.mp3"});
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.options.cbr_target_kbps, 128u);
    EXPECT_EQ(r.options.mode, CliMode::Abr);
}

TEST(CliArgs, AbrInvalidBitrateFails) {
    auto r = parse({"mp3packer", "--abr", "999", "input.mp3"});
    EXPECT_FALSE(r.ok);
}

// --vbr-header принимает как форму с пробелом, так и форму с равно.
TEST(CliArgs, VbrHeaderEqualsForm) {
    auto r1 = parse({"mp3packer", "--vbr-header", "vbri", "in.mp3"});
    ASSERT_TRUE(r1.ok);
    EXPECT_EQ(r1.options.vbr_header, "vbri");

    auto r2 = parse({"mp3packer", "--vbr-header=vbri", "in.mp3"});
    ASSERT_TRUE(r2.ok);
    EXPECT_EQ(r2.options.vbr_header, "vbri");

    // Недопустимое значение отклоняется в обеих формах.
    auto r3 = parse({"mp3packer", "--vbr-header", "bogus", "in.mp3"});
    EXPECT_FALSE(r3.ok);
    auto r4 = parse({"mp3packer", "--vbr-header=bogus", "in.mp3"});
    EXPECT_FALSE(r4.ok);
}

TEST(CliArgs, AbrAndCbrConflict) {
    auto r = parse({"mp3packer", "--abr", "128",
                    "--cbr", "192", "input.mp3"});
    EXPECT_FALSE(r.ok);
}