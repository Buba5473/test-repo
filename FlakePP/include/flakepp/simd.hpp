// Flake++ — simd.hpp
// Runtime-диспетчеризация SIMD: AMD64 (SSE4.1 / AVX2 / AVX-512)
// и NEON (AArch64).
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "core.hpp"
#include <span>

namespace flakepp::simd {

// ---------- Уровни ----------
enum class Level {
    Scalar,
    Sse41,
    Avx2,
    Avx512,
    Neon,
};

// Текущий выбранный уровень (определяется при первом вызове).
Level current_level();
const char* level_name(Level lvl);

// Принудительно установить уровень (для тестов и бенчмарков).
void set_level(Level lvl);

// ---------- LPC ----------
// Вычисление остатков LPC: residual[i] = samples[i] - sum(coeffs[j]*samples[i-j-1])
void compute_residual(std::span<const i32> samples,
                      std::span<const i32> coeffs,
                      int shift,
                      std::span<i32> residual);

// Восстановление сигнала из остатков (для декодера/верификации).
void restore_signal(std::span<const i32> residual,
                    std::span<const i32> coeffs,
                    int shift,
                    std::span<i32> samples);

// ---------- Автокорреляция ----------
// Autocorrelation is deliberately routed to the scalar kernel on every
// SIMD level: the encoder's LPC decisions depend on the exact summation
// order, so lane-based reductions would break byte-identical output
// across machines. compute_residual is the only vectorised primitive.
void autocorrelation(std::span<const i32> samples,
                     std::span<double> autoc,
                     int max_order);

// ---------- Скалярные эталоны ----------
// Scalar reference kernels for tests and external tools (API-EXTENSION).
namespace scalar {
    // Canonical scalar implementations; the dispatcher delegates here.
    void compute_residual(std::span<const i32> samples,
                          std::span<const i32> coeffs,
                          int shift,
                          std::span<i32> residual);
    void restore_signal(std::span<const i32> residual,
                        std::span<const i32> coeffs,
                        int shift,
                        std::span<i32> samples);
    void autocorrelation(std::span<const i32> samples,
                         std::span<double> autoc,
                         int max_order);
}

} // namespace flakepp::simd