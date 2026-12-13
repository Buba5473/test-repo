// Flake++ — simd.hpp
// Runtime-диспетчеризация SIMD под AMD64 (SSE4.1 / AVX2 / AVX-512).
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
// SIMD autocorrelation uses lane-based reduction,
// which differs from the scalar summation order. For a fixed
// input the encoder may produce different (but equally valid
// and lossless) FLAC streams on machines at different SIMD
// levels. Use set_level(Level::Scalar) for byte-reproducible
// output across architectures.
void autocorrelation(std::span<const i32> samples,
                     std::span<double> autoc,
                     int max_order);

// ---------- Скалярные эталоны ----------
// API-HOOK: write_rice_partition и md5_update — reference-wrapper'ы
// для внешних тестов и инструментов; диспетчер их не вызывает.
namespace scalar {
    // tests and external tools. write_rice_partition() and
    // md5_update() are not called by the codec but are part
    // of the public reference API.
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