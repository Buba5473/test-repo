// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// bitread.hpp — big-endian примитивы чтения из байтового буфера.
//
// Используется в ac3.cpp (syncword) и crc.cpp (записанные CRC1/CRC2).
// Общий заголовок устраняет дублирование read_be16().
// ---------------------------------------------------------------------------

#pragma once

#include <cstdint>

namespace ac3syncer {

// Двухбайтовое big-endian слово из буфера (p[0] << 8 | p[1]).
[[nodiscard]] constexpr std::uint16_t
read_be16(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(p[0]) << 8) |
         static_cast<std::uint16_t>(p[1]));
}

}  // namespace ac3syncer
