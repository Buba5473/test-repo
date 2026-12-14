// ============================================================================
//  mp3packercpp — fast search vs exhaustive brute force
//  ---------------------------------------------------------------------------
//  Портировано из go-mp3packer (TestOptimizeMatchesExhaustiveSearch).
//
//  Идея: для случайных наборов QuantPair мы сравниваем результат
//  fast-path (compute_region_cost через dispatch — может быть SIMD)
//  с наивным перебором всех 32 таблиц через scalar. Результаты
//  должны совпадать бит-в-бит, иначе fast path содержит ошибку.
//
// ============================================================================

#include "core/huffman.hpp"
#include "simd/huffman_dispatch.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <random>
#include <vector>

using namespace mp3packer::core;

namespace {

constexpr std::size_t kImpossible =
    std::numeric_limits<std::size_t>::max();

[[nodiscard]] std::vector<QuantPair>
generate_pairs(std::size_t n, std::uint32_t seed, int range)
{
    std::mt19937 rng{seed};
    std::uniform_int_distribution<int> dist{-range, range};
    std::vector<QuantPair> out;
    out.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(QuantPair{
            static_cast<std::int16_t>(dist(rng)),
            static_cast<std::int16_t>(dist(rng))});
    }
    return out;
}

[[nodiscard]] std::size_t exhaustive_min_cost(
    std::span<const QuantPair> pairs)
{
    std::size_t best = kImpossible;
    for (std::uint8_t idx = 0; idx < 32; ++idx) {
        const HuffmanTable& t = get_huffman_table(idx);
        const std::size_t c = compute_region_cost_scalar(pairs, t);
        if (c < best) best = c;
    }
    return best;
}

[[nodiscard]] std::size_t fast_min_cost(
    std::span<const QuantPair> pairs)
{
    std::size_t best = kImpossible;
    for (std::uint8_t idx = 0; idx < 32; ++idx) {
        const HuffmanTable& t = get_huffman_table(idx);
        const std::size_t c =
            mp3packer::simd::dispatch::compute_region_cost(pairs, t);
        if (c < best) best = c;
    }
    return best;
}

} // anonymous namespace

TEST(HuffmanOptimality, FastSearchMatchesExhaustiveSmallRange)
{
    for (std::uint32_t seed = 1; seed <= 40; ++seed) {
        const auto pairs = generate_pairs(64, seed, 8);
        EXPECT_EQ(fast_min_cost(pairs), exhaustive_min_cost(pairs))
            << "seed = " << seed << " (range=8)";
    }
}

TEST(HuffmanOptimality, FastSearchMatchesExhaustiveWideRange)
{
    for (std::uint32_t seed = 100; seed <= 130; ++seed) {
        const auto pairs = generate_pairs(32, seed, 16);
        EXPECT_EQ(fast_min_cost(pairs), exhaustive_min_cost(pairs))
            << "seed = " << seed << " (range=16)";
    }
}

TEST(HuffmanOptimality, FastSearchMatchesExhaustiveLargeBatch)
{
    // 288 — это kMaxBigValues, верхняя граница для одного региона.
    for (std::uint32_t seed = 500; seed <= 510; ++seed) {
        const auto pairs = generate_pairs(288, seed, 4);
        EXPECT_EQ(fast_min_cost(pairs), exhaustive_min_cost(pairs))
            << "seed = " << seed << " (n=288)";
    }
}

TEST(HuffmanOptimality, RecompressorPicksGlobalMinimum)
{
    RecompressionConfig cfg;
    cfg.brute_force = true;
    cfg.min_savings = 0;
    HuffmanRecompressor recomp{cfg};

    for (std::uint32_t seed = 1; seed <= 20; ++seed) {
        const auto pairs = generate_pairs(48, seed, 6);
        const auto result = recomp.recompress_region(pairs, 0);
        const std::size_t expected = exhaustive_min_cost(pairs);
        EXPECT_EQ(result.best_bits, expected)
            << "seed = " << seed;
    }
}