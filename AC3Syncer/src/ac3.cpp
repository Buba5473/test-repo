// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// ac3.cpp — реализация разбора AC3-заголовка.
//
// Ссылки на спецификацию:
//   ATSC A/52 (Digital Audio Compression Standard, AC-3)
//     * Table 5.18 — Frame size in 16-bit words, [fscod][frmsizecod]
//     * Table 5.1  — Audio coding mode (acmod)
//     * Table 5.4  — Bit rate code (frmsizecod) → kbps
//
// Замечания по полям заголовка (байты 0..6):
//   [0..1]  syncword            0x0B77
//   [2..3]  crc1                (не проверяем — большинство декодеров игнорирует)
//   [4]     fscod(2)  frmsizecod(6)
//   [5]     bsid(5)   bsmod(3)
//   [6]     acmod(3)  cmixlev(2)/surmixlev(2)  — зависит от acmod
// ---------------------------------------------------------------------------

#include "ac3.hpp"
#include "bitread.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace ac3syncer {

namespace {

// ---------------------------------------------------------------------------
// Таблицы A/52
// ---------------------------------------------------------------------------

// Frame size в 16-битных словах, индексируется [fscod][frmsizecod].
// fscod: 0 → 48 кГц, 1 → 44.1 кГц, 2 → 32 кГц.
// Внутренние массивы имеют длину 38 (frmsizecod = 0..37).
//
// Полный размер фрейма в байтах = words * 2. Умножение вынесено в код,
// чтобы таблица оставалась читаемой и легко сверялась со спецификацией.
constexpr std::array<std::array<uint16_t, 38>, 3> kFrameSizeWords = {{
    // fscod == 0 (48 kHz)
    {{
          64,   64,   80,   80,   96,   96,  112,  112,  128,  128,
         160,  160,  192,  192,  224,  224,  256,  256,  320,  320,
         384,  384,  448,  448,  512,  512,  640,  640,  768,  768,
         896,  896, 1024, 1024, 1152, 1152, 1280, 1280,
    }},
    // fscod == 1 (44.1 kHz) — размеры не кратны 32 из-за нецелого
    // числа сэмплов на фрейм при данной частоте; спецификация даёт
    // «чередующиеся» значения (69/70, 87/88, ...).
    {{
          69,   70,   87,   88,  104,  105,  121,  122,  139,  140,
         174,  175,  208,  209,  243,  244,  278,  279,  348,  349,
         417,  418,  487,  488,  557,  558,  696,  697,  835,  836,
         975,  976, 1114, 1115, 1253, 1254, 1393, 1394,
    }},
    // fscod == 2 (32 kHz)
    {{
          96,   96,  120,  120,  144,  144,  168,  168,  192,  192,
         240,  240,  288,  288,  336,  336,  384,  384,  480,  480,
         576,  576,  672,  672,  768,  768,  960,  960, 1152, 1152,
        1344, 1344, 1536, 1536, 1728, 1728, 1920, 1920,
    }},
}};

// Номинальный битрейт в кбит/с для каждого frmsizecod (Table 5.4).
// Значения повторяются парами: чётный/нечётный frmsizecod дают один и
// тот же битрейт, но разные размеры фрейма (см. таблицу выше).
constexpr std::array<uint16_t, 38> kBitrateKbps = {{
     32,  32,  40,  40,  48,  48,  56,  56,
     64,  64,  80,  80,  96,  96, 112, 112,
    128, 128, 160, 160, 192, 192, 224, 224,
    256, 256, 320, 320, 384, 384, 448, 448,
    512, 512, 576, 576, 640, 640,
}};

// ---------------------------------------------------------------------------
// Вспомогательные преобразования
// ---------------------------------------------------------------------------

// fscod → частота дискретизации в Гц. 3 — зарезервировано, возвращаем 0.
[[nodiscard]] constexpr uint32_t
sample_rate_from_fscod(uint8_t fscod) noexcept
{
    switch (fscod) {
        case 0: return 48000;
        case 1: return 44100;
        case 2: return 32000;
        default: return 0;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// parse_ac3_header
// ---------------------------------------------------------------------------

std::optional<Ac3Header>
parse_ac3_header(std::span<const uint8_t> data) noexcept
{
    if (data.size() < AC3_MIN_HEADER_BYTES)
        return std::nullopt;

    // --- syncword --------------------------------------------------------
    if (read_be16(data.data()) != AC3_SYNCWORD)
        return std::nullopt;

    // --- fscod / frmsizecod ---------------------------------------------
    const uint8_t b4         = data[4];
    const uint8_t fscod      = static_cast<uint8_t>((b4 >> 6) & 0x03);
    const uint8_t frmsizecod = static_cast<uint8_t>( b4       & 0x3F);

    if (fscod == 3)       return std::nullopt;   // reserved
    if (frmsizecod > 37)  return std::nullopt;   // reserved

    // --- bsid / bsmod ----------------------------------------------------
    const uint8_t b5    = data[5];
    const uint8_t bsid  = static_cast<uint8_t>((b5 >> 3) & 0x1F);
    const uint8_t bsmod = static_cast<uint8_t>( b5       & 0x07);

    // bsid > 8 означает E-AC3 (Dolby Digital Plus) — там переменный
    // размер фрейма и другая структура. Мы такое не поддерживаем.
    if (bsid > 8)
        return std::nullopt;

    // --- acmod / lfeon -------------------------------------------------
    // AC3_MIN_HEADER_BYTES == 7 гарантирует наличие байта 6, поэтому
    // acmod и lfeon разбираются безусловно.
    const uint8_t b6    = data[6];
    const uint8_t acmod = static_cast<uint8_t>((b6 >> 5) & 0x07);

    // LFE-флаг расположен сразу после acmod и опциональных полей
    // cmixlev/surmixlev/dsurmod (ATSC A/52, §5.4.1.3):
    //   cmixlev   (2 бита) — если (acmod & 1) && acmod != 1
    //   surmixlev (2 бита) — если acmod & 4
    //   dsurmod   (2 бита) — если acmod == 2
    // Смещение до lfeon внутри байта 6: (4 - pre_bits).
    unsigned pre_bits = 0;
    if ((acmod & 0x1) && acmod != 0x1) pre_bits += 2;
    if (acmod & 0x4)                   pre_bits += 2;
    if (acmod == 0x2)                  pre_bits += 2;
    const bool lfeon = ((b6 >> (4u - pre_bits)) & 0x1u) != 0;

    // --- сборка результата ----------------------------------------------
    Ac3Header h;
    h.fscod        = fscod;
    h.frmsizecod   = frmsizecod;
    h.bsid         = bsid;
    h.bsmod        = bsmod;
    h.acmod        = acmod;
    h.lfeon        = lfeon;
    h.sample_rate  = sample_rate_from_fscod(fscod);
    h.bitrate_kbps = kBitrateKbps[frmsizecod];
    // words * 2 — потому что таблица A/52 задаёт размер в 16-битных словах,
    // а нам нужны байты (включая 2-байтовый syncword).
    h.frame_size   = static_cast<uint32_t>(kFrameSizeWords[fscod][frmsizecod]) * 2u;

    // Инвариант: при валидных fscod/frmsizecod sample_rate и frame_size
    // всегда ненулевые. Проверка нужна лишь на случай порчи таблиц.
    if (h.sample_rate == 0 || h.frame_size < AC3_MIN_HEADER_BYTES)
        return std::nullopt;

    return h;
}

// ---------------------------------------------------------------------------
// find_ac3_sync
// ---------------------------------------------------------------------------

std::optional<std::size_t>
find_ac3_sync(std::span<const std::uint8_t> data, std::size_t from) noexcept
{
    if (data.size() < 2 || from > data.size() - 2)
        return std::nullopt;

    for (std::size_t i = from; i + 1 < data.size(); ++i) {
        if (data[i] == std::uint8_t{0x0B}
                && data[i + 1] == std::uint8_t{0x77})
            return i;
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// find_ac3_header_offset
// ---------------------------------------------------------------------------

std::optional<std::size_t>
find_ac3_header_offset(std::span<const std::uint8_t> data,
                       std::size_t from) noexcept
{
    while (true) {
        const auto pos = find_ac3_sync(data, from);
        if (!pos)
            return std::nullopt;
        if (parse_ac3_header(data.subspan(*pos)))
            return pos;
        from = *pos + 2;
    }
}

// ---------------------------------------------------------------------------
// detect_frame_size_by_sync
// ---------------------------------------------------------------------------

std::optional<std::uint32_t>
detect_frame_size_by_sync(std::span<const std::uint8_t> data) noexcept
{
    const auto first = find_ac3_sync(data, 0);
    if (!first)
        return std::nullopt;

    // Ищем следующий синхрослов, пропуская текущий.  Дополнительно
    // требуем, чтобы по найденной позиции был валидный AC3-заголовок
    // — это отсекает ложные срабатывания на случайных 0x0B77 в
    // звуковых данных.
    //
    // Для 48/32 кГц все фреймы одного размера, поэтому расстояние
    // между синхрословами в точности равно размеру фрейма.  Для
    // 44.1 кГц размер чередуется между двумя соседними значениями
    // (ATSC A/52, Table 5.18), поэтому расстояние может отличаться
    // от frame_size второго фрейма ровно на одно 16-битное слово.
    std::size_t search_from = *first + 2;
    while (true) {
        const auto second = find_ac3_sync(data, search_from);
        if (!second)
            return std::nullopt;

        const std::size_t diff = *second - *first;
        if (diff >= AC3_MIN_FRAME_BYTES && diff <= AC3_MAX_FRAME_BYTES) {
            const auto hdr = parse_ac3_header(data.subspan(*second));
            if (hdr) {
                const bool exact = (hdr->frame_size == diff);
                const bool alt44 = (hdr->fscod == 1)
                    && (diff == hdr->frame_size + 2u
                        || hdr->frame_size == diff + 2u);
                if (exact || alt44)
                    return static_cast<std::uint32_t>(diff);
            }
        }
        search_from = *second + 2;
    }
}

// ---------------------------------------------------------------------------
// acmod_channels
// ---------------------------------------------------------------------------

uint32_t
acmod_channels(uint8_t acmod) noexcept
{
    // ATSC A/52, Table 5.1.
    //   0: 1+1 (dual mono)      → 2 канала
    //   1: 1/0 (mono)           → 1 канал
    //   2: 2/0 (stereo)         → 2 канала
    //   3: 3/0                  → 3 канала
    //   4: 2/1                  → 3 канала
    //   5: 3/1                  → 4 канала
    //   6: 2/2                  → 4 канала
    //   7: 3/2                  → 5 каналов (LFE — отдельным флагом)
    switch (acmod & 0x07) {
        case 0: return 2;
        case 1: return 1;
        case 2: return 2;
        case 3: return 3;
        case 4: return 3;
        case 5: return 4;
        case 6: return 4;
        case 7: return 5;
        default: return 0; // недостижимо: acmod & 0x07 ∈ [0,7]
    }
}

uint32_t
channels_from_acmod_lfe(uint8_t acmod, bool lfeon) noexcept
{
    return acmod_channels(acmod) + (lfeon ? 1u : 0u);
}

} // namespace ac3syncer
