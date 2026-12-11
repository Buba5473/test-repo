// ============================================================================
//  Unit tests for the bit reservoir solver.
//  ---------------------------------------------------------------------------
//  Проверяем базовые инварианты: пустой вход, отсутствие заимствования
//  при большом слоте, заимствование при дефиците, поведение forces_flush.
//
//  License: MIT
// ============================================================================

#include "core/bit_reservoir.hpp"

#include <gtest/gtest.h>

#include <array>
#include <vector>

using namespace mp3packer::core;

TEST(BitReservoir, EmptyInputReturnsError) {
    BitReservoirSolver solver{};
    std::vector<FrameInput> in;
    auto rc = solver.solve(std::span<const FrameInput>{in});
    ASSERT_FALSE(rc.has_value());
    EXPECT_EQ(rc.error(), ReservoirError::EmptyInput);
}

TEST(BitReservoir, SingleFrameNoBorrowing) {
    BitReservoirSolver solver{};
    std::vector<FrameInput> in(1);
    in[0].main_data_bits.value = 100;
    in[0].slot_bits.value      = 400;

    auto rc = solver.solve(std::span<const FrameInput>{in});
    ASSERT_TRUE(rc.has_value());
    ASSERT_EQ(rc->size(), 1u);
    EXPECT_EQ((*rc)[0].borrowed_bits.value, 0u);
}

TEST(BitReservoir, BorrowsFromReservoirOnDeficit) {
    BitReservoirSolver solver{};
    std::vector<FrameInput> in(2);
    in[0].main_data_bits.value = 100;
    in[0].slot_bits.value      = 400;   // surplus 300 bits → pool
    in[1].main_data_bits.value = 500;
    in[1].slot_bits.value      = 400;   // deficit 100 bits → borrow

    auto rc = solver.solve(std::span<const FrameInput>{in});
    ASSERT_TRUE(rc.has_value());
    EXPECT_GT((*rc)[1].borrowed_bits.value, 0u);
    EXPECT_LE((*rc)[1].borrowed_bits.value, kMaxMainDataBegin * 8u);
}

TEST(BitReservoir, ForcedFlushEmptiesPool) {
    BitReservoirSolver solver{};
    std::vector<FrameInput> in(2);
    in[0].main_data_bits.value = 100;
    in[0].slot_bits.value      = 400;
    in[0].forces_flush         = true;
    in[1].main_data_bits.value = 100;
    in[1].slot_bits.value      = 400;

    auto rc = solver.solve(std::span<const FrameInput>{in});
    ASSERT_TRUE(rc.has_value());
    EXPECT_EQ((*rc)[0].reservoir_after_bits.value, 0u);
}

TEST(BitReservoir, TheoreticalMinimumSizePositive) {
    std::vector<FrameInput> in(4);
    for (auto& f : in) {
        f.main_data_bits.value = 1000;
        f.slot_bits.value      = 1200;
    }
    const auto size = theoretical_minimum_size(std::span<const FrameInput>{in});
    EXPECT_GT(size.value, 0u);
    EXPECT_LT(size.value, 10000u);
}

TEST(BitReservoir, LargeWindowAcceptedBySolve) {
    // WindowTooLarge is no longer returned by solve(): the O(n)
    // forward pass accepts arbitrary stream lengths, and the only
    // remaining window cap applies to compute_prefix_sums(), which
    // is purely diagnostic. See bit_reservoir.cpp::solve().
    BitReservoirSolver solver{};
    std::vector<FrameInput> in(kMaxWindowFrames + 1);
    for (auto& f : in) {
        f.main_data_bits.value = 100;
        f.slot_bits.value      = 200;
    }
    auto rc = solver.solve(std::span<const FrameInput>{in});
    EXPECT_TRUE(rc.has_value());
}

// -----------------------------------------------------------------
//  Regressions for the disabled use_fill_reservoir flag.
//  -------------------------------------------------------------
    //  Fill-reservoir lives in Mp3Optimizer::apply_fill_reservoir()
    //  (see tests/unit/test_fill_reservoir.cpp). At the solver level
    //  the only guarantee is that a silent->complex transition keeps
    //  borrowing from the pool instead of draining it.
// -----------------------------------------------------------------

TEST(BitReservoir, FillReservoirMustNotDrainPool) {
    // With fill disabled, a silent->complex transition must solve
    // successfully (frame 2 borrows from the pool of frames 0 and 1).
    ReservoirConfig cfg;
    cfg.maximize_carryover = true;
    BitReservoirSolver solver{cfg};

    std::vector<FrameInput> in(3);
    in[0].main_data_bits.value = 100;
    in[0].slot_bits.value      = 400;
    in[1].main_data_bits.value = 100;
    in[1].slot_bits.value      = 400;
    in[2].main_data_bits.value = 500;   // deficit 100 bits
    in[2].slot_bits.value      = 400;

    auto rc = solver.solve(std::span<const FrameInput>{in});
    ASSERT_TRUE(rc.has_value()) << to_string(rc.error());
    EXPECT_GT((*rc)[2].borrowed_bits.value, 0u);
}

TEST(BitReservoir, MakeReservoirConfigPolicyMapping) {
    // Fill-reservoir is an orchestrator-level transform
    // (Mp3Optimizer::apply_fill_reservoir); ReservoirConfig must not
    // grow a solver-side capacity knob again. Lock in the mapping
    // from PlacementPolicy onto the two flags that DO exist.
    for (auto p : {PlacementPolicy::Balanced,
                   PlacementPolicy::PushForward,
                   PlacementPolicy::PushBackward}) {
        const auto cfg = make_reservoir_config(p);
        const bool immediate = (p == PlacementPolicy::PushBackward);
        EXPECT_EQ(cfg.prefer_immediate_flush, immediate)
            << "policy " << to_string(p);
        EXPECT_EQ(cfg.maximize_carryover, !immediate)
            << "policy " << to_string(p);
        EXPECT_FALSE(cfg.minimize_reservoir)
            << "policy " << to_string(p);
        EXPECT_FALSE(cfg.verify_round_trip)
            << "policy " << to_string(p);
    }
}

TEST(BitReservoir, GenericRangeApiWorks) {
    std::array<FrameInput, 3> in{};
    in[0].main_data_bits.value = 100;
    in[0].slot_bits.value      = 400;
    in[1].main_data_bits.value = 100;
    in[1].slot_bits.value      = 400;
    in[2].main_data_bits.value = 500;
    in[2].slot_bits.value      = 400;
    auto rc = solve_reservoir_range(in);
    ASSERT_TRUE(rc.has_value()) << to_string(rc.error());
    EXPECT_EQ(rc->size(), 3u);
}
TEST(BitReservoir, SolveReservoirIntoWorks) {
    std::array<FrameInput, 3> in{};
    in[0].main_data_bits.value = 100; in[0].slot_bits.value = 400;
    in[1].main_data_bits.value = 100; in[1].slot_bits.value = 400;
    in[2].main_data_bits.value = 500; in[2].slot_bits.value = 400;

    std::array<FrameOutput, 3> out{};
    auto rc = solve_reservoir_into(in, out);
    ASSERT_TRUE(rc.has_value()) << to_string(rc.error());
    EXPECT_GT(out[2].borrowed_bits.value, 0u);

    std::array<FrameOutput, 2> small{};
    auto rc2 = solve_reservoir_into(in, small);
    ASSERT_FALSE(rc2.has_value());
    EXPECT_EQ(rc2.error(), ReservoirError::InconsistentCapacity);
}

// Регрессия: FrameInput::is_padded() раньше сравнивала slot_bits (в битах).
// с (main_data_bits + 7) / 8 * 8 — смешивая единицы измерения.
// После исправления обе величины сравниваются в байтах.
TEST(BitReservoir, IsPaddedComparesBytesNotBits) {
    FrameInput f;
    // 1000 бит главных данных = 125 байт.
    // 1008 бит слота = 126 байт → есть отступ (избыток в 1 байт).
    f.main_data_bits.value = 1000;
    f.slot_bits.value      = 1008;
    EXPECT_TRUE(f.is_padded());

    // 1000 бит главных данных = 125 байт.
    // 1000 бит слота = 125 байт → отступа НЕТ.
    f.slot_bits.value = 1000;
    EXPECT_FALSE(f.is_padded());

    // 1001 бит главных данных = 126 байт (округление вверх).
    // 1008 бит слота = 126 байт → отступа НЕТ (точное совпадение).
    f.main_data_bits.value = 1001;
    f.slot_bits.value      = 1008;
    EXPECT_FALSE(f.is_padded());
}

TEST(BitReservoir, ThreadedPrefixSumsMatchScalar) {
    // Regression: phase 3 used to skip block 0, dropping the incoming carry.
    const std::size_t n = 5000;
    std::vector<FrameInput> in(n);
    for (auto& f : in) {
        f.main_data_bits.value = 100;
        f.slot_bits.value      = 300;
    }
    ReservoirConfig a; a.use_threads = false; a.use_simd = false;
    ReservoirConfig b; b.use_threads = true;  b.use_simd = false;
    BitReservoirSolver s1{a}; s1.compute_prefix_sums(in);
    BitReservoirSolver s2{b}; s2.compute_prefix_sums(in);
    const auto pa = s1.last_prefix_sums();
    const auto pb = s2.last_prefix_sums();
    ASSERT_EQ(pa.surplus.size(), n);
    ASSERT_EQ(pb.surplus.size(), n);
    for (std::size_t i = 0; i < n; ++i) {
        ASSERT_EQ(pa.surplus[i], pb.surplus[i]) << "surplus i=" << i;
        ASSERT_EQ(pa.need[i],    pb.need[i])    << "need i=" << i;
    }
}

// -----------------------------------------------------------------
//  Non-maximize branch: deficit drains the pool by the BYTE-ALIGNED
//  borrow (matching can_satisfy / verify_round_trip), not the exact
//  bit deficit. Reachable when reservoir_hint credits the pool.
// -----------------------------------------------------------------
TEST(BitReservoir, NonMaximizeDeficitDrainsByteAligned) {
ReservoirConfig cfg;
cfg.maximize_carryover = false;
BitReservoirSolver solver{cfg};
std::vector<FrameInput> in(2);
in[0].main_data_bits.value = 100;
in[0].slot_bits.value      = 400;
in[0].reservoir_hint       = 37;   // credit 296 bits into the pool
in[1].main_data_bits.value = 501;  // deficit 101 -> borrow 104
in[1].slot_bits.value      = 400;
auto rc = solver.solve(std::span<const FrameInput>{in});
ASSERT_TRUE(rc.has_value()) << to_string(rc.error());
EXPECT_EQ((*rc)[1].borrowed_bits.value, 104u);
EXPECT_EQ((*rc)[1].reservoir_after_bits.value, 192u);  // 296 - 104
}

// -----------------------------------------------------------------
//  kThreadedPrefixSumMinFrames was raised to 131072, so the n=5000
//  test above now compares scalar against scalar. This one crosses
//  the threshold and actually exercises the three-phase block scan
//  (the phase-3 carry bug it was written for).
// -----------------------------------------------------------------
TEST(BitReservoir, ThreadedPrefixSumsLargeWindow) {
    const std::size_t n = 131072;   // >= kThreadedPrefixSumMinFrames
    std::vector<FrameInput> in(n);
    for (auto& f : in) {
        f.main_data_bits.value = 100;
        f.slot_bits.value      = 300;
    }
    ReservoirConfig a; a.use_threads = false; a.use_simd = false;
    ReservoirConfig b; b.use_threads = true;  b.use_simd = false;
    BitReservoirSolver s1{a}; s1.compute_prefix_sums(in);
    BitReservoirSolver s2{b}; s2.compute_prefix_sums(in);
    const auto pa = s1.last_prefix_sums();
    const auto pb = s2.last_prefix_sums();
    ASSERT_EQ(pa.surplus.size(), n);
    ASSERT_EQ(pb.surplus.size(), n);
    for (std::size_t i = 0; i < n; ++i) {
        ASSERT_EQ(pa.surplus[i], pb.surplus[i]) << "surplus i=" << i;
        ASSERT_EQ(pa.need[i],    pb.need[i])    << "need i=" << i;
    }
}