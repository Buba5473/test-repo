// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// crc.cpp — реализация CRC16-верификации AC3.
//
// Все внутренние детали скрыты в анонимном пространстве имён — публичен
// только verify_frame_crc().
// ---------------------------------------------------------------------------

#include "crc.hpp"
#include "bitread.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace ac3syncer {

namespace {

constexpr std::uint32_t CRC16_POLY =
    (1u << 0) | (1u << 2) | (1u << 15) | (1u << 16);

// kCrc1Sizes[idx][frmsizecod >> 1] — длина CRC1-части в 16-битных
// словах. idx: 0=48кГц, 1=44.1кГц(чётный), 2=32кГц, 3=44.1кГц(нечётный).
const std::array<std::array<std::uint16_t, 19>, 4> kCrc1Sizes = {{
    {{  40,  50,  60,  70,  80, 100, 120, 140, 160, 200,
       240, 280, 320, 400, 480, 560, 640, 720, 800 }},
    {{  42,  53,  65,  75,  86, 108, 130, 151, 173, 217,
       260, 303, 347, 435, 521, 608, 696, 782, 870 }},
    {{  60,  75,  90, 105, 120, 150, 180, 210, 240, 300,
       360, 420, 480, 600, 720, 840, 960, 1080, 1200 }},
    {{  43,  55,  65,  76,  87, 108, 130, 152, 173, 217,
       261, 305, 348, 435, 522, 610, 696, 783, 871 }},
}};

const std::array<std::uint16_t, 256>& crc_table() {
    static const std::array<std::uint16_t, 256> table = [] {
        std::array<std::uint16_t, 256> t{};
        for (std::uint32_t n = 0; n < 256u; ++n) {
            std::uint32_t c = n << 8;
            for (int k = 0; k < 8; ++k) {
                if (c & (1u << 15))
                    c = ((c << 1) & 0xFFFFu) ^ (CRC16_POLY & 0xFFFFu);
                else
                    c = (c << 1) & 0xFFFFu;
            }
            t[n] = static_cast<std::uint16_t>(c);
        }
        return t;
    }();
    return table;
}

std::uint16_t
crc1_size_words(std::uint8_t fscod, std::uint8_t frmsizecod) noexcept {
    if (fscod > 2 || frmsizecod > 37) return 0;
    const std::size_t idx = (fscod == 1)
        ? static_cast<std::size_t>(1u + 2u * (frmsizecod & 1u))
        : static_cast<std::size_t>(fscod);
    const std::size_t br = static_cast<std::size_t>(frmsizecod) >> 1;
    return kCrc1Sizes[idx][br];
}

std::uint32_t
mul_poly(std::uint32_t a, std::uint32_t b, std::uint32_t poly) noexcept {
    std::uint32_t c = 0;
    while (a) {
        if (a & 1u) c ^= b;
        a >>= 1; b <<= 1;
        if (b & (1u << 16)) b ^= poly;
    }
    return c;
}

std::uint32_t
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
    const auto& table = crc_table();
    std::uint32_t crc = init;
    for (std::uint8_t b : data)
        crc = (table[(b ^ (crc >> 8)) & 0xFFu] ^ (crc << 8)) & 0xFFFFu;
    return static_cast<std::uint16_t>(crc);
}

// Кэш обратных полиномов CRC1. pow_poly() — модульное возведение
// в степень в GF(2); crc_inv зависит только от (fscod, frmsizecod),
// поэтому вычисляется ровно один раз при первом обращении.
[[nodiscard]] std::uint32_t
crc1_inv_for(std::uint8_t fscod, std::uint8_t frmsizecod) noexcept {
    static const std::array<std::uint32_t, 3 * 38> cache = [] {
        std::array<std::uint32_t, 3 * 38> c{};
        for (std::uint8_t f = 0; f < 3; ++f) {
            for (std::uint8_t sz = 0; sz < 38; ++sz) {
                const std::uint16_t w = crc1_size_words(f, sz);
                c[static_cast<std::size_t>(f) * 38 + sz] = w
                    ? pow_poly(CRC16_POLY >> 1,
                               16u * static_cast<std::uint32_t>(w) - 16u,
                               CRC16_POLY)
                    : 1u;
            }
        }
        return c;
    }();
    return cache[static_cast<std::size_t>(fscod) * 38 + frmsizecod];
}

struct FrameCrcs {
    std::uint16_t crc1 = 0;
    std::uint16_t crc2 = 0;
};

[[nodiscard]] std::optional<FrameCrcs>
calculate_frame_crcs(std::span<const std::uint8_t> frame,
                     std::uint8_t fscod,
                     std::uint8_t frmsizecod) noexcept {
    if (fscod > 2 || frmsizecod > 37) return std::nullopt;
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
    // Требуется минимум 5 байт: [0..1] syncword, [2..3] crc1,
    // [4] fscod/frmsizecod. Порог < 5 (а не < 4) исключает
    // чтение за границей span на усечённых входах.
    if (frame.size() < 5)
        return std::nullopt;
    const std::uint16_t fscod =
        static_cast<std::uint16_t>((frame[4] >> 6) & 0x03);
    const std::uint16_t frmsizecod =
        static_cast<std::uint16_t>(frame[4] & 0x3F);
    const auto crcs = calculate_frame_crcs(
        frame, static_cast<std::uint8_t>(fscod),
        static_cast<std::uint8_t>(frmsizecod));
    if (!crcs)
        return std::nullopt;
    const std::uint16_t stored_crc1 = read_be16(frame.data() + 2);
    const std::uint16_t stored_crc2 =
        read_be16(frame.data() + frame.size() - 2);
    return crcs->crc1 == stored_crc1 && crcs->crc2 == stored_crc2;
}

}  // namespace ac3syncer
