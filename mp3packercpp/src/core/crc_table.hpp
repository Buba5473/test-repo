// ============================================================================
//  mp3packercpp — Table-driven CRC-16 for MPEG-1 Layer III
//  ---------------------------------------------------------------------------
//  Polynomial: x^16 + x^15 + x^2 + 1  (0x8005, MSB-first).
//
//  The CRC is computed over the last two header bytes (bitrate_index
//  through emphasis) plus the side-info block, per ISO/IEC 11172-3
//  §2.4.1.4. The bit stream is processed MSB-first, so the bit-by-bit
//  reference loop
//
//      crc ^= (uint16_t)byte << 8;
//      for (int i = 0; i < 8; ++i)
//          crc = (crc & 0x8000) ? (crc << 1) ^ 0x8005 : crc << 1;
//
//  becomes, in table form,
//
//      idx = (crc >> 8) ^ byte;
//      crc = (crc << 8) ^ table[idx];
//
//  The table-driven form is roughly 8× faster and is bit-for-bit identical
//  to the pо́битовый вариант. Идея и раскладка таблицы заимствованы из
//  модуля CrcCalc проекта vbrfix (MIT), но реализация написана заново.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_CRC_TABLE_HPP
#define MP3PACKER_CORE_CRC_TABLE_HPP

#include <array>
#include <cstdint>

#include "core/types.hpp"

namespace mp3packer::core {

namespace crc16 {

/// 256-entry lookup table for the MPEG-1 Layer III CRC-16 polynomial.
/// Built at compile time — the entire table is placed in .rodata.
[[nodiscard]] constexpr std::array<std::uint16_t, 256>
build_table() noexcept
{
    std::array<std::uint16_t, 256> table{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint16_t crc = static_cast<std::uint16_t>(i << 8);
        for (int bit = 0; bit < 8; ++bit) {
            const std::uint32_t shifted = static_cast<std::uint32_t>(crc) << 1;
            crc = (crc & 0x8000u)
                ? static_cast<std::uint16_t>(shifted ^ 0x8005u)
                : static_cast<std::uint16_t>(shifted);
        }
        table[i] = crc;
    }
    return table;
}

inline constexpr auto kTable = build_table();

/// Incremental update. `crc` starts at 0xFFFF and is carried across calls.
[[nodiscard]] MP3PACKER_FORCE_INLINE std::uint16_t
update(std::uint16_t crc, const std::uint8_t* data, usize size) noexcept
{
    for (usize i = 0; i < size; ++i) {
        const std::uint8_t idx =
            static_cast<std::uint8_t>((crc >> 8) ^ data[i]);
        crc = static_cast<std::uint16_t>((crc << 8) ^ kTable[idx]);
    }
    return crc;
}

/// One-shot convenience overload over a byte span.
[[nodiscard]] inline std::uint16_t
compute(ByteView data) noexcept
{
    return update(0xFFFFu, data.data(), data.size());
}


/// CRC-16 over header[2..3] + side info — ISO 11172-3 §2.4.1.4 / LAME
/// CRC_writeheader. Sync/version/layer/protection are NOT covered.
/// Single source of truth for packer (write + verify) and parser (verify).
[[nodiscard]] inline std::uint16_t
frame_crc(const std::uint8_t* header,
          const std::uint8_t* side_info,
          usize               side_info_size) noexcept
{
    ByteArray<2 + 32> buf{};
    buf[0] = header[2];
    buf[1] = header[3];
    if (side_info_size > 32u) side_info_size = 32u;
    for (usize i = 0; i < side_info_size; ++i) buf[2 + i] = side_info[i];
    return compute(ByteView{buf.data(), 2 + side_info_size});
}

} // namespace crc16

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_CRC_TABLE_HPP