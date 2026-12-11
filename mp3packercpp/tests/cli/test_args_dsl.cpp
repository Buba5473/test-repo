// ============================================================================
//  Regression tests for the table-DSL CLI parser.
//  ---------------------------------------------------------------------------
//  A table refactor can silently drop a row or mis-wire an alias. These
//  tests lock in:
//    * every canonical option still parses (completeness);
//    * every alias resolves to the same effect as its canonical name;
//    * arity / equals-form rules are unchanged;
//    * mode exclusivity keeps the --estimate repeat exception.
//
//  License: MIT
// ============================================================================
#include "args_test_util.hpp"
#include <gtest/gtest.h>
#include <string>
#include <string_view>
#include <vector>

using namespace mp3packer::cli::args;
using mp3packer::cli::args::testutil::parse;

namespace {

ParseArgsResult parse_vec(std::vector<std::string> args)
{
    std::vector<char*> argv;
    argv.reserve(args.size());
    for (auto& s : args) argv.push_back(s.data());
    return parse_args(static_cast<int>(argv.size()), argv.data());
}

struct Row { std::string_view name; std::string_view value; };

// One entry per canonical option in kOptionRules.
constexpr Row kAllOptions[] = {
    {"--optimize", ""}, {"--vbr", ""}, {"--recompress", ""},
    {"--analyze", ""}, {"--estimate", ""}, {"--layout-only", ""},
    {"--smallest-cbr", ""}, {"--verify-xing", ""}, {"--self-test", ""},
    {"--validate", ""},
    {"--cbr", "128"}, {"--abr", "128"}, {"--seek-toc", "0.5"},
    {"--output", "out.mp3"}, {"--min-bitrate", "128"}, {"--jobs", "2"},
    {"--depth", "quick"}, {"--seed", "1"}, {"--fuzz-lite", "10"},
    {"--max-frames", "10"}, {"--chunk-frames", "auto"},
    {"--fill-reservoir-max-raise", "2"},
    {"--vbr-header", "xing"}, {"--lang", "en"},
    {"--help", ""}, {"--version", ""}, {"--dry-run", ""}, {"--force", ""},
    {"--no-crc", ""}, {"--skip-existing", ""}, {"--delete-input", ""},
    {"--recursive", ""}, {"--no-recursive", ""}, {"--follow-symlinks", ""},
    {"--include-hidden", ""}, {"--quiet", ""}, {"--verbose", ""},
    {"-vv", ""}, {"--serial", ""}, {"--no-id3", ""}, {"--no-xing", ""},
    {"--verify", ""}, {"--preserve-vbri-body", ""}, {"--streamable", ""},
    {"--no-shrink", ""}, {"--shrink", ""}, {"--no-padding", ""},
    {"--verify-crc", ""}, {"--uniform-padding", ""},
    {"--tolerate-bad-frames", ""}, {"--debug-parse", ""}, {"--repair", ""},
    {"--push-backward", ""}, {"--push-forward", ""},
    {"--fill-reservoir", ""}, {"--no-fill-reservoir", ""},
};

}  // namespace

TEST(CliArgsDsl, EveryCanonicalOptionParses)
{
    for (const auto& r : kAllOptions) {
        std::vector<std::string> argv{"mp3packer", std::string{r.name}};
        if (!r.value.empty()) argv.emplace_back(r.value);
        argv.emplace_back("in.mp3");
        const auto res = parse_vec(argv);
        EXPECT_TRUE(res.ok) << "option " << r.name << ": " << res.error;
    }
}

TEST(CliArgsDsl, AliasesMatchCanonical)
{
    EXPECT_EQ(parse({"mp3packer", "--threads", "4", "in.mp3"}).options.jobs,
              parse({"mp3packer", "--jobs", "4", "in.mp3"}).options.jobs);
    EXPECT_EQ(parse({"mp3packer", "--ib", "in.mp3"}).options.mode,
              parse({"mp3packer", "--smallest-cbr", "in.mp3"}).options.mode);
    EXPECT_EQ(parse({"mp3packer", "--skip-bad-frames", "in.mp3"})
                  .options.tolerate_bad_frames,
              parse({"mp3packer", "--tolerate-bad-frames", "in.mp3"})
                  .options.tolerate_bad_frames);
    EXPECT_EQ(parse({"mp3packer", "--self-test-depth", "full", "in.mp3"})
                  .options.self_test_depth,
              parse({"mp3packer", "--depth", "full", "in.mp3"})
                  .options.self_test_depth);
    EXPECT_EQ(parse({"mp3packer", "-t", "in.mp3"}).options.mode,
              parse({"mp3packer", "--estimate", "in.mp3"}).options.mode);
    EXPECT_EQ(parse({"mp3packer", "--test", "in.mp3"}).options.mode,
              parse({"mp3packer", "--estimate", "in.mp3"}).options.mode);
    EXPECT_TRUE(parse({"mp3packer", "-h"}).options.show_help);
    EXPECT_TRUE(parse({"mp3packer", "-f", "in.mp3"}).options.force_overwrite);
    EXPECT_TRUE(parse({"mp3packer", "-q", "in.mp3"}).options.verbosity == -1);
    EXPECT_TRUE(parse({"mp3packer", "-v", "in.mp3"}).options.verbosity == 1);
    EXPECT_TRUE(parse({"mp3packer", "-vv", "in.mp3"}).options.verbosity == 2);
    EXPECT_TRUE(parse({"mp3packer", "-r", "in.mp3"}).options.push_backward);
    EXPECT_TRUE(parse({"mp3packer", "-R", "in.mp3"}).options.push_forward);
    EXPECT_EQ(parse({"mp3packer", "-b", "192", "in.mp3"}).options.min_bitrate_kbps,
              parse({"mp3packer", "--min-bitrate", "192", "in.mp3"})
                  .options.min_bitrate_kbps);
    EXPECT_EQ(parse({"mp3packer", "-o", "x.mp3", "in.mp3"}).options.output_path,
              parse({"mp3packer", "--output", "x.mp3", "in.mp3"})
                  .options.output_path);
    EXPECT_EQ(parse({"mp3packer", "-L", "ru", "in.mp3"}).options.lang,
              parse({"mp3packer", "--lang", "ru", "in.mp3"}).options.lang);
}

TEST(CliArgsDsl, EqualsFormOnlyWhereDeclared)
{
    EXPECT_TRUE(parse({"mp3packer", "--lang=ru", "in.mp3"}).ok);
    EXPECT_TRUE(parse({"mp3packer", "--vbr-header=vbri", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"mp3packer", "--lang=", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"mp3packer", "--vbr-header=", "in.mp3"}).ok);
    // Options without equals support must stay unknown, not silently accept.
    EXPECT_FALSE(parse({"mp3packer", "--jobs=4", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"mp3packer", "--no-crc=1", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"mp3packer", "--depth=full", "in.mp3"}).ok);
}

TEST(CliArgsDsl, ModeExclusivityKeepsEstimateException)
{
    EXPECT_TRUE(parse({"mp3packer", "--estimate", "--estimate", "in.mp3"}).ok);
    EXPECT_TRUE(parse({"mp3packer", "-t", "--estimate", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"mp3packer", "--optimize", "--optimize", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"mp3packer", "--analyze", "--estimate", "in.mp3"}).ok);
}

TEST(CliArgsDsl, MissingValueUsesCanonicalName)
{
    const auto r = parse({"mp3packer", "--threads"});
    ASSERT_FALSE(r.ok);
    EXPECT_NE(r.error.find("--jobs"), std::string::npos);
}

TEST(CliArgsDsl, RepairStillImpliesTolerate)
{
    const auto r = parse({"mp3packer", "--repair", "in.mp3"});
    ASSERT_TRUE(r.ok);
    EXPECT_TRUE(r.options.repair);
    EXPECT_TRUE(r.options.tolerate_bad_frames);
}

TEST(CliArgsDsl, SeekTocStillRejectsNaN)
{
    EXPECT_FALSE(parse({"mp3packer", "--seek-toc", "nan", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"mp3packer", "--seek-toc", "inf", "in.mp3"}).ok);
    EXPECT_TRUE(parse({"mp3packer", "--seek-toc", "0.25", "in.mp3"}).ok);
}