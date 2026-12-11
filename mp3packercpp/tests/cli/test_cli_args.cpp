// ============================================================================
//  Tests for CLI-level i18n and language handling.
//  ---------------------------------------------------------------------------
//  Argparse живёт в cli/args.cpp (table-DSL) и покрыт test_args.cpp /
//  test_args_extra.cpp / test_args_dsl.cpp. Этот файл — про i18n.
//
//  License: MIT
// ============================================================================

#include "cli/i18n.hpp"

#include <gtest/gtest.h>

using namespace mp3packer::cli::i18n;

TEST(CliI18n, ParseLangAuto) {
    auto l = parse_lang_code("auto");
    ASSERT_TRUE(l.has_value());
    EXPECT_EQ(*l, Lang::Auto);
}

TEST(CliI18n, ParseLangEn) {
    auto l = parse_lang_code("en");
    ASSERT_TRUE(l.has_value());
    EXPECT_EQ(*l, Lang::English);
}

TEST(CliI18n, ParseLangEnUS) {
    auto l = parse_lang_code("en-US");
    ASSERT_TRUE(l.has_value());
    EXPECT_EQ(*l, Lang::English);
}

TEST(CliI18n, ParseLangRu) {
    auto l = parse_lang_code("ru");
    ASSERT_TRUE(l.has_value());
    EXPECT_EQ(*l, Lang::Russian);
}

TEST(CliI18n, ParseLangRuRU) {
    auto l = parse_lang_code("ru_RU");
    ASSERT_TRUE(l.has_value());
    EXPECT_EQ(*l, Lang::Russian);
}

TEST(CliI18n, ParseLangUnknown) {
    EXPECT_FALSE(parse_lang_code("zz").has_value());
    EXPECT_FALSE(parse_lang_code("").has_value());
}

TEST(CliI18n, LangCodeStrings) {
    EXPECT_STREQ(lang_code(Lang::English), "en");
    EXPECT_STREQ(lang_code(Lang::Russian), "ru");
    EXPECT_STREQ(lang_code(Lang::Auto),    "auto");
}

TEST(CliI18n, TranslateReturnsNonEmptyEnglish) {
    set_language(Lang::English);
    EXPECT_FALSE(tr(Str::ErrPrefix).empty());
    EXPECT_FALSE(tr(Str::ErrMissingInput).empty());
}

TEST(CliI18n, TranslateReturnsNonEmptyRussian) {
    set_language(Lang::Russian);
    EXPECT_FALSE(tr(Str::ErrPrefix).empty());
    EXPECT_FALSE(tr(Str::ErrMissingInput).empty());
}

TEST(CliI18n, TranslateReturnsDifferentStrings) {
    set_language(Lang::English);
    const auto en = std::string{tr(Str::ErrPrefix)};
    set_language(Lang::Russian);
    const auto ru = std::string{tr(Str::ErrPrefix)};
    EXPECT_NE(en, ru);
}

TEST(CliI18n, LangDisplayNames) {
    EXPECT_EQ(lang_display_name(Lang::English), "English");
    EXPECT_FALSE(lang_display_name(Lang::Russian).empty());
}