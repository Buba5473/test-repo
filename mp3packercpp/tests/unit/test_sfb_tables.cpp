#include "core/huffman.hpp"
#include <gtest/gtest.h>
using namespace mp3packer::core;
TEST(SfbTables, SelectorReturnsRateSpecificLayout) {
EXPECT_EQ(sfb_long_table(44100).data(), kSfbLong44.data());
EXPECT_EQ(sfb_long_table(48000).data(), kSfbLong48.data());
EXPECT_EQ(sfb_long_table(32000).data(), kSfbLong32.data());
EXPECT_EQ(sfb_long_table(22050).data(), kSfbLong44.data());
EXPECT_EQ(sfb_long_table(24000).data(), kSfbLong48.data());
EXPECT_EQ(sfb_long_table(16000).data(), kSfbLong32.data());
}
TEST(SfbTables, LayoutsActuallyDiffer) {
EXPECT_NE(kSfbLong44[16], kSfbLong48[16]);
EXPECT_NE(kSfbLong44[16], kSfbLong32[16]);
for (const auto* t : {&kSfbLong44, &kSfbLong48, &kSfbLong32}) {
EXPECT_EQ(t->front(), 0u); EXPECT_EQ(t->back(), 576u);
for (std::size_t i = 1; i < t->size(); ++i)
EXPECT_LT((*t)[i - 1], (*t)[i]) << "index " << i;
}
}
TEST(SfbTables, RegionsUseRateSpecificBoundaries) {
const auto r44 = compute_big_values_regions(288, false, 0, 1, 2, 3, 7, 13, 44100);
const auto r48 = compute_big_values_regions(288, false, 0, 1, 2, 3, 7, 13, 48000);
const auto r32 = compute_big_values_regions(288, false, 0, 1, 2, 3, 7, 13, 32000);
EXPECT_EQ(r44.count[0] + r44.count[1] + r44.count[2], 288u);
EXPECT_NE(r44.count[1], r48.count[1]);
EXPECT_NE(r44.count[1], r32.count[1]);
}
TEST(SfbTables, ShortBlocksStayRateIndependent) {
const auto a = compute_big_values_regions(288, true, 2, 1, 2, 0, 0, 0, 44100);
const auto b = compute_big_values_regions(288, true, 2, 1, 2, 0, 0, 0, 32000);
EXPECT_EQ(a.count[0], 18u);
EXPECT_EQ(a.count[0], b.count[0]);
}