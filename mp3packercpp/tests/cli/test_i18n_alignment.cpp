// Sentinel tests: enum Str positions MUST match both string tables.
// A positional drift breaks --validate at
// runtime via std::format_error; these tests catch it at CI time.
#include "cli/i18n.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <string>
using namespace mp3packer::cli::i18n;

TEST(I18nAlignment, ValidateTitleEn) {
    set_language(Lang::English);
    EXPECT_TRUE(tr(Str::MsgValidateTitle).starts_with("Structural validation"));
}
TEST(I18nAlignment, ValidateTitleRu) {
    set_language(Lang::Russian);
    EXPECT_TRUE(tr(Str::MsgValidateTitle).starts_with(
        "Структурная валидация"));
}
TEST(I18nAlignment, StreamApeHasTwoPlaceholders) {
    set_language(Lang::English);
    const auto s = tr(Str::MsgStreamApe);
    EXPECT_EQ(std::count(s.begin(), s.end(), '{'), 2);
}
TEST(I18nAlignment, ValidateStatusFormatsWithoutThrow) {
    set_language(Lang::English);
    EXPECT_NO_THROW((void)trf(Str::MsgValidateStatus, std::string_view{"OK"}));
    set_language(Lang::Russian);
    EXPECT_NO_THROW((void)trf(Str::MsgValidateStatus, std::string_view{"OK"}));
}
TEST(I18nAlignment, MaxFramesErrorFormats) {
    set_language(Lang::English);
    const auto s = trf(Str::ErrInvalidMaxFrames, std::string_view{"x"});
    EXPECT_NE(s.find("--max-frames"), std::string::npos);
}
TEST(I18nAlignment, DryRunKeyFormats) {
    set_language(Lang::English);
    EXPECT_NO_THROW((void)trf(Str::MsgDryRunNoOutput, 123u));
    set_language(Lang::Russian);
    EXPECT_NO_THROW((void)trf(Str::MsgDryRunNoOutput, 123u));
}
TEST(I18nAlignment, PreflightKey) {
    set_language(Lang::English);
    EXPECT_NE(tr(Str::MsgBatchTotalInputPreflight).find("total input"),
              std::string_view::npos);
}