// ============================================================================
//  Unit tests for bitrate control (-b / -r / -R).
//  ---------------------------------------------------------------------------
//  License: MIT
// ============================================================================

#include "core/bitrate_ctrl.hpp"

#include <gtest/gtest.h>

using namespace mp3packer::core;

TEST(BitrateCtrl, ParseSimpleNumber) {
    auto v = parse_bitrate_arg("128");
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(*v, 128u);
}

TEST(BitrateCtrl, ParseWithSuffix) {
    EXPECT_EQ(*parse_bitrate_arg("128kbps"), 128u);
    EXPECT_EQ(*parse_bitrate_arg("128k"),    128u);
    EXPECT_EQ(*parse_bitrate_arg("128 kbps"), 128u);
}

TEST(BitrateCtrl, ParseTrimsWhitespace) {
    EXPECT_EQ(*parse_bitrate_arg("  192  "), 192u);
}

TEST(BitrateCtrl, ParseRejectsInvalid) {
    EXPECT_FALSE(parse_bitrate_arg("").has_value());
    EXPECT_FALSE(parse_bitrate_arg("abc").has_value());
    EXPECT_FALSE(parse_bitrate_arg("0").has_value());
    EXPECT_FALSE(parse_bitrate_arg("-5").has_value());
    EXPECT_FALSE(parse_bitrate_arg("99999").has_value());
    EXPECT_FALSE(parse_bitrate_arg("128MHz").has_value());
}

TEST(BitrateCtrl, ValidBitrateLookup) {
    EXPECT_TRUE (BitrateController::is_valid_bitrate(MpegVersion::Mpeg1, 128));
    EXPECT_TRUE (BitrateController::is_valid_bitrate(MpegVersion::Mpeg1, 320));
    EXPECT_FALSE(BitrateController::is_valid_bitrate(MpegVersion::Mpeg1, 999));
    EXPECT_TRUE (BitrateController::is_valid_bitrate(MpegVersion::Mpeg2,  64));
}

TEST(BitrateCtrl, FindMinBitrateIndexMpeg1) {
    const auto idx = BitrateController::find_min_bitrate_index(
        MpegVersion::Mpeg1, 128);
    EXPECT_NE(idx, 0u);
    const auto& t = mpeg_tables::kBitrateTableMpeg1;
    EXPECT_GE(t[idx], 128u);
}

TEST(BitrateCtrl, FindMaxBitrateIndexMpeg1) {
    const auto idx = BitrateController::find_max_bitrate_index(
        MpegVersion::Mpeg1, 192);
    EXPECT_NE(idx, 0u);
    const auto& t = mpeg_tables::kBitrateTableMpeg1;
    EXPECT_LE(t[idx], 192u);
}

TEST(BitrateCtrl, MakeReservoirConfigPushForward) {
    BitrateCtrlConfig cfg{};
    cfg.placement = PlacementPolicy::PushForward;
    BitrateController ctrl{cfg};
    const auto rc = ctrl.make_reservoir_config();
    EXPECT_TRUE(rc.maximize_carryover);
    EXPECT_FALSE(rc.prefer_immediate_flush);
}

TEST(BitrateCtrl, MakeReservoirConfigPushBackward) {
    BitrateCtrlConfig cfg{};
    cfg.placement = PlacementPolicy::PushBackward;
    BitrateController ctrl{cfg};
    const auto rc = ctrl.make_reservoir_config();
    EXPECT_FALSE(rc.maximize_carryover);
    EXPECT_TRUE(rc.prefer_immediate_flush);
}

TEST(BitrateCtrl, MakeReservoirConfigBalanced) {
    BitrateCtrlConfig cfg{};
    cfg.placement = PlacementPolicy::Balanced;
    BitrateController ctrl{cfg};
    const auto rc = ctrl.make_reservoir_config();
    // Balanced: accumulate naturally — same as PushForward
    // but without surplus hints.
    EXPECT_TRUE (rc.maximize_carryover);
    EXPECT_FALSE(rc.prefer_immediate_flush);
}

TEST(BitrateCtrl, PlacementPolicyToString) {
    EXPECT_EQ(to_string(PlacementPolicy::Balanced),     "balanced");
    EXPECT_EQ(to_string(PlacementPolicy::PushForward),  "push-forward");
    EXPECT_EQ(to_string(PlacementPolicy::PushBackward), "push-backward");
}

TEST(BitrateCtrl, ComputeReservoirHintClamp) {
    using mp3packer::core::compute_reservoir_hint_bytes;
    // Balanced always yields zero.
    EXPECT_EQ(compute_reservoir_hint_bytes(
        PlacementPolicy::Balanced, 1000), 0);
    // Positive hint for PushForward, clamped to 511.
    EXPECT_EQ(compute_reservoir_hint_bytes(
        PlacementPolicy::PushForward, 100), 100);
    EXPECT_EQ(compute_reservoir_hint_bytes(
        PlacementPolicy::PushForward, 511), 511);
    EXPECT_EQ(compute_reservoir_hint_bytes(
        PlacementPolicy::PushForward, 1000), 511);
    // Negative hint for PushBackward, clamped to -511.
    EXPECT_EQ(compute_reservoir_hint_bytes(
        PlacementPolicy::PushBackward, 100), -100);
    EXPECT_EQ(compute_reservoir_hint_bytes(
        PlacementPolicy::PushBackward, 1000), -511);
    // Zero/negative surplus → zero hint for all policies.
    EXPECT_EQ(compute_reservoir_hint_bytes(
        PlacementPolicy::PushForward, 0), 0);
    EXPECT_EQ(compute_reservoir_hint_bytes(
        PlacementPolicy::PushBackward, -10), 0);
}