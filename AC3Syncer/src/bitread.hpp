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

#include <cstddef>
#include <cstdint>
#include <span>

namespace ac3syncer {

// Двухбайтовое big-endian слово из буфера (p[0] << 8 | p[1]).
[[nodiscard]] constexpr std::uint16_t
read_be16(const std::uint8_t* p) noexcept
{
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(p[0]) << 8) |
         static_cast<std::uint16_t>(p[1]));
}

// Извлекает count бит (1..32) из big-endian потока, начиная с
// абсолютной битовой позиции bit_offset. Вызывающий код обязан
// гарантировать, что буфер покрывает все запрашиваемые биты.
// Единая точка побитового чтения. Не проверяет границы, поэтому живёт
// в namespace detail: единственный потребитель — BitReader ниже.
namespace detail {
[[nodiscard]] constexpr std::uint32_t
read_bits_be(const std::uint8_t* p, std::size_t bit_offset,
             unsigned count) noexcept
{
std::uint32_t v = 0;
for (unsigned i = 0; i < count; ++i) {
const std::size_t b = bit_offset + i;
// Явные приведения: смешанная знаковая арифметика (p[...] -> int,
// 7u - ... -> size_t) ловится -Wsign-conversion.
const unsigned byte  = static_cast<unsigned>(p[b >> 3]);
const unsigned shift = 7u - static_cast<unsigned>(b & 7u);
v = (v << 1) | ((byte >> shift) & 1u);
}
return v;
}
}  // namespace detail
// ---------------------------------------------------------------------------
// BitReader — последовательное big-endian чтение с проверкой границ.
//
// read_bits_be() требует от вызывающего гарантию покрытия битов. Разбор
// A/52 с опциональными полями (compr/langcod/audprodie, xbsi, timecod)
// такой гарантии дать не может: длина префикса зависит от значений самих
// флагов. BitReader отслеживает выход за пределы буфера и снимает ok(),
// что позволяет вызывающему вернуть nullopt вместо чтения чужой памяти.
// ---------------------------------------------------------------------------
class BitReader {
public:
    constexpr explicit BitReader(std::span<const std::uint8_t> data) noexcept
        : data_(data) {}

    [[nodiscard]] constexpr std::uint32_t read(unsigned count) noexcept {
        // Чтение нуля бит — не ошибка и не выход за границу.
        if (count == 0) return 0;
if (count > 32 || count > total() - pos_) {
            ok_ = false;
            return 0;
        }
        const std::uint32_t v = detail::read_bits_be(data_.data(), pos_, count);
        pos_ += count;
        return v;
    }

    constexpr void skip(unsigned count) noexcept {
if (count > total() - pos_) { ok_ = false; return; }
        pos_ += count;
    }

    [[nodiscard]] constexpr bool        ok()       const noexcept { return ok_; }
    [[nodiscard]] constexpr std::size_t position() const noexcept { return pos_; }

private:
    [[nodiscard]] constexpr std::size_t total() const noexcept {
        return data_.size() * 8u;
    }

    std::span<const std::uint8_t> data_;
    std::size_t pos_ = 0;
    bool        ok_  = true;
};


}  // namespace ac3syncer