// ============================================================================
//  Unit tests for VBR ↔ CBR conversion helpers.
//  ---------------------------------------------------------------------------
//  License: MIT
// ============================================================================

#include "core/vbr_cbr.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

using namespace mp3packer::core;

namespace {

[[nodiscard]] std::vector<FrameMeasurement>
make_frames(std::size_t n, std::uint8_t idx) {
    std::vector<FrameMeasurement> frames(n);
    for (auto& f : frames) {
        f.original_bitrate_idx = idx;
        f.original_frame_bytes = 417;
        f.payload_bytes        = 380;
        f.version              = MpegVersion::Mpeg1;
        f.channel_mode         = ChannelMode::Stereo;
        f.sample_rate_hz       = 44100;
    }
    return frames;
}

} // anonymous namespace

TEST(VbrCbr, AnalyzeCbrReturnsCbr) {
    auto frames = make_frames(20, 9);
    auto a = analyze_bitrate(frames);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(a->mode, BitrateMode::CBR);
    EXPECT_EQ(a->frame_count, 20u);
}

TEST(VbrCbr, AnalyzeVbrDetectsChanges) {
    auto frames = make_frames(4, 9);
    frames[1].original_bitrate_idx = 10;
    frames[3].original_bitrate_idx = 11;
    auto a = analyze_bitrate(frames);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(a->mode, BitrateMode::VBR);
}

TEST(VbrCbr, SingleFrameIsAnalysable) {
    auto frames = make_frames(1, 9);
    auto a = analyze_bitrate(frames);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(a->frame_count, 1u);
    EXPECT_EQ(a->mode, BitrateMode::CBR);
}

TEST(VbrCbr, EmptyInputRejected) {
    std::vector<FrameMeasurement> frames;
    auto a = analyze_bitrate(frames);
    ASSERT_FALSE(a.has_value());
    EXPECT_EQ(a.error(), VbrCbrError::EmptyInput);
}

TEST(VbrCbr, PaddingPattern128At44k) {
    auto pattern = compute_padding_pattern(128, 44100, 100);
    ASSERT_EQ(pattern.size(), 100u);
    const auto padded = std::count(pattern.begin(), pattern.end(), true);
    // ~96% padded
    EXPECT_GT(padded, 80);
    EXPECT_LE(padded, 100);
}

TEST(VbrCbr, PaddingPatternExactIntegerNoPadding) {
    // 128 kbps @ 32 kHz is an exact integer frame size → no padding.
    auto pattern = compute_padding_pattern(128, 32000, 100);
    const auto padded = std::count(pattern.begin(), pattern.end(), true);
    EXPECT_EQ(padded, 0);
}

TEST(VbrCbr, PaddingPatternZeroFrames) {
    auto pattern = compute_padding_pattern(128, 44100, 0);
    EXPECT_TRUE(pattern.empty());
}

TEST(VbrCbr, SelectCbrTargetExplicit) {
    auto frames = make_frames(4, 9);
    auto a = analyze_bitrate(frames);
    ASSERT_TRUE(a.has_value());

    auto target = select_cbr_target(
        *a, VbrToCbrConfig::TargetMode::Explicit, 192, 4);
    ASSERT_TRUE(target.has_value());
    EXPECT_EQ(*target, 192u);
}

// ============================================================================
//  Diagnostic helpers (detail::)
// ============================================================================
//  Проверяем `detail::padding_pattern_error` и `detail::achieved_bitrate_bps`,
//  вынесенные в `vbr_cbr.hpp` из `vbr_cbr.cpp` ради доступности из тестов.
//
//  Оба helper-а — диагностические: они не влияют на продакшн-пайплайн.
//  Тем важнее проверить их сами, потому что раньше они были мёртвым
//  кодом и содержали два латентных бага (hardcoded MPEG-1 mult и
//  spurious `* 8` в формуле битрейта).
//

TEST(VbrCbrDiag, PaddingPatternErrorExact) {
    // 128 kbps @ 32 kHz — целочисленный кадр, padding не нужен.
    for (std::size_t n : {1u, 10u, 100u, 1000u}) {
        EXPECT_EQ(detail::padding_pattern_error(128, 32000, n), 0u)
            << "n=" << n;
    }
}

TEST(VbrCbrDiag, PaddingPatternErrorFractional) {
    // 128 kbps @ 44.1 kHz — дробная скорость, паттерн ~96% padded.
    for (std::size_t n : {10u, 100u, 1000u, 10000u}) {
        EXPECT_EQ(detail::padding_pattern_error(128, 44100, n), 0u)
            << "n=" << n;
    }
}

TEST(VbrCbrDiag, PaddingPatternErrorDegenerate) {
    EXPECT_EQ(detail::padding_pattern_error(0, 44100, 100), 0u);
    EXPECT_EQ(detail::padding_pattern_error(128, 0, 100), 0u);
    EXPECT_EQ(detail::padding_pattern_error(128, 44100, 0), 0u);
}

TEST(VbrCbrDiag, PaddingPatternErrorMpeg2) {
    // MPEG-2 LSF: mult = 72, другие таблицы частот.
    for (std::size_t n : {10u, 100u, 1000u}) {
        EXPECT_EQ(
            detail::padding_pattern_error(64, 22050, n,
                                          MpegVersion::Mpeg2),
            0u) << "n=" << n;
    }
}

TEST(VbrCbrDiag, AchievedBitrateBpsExact) {
    // 128 kbps @ 32 kHz: точная целочисленная скорость.
    constexpr std::uint32_t kKbps = 128;
    const auto bps = detail::achieved_bitrate_bps(128, 32000, 1000);
    EXPECT_EQ(bps, static_cast<std::int64_t>(kKbps) * 1000);
}

TEST(VbrCbrDiag, AchievedBitrateBpsFractional) {
    // 128 kbps @ 44.1 kHz: дробная. На большом окне средний битрейт
    // должен сойтись с точностью до ±1 бит/с (усечение вниз).
    constexpr std::uint32_t kKbps = 128;
    const auto bps      = detail::achieved_bitrate_bps(128, 44100, 10000);
    const auto expected = static_cast<std::int64_t>(kKbps) * 1000;
    const auto diff     = bps > expected ? bps - expected : expected - bps;
    EXPECT_LE(diff, 1) << "bps=" << bps << " expected=" << expected;
}

TEST(VbrCbrDiag, AchievedBitrateBpsDegenerate) {
    EXPECT_EQ(detail::achieved_bitrate_bps(128, 0, 100), 0);
    EXPECT_EQ(detail::achieved_bitrate_bps(0, 44100, 100), 0);
    EXPECT_EQ(detail::achieved_bitrate_bps(128, 44100, 0), 0);
}

TEST(VbrCbrDiag, AchievedBitrateBpsMpeg2) {
    // MPEG-2: mult = 72. Та же сходимость.
    constexpr std::uint32_t kKbps = 64;
    const auto bps = detail::achieved_bitrate_bps(
        64, 22050, 10000, MpegVersion::Mpeg2);
    const auto expected = static_cast<std::int64_t>(kKbps) * 1000;
    const auto diff     = bps > expected ? bps - expected : expected - bps;
    EXPECT_LE(diff, 1) << "bps=" << bps << " expected=" << expected;
}

TEST(VbrCbrDiag, PaddingPatternIsPeriodic) {
    // 128 kbps @ 44.1 kHz: numerator = 144 * 128 * 1000 = 18_432_000;
    // frac = 18_432_000 %% 44_100 = 42_300.
    // Period = denominator / gcd(frac, denominator)
    //        = 44_100 / gcd(42_300, 44_100) = 44_100 / 900 = 49.
    constexpr std::size_t kPeriod = 49;
    const auto pattern = compute_padding_pattern(128, 44100, 2 * kPeriod);
    ASSERT_EQ(pattern.size(), 2 * kPeriod);
    for (std::size_t i = 0; i < kPeriod; ++i) {
        EXPECT_EQ(pattern[i], pattern[i + kPeriod])
            << "pattern must repeat every " << kPeriod
            << " frames; i=" << i;
    }
}

TEST(VbrCbr, PlacementDefaultBalanced) {
    VbrToCbrConfig cfg1;
    EXPECT_EQ(cfg1.placement, PlacementPolicy::Balanced);
    CbrToVbrConfig cfg2;
    EXPECT_EQ(cfg2.placement, PlacementPolicy::Balanced);
}

TEST(VbrCbr, PlacementHintPropagation) {
    auto frames = make_frames(4, 9);
    for (auto& f : frames) {
        f.main_data_bits = 380u * 8u;
        f.payload_bytes  = 380;
    }
    VbrToCbrConfig cfg;
    cfg.placement            = PlacementPolicy::PushForward;
    cfg.target_mode          = VbrToCbrConfig::TargetMode::Explicit;
    cfg.explicit_target_kbps = 192;
    cfg.variable_padding     = false;

    VbrToCbrConverter conv{cfg};
    std::vector<FrameHeader> headers(frames.size());
    std::vector<std::uint16_t> mdb(frames.size());
    auto rc = conv.convert(frames, headers, mdb);
    ASSERT_TRUE(rc.has_value());
    for (auto m : mdb) {
        EXPECT_LE(m, kMaxMainDataBegin);
    }
    EXPECT_GT(rc->frames_written, 0u);
}


TEST(VbrCbr, AnalyzeAbrDetectsNarrowSpread) {
    // 95% of frames share one index, 5% deviate by one step:
    // the profile LAME --abr produces in practice.
    auto frames = make_frames(100, 9);           // 128 kbps
    for (std::size_t i = 0; i < 5; ++i) {
        frames[i * 20].original_bitrate_idx = 10;  // 160 kbps
    }
    auto a = analyze_bitrate(frames);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(a->mode, BitrateMode::ABR);
    EXPECT_EQ(a->dominant_bitrate_idx, 9u);
    EXPECT_EQ(a->dominant_bitrate_kbps, 128u);
    EXPECT_GE(a->dominant_ratio, kAbrDominantThreshold);
    EXPECT_TRUE(a->is_vbr());
    EXPECT_FALSE(a->is_cbr());
}

TEST(VbrCbr, AnalyzeAbrBoundary) {
    // 90 of 100 = 0.90 exactly -> ABR (threshold is >=).
    auto frames = make_frames(100, 9);
    for (std::size_t i = 0; i < 10; ++i) {
        frames[i * 10].original_bitrate_idx = 10;
    }
    auto a = analyze_bitrate(frames);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(a->mode, BitrateMode::ABR);
    EXPECT_DOUBLE_EQ(a->dominant_ratio, 0.90);

    // 89 of 100 = 0.89 -> VBR.
    auto frames2 = make_frames(100, 9);
    for (std::size_t i = 0; i < 11; ++i) {
        frames2[i * 9].original_bitrate_idx = 10;
    }
    auto a2 = analyze_bitrate(frames2);
    ASSERT_TRUE(a2.has_value());
    EXPECT_EQ(a2->mode, BitrateMode::VBR);
    EXPECT_LT(a2->dominant_ratio, kAbrDominantThreshold);
}

TEST(VbrCbr, AnalyzeWideSpreadIsVbr) {
    // 4-way even distribution: dominant ratio = 0.25 -> VBR.
    auto frames = make_frames(100, 9);
    for (std::size_t i = 0; i < 100; ++i) {
        frames[i].original_bitrate_idx =
            static_cast<std::uint8_t>(9 + (i % 4));
    }
    auto a = analyze_bitrate(frames);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(a->mode, BitrateMode::VBR);
    EXPECT_LT(a->dominant_ratio, kAbrDominantThreshold);
}

TEST(VbrCbr, AnalyzeCbrIsNotAbr) {
    // Perfect CBR must stay CBR, not degrade to ABR —
    // dominant_ratio == 1.0 would otherwise match the threshold.
    auto frames = make_frames(20, 9);
    auto a = analyze_bitrate(frames);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(a->mode, BitrateMode::CBR);
    EXPECT_DOUBLE_EQ(a->dominant_ratio, 1.0);
    EXPECT_FALSE(a->is_vbr());
}

TEST(VbrCbr, AbrModeEscalatesHighPayloadFrames) {
    // Target 128 kbps; frame 2 needs > 128 kbps of payload.
    // Frames 0, 1, 3 stay at target; frame 2 escalates.
    auto frames = make_frames(4, 9);
    for (auto& f : frames) {
        f.payload_bytes  = 380;
        f.main_data_bits = 380u * 8u;
    }
    frames[2].payload_bytes  = 900;  // fits only at 320 kbps
    frames[2].main_data_bits = 900u * 8u;

    VbrToCbrConfig cfg;
    cfg.target_mode          = VbrToCbrConfig::TargetMode::Abr;
    cfg.explicit_target_kbps = 128;
    cfg.variable_padding     = false;

    VbrToCbrConverter conv{cfg};
    std::vector<FrameHeader> headers(frames.size());
    std::vector<std::uint16_t> mdb(frames.size());
    auto rc = conv.convert(frames, headers, mdb);
    ASSERT_TRUE(rc.has_value());

    EXPECT_GT(headers[2].bitrate_idx, 9u);   // escalated
    EXPECT_EQ(headers[0].bitrate_idx, 9u);   // at target
    EXPECT_EQ(headers[1].bitrate_idx, 9u);
    EXPECT_EQ(headers[3].bitrate_idx, 9u);
}

TEST(VbrCbr, AbrModeRejectsImpossiblePayload) {
    // Payload larger than any MP3 frame's main data — no
    // index fits, so convert() returns TargetBitrateTooLow.
    auto frames = make_frames(4, 9);
    for (auto& f : frames) {
        f.payload_bytes  = 380;
        f.main_data_bits = 380u * 8u;
    }
    frames[0].payload_bytes  = 5000;
    frames[0].main_data_bits = 5000u * 8u;

    VbrToCbrConfig cfg;
    cfg.target_mode          = VbrToCbrConfig::TargetMode::Abr;
    cfg.explicit_target_kbps = 128;
    cfg.variable_padding     = false;

    VbrToCbrConverter conv{cfg};
    std::vector<FrameHeader> headers(frames.size());
    std::vector<std::uint16_t> mdb(frames.size());
    auto rc = conv.convert(frames, headers, mdb);
    EXPECT_FALSE(rc.has_value());
    EXPECT_EQ(rc.error(), VbrCbrError::TargetBitrateTooLow);
}

TEST(VbrCbr, AutoMinimumStartsFromDominant) {
    // Dominant = 192 (idx 11); 5% deviate to 160 (idx 10).
    // Payload 400 needs >= 160. AutoMinimum must return >= 192.
    auto frames = make_frames(100, 11);
    for (auto& f : frames) {
        f.payload_bytes  = 400;
        f.main_data_bits = 400u * 8u;
    }
    for (std::size_t i = 0; i < 5; ++i) {
        frames[i * 20].original_bitrate_idx = 10;   // 160
    }
    auto a = analyze_bitrate(frames);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(a->dominant_bitrate_idx, 11u);

    auto target = select_cbr_target(
        *a, VbrToCbrConfig::TargetMode::AutoMinimum);
    ASSERT_TRUE(target.has_value());
    EXPECT_GE(*target, a->dominant_bitrate_kbps);
}

TEST(VbrCbr, AutoMinimumStrictIgnoresDominant) {
    // Same setup; AutoMinimumStrict returns the TRUE
    // minimum sufficient index (160 < 192).
    auto frames = make_frames(100, 11);
    for (auto& f : frames) {
        f.payload_bytes  = 400;
        f.main_data_bits = 400u * 8u;
    }
    for (std::size_t i = 0; i < 5; ++i) {
        frames[i * 20].original_bitrate_idx = 10;
    }
    auto a = analyze_bitrate(frames);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(a->dominant_bitrate_idx, 11u);

    auto target = select_cbr_target(
        *a, VbrToCbrConfig::TargetMode::AutoMinimumStrict);
    ASSERT_TRUE(target.has_value());
    EXPECT_LT(*target, a->dominant_bitrate_kbps);
}

TEST(VbrCbr, SingleFrameConverts) {
auto frames = make_frames(1, 9);
frames[0].main_data_bits = 380u * 8u;
VbrToCbrConfig cfg;
cfg.target_mode          = VbrToCbrConfig::TargetMode::Explicit;
cfg.explicit_target_kbps = 192;
VbrToCbrConverter conv{cfg};
std::vector<FrameHeader> headers(1);
std::vector<std::uint16_t> mdb(1);
auto rc = conv.convert(frames, headers, mdb);
ASSERT_TRUE(rc.has_value()) << to_string(rc.error());
EXPECT_EQ(rc->frames_written, 1u);
}