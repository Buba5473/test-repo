// ============================================================================
//  mp3packercpp — libFuzzer harness for bit-reservoir solver
//  ---------------------------------------------------------------------------
//  Портировано из go-mp3packer (FuzzReservoirSolve).
//
//  Интерпретируем входные байты как последовательность записей
//  FrameInput (по 4 байта: slot_bits, main_data_bits, flags,
//  reservoir_hint). Прогоняем через solve_reservoir. Проверяем,
//  что на выходе — либо корректный вектор, либо ошибка, но не
//  паника.
//
// ============================================================================

#include "core/bit_reservoir.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

using namespace mp3packer::core;

extern "C" int
LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size < 4) return 0;

    const std::size_t n = std::min<std::size_t>(
        size / 4, kMaxWindowFrames);
    if (n == 0) return 0;

    std::vector<FrameInput> inputs;
    try {
        inputs.reserve(n);
    } catch (...) {
        return 0;
    }

    for (std::size_t i = 0; i < n; ++i) {
        FrameInput in{};
        in.slot_bits.value = static_cast<std::uint32_t>(
            data[i * 4]) * 8u;
        in.main_data_bits.value = static_cast<std::uint32_t>(
            data[i * 4 + 1]) * 8u;
        in.forces_flush = (data[i * 4 + 2] & 1u) != 0;
        in.reservoir_hint = static_cast<std::int16_t>(
            static_cast<std::int8_t>(data[i * 4 + 3]));
        inputs.push_back(in);
    }

    // Пробуем обе конфигурации: balanced и maximize_carryover.
    {
        ReservoirConfig cfg;
        cfg.maximize_carryover = false;
        (void)solve_reservoir(inputs, cfg);
    }
    {
        ReservoirConfig cfg;
        cfg.maximize_carryover = true;
        (void)solve_reservoir(inputs, cfg);
    }

    return 0;
}