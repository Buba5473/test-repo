#include "cli/i18n.hpp"
#include <gtest/gtest.h>
#include <string>
using namespace mp3packer::cli::i18n;
namespace {
std::size_t placeholders(std::string_view s) {
std::size_t n = 0;
for (std::size_t i = 0; i < s.size(); ++i) {
if (s[i] != '{') continue;
if (i + 1 < s.size() && s[i + 1] == '{') { ++i; continue; }
++n;
}
return n;
}
}
TEST(I18nParity, EveryKeyNonEmptyInBothLanguages) {
const auto count = static_cast<std::uint16_t>(Str::_Count);
for (std::uint16_t i = 0; i < count; ++i) {
const auto key = static_cast<Str>(i);
set_language(Lang::English); const auto en = tr(key);
set_language(Lang::Russian); const auto ru = tr(key);
EXPECT_FALSE(en.empty()) << "key " << i;
EXPECT_FALSE(ru.empty()) << "key " << i;
EXPECT_NE(en, "?") << "key " << i;
EXPECT_NE(ru, "?") << "key " << i;
}
}
TEST(I18nParity, PlaceholderCountsMatch) {
const auto count = static_cast<std::uint16_t>(Str::_Count);
for (std::uint16_t i = 0; i < count; ++i) {
const auto key = static_cast<Str>(i);
set_language(Lang::English); const auto en = std::string{tr(key)};
set_language(Lang::Russian); const auto ru = std::string{tr(key)};
EXPECT_EQ(placeholders(en), placeholders(ru)) << "key " << i;
}
}