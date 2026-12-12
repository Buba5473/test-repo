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
//   [2..3]  crc1                (верифицируется в crc.cpp)
//   [4]     fscod(2)  frmsizecod(6)
//   [5]     bsid(5)   bsmod(3)
//   [6]     acmod(3)  cmixlev(2)/surmixlev(2)  — зависит от acmod
// ---------------------------------------------------------------------------

#include "ac3.hpp"
#include "bitread.hpp"
#include "crc.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cassert>
#include <cstring>
#include <utility>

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
constexpr std::array<std::array<uint16_t, AC3SYNCER_AC3_FRMSIZECOD_COUNT>, 3> kFrameSizeWords = {{
    // fscod == 0 (48 kHz)
    {{
          64,   64,   80,   80,   96,   96,  112,  112,  128,  128,
         160,  160,  192,  192,  224,  224,  256,  256,  320,  320,
         384,  384,  448,  448,  512,  512,  640,  640,  768,  768,
         896,  896, 1024, 1024, 1152, 1152, 1280, 1280,
    }},
    // fscod == 1 (44.1 kHz) — размеры не кратны 32 из-за нецелого
    // числа сэмплов на фрейм при данной частоте; спецификация даёт
    // два соседних значения (69/70, 87/88, ...).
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
// Таблица ВЫВОДИТСЯ из kAc3Bitrates (ac3.hpp): список не дублируется,
// а --selftest сверяет её синтетическими заголовками по всем 38 кодам.
constexpr std::array<uint16_t, AC3SYNCER_AC3_FRMSIZECOD_COUNT> kBitrateKbps = [] {
    std::array<uint16_t, AC3SYNCER_AC3_FRMSIZECOD_COUNT> t{};
    for (std::size_t i = 0; i < kAc3Bitrates.size(); ++i) {
        t[2 * i]     = kAc3Bitrates[i];
        t[2 * i + 1] = kAc3Bitrates[i];
    }
    return t;
}();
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

// Обратная карта к sample_rate_from_fscod(). Единая точка.
// 3 — зарезервировано / неизвестная частота.
[[nodiscard]] constexpr uint8_t
fscod_from_sample_rate(uint32_t hz) noexcept
{
    switch (hz) {
    case 48000: return 0;
    case 44100: return 1;
    case 32000: return 2;
    default:    return 3;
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
    if (frmsizecod > AC3SYNCER_AC3_FRMSIZECOD_MAX)  return std::nullopt;   // reserved

    // --- bsid / bsmod ----------------------------------------------------
    const uint8_t b5    = data[5];
    const uint8_t bsid  = static_cast<uint8_t>((b5 >> 3) & 0x1F);
    const uint8_t bsmod = static_cast<uint8_t>( b5       & 0x07);

    // bsid 9/10 = DolbyNet (half/quarter rate AC-3),
    // 11..15 reserved, 16 = E-AC-3. Only bsid <= 8 is supported.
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
    const unsigned pre_bits = acmod_mixlev_bits(acmod);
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
    // words * 2: таблица A/52 задаёт размер в 16-битных словах, а нужен
// размер в байтах, включая 2-байтовый syncword.
const auto frame_bytes = frame_size_from_codes(fscod, frmsizecod);
// Defensive: unreachable today (fscod/frmsizecod validated above);
// guards future table changes.
if (!frame_bytes)
return std::nullopt;
h.frame_size = *frame_bytes;
// sample_rate != 0 (fscod <= 2) и frame_size >= 128 гарантированы
// таблицами выше.
return h;
}

// ---------------------------------------------------------------------------
// parse_ac3_metadata
// ---------------------------------------------------------------------------
std::optional<Ac3Metadata>
parse_ac3_metadata(std::span<const uint8_t> data) noexcept
{
    const auto h = parse_ac3_header(data);
    if (!h || data.size() < AC3_MIN_METADATA_BYTES)
        return std::nullopt;

    // Последовательный обход syncinfo() (ATSC A/52 5.4.1). Все
    // опциональные поля пропускаются по их собственным флагам.
    BitReader br(data);
    Ac3Metadata m;

    m.bsid = h->bsid;
    // syncinfo() prefix up to and including acmod:
// syncword(16)+crc1(16)+fscod(2)+frmsizecod(6)+bsid(5)+bsmod(3)+acmod(3) = 51.
br.skip(51);
if (!br.ok()) return std::nullopt;
    const auto mf = acmod_mixlev_fields(h->acmod);
if (mf.cmixlev)
m.cmixlev = static_cast<uint8_t>(br.read(2));
if (mf.surmixlev)
m.surmixlev = static_cast<uint8_t>(br.read(2));
if (mf.dsurmod)
m.dsurmod = static_cast<uint8_t>(br.read(2));
    br.skip(1);                            // lfeon

    // Одна программа: dialnorm(5) compre(1)[compr(8)] langcode(1)[langcod(8)]
    //                 audprodie(1)[mixlevel(5) roomtyp(2)]
    struct ProgramInfo {
    std::uint8_t dialnorm = 31;
    bool compre = false, langcode = false;
    std::uint8_t langcod = 0;
    bool audprodie = false;
    std::uint8_t mixlevel = 0, roomtyp = 0;
};
const auto read_program = [&br]() -> ProgramInfo {
    ProgramInfo p;
    const auto dn = br.read(5);
    p.dialnorm = static_cast<std::uint8_t>((dn == 0) ? 31 : dn);
    p.compre = br.read(1) != 0;
    if (p.compre) br.skip(8);
    p.langcode = br.read(1) != 0;
    if (p.langcode) p.langcod = static_cast<std::uint8_t>(br.read(8));
    p.audprodie = br.read(1) != 0;
    if (p.audprodie) {
        p.mixlevel = static_cast<std::uint8_t>(br.read(5));
        p.roomtyp = static_cast<std::uint8_t>(br.read(2));
    }
    return p;
};
const auto p1 = read_program();
m.dialnorm = p1.dialnorm; m.compre = p1.compre;
m.langcode = p1.langcode; m.langcod = p1.langcod; m.audprodie = p1.audprodie;
m.mixlevel = p1.mixlevel; m.roomtyp = p1.roomtyp;
m.dialnorm2 = m.dialnorm;
if (h->acmod == 0x0) {
    const auto p2 = read_program();
    m.dialnorm2 = p2.dialnorm; m.compre2 = p2.compre;
    m.langcode2 = p2.langcode; m.langcod2 = p2.langcod; m.audprodie2 = p2.audprodie;
    m.mixlevel2 = p2.mixlevel; m.roomtyp2 = p2.roomtyp;
}

    m.copyrightb = br.read(1) != 0;
    m.origbs     = br.read(1) != 0;

    if (h->bsid == 6) {
        m.xbsi1e = br.read(1) != 0;
        if (m.xbsi1e) {
            m.dmixmod     = static_cast<uint8_t>(br.read(2));
            m.ltrtcmixlev = static_cast<uint8_t>(br.read(3));
            m.ltrtsmixlev = static_cast<uint8_t>(br.read(3));
            m.lorocmixlev = static_cast<uint8_t>(br.read(3));
            m.lorosmixlev = static_cast<uint8_t>(br.read(3));
        }
        m.xbsi2e = br.read(1) != 0;
        if (m.xbsi2e) {
            m.dsurexmod    = static_cast<uint8_t>(br.read(2));
            m.dheadphonmod = static_cast<uint8_t>(br.read(2));
            m.adconvtyp    = static_cast<uint8_t>(br.read(1));
            br.skip(9);                    // xbsi2(8) + encinfo(1)
        }
    } else {
        // xbsi определён ТОЛЬКО для bsid == 6; все прочие bsid <= 8
        // (включая 0..5 и 7) несут timecod1e/timecod2e.
        if (br.read(1)) br.skip(14);       // timecod1e -> timecod1
        if (br.read(1)) br.skip(14);       // timecod2e -> timecod2
    }

    // syncinfo() завершается полем addbsie (ATSC A/52 §5.4.1.12):
    // флаг (1 бит) и опциональные addbsil(6) + addbsi((len+1)*8).
    // Без этого чтения dynrnge ниже попадал бы на dithflag последнего
    // канала, и --info сообщал бы о DRC там, где его нет.
    if (br.read(1)) {
    const auto addbsil = br.read(6);
    br.skip((addbsil + 1u) * 8u);
    }
    // audblk(0): blksw[nch], dithflag[nch], dynrnge[dynrng],
    // затем dynrng2e[dynrng2] для dual mono. Именно здесь
    // libaften размещает DRC, а не в syncinfo/compre.
    br.skip(acmod_channels(h->acmod) * 2u);
    m.dynrnge = br.read(1) != 0;
    if (m.dynrnge) br.skip(8);
    if (h->acmod == 0x0) {
        m.dynrng2e = br.read(1) != 0;
        if (m.dynrng2e) br.skip(8);
    }
    // Усечённый буфер — отказ, а не «частичные метаданные».
    if (!br.ok())
        return std::nullopt;
    return m;
}

// ---------------------------------------------------------------------------
// find_ac3_sync
// ---------------------------------------------------------------------------

std::optional<std::size_t>
find_ac3_sync(std::span<const std::uint8_t> data, std::size_t from) noexcept
{
    if (data.size() < 2 || from > data.size() - 2)
        return std::nullopt;
    // memchr is SIMD-accelerated in every libc. Scanning garbage for the
    // 0x0B prefix is an order of magnitude faster than a byte loop; the
    // semantics (first 0x0B77 at or after `from`) are unchanged.
    std::size_t i = from;
    while (i + 1 < data.size()) {
        const auto* p = static_cast<const std::uint8_t*>(
            std::memchr(data.data() + i, (AC3_SYNCWORD >> 8) & 0xFF,
                data.size() - 1 - i));
        if (!p) return std::nullopt;
        i = static_cast<std::size_t>(p - data.data());
        if (data[i + 1] == static_cast<std::uint8_t>(AC3_SYNCWORD & 0xFF)) return i;
        ++i;
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// find_ac3_header_offset
// ---------------------------------------------------------------------------

std::optional<Ac3HeaderLocation>
find_ac3_header(std::span<const std::uint8_t> data, std::size_t from) noexcept
{
    // Two-tier acceptance:
    //  1) strong — second valid header at +frame_size (same fscod), or a
    //     full frame whose CRC1/CRC2 verify (definitive validator);
    //  2) fallback — first parse-valid candidate, returned only when no
    //     strongly-confirmed candidate exists. Keeps a lone valid frame
    //     before damage recoverable (--repair) instead of skipping it.
    std::optional<Ac3HeaderLocation> fallback;
    while (true) {
        const auto pos = find_ac3_sync(data, from);
        if (!pos)
            return fallback;
        if (auto h = parse_ac3_header(data.subspan(*pos))) {
            if (!fallback)
                fallback = Ac3HeaderLocation{ *pos, *h };
            const std::size_t nxt = *pos + h->frame_size;
            if (nxt + AC3_MIN_HEADER_BYTES <= data.size()) {
                const auto h2 = parse_ac3_header(data.subspan(nxt));
                if (h2 && h2->fscod == h->fscod)
                    return Ac3HeaderLocation{ *pos, *h };
            } else {
    // Near-EOF: a full frame still present must pass CRC before strong
    // acceptance; a genuinely truncated frame keeps the lone-frame
    // policy so --repair can recover it.
    if (*pos + h->frame_size <= data.size()) {
        const auto crc = verify_frame_crc(data.subspan(*pos, h->frame_size));
        if (crc.has_value() && *crc)
            return Ac3HeaderLocation{ *pos, *h };
    } else {
        return Ac3HeaderLocation{ *pos, *h };
    }
}
            if (*pos + h->frame_size <= data.size()) {
                const auto crc = verify_frame_crc(
                    data.subspan(*pos, h->frame_size));
                if (crc.has_value() && *crc)
                    return Ac3HeaderLocation{ *pos, *h };
            }
        }
        from = *pos + 2;
    }
}

std::optional<std::size_t>
find_ac3_header_offset(std::span<const std::uint8_t> data,
                       std::size_t from) noexcept
{
    const auto loc = find_ac3_header(data, from);
    return loc ? std::optional<std::size_t>(loc->offset) : std::nullopt;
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
    // The first syncword must itself be a valid header: a random 0x0B77
    // inside audio data must not seed the measurement (VBR 44.1 kHz).
    const auto first_hdr = parse_ac3_header(data.subspan(*first));
    if (!first_hdr)
        return std::nullopt;

    // Ищем следующий синхрослов, пропуская текущий.  Дополнительно
    // требуем, чтобы по найденной позиции был валидный AC3-заголовок
    // — это отсекает ложные срабатывания на случайных 0x0B77 в
    // звуковых данных.
    //
    // Для 48/32 кГц все фреймы одного размера, поэтому расстояние
    // между синхрословами в точности равно размеру фрейма.  Для
    // 44.1 кГц размер принимает одно из двух соседних значений
    // (ATSC A/52, Table 5.18), поэтому расстояние может отличаться
    // от frame_size второго фрейма ровно на одно 16-битное слово.
    std::size_t search_from = *first + 2;
    while (true) {
        const auto second = find_ac3_sync(data, search_from);
        if (!second)
            return std::nullopt;
// 'distance' = measured gap between syncwords (NOT a canonical size):
// on 44.1 kHz it legitimately alternates between two neighbours.
const std::size_t distance = *second - *first;
if (distance >= AC3_MIN_FRAME_BYTES && distance <= AC3_MAX_FRAME_BYTES) {
            const auto hdr = parse_ac3_header(data.subspan(*second));
            if (hdr) {const bool exact = (hdr->frame_size == distance)
                    && (hdr->fscod == first_hdr->fscod);
                // CBR 44.1 kHz alternates two sizes at a CONSTANT bitrate.
                // Requiring equal bitrate kills random-body false positives
                // on VBR streams, where the +-2 rule proves nothing.
                const bool alt44 = (hdr->fscod == 1)
                    && (first_hdr->fscod == 1)
                    && (hdr->bitrate_kbps == first_hdr->bitrate_kbps)
&& (distance == hdr->frame_size + 2u
|| hdr->frame_size == distance + 2u);
                if (exact || alt44)
return static_cast<std::uint32_t>(distance);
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
        default:
        assert(false && "acmod must be 0..7 (masked by caller)");
        return 0; // acmod & 0x07 is 0..7
    }
}

uint32_t
channels_from_acmod_lfe(uint8_t acmod, bool lfeon) noexcept
{
    return acmod_channels(acmod) + (lfeon ? 1u : 0u);
}

std::optional<std::uint32_t>
frame_size_from_codes(std::uint8_t fscod, std::uint8_t frmsizecod) noexcept
{
    if (fscod > 2 || frmsizecod > AC3SYNCER_AC3_FRMSIZECOD_MAX)
        return std::nullopt;
    return static_cast<std::uint32_t>(kFrameSizeWords[fscod][frmsizecod]) * 2u;
}

bool
is_frame_size_for_rate(std::uint32_t sample_rate, std::uint32_t size) noexcept
{
    const std::uint8_t fscod = fscod_from_sample_rate(sample_rate);
    if (fscod > 2)
        return false;
    for (const auto words : kFrameSizeWords[fscod]) {
        if (static_cast<std::uint32_t>(words) * 2u == size)
            return true;
    }
    return false;
}

} // namespace ac3syncer