// ============================================================================
//  Unit tests for stream-level parser behaviour.
//  ---------------------------------------------------------------------------
//  Covers mode-switching adoption:
//    * Stereo <-> JointStereo <-> DualChannel adopted silently;
//    * Mono <-> Stereo rejected in strict mode;
//    * Mono <-> Stereo adopted under --tolerate-bad-frames.
//
//  License: MIT
// ============================================================================

#include "core/parse.hpp"
#include "core/frame_packer.hpp"
#include "synthetic_frame.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

using namespace mp3packer;
using namespace mp3packer::core;

using mp3packer::test::make_frame;
TEST(Parse, ModeSwitchTwoChannelAdoptedSilently) {
    // Stereo -> Stereo -> JointStereo -> Stereo.
    // All three modes share the 2-channel side-info layout, so the
    // parser must accept the whole stream in strict mode.
    const auto f1 = make_frame(ChannelMode::Stereo);
    const auto f2 = make_frame(ChannelMode::Stereo);
    const auto f3 = make_frame(ChannelMode::JointStereo);
    const auto f4 = make_frame(ChannelMode::Stereo);

    std::vector<std::uint8_t> stream;
    stream.insert(stream.end(), f1.begin(), f1.end());
    stream.insert(stream.end(), f2.begin(), f2.end());
    stream.insert(stream.end(), f3.begin(), f3.end());
    stream.insert(stream.end(), f4.begin(), f4.end());

    Mp3Parser parser{};
    auto rc = parser.parse(ByteView{stream});
    ASSERT_TRUE(rc.has_value());
    EXPECT_EQ(rc->frames.size(), 4u);
}

TEST(Parse, MonoStereoTransitionRejectedInStrictMode) {
    const auto f1 = make_frame(ChannelMode::Stereo);
    const auto f2 = make_frame(ChannelMode::Mono);

    std::vector<std::uint8_t> stream;
    stream.insert(stream.end(), f1.begin(), f1.end());
    stream.insert(stream.end(), f2.begin(), f2.end());

    Mp3Parser parser{};
    auto rc = parser.parse(ByteView{stream});
    ASSERT_FALSE(rc.has_value());
    EXPECT_EQ(rc.error(), ParseError::InconsistentStream);
}

TEST(Parse, MonoStereoTransitionAdoptedWithTolerateFlag) {
    // Stereo -> Mono -> Mono.
    // With tolerate_bad_frames the first Mono is skipped AND the parser
    // adopts the new mode, so the second Mono is accepted. Total = 2.
    const auto f1 = make_frame(ChannelMode::Stereo);
    const auto f2 = make_frame(ChannelMode::Mono);
    const auto f3 = make_frame(ChannelMode::Mono);

    std::vector<std::uint8_t> stream;
    stream.insert(stream.end(), f1.begin(), f1.end());
    stream.insert(stream.end(), f2.begin(), f2.end());
    stream.insert(stream.end(), f3.begin(), f3.end());

    ParseConfig cfg;
    cfg.tolerate_bad_frames = true;
    Mp3Parser parser{cfg};
    auto rc = parser.parse(ByteView{stream});
    ASSERT_TRUE(rc.has_value());
    EXPECT_EQ(rc->frames.size(), 2u);
}