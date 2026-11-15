// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// crc.hpp — CRC16-верификация AC3-фреймов (ATSC A/52 §5.4.3).
//
// Все внутренние детали (полином, таблицы, mul_poly/pow_poly, crc16,
// calculate_frame_crcs) скрыты в crc.cpp. Публичен только verify_frame_crc().
// ---------------------------------------------------------------------------

#pragma once

#include <cstdint>
#include <optional>
#include <span>

namespace ac3syncer {

// Проверяет CRC1/CRC2 фрейма целиком. Возвращает:
//   nullopt — заголовок не распознан или CRC не вычислить;
//   true    — оба CRC совпали;
//   false   — хотя бы один CRC не совпал.
[[nodiscard]] std::optional<bool>
verify_frame_crc(std::span<const std::uint8_t> frame) noexcept;

}  // namespace ac3syncer
