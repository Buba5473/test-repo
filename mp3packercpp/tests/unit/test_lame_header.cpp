// ============================================================================
//  Unit tests for XING / LAME / VBRI headers.
//  ---------------------------------------------------------------------------
//  License: MIT
// ============================================================================

#include "core/lame_header.hpp"
#include "core/types.hpp"

#include <gtest/gtest.h>

#include <array>

using namespace mp3packer;       // ByteView, MutableByteView, write_be32, etc.
using namespace mp3packer::core; // LameTag, XingHeaderFull, etc.

TEST(LameHeader, TagSizeIs36) {
    LameTag tag{};
    std::array<std::uint8_t, 64> buf{};
    auto rc = write_lame_tag(MutableByteView{buf}, 0, tag);
    ASSERT_TRUE(rc.has_value());
    EXPECT_EQ(*rc, kLameTagSize);
}

TEST(LameHeader, LameMagicDetection) {
    std::array<std::uint8_t, 4> yes = {'L', 'A', 'M', 'E'};
    EXPECT_TRUE(is_lame_at(ByteView{yes}, 0));
    std::array<std::uint8_t, 4> no = {'X', 'I', 'N', 'G'};
    EXPECT_FALSE(is_lame_at(ByteView{no}, 0));
}

TEST(LameHeader, XingMagicDetection) {
    std::array<std::uint8_t, 4> xing = {'X', 'i', 'n', 'g'};
    EXPECT_TRUE(is_xing_at(ByteView{xing}, 0));
    std::array<std::uint8_t, 4> info = {'I', 'n', 'f', 'o'};
    EXPECT_TRUE(is_xing_at(ByteView{info}, 0));
    std::array<std::uint8_t, 4> other = {'V', 'B', 'R', 'I'};
    EXPECT_FALSE(is_xing_at(ByteView{other}, 0));
}

TEST(LameHeader, VbriMagicDetection) {
    std::array<std::uint8_t, 4> vbri = {'V', 'B', 'R', 'I'};
    EXPECT_TRUE(is_vbri_at(ByteView{vbri}, 0));
    std::array<std::uint8_t, 4> other = {'X', 'i', 'n', 'g'};
    EXPECT_FALSE(is_vbri_at(ByteView{other}, 0));
}

TEST(LameHeader, ReadXingBasic) {
    std::array<std::uint8_t, 16> buf{};
    write_be32(buf.data() + 0, kXingMagic);
    write_be32(buf.data() + 4, kXingFlagFrames | kXingFlagBytes);
    write_be32(buf.data() + 8, 42u);
    write_be32(buf.data() + 12, 12345u);

    auto xing = read_xing_header(ByteView{buf}, 0);
    ASSERT_TRUE(xing.has_value());
    EXPECT_FALSE(xing->is_info);
    EXPECT_TRUE(xing->has_frames);
    EXPECT_TRUE(xing->has_bytes);
    EXPECT_EQ(xing->frame_count, 42u);
    EXPECT_EQ(xing->byte_count,  12345u);
}

TEST(LameHeader, ReadXingWrongMagic) {
    std::array<std::uint8_t, 8> buf{};
    write_be32(buf.data(), 0xDEADBEEFu);
    auto xing = read_xing_header(ByteView{buf}, 0);
    ASSERT_FALSE(xing.has_value());
    EXPECT_EQ(xing.error(), LameHeaderError::InvalidMagic);
}

TEST(LameHeader, MakeLameTagHasEncoderName) {
    XingWriterConfig cfg{};
    auto tag = make_lame_tag(cfg, 100, 50000);
    EXPECT_FALSE(tag.encoder_view().empty());
    // `make_lame_tag` synthesizes "LAME<major>.<minor:03>"
    // when `encoder_name` is the default "mp3packr".
    EXPECT_EQ(tag.encoder_view().substr(0, 4), "LAME");
}

TEST(LameHeader, MakeLameTagEncoderDelayDefaults) {
    XingWriterConfig cfg{};
    auto tag = make_lame_tag(cfg, 100, 50000);
    EXPECT_EQ(tag.encoder_delay, cfg.encoder_delay);
    EXPECT_EQ(tag.encoder_padding, cfg.encoder_padding);
}

TEST(LameHeader, XingHeaderSerializedSize) {
    XingHeaderFull x{};
    x.has_frames = true;
    x.has_bytes  = true;
    x.has_toc    = true;
    x.has_quality = false;
    // magic + flags + frames + bytes + TOC = 8 + 4 + 4 + 100 = 116
    EXPECT_EQ(x.serialized_size(false), 116u);
}