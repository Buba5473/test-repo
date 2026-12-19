// Flake++ — test_lpc.cpp
// Юнит-тесты для модуля LPC: автокорреляция, Левинсон-Дурбин,
// квантование, поиск кандидатов.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/lpc.hpp"
#include "flakepp/simd.hpp"
#include "flakepp/detmath.hpp"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>
#include "test_util.hpp"

namespace {


#define CHECK_NEAR(a, b, eps)                                                \
    do {                                                                     \
        const double _a = (a);                                               \
        const double _b = (b);                                               \
        if (std::fabs(_a - _b) > (eps)) {                                    \
            std::fprintf(stderr, "FAIL %s:%d: %s (%.9g) vs %s (%.9g)\n",     \
                         __FILE__, __LINE__, #a, _a, #b, _b);                \
            ++test_util::failures();                                                    \
        }                                                                    \
    } while (0)

std::vector<flakepp::i32> make_signal(std::size_t n, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> dist(-1000, 1000);
    std::vector<flakepp::i32> out(n);
    double prev = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        // Авторегрессионный сигнал + шум — LPC должен находить структуру.
        prev = 0.9 * prev + 0.1 * dist(rng);
        out[i] = static_cast<flakepp::i32>(prev);
    }
    return out;
}

// ---------------------------------------------------------------------------
// autocorrelation: проверка на простом случае
// ---------------------------------------------------------------------------
void test_autocorrelation_constant() {
    std::vector<flakepp::i32> s(64, 5); // все сэмплы равны 5
    std::vector<double> autoc(5, 0.0);
    flakepp::lpc::autocorrelation(s, autoc, 4);

    // autoc[k] = sum_{i=k}^{N-1} 5*5 = (N-k)*25
    for (int k = 0; k <= 4; ++k) {
        const double expected = static_cast<double>(64 - k) * 25.0;
        CHECK_NEAR(autoc[static_cast<std::size_t>(k)], expected, 1e-9);
    }
}

void test_autocorrelation_impulse() {
    // Импульс: s[0] = 1, остальные 0.
    std::vector<flakepp::i32> s(32, 0);
    s[0] = 1;
    std::vector<double> autoc(4, 0.0);
    flakepp::lpc::autocorrelation(s, autoc, 3);

    // autoc[0] = 1, autoc[k>0] = 0
    CHECK_NEAR(autoc[0], 1.0, 1e-12);
    CHECK_NEAR(autoc[1], 0.0, 1e-12);
    CHECK_NEAR(autoc[2], 0.0, 1e-12);
    CHECK_NEAR(autoc[3], 0.0, 1e-12);
}

// ---------------------------------------------------------------------------
// levinson_durbin: проверка на AR(1)-процессе
// ---------------------------------------------------------------------------
void test_levinson_durbin_ar1() {
    // Для AR(1) с коэффициентом 0.9 истинный LPC порядка 1 = 0.9.
    const std::size_t n = 4096;
    std::mt19937 rng(42);
    std::normal_distribution<double> noise(0.0, 1.0);

    std::vector<flakepp::i32> s(n);
    double x = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        x = 0.9 * x + noise(rng);
        s[i] = static_cast<flakepp::i32>(x * 1000.0);
    }

    std::vector<double> autoc(2, 0.0);
    flakepp::lpc::autocorrelation(s, autoc, 1);

    std::vector<double> coeffs(1, 0.0);
    const double err = flakepp::lpc::levinson_durbin(autoc, coeffs, 1);

    CHECK(err > 0.0);
    CHECK_NEAR(coeffs[0], 0.9, 0.05); // допускаем погрешность из-за шума
}

void test_levinson_durbin_zero_input() {
    std::vector<double> autoc = {0.0, 0.0, 0.0};
    std::vector<double> coeffs(2, 1.0);
    const double err = flakepp::lpc::levinson_durbin(autoc, coeffs, 2);

    // Нулевой вход → нулевая ошибка и обнулённые коэффициенты.
    CHECK_NEAR(err, 0.0, 1e-12);
    CHECK_NEAR(coeffs[0], 0.0, 1e-12);
    CHECK_NEAR(coeffs[1], 0.0, 1e-12);
}

// ---------------------------------------------------------------------------
// quantize_coeffs
// ---------------------------------------------------------------------------
void test_quantize_bounds() {
    std::vector<double> coeffs = {0.5, -0.25, 0.125, -0.0625};
    std::vector<flakepp::i32> out(coeffs.size(), 0);
    int shift = 0;

    flakepp::lpc::quantize_coeffs(coeffs, out, 15, shift);

    // Каждый квантованный коэффициент должен влезать в 14 значащих бит.
    const flakepp::i32 limit = (1 << 14) - 1;
    for (flakepp::i32 c : out) {
        CHECK(c >= -limit && c <= limit);
    }

    // Восстановление с учётом shift должно давать исходные значения
    // с точностью, определяемой 15-битной мантиссой.
    const double scale = static_cast<double>(1u << shift);
    for (std::size_t i = 0; i < coeffs.size(); ++i) {
        CHECK_NEAR(static_cast<double>(out[i]) / scale, coeffs[i], 1e-4);
    }
}

// ---------------------------------------------------------------------------
// find_best_lpc
// ---------------------------------------------------------------------------
void test_find_best_lpc_short_block() {
    // Слишком короткий блок — должен вернуть order == 0.
    std::vector<flakepp::i32> s(8, 1);
    flakepp::lpc::SearchConfig cfg;
    const auto res = flakepp::lpc::find_best_lpc(s, cfg);
    CHECK(res.order == 0);
}

void test_find_best_lpc_normal() {
    const auto signal = make_signal(2048, 12345);
    flakepp::lpc::SearchConfig cfg;
    cfg.min_order = 1;
    cfg.max_order = 8;
    cfg.max_candidates = 4;

    const auto res = flakepp::lpc::find_best_lpc(signal, cfg);

    CHECK(res.order >= 1);
    CHECK(res.order <= 8);
    CHECK(res.coeffs.size() == static_cast<std::size_t>(res.order));
    CHECK(res.residual_bits > 0);
}

// ---------------------------------------------------------------------------
// compute_residual + restore_signal — round-trip
// ---------------------------------------------------------------------------
void test_residual_roundtrip() {
    const auto signal = make_signal(512, 777);

    flakepp::lpc::SearchConfig cfg;
    cfg.max_order = 8;
    const auto lpc = flakepp::lpc::find_best_lpc(signal, cfg);

    if (lpc.order == 0) {
        // Нечего проверять.
        return;
    }

    std::vector<flakepp::i32> residual(signal.size(), 0);
    flakepp::lpc::compute_residual(signal, lpc.coeffs, lpc.shift, residual);

    std::vector<flakepp::i32> restored(signal.size(), 0);
    flakepp::simd::restore_signal(residual, lpc.coeffs, lpc.shift, restored);

    // Warmup-сэмплы (i < order) не восстанавливаются из остатков:
    // compute_residual() обнуляет их, а restore_signal() просто
    // копирует residual в samples. Это соответствует тому, как
    // декодер FLAC обрабатывает warmup (он читает их из заголовка
    // сабфрейма, а не из Rice-кодов).
    const std::size_t warm = static_cast<std::size_t>(lpc.order);
    for (std::size_t i = 0; i < warm && i < signal.size(); ++i) {
        CHECK(restored[i] == 0);
    }
    for (std::size_t i = warm; i < signal.size(); ++i) {
        CHECK(restored[i] == signal[i]);
    }
}

// ---------------------------------------------------------------------------
// SIMD-эквивалентность: scalar vs sse41 vs avx2
// ---------------------------------------------------------------------------
void test_simd_equivalence() {
    const auto signal = make_signal(1024, 99);

    flakepp::lpc::SearchConfig cfg;
    cfg.max_order = 12;
    const auto lpc = flakepp::lpc::find_best_lpc(signal, cfg);
    if (lpc.order == 0) return;
    const auto saved = flakepp::simd::current_level();

    using flakepp::simd::Level;

    std::vector<flakepp::i32> res_scalar(signal.size(), 0);
    flakepp::simd::set_level(Level::Scalar);
    flakepp::simd::compute_residual(signal, lpc.coeffs, lpc.shift, res_scalar);

#ifdef FLAKEPP_HAVE_sse41
    std::vector<flakepp::i32> res_sse41(signal.size(), 0);
    flakepp::simd::set_level(Level::Sse41);
    flakepp::simd::compute_residual(signal, lpc.coeffs, lpc.shift, res_sse41);
    for (std::size_t i = 0; i < signal.size(); ++i) {
        CHECK(res_scalar[i] == res_sse41[i]);
    }
#endif

#ifdef FLAKEPP_HAVE_avx2
    if (flakepp::has_avx2()) {
        std::vector<flakepp::i32> res_avx2(signal.size(), 0);
        flakepp::simd::set_level(Level::Avx2);
        flakepp::simd::compute_residual(signal, lpc.coeffs, lpc.shift, res_avx2);
        for (std::size_t i = 0; i < signal.size(); ++i) {
            CHECK(res_scalar[i] == res_avx2[i]);
        }
    }
#endif

#ifdef FLAKEPP_HAVE_avx512
    if (flakepp::has_avx512()) {
        std::vector<flakepp::i32> res_avx512(signal.size(), 0);
        flakepp::simd::set_level(Level::Avx512);
        flakepp::simd::compute_residual(signal, lpc.coeffs, lpc.shift, res_avx512);
        for (std::size_t i = 0; i < signal.size(); ++i) {
            CHECK(res_scalar[i] == res_avx512[i]);
        }
    }
#endif

    {
std::vector<double> a_ref(13,0.0), a_cur(13,0.0);
flakepp::simd::set_level(Level::Scalar);
flakepp::simd::autocorrelation(signal,a_ref,12);
flakepp::simd::set_level(saved);
flakepp::simd::autocorrelation(signal,a_cur,12);
CHECK(a_ref==a_cur);
}
flakepp::simd::set_level(saved);
}
void test_no_fixed_order_zero() {
    // A fixed-order-0 candidate is mathematically verbatim
    // plus a subframe header; it can never win on real input.
    // rank_candidates() now starts fixed order at 1; this test
    // locks that behaviour in.
    for (unsigned seed : {1u, 7u, 42u, 0xC0FFEEu}) {
        auto signal = make_signal(1024, seed);
        flakepp::lpc::SearchConfig cfg;
        cfg.max_order = 8;
        cfg.max_candidates = 8;
        cfg.bits_per_sample = 16;
        const auto res = flakepp::lpc::find_best_lpc(signal, cfg);
        if (res.is_fixed) {
            CHECK(res.order >= 1);
        }
    }
}

void test_detmath_asin() {
    constexpr double kPi = 3.14159265358979323846;
    // Exact boundary cases.
    CHECK(std::fabs(flakepp::detmath::asin(0.0)) < 1e-12);
    CHECK(std::fabs(flakepp::detmath::asin(1.0) - kPi / 2.0) < 1e-12);
    CHECK(std::fabs(flakepp::detmath::asin(-1.0) + kPi / 2.0) < 1e-12);
    // Interior points: match std::asin to ~1e-9 (double).
    for (double x : {-0.99, -0.7, -0.3, 0.0, 0.1, 0.5, 0.9, 0.99}) {
        const double got  = flakepp::detmath::asin(x);
        const double want = std::asin(x);
        if (std::fabs(got - want) > 1e-9) {
            std::fprintf(stderr,
                "asin mismatch at %.3f: got %.15f, want %.15f\n",
                x, got, want);
            ++test_util::failures();
        }
    }
    // Determinism: two calls give bit-identical results.
    for (double x : {-0.5, 0.0, 0.25, 0.75}) {
        const double a = flakepp::detmath::asin(x);
        const double b = flakepp::detmath::asin(x);
        CHECK(std::memcmp(&a, &b, sizeof(a)) == 0);
    }
}

} // namespace

int main() {
    std::printf("test_lpc: running ...\n");

    test_autocorrelation_constant();
    test_autocorrelation_impulse();
    test_levinson_durbin_ar1();
    test_levinson_durbin_zero_input();
    test_quantize_bounds();
    test_find_best_lpc_short_block();
    test_find_best_lpc_normal();
    test_residual_roundtrip();
    test_simd_equivalence();
    test_no_fixed_order_zero();
    test_detmath_asin();

    if (test_util::failures() == 0) {
        std::printf("test_lpc: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test: %d failure(s)\n", test_util::failures());
    return 1;
}