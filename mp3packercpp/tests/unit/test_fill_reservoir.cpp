// ============================================================================
//  Unit tests for the orchestrator-level fill-reservoir transform.
//  ---------------------------------------------------------------------------
//  apply_fill_reservoir() raises bitrate_idx on earlier frames so that
//  a later frame with a deficit can borrow enough from the reservoir.
//  It replaces the broken fill_reservoir_iterative() that used to live
//  in bit_reservoir.hpp.
//
//  License: MIT
// ============================================================================

#include "core/optimizer.hpp"
#include "core/frame_packer.hpp"
#include "synthetic_frame.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

using namespace mp3packer;
using namespace mp3packer::core;
using mp3packer::test::make_frame;

using mp3packer::test::make_stream;

TEST(FillReservoir, NoOpOnUniformStream) {
    const auto bytes = make_stream(10);

    OptimizerConfig cfg;
    cfg.output_mode             = OutputMode::Preserve;
    cfg.enable_fill_reservoir   = true;
    cfg.bitrate_ctrl.placement  = PlacementPolicy::PushForward;
    cfg.xing.write_for_cbr      = false;

    Mp3Optimizer opt{cfg};
    auto r = opt.optimize(ByteView{bytes});
    ASSERT_TRUE(r.has_value()) << to_string(r.error());
    EXPECT_EQ(r->stats.frames_fill_reservoir_enlarged, 0u);
    EXPECT_GT(r->output.size(), 0u);
}

TEST(FillReservoir, DisabledByDefault) {
    const auto bytes = make_stream(8);

    OptimizerConfig cfg;
    cfg.output_mode             = OutputMode::Preserve;
    cfg.bitrate_ctrl.placement  = PlacementPolicy::PushForward;
    cfg.xing.write_for_cbr      = false;

    Mp3Optimizer opt{cfg};
    auto r = opt.optimize(ByteView{bytes});
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->stats.frames_fill_reservoir_enlarged, 0u);
}

TEST(FillReservoir, RequiresPushForward) {
    const auto bytes = make_stream(8);

    for (auto policy : {PlacementPolicy::Balanced,
                        PlacementPolicy::PushBackward}) {
        OptimizerConfig cfg;
        cfg.output_mode             = OutputMode::Preserve;
        cfg.enable_fill_reservoir   = true;
        cfg.bitrate_ctrl.placement  = policy;
        cfg.xing.write_for_cbr      = false;

        Mp3Optimizer opt{cfg};
        auto r = opt.optimize(ByteView{bytes});
        ASSERT_TRUE(r.has_value()) << to_string(policy);
        EXPECT_EQ(r->stats.frames_fill_reservoir_enlarged, 0u)
            << to_string(policy);
    }
}

TEST(FillReservoir, ChunkedModeFallsBackGracefully) {
    const auto bytes = make_stream(10);

    OptimizerConfig cfg;
    cfg.output_mode             = OutputMode::Preserve;
    cfg.enable_fill_reservoir   = true;
    cfg.bitrate_ctrl.placement  = PlacementPolicy::PushForward;
    cfg.chunk_frames            = 3;
    cfg.xing.write_for_cbr      = false;

    Mp3Optimizer opt{cfg};
    auto r = opt.optimize(ByteView{bytes});
    ASSERT_TRUE(r.has_value()) << to_string(r.error());
    EXPECT_GT(r->output.size(), 0u);
    EXPECT_EQ(r->stats.input_frames, 10u);
}

TEST(FillReservoir, PreservesRoundTripVerification) {
    const auto bytes = make_stream(12);

    OptimizerConfig cfg;
    cfg.output_mode             = OutputMode::Preserve;
    cfg.enable_fill_reservoir   = true;
    cfg.bitrate_ctrl.placement  = PlacementPolicy::PushForward;
    cfg.verify_round_trip       = true;
    cfg.xing.write_for_cbr      = false;

    Mp3Optimizer opt{cfg};
    auto r = opt.optimize(ByteView{bytes});
    ASSERT_TRUE(r.has_value()) << to_string(r.error());
    EXPECT_GT(r->output.size(), 0u);
}

TEST(FillReservoir, MaxRaiseZeroDisables) {
    // fill_reservoir_max_raise == 0 turns the pass into a strict
    // no-op even when enable_fill_reservoir is true. Stats must
    // stay at zero regardless of the input.
    const auto bytes = make_stream(10);

    OptimizerConfig cfg;
    cfg.output_mode             = OutputMode::Preserve;
    cfg.enable_fill_reservoir   = true;
    cfg.fill_reservoir_max_raise = 0;
    cfg.bitrate_ctrl.placement  = PlacementPolicy::PushForward;
    cfg.xing.write_for_cbr      = false;

    Mp3Optimizer opt{cfg};
    auto r = opt.optimize(ByteView{bytes});
    ASSERT_TRUE(r.has_value()) << to_string(r.error());
    EXPECT_EQ(r->stats.frames_fill_reservoir_enlarged, 0u);
    EXPECT_EQ(r->stats.fill_reservoir_bytes_added, 0u);
}

TEST(FillReservoir, DefaultMaxRaiseIsTwo) {
    // The public config defaults must stay stable: changing them
    // would silently alter -R's cost profile for every user.
    OptimizerConfig cfg;
    EXPECT_EQ(cfg.fill_reservoir_max_raise, 2u);
}

TEST(FillReservoir, BytesAddedStaysZeroWithoutRaises) {
    // No deficit means no raise, which means no bytes added —
    // regardless of max_raise. Guards against a regression where
    // the counter is bumped on non-mutating visits.
    const auto bytes = make_stream(15);

    for (u8 mr : {1u, 2u, 4u, 14u}) {
        OptimizerConfig cfg;
        cfg.output_mode              = OutputMode::Preserve;
        cfg.enable_fill_reservoir    = true;
        cfg.fill_reservoir_max_raise = mr;
        cfg.bitrate_ctrl.placement   = PlacementPolicy::PushForward;
        cfg.xing.write_for_cbr       = false;

        Mp3Optimizer opt{cfg};
        auto r = opt.optimize(ByteView{bytes});
        ASSERT_TRUE(r.has_value()) << to_string(r.error())
            << " max_raise=" << static_cast<unsigned>(mr);
        EXPECT_EQ(r->stats.fill_reservoir_bytes_added, 0u)
            << " max_raise=" << static_cast<unsigned>(mr);
    }
}