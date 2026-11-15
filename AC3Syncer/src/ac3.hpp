// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// ac3.hpp — разбор заголовка AC3-фрейма (ATSC A/52).
//
// Каждый AC3-фрейм начинается с 16-битного syncword 0x0B77 и содержит
// достаточно информации, чтобы определить его полный размер в байтах:
//   * fscod       — частота дискретизации (48/44.1/32 кГц);
//   * frmsizecod  — индекс скорости передачи (0..37);
//   * bsid        — версия битстрима (AC3 <= 8, E-AC3 > 8).
//
// Размер фрейма однозначно находится по таблице A/52 (см. ac3.cpp),
// что избавляет пользователя от ручного ввода "Bytes per Frame".
//
// Этот заголовок намеренно не тянет за собой ничего тяжёлого: только
// целочисленные типы, span и optional. Все детали реализации — в ac3.cpp.
// ---------------------------------------------------------------------------

#pragma once

#include <cstdint>
#include <optional>
#include <span>

namespace ac3syncer {

// Синхрослово в начале каждого AC3-фрейма (big-endian).
inline constexpr uint16_t AC3_SYNCWORD = 0x0B77;

// Размер AC3-фрейма в сэмплах (всегда одинаков для AC3, кроме E-AC3).
inline constexpr uint32_t AC3_SAMPLES_PER_FRAME = 1536;

// Минимальный объём данных, необходимый для полного разбора заголовка:
// syncword (2) + crc1 (2) + fscod/frmsizecod (1) + bsid/bsmod (1) + acmod (1).
inline constexpr std::size_t AC3_MIN_HEADER_BYTES = 7;

// Минимальный размер полного AC3-фрейма: 64 16-битных слова = 128 байт.
// Это значение из ATSC A/52 Table 5.18 для наименьшего битрейта (32 kbps).
inline constexpr std::size_t AC3_MIN_FRAME_BYTES = 128;

// Максимальный размер полного AC3-фрейма по ATSC A/52 Table 5.18:
// 1920 16-битных слов = 3840 байт (32 кГц, frmsizecod = 37).
// Используется в detect_frame_size_by_sync для отсечения ложных
// синхрослов на слишком большом расстоянии, а также в CLI для
// верхней границы --frame-size.
inline constexpr std::size_t AC3_MAX_FRAME_BYTES = 1920 * 2;

// Максимальное число каналов в AC-3: 5.1 (acmod = 3/2 + LFE).
// ATSC A/52, Table 5.1: acmod 0..7 дают не более 5 каналов, плюс LFE.
inline constexpr uint32_t AC3_MAX_CHANNELS = 6;

// Возвращает true для всех CBR-битрейтов из ATSC A/52 Table 5.4.
// Единая точка проверки для CLI, --encode и silence.cpp:
// исключает дублирование списка значений в нескольких модулях.
[[nodiscard]] constexpr bool
is_standard_ac3_bitrate(std::uint32_t kbps) noexcept
{
    switch (kbps) {
        case  32: case  40: case  48: case  56: case  64:
        case  80: case  96: case 112: case 128: case 160:
        case 192: case 224: case 256: case 320: case 384:
        case 448: case 512: case 576: case 640:
            return true;
        default:
            return false;
    }
}


// Проверяет, что размер фрейма укладывается в допустимый
// диапазон ATSC A/52. Единая точка проверки для CLI
// (--frame-size) и probe_impl().
[[nodiscard]] constexpr bool
is_valid_frame_size(std::uint32_t size) noexcept
{
    return size >= AC3_MIN_FRAME_BYTES
        && size <= AC3_MAX_FRAME_BYTES;
}

// ---------------------------------------------------------------------------
// Ac3Header
// ---------------------------------------------------------------------------

struct Ac3Header {
    // Частота дискретизации в герцах: 48000, 44100 или 32000.
    uint32_t sample_rate = 0;

    // Номинальный битрейт в кбит/с (32..640, шаг зависит от frmsizecod).
    uint32_t bitrate_kbps = 0;

    // Полный размер фрейма в байтах, включая 2-байтовый syncword.
    // Это именно то значение, которое раньше приходилось вводить вручную.
    uint32_t frame_size = 0;

    // Сырые поля заголовка — сохраняются для диагностики и вывода --info.
    uint8_t fscod      = 0;   // 0..2, 3 зарезервировано
    uint8_t frmsizecod = 0;   // 0..37, 38..63 зарезервировано
    uint8_t bsid       = 0;   // <= 8 для AC3
    uint8_t bsmod      = 0;   // audio coding mode (не путать с acmod)
    uint8_t acmod      = 0;   // 0..7, реальное число каналов
    bool    lfeon      = false; // наличие LFE-канала
};

// ---------------------------------------------------------------------------
// Публичный API
// ---------------------------------------------------------------------------

// Пытается разобрать AC3-заголовок в начале буфера.
//
// Возвращает std::nullopt, если:
//   * буфер короче AC3_MIN_HEADER_BYTES;
//   * первые два байта не равны AC3_SYNCWORD;
//   * fscod == 3 (зарезервировано);
//   * frmsizecod > 37 (зарезервировано);
//   * bsid > 8 (это E-AC3, а не AC3).
//
// Функция не бросает исключений и не модифицирует входные данные.
[[nodiscard]] std::optional<Ac3Header>
parse_ac3_header(std::span<const uint8_t> data) noexcept;

// --- Утилиты синхрослова --------------------------------------------------

// Проверяет, что буфер начинается с AC3-синхрослова 0x0B77.
[[nodiscard]] constexpr bool
has_ac3_sync(std::span<const std::uint8_t> data) noexcept
{
    return data.size() >= 2
        && data[0] == std::uint8_t{0x0B}
        && data[1] == std::uint8_t{0x77};
}

// Ищет первое вхождение синхрослова 0x0B77 в буфере, начиная с позиции
// `from`. Возвращает абсолютное смещение или nullopt, если синхрослово
// не найдено. Не бросает исключений.
[[nodiscard]] std::optional<std::size_t>
find_ac3_sync(std::span<const std::uint8_t> data,
              std::size_t from = 0) noexcept;

// Ищет смещение первого валидного AC3-заголовка. В отличие от
// find_ac3_sync проверяет не только байты 0x0B 0x77, но и то, что
// следующий за ними заголовок действительно разбирается через
// parse_ac3_header (валидные fscod / frmsizecod / bsid). Это
// позволяет пропустить ведущий мусор, не наткнувшись на случайное
// 0x0B77 внутри аудиоданных. Возвращает абсолютное смещение или
// nullopt. Не бросает исключений.
[[nodiscard]] std::optional<std::size_t>
find_ac3_header_offset(std::span<const std::uint8_t> data,
                       std::size_t from = 0) noexcept;

// Измеряет размер AC3-фрейма по расстоянию между двумя соседними
// синхрословами. Работает без таблицы A/52 и потому пригоден для файлов
// с повреждённым первым заголовком. Возвращает nullopt, если:
//   * в буфере меньше двух синхрослов;
//   * расстояние вне [AC3_MIN_FRAME_BYTES, AC3_MAX_FRAME_BYTES];
//   * по найденной позиции нет валидного AC3-заголовка.
//
// ВАЖНО: функция предполагает, что первый найденный 0x0B77 —
// валидный синхрослов кадра, а не случайное совпадение внутри
// аудиоданных. Если это не гарантировано, сначала вызовите
// find_ac3_header_offset() и передайте срез с найденного смещения.
[[nodiscard]] std::optional<std::uint32_t>
detect_frame_size_by_sync(std::span<const std::uint8_t> data) noexcept;

// @api_extension Public API, but only used internally by
// channels_from_acmod_lfe(). Exposed for callers that need
// acmod-only channel count (without LFE).
// Возвращает число аудиоканалов по полю acmod (ATSC A/52, Table 5.1).
// Возвращает 0 для зарезервированного значения acmod == 7 + ...
// (в AC3 все 8 значений определены, поэтому 0 здесь не встречается).
[[nodiscard]] uint32_t
acmod_channels(uint8_t acmod) noexcept;

// Комбинирует acmod_channels() с LFE-флагом. Единая точка
// вычисления числа каналов для probe_impl() и silence.cpp
// (ATSC A/52, §5.4.1).
[[nodiscard]] uint32_t
channels_from_acmod_lfe(uint8_t acmod, bool lfeon) noexcept;

} // namespace ac3syncer