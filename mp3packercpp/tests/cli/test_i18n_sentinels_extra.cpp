// ============================================================================
//  Additional i18n sentinels for tail keys.
//  License: MIT
// ============================================================================
#include "cli/i18n.hpp"
#include <gtest/gtest.h>
#include <string>
#include <string_view>

using namespace mp3packer::cli::i18n;

namespace {
std::string en(Str k) { set_language(Lang::English); return std::string{tr(k)}; }
std::string ru(Str k) { set_language(Lang::Russian); return std::string{tr(k)}; }
}  // namespace

TEST(I18nSentinelsExtra, StreamLyrics) {
    EXPECT_NE(en(Str::MsgStreamLyrics).find("Lyrics3"), std::string::npos);
    EXPECT_NE(ru(Str::MsgStreamLyrics).find("Lyrics3"), std::string::npos);
}
TEST(I18nSentinelsExtra, StreamLayer) {
    EXPECT_NE(en(Str::MsgStreamLayer).find("Layer"), std::string::npos);
    EXPECT_NE(ru(Str::MsgStreamLayer).find("Слой"), std::string::npos);
}
TEST(I18nSentinelsExtra, StreamEmphasis) {
    EXPECT_NE(en(Str::MsgStreamEmphasis).find("Emphasis"), std::string::npos);
    EXPECT_NE(ru(Str::MsgStreamEmphasis).find("Emphasis"), std::string::npos);
}
TEST(I18nSentinelsExtra, StreamId3v2Body) {
    EXPECT_NE(en(Str::MsgStreamId3v2Body).find("ID3v2"), std::string::npos);
    EXPECT_NE(ru(Str::MsgStreamId3v2Body).find("ID3v2"), std::string::npos);
}
TEST(I18nSentinelsExtra, ValidateBitrateFormatsWithTwoArgs) {
    set_language(Lang::English);
    EXPECT_NO_THROW((void)trf(Str::MsgValidateBitrate, 128u,
                              std::string_view{"CBR"}));
    set_language(Lang::Russian);
    EXPECT_NO_THROW((void)trf(Str::MsgValidateBitrate, 128u,
                              std::string_view{"CBR"}));
}
TEST(I18nSentinelsExtra, BatchSkippedFormatsOneArg) {
    set_language(Lang::English);
    EXPECT_NO_THROW((void)trf(Str::MsgBatchSkipped,
                              std::string_view{"out.mp3"}));
}