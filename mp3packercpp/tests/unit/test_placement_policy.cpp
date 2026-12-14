// ============================================================================
//  Placement-policy regression tests.
//  ---------------------------------------------------------------------------
//  Locks in the policy-aware packer:
//    * PushBackward (-r) and --streamable emit main_data_begin == 0 everywhere;
//    * PushForward carries surplus forward (mdb > 0 on a real-payload stream);
//    * mdb never exceeds a frame's own audio size (the old open-coded carry cap
//      could point main_data_begin into a later frame's bytes).
//
//  Empty synthetic frames carry NO audio, so they cannot exercise the borrow
//  path; the positive assertions use the self-test corpus generator instead.
//
//  License: MIT
// ============================================================================
#include "core/optimizer.hpp"
#include "core/parse.hpp"
#include "cli/self_test_corpus.hpp"
#include "synthetic_frame.hpp"
#include <gtest/gtest.h>
#include <vector>

using namespace mp3packer;
using namespace mp3packer::core;

namespace {

OptimizerConfig base() {
    OptimizerConfig cfg;
    cfg.output_mode = OutputMode::Preserve;
    cfg.xing.write_for_cbr = false;
    cfg.huffman.brute_force = false;
    return cfg;
}

// 320 kbps frames with a modest payload: every slot has a large surplus,
// so a forward-carrying packer must produce non-zero main_data_begin.
std::vector<u8> payload_stream() {
    namespace st = mp3packer::cli::selftest;
    std::vector<st::FrameSpec> specs;
    for (u32 i = 0; i < 8; ++i) {
        st::FrameSpec s;
        s.bitrate_idx  = 14;
        s.big_values   = 48;
        s.table        = 7;
        s.table_b      = 7;
        s.count1_quads = 8;
        s.seed         = 1000u + i;
        specs.push_back(s);
    }
    return st::make_stream(specs);
}

}  // namespace

TEST(PlacementPolicy, PushBackwardFlushesEveryFrame) {
    const auto bytes = payload_stream();
    ASSERT_FALSE(bytes.empty());
    auto cfg = base();
    cfg.enable_frame_shrinking = false;
    cfg.bitrate_ctrl.placement = PlacementPolicy::PushBackward;
    Mp3Optimizer opt{cfg};
    auto r = opt.optimize(ByteView{bytes});
    ASSERT_TRUE(r.has_value()) << to_string(r.error());
    Mp3Parser p{};
    auto parsed = p.parse(ByteView{r->output});
    ASSERT_TRUE(parsed.has_value());
    ASSERT_FALSE(parsed->frames.empty());
    for (const auto& f : parsed->frames) {
        EXPECT_EQ(f.side_info.main_data_begin, 0u);
    }
}

TEST(PlacementPolicy, PushForwardCarriesSurplus) {
    const auto bytes = payload_stream();
    ASSERT_FALSE(bytes.empty());
    auto cfg = base();
    cfg.enable_frame_shrinking = false;
    cfg.bitrate_ctrl.placement = PlacementPolicy::PushForward;
    Mp3Optimizer opt{cfg};
    auto r = opt.optimize(ByteView{bytes});
    ASSERT_TRUE(r.has_value()) << to_string(r.error());
    Mp3Parser p{};
    auto parsed = p.parse(ByteView{r->output});
    ASSERT_TRUE(parsed.has_value());
    bool any_borrow = false;
    for (const auto& f : parsed->frames) {
        if (f.side_info.main_data_begin > 0) any_borrow = true;
    }
    EXPECT_TRUE(any_borrow) << "PushForward must carry surplus forward";
}

TEST(PlacementPolicy, StreamableIsSelfContainedAndSucceeds) {
    const auto bytes = payload_stream();
    ASSERT_FALSE(bytes.empty());
    auto cfg = base();
    cfg.packer.streamable = true;
    Mp3Optimizer opt{cfg};
    auto r = opt.optimize(ByteView{bytes});
    ASSERT_TRUE(r.has_value()) << to_string(r.error());
    Mp3Parser p{};
    auto parsed = p.parse(ByteView{r->output});
    ASSERT_TRUE(parsed.has_value());
    for (const auto& f : parsed->frames) {
        EXPECT_EQ(f.side_info.main_data_begin, 0u);
    }
}

TEST(PlacementPolicy, BorrowNeverExceedsOwnAudio) {
    // Zero-payload frames shrink to tiny slots. The carry must stay bounded
    // by each frame's own audio size (0 here), i.e. mdb == 0 — the old cap
    // let the write cursor run ahead into foreign bytes.
    const auto bytes = mp3packer::test::make_stream(24);
    auto cfg = base();
    cfg.enable_frame_shrinking = true;
    Mp3Optimizer opt{cfg};
    auto r = opt.optimize(ByteView{bytes});
    ASSERT_TRUE(r.has_value()) << to_string(r.error());
    Mp3Parser p{};
    auto parsed = p.parse(ByteView{r->output});
    ASSERT_TRUE(parsed.has_value());
    for (const auto& f : parsed->frames) {
        const u32 audio_bits = total_main_data_bits(f);
        const u32 audio_bytes = (audio_bits + 7u) / 8u;
        EXPECT_LE(f.side_info.main_data_begin, audio_bytes);
    }
}