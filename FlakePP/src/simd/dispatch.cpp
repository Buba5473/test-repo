// Flake++ — dispatch.cpp
// Runtime-диспетчеризация SIMD. Публичный API модуля flakepp::simd.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/simd.hpp"
#include "flakepp/core.hpp"

#include <atomic>
#include <cstdio>

namespace flakepp::simd {

// ---------------------------------------------------------------------------
// Уровень диспетчеризации
// ---------------------------------------------------------------------------

namespace {

std::atomic<int> g_forced_level{-1}; // -1 = auto

Level detect_level() noexcept {
    const CpuFeatures& f = cpu_features();

#if defined(FLAKEPP_HAVE_neon)
    return Level::Neon;
#endif
#if defined(FLAKEPP_HAVE_avx512)
    if (f.avx512f && f.avx512bw && f.avx512vl) return Level::Avx512;
#endif
#if defined(FLAKEPP_HAVE_avx2)
    if (f.avx2 && f.fma) return Level::Avx2;
#endif
#if defined(FLAKEPP_HAVE_sse41)
    if (f.sse41) return Level::Sse41;
#endif
    (void)f;
    return Level::Scalar;
}

} // namespace

Level current_level() {
    const int forced = g_forced_level.load(std::memory_order_acquire);
    if (forced >= 0) return static_cast<Level>(forced);

    static const Level auto_level = detect_level();
    return auto_level;
}

const char* level_name(Level lvl) {
    switch (lvl) {
        case Level::Scalar: return "scalar";
        case Level::Sse41:  return "sse4.1";
        case Level::Avx2:   return "avx2";
        case Level::Avx512: return "avx512";
    case Level::Neon:   return "neon";
    }
    return "unknown";
}

void set_level(Level lvl) {
    // Verify runtime CPU support in addition to compile-time flags:
    // forcing a level the CPU lacks would raise SIGILL.
    if (lvl == Level::Avx512 && !has_avx512()) {
        std::fprintf(stderr,
            "flakepp: CPU lacks AVX-512; falling back to scalar\n");
        lvl = Level::Scalar;
    }
    if (lvl == Level::Avx2 && !has_avx2()) {
        std::fprintf(stderr,
            "flakepp: CPU lacks AVX2; falling back to scalar\n");
        lvl = Level::Scalar;
    }
    if (lvl == Level::Sse41 && !has_sse41()) {
        std::fprintf(stderr,
            "flakepp: CPU lacks SSE4.1; falling back to scalar\n");
        lvl = Level::Scalar;
    }
#ifndef FLAKEPP_HAVE_neon
    if (lvl == Level::Neon) {
        std::fprintf(stderr,
                     "flakepp: NEON not compiled in; "
                     "falling back to scalar\n");
        lvl = Level::Scalar;
    }
#endif
#ifndef FLAKEPP_HAVE_avx512
    if (lvl == Level::Avx512) {
        std::fprintf(stderr,
            "flakepp: AVX-512 not compiled in; "
            "falling back to scalar\n");
        lvl = Level::Scalar;
    }
#endif
#ifndef FLAKEPP_HAVE_avx2
    if (lvl == Level::Avx2) {
        std::fprintf(stderr,
            "flakepp: AVX2 not compiled in; "
            "falling back to scalar\n");
        lvl = Level::Scalar;
    }
#endif
#ifndef FLAKEPP_HAVE_sse41
    if (lvl == Level::Sse41) {
        std::fprintf(stderr,
            "flakepp: SSE4.1 not compiled in; "
            "falling back to scalar\n");
        lvl = Level::Scalar;
    }
#endif
    g_forced_level.store(static_cast<int>(lvl), std::memory_order_release);
}

// ---------------------------------------------------------------------------
// Объявления per-ISA реализаций (определены в соответствующих .cpp).
// ---------------------------------------------------------------------------
//
// Скалярные реализации живут в flakepp::simd::scalar::* (см.
// src/simd/scalar.cpp) и вызываются напрямую из switch ниже.
//
// Диспетчеризуется только compute_residual — единственный примитив
// с реальными per-ISA векторными вариантами. restore_signal имеет
// строгую последовательную зависимость между отсчётами, а
// autocorrelation делегируется в scalar ради bit-exact
// воспроизводимости. write_rice_partition и md5_update также
// последовательны по своей природе.

namespace detail {

#ifdef FLAKEPP_HAVE_neon
void compute_residual_neon(std::span<const i32>, std::span<const i32>,
                           int, std::span<i32>);
#endif
#ifdef FLAKEPP_HAVE_sse41
void compute_residual_sse41(std::span<const i32>, std::span<const i32>,
                            int, std::span<i32>);
#endif

#ifdef FLAKEPP_HAVE_avx2
void compute_residual_avx2(std::span<const i32>, std::span<const i32>,
                           int, std::span<i32>);
#endif

#ifdef FLAKEPP_HAVE_avx512
void compute_residual_avx512(std::span<const i32>, std::span<const i32>,
                             int, std::span<i32>);
#endif

#ifdef FLAKEPP_HAVE_sse41
void autocorrelation_sse41(std::span<const i32>,std::span<double>,int);
#endif
#ifdef FLAKEPP_HAVE_avx2
void autocorrelation_avx2(std::span<const i32>,std::span<double>,int);
#endif
#ifdef FLAKEPP_HAVE_avx512
void autocorrelation_avx512(std::span<const i32>,std::span<double>,int);
#endif
#ifdef FLAKEPP_HAVE_neon
void autocorrelation_neon(std::span<const i32>,std::span<double>,int);
#endif
} // namespace detail

// ---------------------------------------------------------------------------
// Публичный API
// ---------------------------------------------------------------------------

void compute_residual(std::span<const i32> samples,
                      std::span<const i32> coeffs,
                      int shift,
                      std::span<i32> residual) {
    switch (current_level()) {
#ifdef FLAKEPP_HAVE_neon
    case Level::Neon:
        detail::compute_residual_neon(samples, coeffs, shift, residual);
        return;
#endif
#ifdef FLAKEPP_HAVE_avx512
        case Level::Avx512:
            detail::compute_residual_avx512(samples, coeffs, shift, residual);
            return;
#endif
#ifdef FLAKEPP_HAVE_avx2
        case Level::Avx2:
            detail::compute_residual_avx2(samples, coeffs, shift, residual);
            return;
#endif
#ifdef FLAKEPP_HAVE_sse41
        case Level::Sse41:
            detail::compute_residual_sse41(samples, coeffs, shift, residual);
            return;
#endif
        default:
            scalar::compute_residual(samples, coeffs, shift, residual);
            return;
    }
}

void restore_signal(std::span<const i32> residual,
                    std::span<const i32> coeffs,
                    int shift,
                    std::span<i32> samples) {
    // Restore has a strict sequential dependency: each decoded
    // sample depends on the previous decoded samples, so SIMD
    // cannot parallelise the recurrence. The scalar kernel is
    // the single, canonical implementation.
    scalar::restore_signal(residual, coeffs, shift, samples);
}

void autocorrelation(std::span<const i32> samples,
 std::span<double> autoc,
 int max_order){
 switch(current_level()){
#ifdef FLAKEPP_HAVE_neon
 case Level::Neon: detail::autocorrelation_neon(samples,autoc,max_order);return;
#endif
#ifdef FLAKEPP_HAVE_avx512
 case Level::Avx512: detail::autocorrelation_avx512(samples,autoc,max_order);return;
#endif
#ifdef FLAKEPP_HAVE_avx2
 case Level::Avx2: detail::autocorrelation_avx2(samples,autoc,max_order);return;
#endif
#ifdef FLAKEPP_HAVE_sse41
 case Level::Sse41: detail::autocorrelation_sse41(samples,autoc,max_order);return;
#endif
 default: scalar::autocorrelation(samples,autoc,max_order);return;
 }
}


} // namespace flakepp::simd