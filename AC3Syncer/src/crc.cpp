// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// crc.cpp — реализация CRC16-верификации AC3.
//
// Все внутренние детали скрыты в анонимном пространстве имён — публичен
// только verify_frame_crc().
//
// Дублирование с third_party/libaften/crc.c НАМЕРЕННОЕ и не подлежит
// объединению: (1) верификатор не должен разделять баги энкодера —
// независимая реализация ловит ошибки разметки CRC на обеих сторонах;
// (2) модуль переписан по публичной спецификации ATSC A/52, чтобы не
// тянуть GPLv2-код прежнего AC3 Cutter. Эквивалентность таблиц и
// границы CRC1 подтверждены --selftest (check_crc_boundaries).
// ---------------------------------------------------------------------------

#include "crc.hpp"
#include "ac3.hpp"
#include "bitread.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace ac3syncer {

namespace {

constexpr std::uint32_t CRC16_POLY =
    (1u << 0) | (1u << 2) | (1u << 15) | (1u << 16);


constexpr std::array<std::array<std::uint16_t, 256>, 8> kCrcTable = [] {
    std::array<std::array<std::uint16_t, 256>, 8> t{};
    for (std::uint32_t n = 0; n < 256u; ++n) {
        std::uint32_t c = n << 8;
        for (int k = 0; k < 8; ++k)
            c = (c & 0x8000u) ? ((c << 1) & 0xFFFFu) ^ (CRC16_POLY & 0xFFFFu)
                              : (c << 1) & 0xFFFFu;
        t[0][n] = static_cast<std::uint16_t>(c);
    }
    for (std::size_t s = 1; s < 8; ++s)
        for (std::uint32_t n = 0; n < 256u; ++n) {
            const std::uint32_t prev = t[s-1][n];
            t[s][n] = static_cast<std::uint16_t>(
                ((prev << 8) & 0xFFFFu) ^ t[0][prev >> 8]);
        }
    return t;
}();

// Compile-time table: no first-call construction, no static-init guard.
const std::array<std::array<std::uint16_t, 256>, 8>& crc_table() {
    return kCrcTable;
}


// Граница CRC1 (ATSC A/52 5.4.3): первые 5/8 фрейма в 16-битных словах.
//
// Значение ВЫВОДИТСЯ из размера фрейма, а не дублируется таблицей:
//     fs58 = (words >> 1) + (words >> 3)
// Это ровно та формула, по которой libaften размечает CRC1 при
// кодировании (a52enc.c: output_frame_end), поэтому обе стороны
// согласованы по построению для всех 114 комбинаций fscod/frmsizecod.
[[nodiscard]] std::uint16_t
crc1_size_words(std::uint8_t fscod, std::uint8_t frmsizecod) noexcept {
    const auto bytes = frame_size_from_codes(fscod, frmsizecod);
    if (!bytes) return 0;
    const std::uint32_t words = *bytes / 2u;
    return static_cast<std::uint16_t>((words >> 1) + (words >> 3));
}

constexpr std::uint32_t
mul_poly(std::uint32_t a, std::uint32_t b, std::uint32_t poly) noexcept {
    std::uint32_t c = 0;
    while (a) {
        if (a & 1u) c ^= b;
        a >>= 1; b <<= 1;
        if (b & (1u << 16)) b ^= poly;
    }
    return c;
}

constexpr std::uint32_t
pow_poly(std::uint32_t a, std::uint32_t n, std::uint32_t poly) noexcept {
    std::uint32_t r = 1u;
    while (n) {
        if (n & 1u) r = mul_poly(r, a, poly);
        a = mul_poly(a, a, poly);
        n >>= 1;
    }
    return r;
}

std::uint16_t
crc16(std::span<const std::uint8_t> data, std::uint16_t init) noexcept {
    const auto& t = crc_table();
    std::uint32_t crc = init;
    std::size_t i = 0;
for (; i + 8 <= data.size(); i += 8) {
const std::uint32_t i0 = ((crc >> 8) ^ data[i]) & 0xFFu;
const std::uint32_t i1 = (crc & 0xFFu) ^ data[i+1];
crc = t[7][i0] ^ t[6][i1] ^ t[5][data[i+2]] ^ t[4][data[i+3]]
^ t[3][data[i+4]] ^ t[2][data[i+5]] ^ t[1][data[i+6]] ^ t[0][data[i+7]];
}
    for (; i < data.size(); ++i)
        crc = (t[0][(data[i] ^ (crc >> 8)) & 0xFFu] ^ (crc << 8)) & 0xFFFFu;
    return static_cast<std::uint16_t>(crc);
}

// Кэш обратных полиномов CRC1. pow_poly() — модульное возведение
// в степень в GF(2); crc_inv зависит только от (fscod, frmsizecod),
// поэтому вычисляется ровно один раз при первом обращении.
[[nodiscard]] std::uint32_t
crc1_inv_for(std::uint8_t fscod, std::uint8_t frmsizecod) noexcept {
    static const std::array<std::uint32_t, 3 * AC3SYNCER_AC3_FRMSIZECOD_COUNT> cache = [] {
        std::array<std::uint32_t, 3 * AC3SYNCER_AC3_FRMSIZECOD_COUNT> c{};
        for (std::uint8_t f = 0; f < 3; ++f) {
            for (std::uint8_t sz = 0; sz < AC3SYNCER_AC3_FRMSIZECOD_COUNT; ++sz) {
                const std::uint16_t w = crc1_size_words(f, sz);
                c[static_cast<std::size_t>(f) * AC3SYNCER_AC3_FRMSIZECOD_COUNT + sz] = w
                    ? pow_poly(CRC16_POLY >> 1,
                               16u * static_cast<std::uint32_t>(w) - 16u,
                               CRC16_POLY)
                    : 1u;
            }
        }
        return c;
    }();
    return cache[static_cast<std::size_t>(fscod) * AC3SYNCER_AC3_FRMSIZECOD_COUNT + frmsizecod];
}

struct FrameCrcs {
    std::uint16_t crc1 = 0;
    std::uint16_t crc2 = 0;
};

[[nodiscard]] std::optional<FrameCrcs>
calculate_frame_crcs(std::span<const std::uint8_t> frame,
                     std::uint8_t fscod,
                     std::uint8_t frmsizecod) noexcept {
    if (fscod > 2 || frmsizecod > AC3SYNCER_AC3_FRMSIZECOD_MAX) return std::nullopt;
        // Границы CRC1/CRC2 выводятся из frmsizecod. Если фактическая длина
        // буфера не совпадает с табличной, вычисление бессмысленно.
        const auto expected = frame_size_from_codes(fscod, frmsizecod);
        if (!expected || frame.size() != *expected) return std::nullopt;
        const std::uint16_t c1_words = crc1_size_words(fscod, frmsizecod);

if (c1_words == 0) return std::nullopt;
    const std::size_t c1_bytes = static_cast<std::size_t>(c1_words) * 2u;
    if (frame.size() < c1_bytes || c1_bytes < 4) return std::nullopt;

    std::uint16_t crc1 = crc16(frame.subspan(4, c1_bytes - 4), 0);
    const std::uint32_t crc_inv = crc1_inv_for(fscod, frmsizecod);
    crc1 = static_cast<std::uint16_t>(
        mul_poly(crc_inv, crc1, CRC16_POLY) & 0xFFFFu);

    std::uint16_t crc2 = 0;
    if (frame.size() > c1_bytes + 2)
        crc2 = crc16(frame.subspan(c1_bytes, frame.size() - c1_bytes - 2), 0);

    return FrameCrcs{ crc1, crc2 };
}

} // namespace

std::optional<bool>
verify_frame_crc(std::span<const std::uint8_t> frame) noexcept {
    // Единый источник истины по заголовку: parse_ac3_header() отсекает
    // зарезервированные fscod/frmsizecod и bsid > 8 (DolbyNet/E-AC-3),
    // где границы CRC1/CRC2 определяются иначе. Проверка длины буфера живёт в calculate_frame_crcs().
    const auto h = parse_ac3_header(frame);
    if (!h)
        return std::nullopt;
    const auto crcs = calculate_frame_crcs(frame, h->fscod, h->frmsizecod);
    if (!crcs)
        return std::nullopt;
    const std::uint16_t stored_crc1 = read_be16(frame.data() + 2);
    const std::uint16_t stored_crc2 =
        read_be16(frame.data() + frame.size() - 2);
    return crcs->crc1 == stored_crc1 && crcs->crc2 == stored_crc2;
}

}  // namespace ac3syncer