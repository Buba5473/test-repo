// ============================================================================
//  Unit tests for SIMD feature detection & dispatch.
//  ---------------------------------------------------------------------------
//  License: MIT
// ============================================================================

#include "simd/dispatch.hpp"

#include <gtest/gtest.h>

using namespace mp3packer::simd;

TEST(SimdDispatch, DetectReturnsKnownValue) {
    const auto isa = detect_isa();
    EXPECT_GE(static_cast<int>(isa), static_cast<int>(Isa::Scalar));
    EXPECT_LE(static_cast<int>(isa), static_cast<int>(Isa::Avx512));
}

TEST(SimdDispatch, DetectIsCached) {
    EXPECT_EQ(detect_isa(), detect_isa());
}

TEST(SimdDispatch, IsaNames) {
    EXPECT_EQ(isa_name(Isa::Scalar), "scalar");
    EXPECT_EQ(isa_name(Isa::Sse41),  "sse4.1");
    EXPECT_EQ(isa_name(Isa::Avx2),   "avx2");
    EXPECT_EQ(isa_name(Isa::Avx512), "avx-512");
}

TEST(SimdDispatch, RegisterBytes) {
    EXPECT_EQ(simd_register_bytes(Isa::Scalar), 0u);
    EXPECT_EQ(simd_register_bytes(Isa::Sse41),  16u);
    EXPECT_EQ(simd_register_bytes(Isa::Avx2),   32u);
    EXPECT_EQ(simd_register_bytes(Isa::Avx512), 64u);
}

TEST(SimdDispatch, LanesI32) {
    EXPECT_EQ(simd_lanes_i32(Isa::Scalar), 0u);
    EXPECT_EQ(simd_lanes_i32(Isa::Sse41),  4u);
    EXPECT_EQ(simd_lanes_i32(Isa::Avx2),   8u);
    EXPECT_EQ(simd_lanes_i32(Isa::Avx512), 16u);
}

TEST(SimdDispatch, HasIsaIsMonotonic) {
    if (has_isa(Isa::Avx512)) {
        EXPECT_TRUE(has_isa(Isa::Avx2));
        EXPECT_TRUE(has_isa(Isa::Sse41));
    }
    if (has_isa(Isa::Avx2)) {
        EXPECT_TRUE(has_isa(Isa::Sse41));
    }
    // Scalar is always available.
    EXPECT_TRUE(has_isa(Isa::Scalar));
}

TEST(SimdDispatch, QueryCpuFeaturesDoesNotCrash) {
    const auto f = query_cpu_features();
    // SSE2 is mandatory for x86-64; on non-x86 it's false. Just
    // assert we don't crash and get a coherent result.
    (void)f;
    SUCCEED();
}

TEST(SimdDispatch, ForceIsaOverridesDetect) {
#ifndef NDEBUG
    const Isa prev = testing::force_isa(Isa::Scalar);
    EXPECT_TRUE(testing::is_forced());
    EXPECT_EQ(detect_isa(), Isa::Scalar);
    testing::force_isa(prev);
    testing::clear_force();
    EXPECT_FALSE(testing::is_forced());
#else
    GTEST_SKIP() << "force_isa is a no-op in Release builds";
#endif
}