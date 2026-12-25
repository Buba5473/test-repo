// mp3packercpp — CLI argument-parser and i18n regression tests
#include <gtest/gtest.h>
#include <string>
#include <vector>
#include "cli/args.hpp"
#include "cli/i18n.hpp"
using namespace mp3packer::cli;
namespace {
args::ParseArgsResult parse(std::vector<std::string> tok) {
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>("mp3packer"));
    for (auto& s : tok) argv.push_back(const_cast<char*>(s.c_str()));
    return args::parse_args(static_cast<int>(argv.size()), argv.data());
}
unsigned placeholders(std::string_view s) {
    unsigned n = 0;
    for (std::size_t i = 0; i < s.size(); ++i)
        if (s[i] == '{') {
            if (i + 1 < s.size() && s[i + 1] == '{') ++i; else ++n;
        }
    return n;
}
}  // namespace
TEST(Args, DefaultOptimize) {
    auto r = parse({"in.mp3"});
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.options.mode, args::CliMode::Optimize);
}
TEST(Args, ConflictingModes) {
    EXPECT_FALSE(parse({"--vbr", "--analyze", "in.mp3"}).ok);
}
TEST(Args, JobsValidation) {
    // 0 = auto: val_jobs accepts it; resolve_thread_count maps it to
    // hardware_concurrency (capped). Reject only out-of-range values.
    const auto zero = parse({"--jobs", "0", "in.mp3"});
    ASSERT_TRUE(zero.ok);
    EXPECT_EQ(zero.options.jobs, 0u);
    EXPECT_TRUE(parse({"--jobs", "4", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"--jobs", "257", "in.mp3"}).ok);
    EXPECT_FALSE(parse({"--jobs", "4x", "in.mp3"}).ok);
}
TEST(I18n, PlaceholderParity) {
    for (unsigned k = 0; k < static_cast<unsigned>(i18n::Str::_Count); ++k) {
        i18n::set_language(i18n::Lang::English);
        const auto en = i18n::tr(static_cast<i18n::Str>(k));
        i18n::set_language(i18n::Lang::Russian);
        const auto ru = i18n::tr(static_cast<i18n::Str>(k));
        EXPECT_EQ(placeholders(en), placeholders(ru)) << "key " << k;
    }
    i18n::set_language(i18n::Lang::English);
}

// Regression: alias / short equals forms.
TEST(Args, EqualsFormAcceptsAliases) {
    const auto r = parse({"--threads=4", "in.mp3"});
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.options.jobs, 4u);
    const auto d = parse({"--self-test-depth=full", "--self-test"});
    ASSERT_TRUE(d.ok);
    EXPECT_EQ(d.options.self_test_depth, 1);
}
TEST(Args, ShortAliasEqualsForm) {
    const auto r = parse({"-o=out.mp3", "in.mp3"});
    ASSERT_TRUE(r.ok);
    ASSERT_TRUE(r.options.output_path.has_value());
    EXPECT_EQ(r.options.output_path->filename().string(), "out.mp3");
    const auto b = parse({"-b=128", "in.mp3"});
    ASSERT_TRUE(b.ok);
    ASSERT_TRUE(b.options.min_bitrate_kbps.has_value());
    EXPECT_EQ(*b.options.min_bitrate_kbps, 128u);
}
TEST(Args, AttachedShortValueStillRejected) {
    EXPECT_FALSE(parse({"-output", "in.mp3"}).ok);
}

TEST(Args, SelfTestFlagsRouteWithoutMode) {
    const auto d = parse({"--depth", "quick"});
    ASSERT_TRUE(d.ok); EXPECT_EQ(d.options.mode, args::CliMode::SelfTest);
    const auto s = parse({"--seed", "42"});
    ASSERT_TRUE(s.ok); EXPECT_EQ(s.options.mode, args::CliMode::SelfTest);
    const auto dr = parse({"--dry-run", "--depth", "quick"});
    ASSERT_TRUE(dr.ok); EXPECT_EQ(dr.options.mode, args::CliMode::SelfTest);
}