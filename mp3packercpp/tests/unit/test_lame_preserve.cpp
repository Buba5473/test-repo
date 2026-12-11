#include "core/lame_header.hpp"
#include <gtest/gtest.h>
using namespace mp3packer::core;
TEST(LamePreserve, CopiesGaplessAndReplayGain) {
LameTag src{};
src.encoder_delay = 576; src.encoder_padding = 1080;
src.radio_replaygain = -123; src.audiophile_replaygain = 45;
src.lowpass_100hz = 195; src.ath_type = 3; src.mp3gain = 7;
src.preset_surround = 0x1234;
XingWriterConfig cfg{};
auto dst = make_lame_tag(cfg, 100, 40000);
preserve_source_lame_tag(dst, src, cfg);
EXPECT_EQ(dst.encoder_delay, 576u);
EXPECT_EQ(dst.encoder_padding, 1080u);
EXPECT_EQ(dst.radio_replaygain, -123);
EXPECT_EQ(dst.lowpass_100hz, 195u);
EXPECT_EQ(dst.music_length, 40000u);
}
TEST(LamePreserve, CanBeDisabled) {
LameTag src{}; src.encoder_padding = 999;
XingWriterConfig cfg{}; cfg.preserve_source_lame_tag = false;
auto dst = make_lame_tag(cfg, 10, 1000);
preserve_source_lame_tag(dst, src, cfg);
EXPECT_EQ(dst.encoder_padding, cfg.encoder_padding);
}
TEST(LamePreserve, TagCrcStaysConsistent) {
LameTag src{}; src.encoder_delay = 1;
XingWriterConfig cfg{};
auto dst = make_lame_tag(cfg, 5, 500);
preserve_source_lame_tag(dst, src, cfg);
const auto before = dst.tag_crc;
finalize_lame_tag(dst);
EXPECT_EQ(dst.tag_crc, before);
}