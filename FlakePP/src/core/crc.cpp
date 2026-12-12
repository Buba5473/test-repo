// Flake++ — crc.cpp
// CRC-8 и CRC-16 для формата FLAC.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/core.hpp"

#include <array>

namespace flakepp {

namespace {

// CRC-8: полином x^8 + x^2 + x + 1 (0x07), без отражения.
struct Crc8Table {
    std::array<u8, 256> t{};
    constexpr Crc8Table() {
        for (int i = 0; i < 256; ++i) {
            u8 c = static_cast<u8>(i);
            for (int j = 0; j < 8; ++j) {
                c = (c & 0x80u)
                    ? static_cast<u8>((c << 1) ^ 0x07u)
                    : static_cast<u8>(c << 1);
            }
            t[static_cast<std::size_t>(i)] = c;
        }
    }
};

// CRC-16: полином x^16 + x^15 + x^2 + 1 (0x8005), без отражения.
struct Crc16Table {
    std::array<u16, 256> t{};
    constexpr Crc16Table() {
        for (int i = 0; i < 256; ++i) {
            u16 c = static_cast<u16>(i << 8);
            for (int j = 0; j < 8; ++j) {
                c = (c & 0x8000u)
                    ? static_cast<u16>((c << 1) ^ 0x8005u)
                    : static_cast<u16>(c << 1);
            }
            t[static_cast<std::size_t>(i)] = c;
        }
    }
};

constexpr Crc8Table  crc8_table{};
constexpr Crc16Table crc16_table{};

} // namespace

u8 crc8(const u8* data, std::size_t size) {
    u8 crc = 0;
    for (std::size_t i = 0; i < size; ++i) {
        crc = crc8_table.t[crc ^ data[i]];
    }
    return crc;
}

u16 crc16(const u8* data, std::size_t size, u16 seed) {
    u16 crc = seed;
    for (std::size_t i = 0; i < size; ++i) {
        const u8 idx = static_cast<u8>((crc >> 8) ^ data[i]);
        crc = static_cast<u16>((crc << 8) ^ crc16_table.t[idx]);
    }
    return crc;
}

} // namespace flakepp