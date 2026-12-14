// ============================================================================
//  End-to-end LAME gapless preservation through optimize().
//  License: MIT
// ============================================================================
#include "core/optimizer.hpp"
#include "core/lame_header.hpp"
#include "core/parse.hpp"
#include "synthetic_frame.hpp"
#include <gtest/gtest.h>
#include <cstring>
#include <span>
#include <vector>

using namespace mp3packer;
using namespace mp3packer::core;

TEST(LameE2E, RepackPreservesGaplessAndReplayGain)
{
// ---- Craft a XING+LAME metadata frame -----------------------------
auto first = mp3packer::test::make_frame();
FrameHeader h{};
h.version        = MpegVersion::Mpeg1;
h.layer          = MpegLayer::Layer3;
h.bitrate_idx    = 9;
h.samplerate_idx = 0;
h.mode           = ChannelMode::Stereo;

XingHeaderFull x{};
x.is_info    = false;
x.has_frames = true;
x.has_bytes  = true;
x.has_toc    = false;
x.frame_count = 9;
x.byte_count  = static_cast<u32>(first.size() * 9);

LameTag lt{};
std::memcpy(lt.encoder.data(), "LAME3.100", 9);
lt.encoder_delay       = 576;
lt.encoder_padding     = 1080;
lt.radio_replaygain    = -123;
lt.lowpass_100hz       = 195;
x.lame = lt;

XingWriterConfig wc{};
auto wr = write_xing_into_first_frame(
std::span<u8>{first.data(), first.size()}, h, x, wc);
ASSERT_TRUE(wr.has_value());

std::vector<u8> stream = first;
for (int i = 0; i < 8; ++i) {
const auto f = mp3packer::test::make_frame();
stream.insert(stream.end(), f.begin(), f.end());
}

// ---- Parse: the source LAME tag must be captured ------------------
Mp3Parser parser{};
auto parsed = parser.parse(ByteView{stream});
ASSERT_TRUE(parsed.has_value());
ASSERT_TRUE(parsed->lame_tag.has_value());
EXPECT_EQ(parsed->lame_tag->encoder_delay, 576u);

// ---- Optimize: regenerated XING must inherit gapless metadata -----
OptimizerConfig cfg;
cfg.output_mode        = OutputMode::Preserve;
cfg.xing.write_for_cbr = true;
cfg.xing.write_for_vbr = true;
Mp3Optimizer opt{cfg};
auto r = opt.optimize(ByteView{stream});
ASSERT_TRUE(r.has_value()) << to_string(r.error());
ASSERT_TRUE(r->written_xing.has_value());
ASSERT_TRUE(r->written_xing->lame.has_value());
EXPECT_EQ(r->written_xing->lame->encoder_delay, 576u);
EXPECT_EQ(r->written_xing->lame->encoder_padding, 1080u);
EXPECT_EQ(r->written_xing->lame->radio_replaygain, -123);
EXPECT_EQ(r->written_xing->lame->lowpass_100hz, 195u);
EXPECT_EQ(r->written_xing->lame->encoder_view().substr(0, 4), "LAME");
}