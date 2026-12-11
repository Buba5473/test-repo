// ============================================================================
//  Parser robustness: junk before first sync, mid-stream break tolerance.
//  ---------------------------------------------------------------------------
//  Real-world "dirty" MP3 files often carry arbitrary bytes before the
//  first frame sync (e.g. half-written ID3v2, offline edits) and
//  occasional gaps. The parser must:
//    * skip junk before the first valid sync (not refuse the file),
//    * keep decoding around a damaged gap when tolerate_bad_frames=true.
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
TEST(ParserRobustness, JunkBeforeFirstSyncIsSkipped)
{
    std::vector<std::uint8_t> stream;
    // 200 bytes of junk (no valid 0xFFE sync).
    for (int i = 0; i < 200; ++i) {
        stream.push_back(static_cast<std::uint8_t>(i ^ 0x42u));
    }
    // Then 3 valid frames.
    for (int i = 0; i < 3; ++i) {
        auto f = make_frame();
        stream.insert(stream.end(), f.begin(), f.end());
    }

    Mp3Parser parser{};
    auto rc = parser.parse(ByteView{stream});
    ASSERT_TRUE(rc.has_value()) << to_string(rc.error());
    EXPECT_EQ(rc->frames.size(), 3u);
}

TEST(ParserRobustness, MidStreamBreakTolerated)
{
    std::vector<std::uint8_t> stream;
    auto f = make_frame();
    stream.insert(stream.end(), f.begin(), f.end());   // frame 0
    stream.insert(stream.end(), f.begin(), f.end());   // frame 1
    // 100 bytes of garbage (invalid sync).
    for (int i = 0; i < 100; ++i) {
        stream.push_back(static_cast<std::uint8_t>(i));
    }
    stream.insert(stream.end(), f.begin(), f.end());   // frame 2
    stream.insert(stream.end(), f.begin(), f.end());   // frame 3

    ParseConfig cfg;
    cfg.tolerate_bad_frames = true;
    Mp3Parser parser{cfg};
    auto rc = parser.parse(ByteView{stream});
    ASSERT_TRUE(rc.has_value()) << to_string(rc.error());
    EXPECT_EQ(rc->frames.size(), 4u);
    EXPECT_GT(rc->stats.frames_skipped, 0u);
}