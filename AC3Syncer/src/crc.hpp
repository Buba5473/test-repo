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
//   nullopt — заголовок не распознан, либо длина буфера не совпадает с
//             размером, объявленным в заголовке (границы CRC ненадёжны,
//             verdict выносить нельзя);
//   true    — оба CRC совпали;
//   false   — хотя бы один CRC не совпал.
//
// Проверка длины принципиальна: при --frame-size или потере синхронизации
// границы фрейма смещаются, и "false" означал бы не порчу данных, а
// неверную нарезку. nullopt заставляет вызывающий код считать фрейм
// непроверенным, а не повреждённым.

[[nodiscard]] std::optional<bool>
verify_frame_crc(std::span<const std::uint8_t> frame) noexcept;

}  // namespace ac3syncer