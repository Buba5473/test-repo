// ============================================================================
//  Unit tests for Unicode-aware path handling.
//  ---------------------------------------------------------------------------
//  License: MIT
// ============================================================================

#include "platform/unicode_path.hpp"

#include <gtest/gtest.h>

using namespace mp3packer::platform::upath;
namespace fs = std::filesystem;

TEST(UnicodePath, ValidAscii) {
    EXPECT_FALSE(validate_utf8(u8"hello.mp3").has_value());
}

TEST(UnicodePath, ValidCyrillic) {
    EXPECT_FALSE(validate_utf8(u8"музыка.mp3").has_value());
}

TEST(UnicodePath, InvalidOverlongSequence) {
    // 0xC0 0x80 is an overlong encoding of U+0000 → invalid.
    const std::u8string_view bad = u8"\xC0\x80";
    EXPECT_TRUE(validate_utf8(bad).has_value());
}

TEST(UnicodePath, InvalidLoneSurrogateBytes) {
    // 0xED 0xA0 0x80 encodes U+D800 — a surrogate, forbidden in UTF-8.
    const std::u8string_view bad = u8"\xED\xA0\x80";
    EXPECT_TRUE(validate_utf8(bad).has_value());
}

TEST(UnicodePath, Utf8ToUtf16RoundTrip) {
    const std::u8string_view src = u8"тест/файл.mp3";
    auto u16  = utf8_to_utf16(src);
    ASSERT_TRUE(u16.has_value());
    auto back = utf16_to_utf8(*u16);
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(*back, src);
}

TEST(UnicodePath, SanitizePreservesValidName) {
    fs::path p = "normal_file.mp3";
    auto s = sanitize_filename(p);
    ASSERT_TRUE(s.has_value());
    EXPECT_EQ(s->string(), "normal_file.mp3");
}

TEST(UnicodePath, SanitizeReplacesForbiddenChar) {
    fs::path p = "file/name.mp3";  // "/" is invalid inside filenames
    auto s = sanitize_filename(p);
    ASSERT_TRUE(s.has_value());
EXPECT_EQ(s->string().find('/'), std::string::npos);
}

TEST(UnicodePath, HasExtensionCaseInsensitive) {
    EXPECT_TRUE (has_extension("file.mp3", ".mp3"));
    EXPECT_TRUE (has_extension("file.MP3", "mp3"));
    EXPECT_FALSE(has_extension("file.wav", ".mp3"));
}

TEST(UnicodePath, JoinSafeRejectsAbsoluteChild) {
    auto rc = join_safe("/base", "/abs/path");
    ASSERT_FALSE(rc.has_value());
    EXPECT_EQ(rc.error(), PathError::AbsolutePathNotAllowed);
}

TEST(UnicodePath, JoinSafeRejectsParentTraversal) {
    auto rc = join_safe("/base", "../../etc/passwd");
    ASSERT_FALSE(rc.has_value());
    EXPECT_EQ(rc.error(), PathError::ParentTraversal);
}

TEST(UnicodePath, JoinSafeAcceptsNormalChild) {
    auto rc = join_safe("/base", "sub/file.mp3");
    ASSERT_TRUE(rc.has_value());
    // generic_string() always uses '/' — portable across POSIX
    // and Windows (where string() uses '\').
    EXPECT_EQ(rc->generic_string(), "/base/sub/file.mp3");
}