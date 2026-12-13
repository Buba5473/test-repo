// Flake++ — test_partition.cpp
// Юнит-тесты для модуля partition: DP-разбиение, жадное разбиение,
// переменный размер блока.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/partition.hpp"
#include "flakepp/lpc.hpp"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>
#include "test_util.hpp"

namespace {


std::vector<flakepp::i32> make_signal(std::size_t n, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> dist(-500, 500);
    std::vector<flakepp::i32> out(n);
    double prev = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        prev = 0.95 * prev + 0.05 * dist(rng);
        out[i] = static_cast<flakepp::i32>(prev);
    }
    return out;
}

// ---------------------------------------------------------------------------
// partition_greedy: все блоки в допустимом диапазоне
// ---------------------------------------------------------------------------
void test_greedy_block_sizes() {
    const auto signal = make_signal(10000, 1);

    flakepp::partition::PartitionConfig pcfg;
    pcfg.min_block_size = 256;
    pcfg.max_block_size = 4096;
    pcfg.use_dp = false;

    flakepp::lpc::SearchConfig lcfg;
    lcfg.max_order = 8;

    const auto res = flakepp::partition::partition_greedy(signal, pcfg, lcfg);

    CHECK(!res.blocks.empty());

    std::size_t total = 0;
    for (const auto& b : res.blocks) {
        CHECK(b.length >= static_cast<std::size_t>(pcfg.min_block_size));
        CHECK(b.length <= static_cast<std::size_t>(pcfg.max_block_size));
        total += b.length;
    }
    CHECK(total == signal.size());

    // Блоки должны покрывать сигнал без пропусков и наложений.
    std::size_t expected_offset = 0;
    for (const auto& b : res.blocks) {
        CHECK(b.offset == expected_offset);
        expected_offset += b.length;
    }
}

// ---------------------------------------------------------------------------
// partition_dp: покрытие полное, стоимость не хуже жадного.
// Multi-seed / multi-signal: catches regressions that a single
// seed cannot (different signal shapes exercise different branch
// combinations inside the DP).
// ---------------------------------------------------------------------------
void test_dp_not_worse_than_greedy_multi() {
    for (unsigned seed : {1u, 7u, 0xC0FFEEu, 42u, 0xDEADBEEFu}) {
        for (std::size_t n : {std::size_t{8000}, std::size_t{16384}}) {
            const auto signal = make_signal(n, seed);

            flakepp::partition::PartitionConfig pcfg;
            pcfg.min_block_size = 256;
            pcfg.max_block_size = 4096;
            pcfg.use_dp = true;
            pcfg.effort = 10;

            flakepp::lpc::SearchConfig lcfg;
            lcfg.max_order = 8;

            const auto greedy = flakepp::partition::partition_greedy(
                signal, pcfg, lcfg);
            const auto dp = flakepp::partition::partition_dp(
                signal, pcfg, lcfg);

            if (dp.total_bits > greedy.total_bits) {
                std::fprintf(stderr,
                    "FAIL: seed=%u n=%zu dp=%llu greedy=%llu\n",
                    seed, n,
                    static_cast<unsigned long long>(dp.total_bits),
                    static_cast<unsigned long long>(greedy.total_bits));
                ++test_util::failures();
            }

            std::size_t total = 0;
            for (const auto& b : dp.blocks) total += b.length;
            CHECK(total == signal.size());
        }
    }
}

// ---------------------------------------------------------------------------
// evaluate_block
// ---------------------------------------------------------------------------
void test_evaluate_block_returns_bits() {
    const auto signal = make_signal(2048, 3);

    flakepp::partition::PartitionConfig pcfg;
    pcfg.min_block_size = 16;
    pcfg.max_block_size = 4096;

    flakepp::lpc::SearchConfig lcfg;
    lcfg.max_order = 8;

    flakepp::partition::Block b;
    const auto bits = flakepp::partition::evaluate_block(
        signal, pcfg, lcfg, b);

    CHECK(bits > 0);
    CHECK(bits == b.estimated_bits);
    CHECK(b.length == signal.size());
}

// ---------------------------------------------------------------------------
// early_exit_allowed
// ---------------------------------------------------------------------------
void test_early_exit_behavior() {
    flakepp::partition::PartitionConfig cfg;

    // На высоком effort ранний выход запрещён.
    cfg.effort = 12;
    cfg.patience = false;
    cfg.exhaustive = false;
    CHECK(!flakepp::partition::early_exit_allowed(cfg, 100));

    // На низком effort разрешён после нескольких кандидатов.
    cfg.effort = 2;
    CHECK(!flakepp::partition::early_exit_allowed(cfg, 1));
    CHECK(flakepp::partition::early_exit_allowed(cfg, 10));

    // patience выключает ранний выход.
    cfg.effort = 2;
    cfg.patience = true;
    CHECK(!flakepp::partition::early_exit_allowed(cfg, 100));
}

// ---------------------------------------------------------------------------
// variable_block: слияние уменьшает или сохраняет стоимость
// ---------------------------------------------------------------------------
void test_variable_block_merge() {
    const auto signal = make_signal(16000, 4);

    flakepp::partition::PartitionConfig pcfg;
    pcfg.min_block_size = 256;
    pcfg.max_block_size = 8192;
    pcfg.use_dp = true;
    pcfg.effort = 8;
    pcfg.allow_variable = false; // сначала без VBS

    flakepp::lpc::SearchConfig lcfg;
    lcfg.max_order = 8;

    auto res = flakepp::partition::partition_dp(signal, pcfg, lcfg);
    const auto bits_before = res.total_bits;
    const auto blocks_before = res.blocks.size();

    // Включаем VBS.
    pcfg.allow_variable = true;
    flakepp::partition::merge_blocks_variable(signal, res, pcfg);

    // Стоимость не должна вырасти (по построению merge).
    CHECK(res.total_bits <= bits_before);
    // Число блоков не должно увеличиться.
    CHECK(res.blocks.size() <= blocks_before);
    // Покрытие сохраняется.
    std::size_t total = 0;
    for (const auto& b : res.blocks) total += b.length;
    CHECK(total == signal.size());
}

// ---------------------------------------------------------------------------
// Короткий сигнал: один блок
// ---------------------------------------------------------------------------
void test_short_signal_single_block() {
    const std::vector<flakepp::i32> signal(100, 0);

    flakepp::partition::PartitionConfig pcfg;
    pcfg.min_block_size = 256; // больше сигнала
    pcfg.max_block_size = 4096;

    flakepp::lpc::SearchConfig lcfg;

    const auto res = flakepp::partition::partition_dp(signal, pcfg, lcfg);
    CHECK(res.blocks.size() == 1);
    CHECK(res.blocks[0].length == signal.size());
}


// L3AC-inspired multiscale applied to partition_chunk.
// A block with a sharp change point should not get worse when
// split_at_change_points is enabled.
void test_chunk_multiscale() {
    constexpr double kPi = 3.14159265358979323846;
    std::vector<flakepp::i32> signal(16384, 0);
    for (std::size_t i = 8192; i < 16384; ++i) {
        signal[i] = static_cast<flakepp::i32>(
            30000.0 * std::sin(2.0 * kPi * 440.0 *
                               static_cast<double>(i) / 44100.0));
    }

    flakepp::partition::PartitionConfig pcfg;
    pcfg.min_block_size = 256;
    pcfg.max_block_size = 8192;
    pcfg.effort = 8;
    pcfg.use_multiscale = false;

    flakepp::lpc::SearchConfig lcfg;
    lcfg.max_order = 8;

    const auto no_ms = flakepp::partition::partition_chunk(
        signal, pcfg, lcfg);

    pcfg.use_multiscale = true;
    const auto with_ms = flakepp::partition::partition_chunk(
        signal, pcfg, lcfg);

    // Multiscale may only reduce or equal the total bit cost.
    CHECK(with_ms.total_bits <= no_ms.total_bits);

    // Coverage is preserved.
    std::size_t total = 0;
    for (const auto& b : with_ms.blocks) total += b.length;
    CHECK(total == signal.size());
}

} // namespace

int main() {
    std::printf("test_partition: running ...\n");

    test_greedy_block_sizes();
    test_dp_not_worse_than_greedy_multi();
    test_evaluate_block_returns_bits();
    test_early_exit_behavior();
    test_variable_block_merge();
    test_short_signal_single_block();
    test_chunk_multiscale();

    if (test_util::failures() == 0) {
        std::printf("test_partition: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test: %d failure(s)\n", test_util::failures());
    return 1;
}