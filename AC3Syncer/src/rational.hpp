// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// rational.hpp — точное представление частоты кадров.
//
// Частоты кадров в видео (23.976 = 24000/1001, 29.97 = 30000/1001 и т.п.)
// не являются точно представимыми в double. Хранение их в виде рациональной
// дроби с целочисленным числителем/знаменателем позволяет:
//   * точно вычислять коэффициент растяжения from/to;
//   * вести накопление без потери точности на длинных файлах;
//   * однозначно сравнивать два значения (from == to).
//
// Класс поддерживает три формы записи в CLI:
//   "25"           — целое,
//   "23.976"       — десятичное (преобразуется в 23976/1000),
//   "24000/1001"   — точная рациональная дробь,
// а также предустановленные алиасы (pal, ntsc, film, ntsc-film).
// ---------------------------------------------------------------------------

#pragma once

#include <cassert>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace ac3syncer {

// Locale-independent ASCII case fold. std::tolower depends on the
// active C locale and is not constexpr; this fold is both.
[[nodiscard]] constexpr char
ascii_to_lower(char c) noexcept
{
    return (c >= 'A' && c <= 'Z')
        ? static_cast<char>(c + ('a' - 'A')) : c;
}

// Регистронезависимое сравнение ASCII-строк. Общий источник для алиасов
// Rational и кодов языка i18n.
[[nodiscard]] constexpr bool
ascii_iequals(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (ascii_to_lower(a[i]) != ascii_to_lower(b[i]))
            return false;
    }
    return true;
}
static_assert(ascii_iequals("PAL", "pal"));
static_assert(!ascii_iequals("pal", "pAl "));
// ---------------------------------------------------------------------------
// Rational
// ---------------------------------------------------------------------------
struct Rational {
    int64_t num = 0;
    int64_t den = 1;

    // --- Конструирование -------------------------------------------------

    constexpr Rational() noexcept = default;

    constexpr Rational(int64_t numerator, int64_t denominator = 1)
        : num(numerator), den(denominator)
    {
        normalize();
    }

    // Приводит дробь к каноническому виду: den > 0, gcd(num, den) == 1.
    // Для num == 0 принудительно устанавливает den = 1.
    constexpr void normalize() noexcept {
        if (den == 0) {
            assert(false && "Rational: zero denominator");
            num = 0;
            den = 1;
            return;
        }
        if (den < 0) {
            // -INT64_MIN непредставим в int64_t, поэтому проверяются ОБА
// операнда; такой вход сбрасывается в 0/1 вместо переполнения.
            if (num == INT64_MIN || den == INT64_MIN) {
assert(false && "Rational: INT64_MIN operand is not supported");
                num = 0;
                den = 1;
                return;
            }
            num = -num;
            den = -den;
        }
        if (num == 0) {
            den = 1;
            return;
        }
        // |num| вычисляется в uint64_t: -(INT64_MIN)
        // непредставимо в int64_t и приводит к UB. den > 0,
        // поэтому приведение к uint64_t безопасно, а gcd
        // всегда укладывается обратно в int64_t (gcd <= den).
        const uint64_t abs_num = (num < 0)
            ? static_cast<uint64_t>(-(num + 1)) + 1u
            : static_cast<uint64_t>(num);
        const uint64_t g =
            std::gcd(abs_num, static_cast<uint64_t>(den));
        num /= static_cast<int64_t>(g);
        den /= static_cast<int64_t>(g);
    }

    // --- Наблюдатели -----------------------------------------------------

    [[nodiscard]] constexpr bool is_valid() const noexcept {
        return num > 0 && den > 0;
    }

    // Проверяет, переполнится ли int64_t при умножении a * b.
    // Используется при вычислении коэффициента растяжения, где
    // произведение num1*den2 может выйти за пределы int64_t.
    [[nodiscard]] static constexpr bool
    mul_would_overflow(std::int64_t a, std::int64_t b) noexcept
    {
        if (a == 0 || b == 0)
            return false;
        if (a > 0) {
            if (b > 0) return a > INT64_MAX / b;
            return b < INT64_MIN / a;
        }
        if (b > 0) return a < INT64_MIN / b;
        return a < INT64_MAX / b;
    }

    // Точное значение дроби в double. Используется в converter.cpp
    // (ConvertStats::from_fps_value/to_fps_value) для отображения
    // частоты кадров в результате конвертации; также доступно
    // внешним инструментам. Внутри проекта для расчётов всегда
    // используется целочисленная арифметика.
    [[nodiscard]] constexpr double to_double() const noexcept {
        return static_cast<double>(num) / static_cast<double>(den);
    }

    // Строковое представление дроби: "25" для целых, "24000/1001"
    // для рациональных. Используется в --verbose выводе.
    [[nodiscard]] std::string to_string() const {
        if (den == 1)
            return std::to_string(num);
        return std::to_string(num) + "/" + std::to_string(den);
    }

    [[nodiscard]] constexpr bool operator==(const Rational&) const noexcept = default;

    // --- Парсинг ---------------------------------------------------------

    // Парсит "25", "23.976", "24000/1001".
    // Возвращает nullopt, если строка пустая, содержит мусор,
    // представляет неположительное или не-конечное значение.
    [[nodiscard]] static std::optional<Rational>
    parse(std::string_view s) noexcept
    {
        s = trim(s);
        if (s.empty())
            return std::nullopt;

        if (const auto slash = s.find('/'); slash != std::string_view::npos)
            return parse_fraction(s, slash);

        return parse_decimal(s);
    }

    // Парсит алиасы распространённых FPS, иначе делегирует parse().
    [[nodiscard]] static std::optional<Rational>
    parse_alias(std::string_view s) noexcept
    {
        s = trim(s);

        if (ascii_iequals(s, "pal"))       return Rational(25, 1);
if (ascii_iequals(s, "film"))      return Rational(24, 1);
if (ascii_iequals(s, "ntsc"))      return Rational(30000, 1001);
if (ascii_iequals(s, "ntsc-film")) return Rational(24000, 1001);

        return parse(s);
    }

private:
    // --- Вспомогательные -------------------------------------------------


    [[nodiscard]] static  std::string_view
    trim(std::string_view s) noexcept
    {
        const auto is_space = [](char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n'
        || c == '\r' || c == '\f' || c == '\v';
};
while (!s.empty() && is_space(s.front()))
    s.remove_prefix(1);
while (!s.empty() && is_space(s.back()))
    s.remove_suffix(1);
        return s;
    }

    // "num/den"
    [[nodiscard]] static std::optional<Rational>
    parse_fraction(std::string_view s, std::size_t slash) noexcept
    {
        const std::string_view num_sv = trim(s.substr(0, slash));
        const std::string_view den_sv = trim(s.substr(slash + 1));

        if (num_sv.empty() || den_sv.empty())
            return std::nullopt;

        int64_t n = 0;
        int64_t d = 0;

        const auto [n_ptr, n_ec] = std::from_chars(
            num_sv.data(), num_sv.data() + num_sv.size(), n);
        if (n_ec != std::errc{} || n_ptr != num_sv.data() + num_sv.size())
            return std::nullopt;
        const auto [d_ptr, d_ec] = std::from_chars(
            den_sv.data(), den_sv.data() + den_sv.size(), d);
        if (d_ec != std::errc{} || d_ptr != den_sv.data() + den_sv.size())
            return std::nullopt;

        if (n <= 0 || d <= 0)
            return std::nullopt;

        return Rational(n, d);
    }

    // "25", "23.976", "0.5", ".5", "25."
    //
    // Реализовано без std::strtod / std::llround, чтобы:
    //   * не принимать hex-float ("0x1p4"), "inf", "nan";
    //   * не полагаться на errno и UB при переполнении llround;
    //   * точно контролировать число знаков после запятой.
    [[nodiscard]] static std::optional<Rational>
    parse_decimal(std::string_view s) noexcept
    {
        if (s.empty())
            return std::nullopt;

        // Допускаем только цифры и не более одной точки.
        int dot_count = 0;
        for (char c : s) {
            if (c == '.') {
                if (++dot_count > 1)
                    return std::nullopt;
            } else if (c < '0' || c > '9') {
                return std::nullopt;
            }
        }

        const auto dot = s.find('.');

        // Целое без точки.
        if (dot == std::string_view::npos) {
            std::int64_t n = 0;
            const auto [ptr, ec] =
                std::from_chars(s.data(), s.data() + s.size(), n);
            if (ec != std::errc{} || ptr != s.data() + s.size() || n <= 0)
                return std::nullopt;
            return Rational(n, 1);
        }

        const std::string_view int_part  = s.substr(0, dot);
        const std::string_view frac_part = s.substr(dot + 1);

        // 18 цифр гарантируют, что 10^18 < 2^63 и scale не переполнит
        // int64_t; дополнительно проверяется int_val * scale ниже.
        if (frac_part.size() > 18)
            return std::nullopt;

        std::int64_t int_val = 0;
        if (!int_part.empty()) {
            const auto [ptr, ec] = std::from_chars(
                int_part.data(), int_part.data() + int_part.size(), int_val);
            if (ec != std::errc{}
                    || ptr != int_part.data() + int_part.size()
                    || int_val < 0)
                return std::nullopt;
        }

        std::int64_t frac_val = 0;
        if (!frac_part.empty()) {
            const auto [ptr, ec] = std::from_chars(
                frac_part.data(), frac_part.data() + frac_part.size(),
                frac_val);
            if (ec != std::errc{}
                    || ptr != frac_part.data() + frac_part.size()
                    || frac_val < 0)
                return std::nullopt;
        }

        std::int64_t scale = 1;
        for (std::size_t i = 0; i < frac_part.size(); ++i)
            scale *= 10;

        // Переполнение при int_val * scale + frac_val?
        if (int_val > (INT64_MAX - frac_val) / scale)
            return std::nullopt;

        const std::int64_t n = int_val * scale + frac_val;
        if (n <= 0)
            return std::nullopt;

        return Rational(n, scale);
    }
};

} // namespace ac3syncer