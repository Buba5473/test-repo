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
//   * bsid        — версия битстрима (AC3 <= 8; 9/10 DolbyNet, 16 E-AC3).
//
// Размер фрейма однозначно находится по таблице A/52 (см. ac3.cpp),
// что избавляет пользователя от ручного ввода "Bytes per Frame".
//
// Этот заголовок намеренно не тянет за собой ничего тяжёлого: только
// целочисленные типы, span и optional. Все детали реализации — в ac3.cpp.
// ---------------------------------------------------------------------------

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include "cli_tables.h"   // AC3SYNCER_AC3_BITRATE_LIST (C <-> C++)

namespace ac3syncer {

// Синхрослово в начале каждого AC3-фрейма (big-endian).
inline constexpr uint16_t AC3_SYNCWORD = AC3SYNCER_AC3_SYNCWORD;

// Размер AC3-фрейма в сэмплах (всегда одинаков для AC3, кроме E-AC3).
inline constexpr uint32_t AC3_SAMPLES_PER_FRAME = 1536;

// Минимальный объём данных, необходимый для полного разбора заголовка:
// syncword (2) + crc1 (2) + fscod/frmsizecod (1) + bsid/bsmod (1) + acmod (1).
inline constexpr std::size_t AC3_MIN_HEADER_BYTES = 7;
// Quick-reject floor, NOT a sufficiency guarantee: 12 bytes only prove the
// buffer cannot hold syncinfo(). The real prefix depends on optional fields;
// worst case (dual mono + compr/langcod/audprodie both programs + xbsi1/2 +
// addbsi(64B) + audblk(0) DRC) is ~87 bytes. Callers pass the whole frame;
// BitReader returns nullopt on any truncation (no partial metadata).
inline constexpr std::size_t AC3_MIN_METADATA_BYTES = 12;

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

// Единственный список CBR-битрейтов ATSC A/52 Table 5.4 (19 значений).
// Из него выводятся и проверка CLI, и парная таблица frmsizecod в
// ac3.cpp.
inline constexpr std::array<std::uint16_t, AC3SYNCER_AC3_BITRATE_COUNT> kAc3Bitrates = {
#define AC3SYNCER_BR_ENTRY(v) v,
    AC3SYNCER_AC3_BITRATE_LIST(AC3SYNCER_BR_ENTRY)
#undef AC3SYNCER_BR_ENTRY
};

// Возвращает true для всех CBR-битрейтов из kAc3Bitrates.
// Единая точка проверки для CLI, --encode и silence.cpp.
[[nodiscard]] constexpr bool
is_standard_ac3_bitrate(std::uint32_t kbps) noexcept
{
    for (const auto b : kAc3Bitrates)
        if (static_cast<std::uint32_t>(b) == kbps)
            return true;
    return false;
}
// Проверяет, что частота дискретизации поддерживается AC-3
// (ATSC A/52, Table 5.6: fscod 0/1/2 => 48/44.1/32 кГц).
// Единая точка проверки для CLI (--raw-rate) и --encode.
[[nodiscard]] constexpr bool
is_supported_ac3_rate(std::uint32_t hz) noexcept
{
    return hz == 32000u || hz == 44100u || hz == 48000u;
}


// Проверяет, что размер фрейма укладывается в допустимый диапазон
// ATSC A/52 и чётен: размер всегда выражается в целых 16-битных словах.
// Единая точка проверки для CLI (--frame-size) и probe_impl().
[[nodiscard]] constexpr bool
is_valid_frame_size(std::uint32_t size) noexcept
{
    return size >= AC3_MIN_FRAME_BYTES
        && size <= AC3_MAX_FRAME_BYTES
        && (size % 2u) == 0u;
}

// ---------------------------------------------------------------------------
// Ac3Header
// ---------------------------------------------------------------------------

// Which optional 2-bit mix-level fields precede lfeon for a given
// acmod (ATSC A/52 5.4.1.3). Single source of truth: the header
// parser, the metadata parser and silence.cpp all derive their
// layout from it, and --selftest locks it against the encoder's
// frame_bits_inc[] table.
struct AcmodMixlev { bool cmixlev; bool surmixlev; bool dsurmod; };
[[nodiscard]] constexpr AcmodMixlev
acmod_mixlev_fields(std::uint8_t acmod) noexcept
{
    return { ((acmod & 0x1u) && acmod != 0x1u),
             (acmod & 0x4u) != 0u,
             acmod == 0x2u };
}
[[nodiscard]] constexpr unsigned
acmod_mixlev_bits(std::uint8_t acmod) noexcept
{
    const auto f = acmod_mixlev_fields(acmod);
    return (f.cmixlev ? 2u : 0u) + (f.surmixlev ? 2u : 0u)
         + (f.dsurmod ? 2u : 0u);
}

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
// Ac3Metadata
// ---------------------------------------------------------------------------
// Поля, влияющие на байты фрейма: обязаны наследоваться шаблоном тишины
// в --repair, иначе восстановленный фрейм меняет нормализацию диалога
// (dialnorm), сервис (bsmod) и версию синтаксиса (bsid 6 против 8).
struct Ac3Metadata {
    uint8_t dialnorm  = 31;   // 1..31; 0 зарезервировано
    uint8_t dialnorm2 = 31;   // вторая программа dual mono (acmod == 0)
    uint8_t dsurmod   = 0;    // только acmod == 2
    uint8_t cmixlev   = 0;    // только (acmod & 1) && acmod != 1
    uint8_t surmixlev = 0;    // только acmod & 4
    // syncinfo: наследуются шаблоном тишины байт в байт.
    bool    copyrightb = false;
    bool    origbs     = true;
    // Наличие compression control word (compr/compr2). Само значение не
    // наследуется (тишина пишется без DRC), но флаг определяет смещение
    // всех последующих полей и выводится режимом --info.
    bool    compre  = false;
    bool    compre2 = false;
    // dynrnge первого аудиоблока. libaften пишет DRC именно
    // здесь (compre всегда 0), поэтому --info обязан смотреть
    // оба поля. Наследование не требуется: тишина без DRC.
    bool    dynrnge = false;
    // dynrng2e: DRC второй программы dual mono (acmod == 0). Программы
    // независимы, и A/52 разрешает dynrnge != dynrng2e. Без этого поля
    // --info сообщал "DRC: absent" для потока, где DRC есть только во
    // второй программе. Наследование не требуется: тишина без DRC.
    bool    dynrng2e = false;
    // syncinfo: langcod и audio production info. Влияют на байты фрейма,
    // поэтому наследуются шаблоном тишины (уровень они не меняют — на
    // него влияет dialnorm, — но пропуск менял синтаксис кадра).
    bool    langcode   = false;
    uint8_t langcod    = 0;    // 0..255
    bool    audprodie  = false;
    uint8_t mixlevel   = 0;    // 0..31
    uint8_t roomtyp    = 0;    // 0..3
    // Вторая программа dual mono; для прочих acmod обнуляется.
    bool    langcode2  = false;
    uint8_t langcod2   = 0;
    bool    audprodie2 = false;
    uint8_t mixlevel2  = 0;
    uint8_t roomtyp2   = 0;
    bool    xbsi1e  = false;  // bsid 6: preferred downmix / LtRt / LoRo
    bool    xbsi2e  = false;  // bsid 6: dsurexmod / dheadphonmod / adconvtyp
    // Полезная нагрузка xbsi. Без неё шаблон тишины писал бы дефолты
    // libaften и менял предпочитаемый даунмикс относительно соседей.
    uint8_t dmixmod      = 0;
    uint8_t ltrtcmixlev  = 4;
    uint8_t ltrtsmixlev  = 4;
    uint8_t lorocmixlev  = 4;
    uint8_t lorosmixlev  = 4;
    uint8_t dsurexmod    = 0;
    uint8_t dheadphonmod = 0;
    uint8_t adconvtyp    = 0;

    // Версия синтаксиса (bsid): наследуется шаблоном тишины, чтобы
    // bsid 6 без xbsi-полей не становился bsid 8.
    uint8_t bsid      = 8;
    [[nodiscard]] constexpr bool
    operator==(const Ac3Metadata&) const noexcept = default;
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
//   * bsid > 8 (9/10 DolbyNet, 16 E-AC3).
//
// Функция не бросает исключений и не модифицирует входные данные.
[[nodiscard]] std::optional<Ac3Header>
parse_ac3_header(std::span<const uint8_t> data) noexcept;

// Разбирает метаданные фрейма (ATSC A/52, §5.4.1.4..§5.4.1.12).
// nullopt, если заголовок невалиден или буфер короче
// AC3_MIN_METADATA_BYTES. Не бросает исключений.
// Отдельная функция сохраняет контракт покадрового ридера:
// тот читает ровно AC3_MIN_HEADER_BYTES.
[[nodiscard]] std::optional<Ac3Metadata>
parse_ac3_metadata(std::span<const uint8_t> data) noexcept;

// --- Утилиты синхрослова --------------------------------------------------

// Проверяет, что буфер начинается с AC3-синхрослова 0x0B77.
[[nodiscard]] constexpr bool
has_ac3_sync(std::span<const std::uint8_t> data) noexcept
{
    return data.size() >= 2
        && data[0] == static_cast<std::uint8_t>(AC3_SYNCWORD >> 8)
&& data[1] == static_cast<std::uint8_t>(AC3_SYNCWORD & 0xFF);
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

// Результат поиска первого валидного заголовка: смещение и уже
// разобранный заголовок. Устраняет повторный parse_ac3_header() в
// вызывающем коде (find_ac3_header_offset — тонкая обёртка).
struct Ac3HeaderLocation { std::size_t offset; Ac3Header header; };
// Acceptance policy: returned immediately when the next header confirms
// framing OR its own CRC1/CRC2 verify; otherwise the first parse-valid
// candidate is kept as a fallback so a lone valid frame before damage
// stays recoverable (--repair).
[[nodiscard]] std::optional<Ac3HeaderLocation>
find_ac3_header(std::span<const std::uint8_t> data,
                std::size_t from = 0) noexcept;

// Измеряет расстояние между двумя соседними синхрословами и сверяет
// его с размером из таблицы A/52. Используется probe_impl() как
// независимая проверка окадрирования (предупреждение о расхождении),
// а не как fallback: ведущий мусор закрывает find_ac3_header_offset().
// Возвращает nullopt, если:
//   * в буфере меньше двух синхрослов;
//   * расстояние вне [AC3_MIN_FRAME_BYTES, AC3_MAX_FRAME_BYTES];
//   * по найденной позиции нет валидного AC3-заголовка.
//
// The function validates the first header itself (parse_ac3_header on the
// first syncword), so a random 0x0B77 cannot seed the measurement. Callers
// may still pass a slice from find_ac3_header_offset() to skip leading garbage.
[[nodiscard]] std::optional<std::uint32_t>
detect_frame_size_by_sync(std::span<const std::uint8_t> data) noexcept;

// Возвращает число аудиоканалов по полю acmod (ATSC A/52, Table 5.1).
// Предумова: acmod уже маскирован вызывающим (acmod & 0x07), все 8 значений
// определены. default недостижим; assert+return 0 страхует от UB при нарушении
// контракта вместо std::unreachable(). Используется
// channels_from_acmod_lfe(); публична для внешних вызывающих.

[[nodiscard]] uint32_t
acmod_channels(uint8_t acmod) noexcept;

// Комбинирует acmod_channels() с LFE-флагом. Единая точка
// вычисления числа каналов для probe_impl() и silence.cpp
// (ATSC A/52, §5.4.1).
[[nodiscard]] uint32_t
channels_from_acmod_lfe(uint8_t acmod, bool lfeon) noexcept;

// Размер полного AC-3 фрейма в байтах по полям заголовка.
// Единый источник истины: таблица A/52 Table 5.18 живёт только в ac3.cpp.
// Возвращает nullopt для зарезервированных fscod/frmsizecod.
// Используется parse_ac3_header() и crc.cpp (проверка согласованности
// длины фрейма перед вычислением CRC).
[[nodiscard]] std::optional<std::uint32_t>
frame_size_from_codes(std::uint8_t fscod, std::uint8_t frmsizecod) noexcept;

// True, если size — ЛЕГАЛЬНЫЙ (не обязательно единственный) размер
// AC-3 фрейма для данной частоты: на 44.1 кГц допустимы ОБА соседних
// значения (Table 5.18), поэтому true не означает «единственно верный».
// Используется probe_impl() для диагностики --frame-size
// и для распознавания 44.1 кГц при битом заголовке.
[[nodiscard]] bool
is_frame_size_for_rate(std::uint32_t sample_rate, std::uint32_t size) noexcept;

} // namespace ac3syncer