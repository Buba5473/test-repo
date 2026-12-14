// ============================================================================
//  Unit tests for the top-level optimizer.
//  ---------------------------------------------------------------------------
//  Полноценная проверка оптимизации требует настоящего MP3-файла;
//  здесь мы проверяем только edge-cases (пустой вход, мусор) и
//  корректность строковых преобразований.
//
//  License: MIT
// ============================================================================

#include "core/optimizer.hpp"

#include <gtest/gtest.h>

#include <array>

using namespace mp3packer;       // ByteView
using namespace mp3packer::core; // Mp3Optimizer, OptimizerConfig, etc.

TEST(Optimizer, EmptyInputFails) {
    Mp3Optimizer opt{};
    std::array<std::uint8_t, 0> empty{};
    auto result = opt.optimize(ByteView{empty});
    ASSERT_FALSE(result.has_value());
}

TEST(Optimizer, GarbageInputFails) {
    std::array<std::uint8_t, 64> junk{};
    for (auto& b : junk) b = 0xAA;
    Mp3Optimizer opt{};
    auto result = opt.optimize(ByteView{junk});
    ASSERT_FALSE(result.has_value());
}

TEST(Optimizer, CancelFlagStopsEarly) {
    std::atomic<bool> cancel{true};
    OptimizerConfig cfg;
    cfg.cancel_flag = &cancel;
    Mp3Optimizer opt{cfg};
    std::array<std::uint8_t, 64> junk{};
    for (auto& b : junk) b = 0xAA;
    auto result = opt.optimize(ByteView{junk});
    ASSERT_FALSE(result.has_value());
}

TEST(Optimizer, OutputModeToString) {
    EXPECT_EQ(to_string(OutputMode::Preserve),       "preserve");
    EXPECT_EQ(to_string(OutputMode::ForceCbr),       "force-cbr");
    EXPECT_EQ(to_string(OutputMode::ForceVbr),       "force-vbr");
    EXPECT_EQ(to_string(OutputMode::RecompressOnly), "recompress-only");
}

TEST(Optimizer, ErrorToString) {
    EXPECT_EQ(to_string(OptimizeError::Ok),           "ok");
    EXPECT_EQ(to_string(OptimizeError::ParseFailed),  "parse failed");
    EXPECT_EQ(to_string(OptimizeError::Cancelled),    "operation cancelled");
}

TEST(Optimizer, VbrHeaderTypeToString) {
    EXPECT_EQ(to_string(VbrHeaderType::Xing), "XING");
    EXPECT_EQ(to_string(VbrHeaderType::Vbri), "VBRI");
    EXPECT_EQ(to_string(VbrHeaderType::None), "none");
}