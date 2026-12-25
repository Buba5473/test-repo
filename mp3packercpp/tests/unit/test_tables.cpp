// mp3packercpp — table-driven invariants (padding / ABR / TOC rounding).
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include "core/vbr_cbr.hpp"
#include "core/lame_header.hpp"
using namespace mp3packer;
using namespace mp3packer::core;

TEST(Tables, PaddingPatternExactRate) {
    const auto p = compute_padding_pattern(128, 32000, 500);
    ASSERT_EQ(p.size(), 500u);
    EXPECT_EQ(std::count(p.begin(), p.end(), true), 0);
}
TEST(Tables, PaddingPatternFractional) {
    const auto p = compute_padding_pattern(128, 44100, 1000);
    ASSERT_EQ(p.size(), 1000u);
    const auto n = std::count(p.begin(), p.end(), true);
    EXPECT_GT(n, 0); EXPECT_LT(n, 1000);
    EXPECT_LE(detail::padding_pattern_error(128, 44100, 1000), 1u);
}
TEST(Tables, AbrDominantThreshold) {
    std::array<u32, 16> h{};
    h[9] = 95; h[10] = 5;
    EXPECT_EQ(detail::classify_mode(h, 100).mode, BitrateMode::ABR);
    h[9] = 70; h[10] = 30;
    EXPECT_EQ(detail::classify_mode(h, 100).mode, BitrateMode::VBR);
}
TEST(Tables, TocEndpoints) {
    std::array<u8, kSeekTocSize> toc{};
    for (usize i = 0; i < toc.size(); ++i)
        toc[i] = static_cast<u8>(i * 255 / 99);
    EXPECT_EQ(*interpolate_toc_offset(toc, 0.0, 1000), 0u);
    EXPECT_EQ(*interpolate_toc_offset(toc, 1.0, 1000), 1000u);
}