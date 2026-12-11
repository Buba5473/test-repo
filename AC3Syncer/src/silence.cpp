// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// silence.cpp — динамическая генерация «тихих» AC3-фреймов.
//
// Фрейм генерируется libaften: 1536 нулевых сэмплов на нужное число
// каналов, CBR-режим с заданным битрейтом. libaften сам строит
// корректный заголовок AC-3 и считает CRC1/CRC2.
//
// Результат кэшируется в thread_local LRU (слотов по числу битрейтов A/52): в CBR-потоке
// энкодер запускается один раз, в VBR — по разу на конфигурацию.
// ---------------------------------------------------------------------------

#include "silence.hpp"
#include "ac3.hpp"
#include "crc.hpp"
#include "mem.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

#include <cstring>
extern "C" {
#include "aften.h"          // libaften public API
}

namespace ac3syncer {

namespace {

// Ключ кэша: конфигурация потока плюс метаданные, влияющие на байты
// фрейма. Структура вместо битовой упаковки: поля A/52 не помещаются
// в свободные биты 64-битного ключа, а упаковка молча теряла бы их.
struct CacheKey {
std::uint32_t sr    = 0;
std::uint32_t br    = 0;
std::uint8_t  ch    = 0;
std::uint8_t  acmod = 0;
std::uint8_t  bsmod = 0;
bool          lfe   = false;
Ac3Metadata   meta{};
[[nodiscard]] bool operator==(const CacheKey&) const noexcept = default;
};

// AC3_MAX_FRAME_BYTES, AC3_SAMPLES_PER_FRAME, AC3_MAX_CHANNELS —
// из ac3.hpp (единый источник истины по ATSC A/52).
// 44.1 кГц использует два возможных размера (Table 5.18),
// поэтому каждый слот хранит оба варианта.
struct Cache {
std::array<std::array<std::uint8_t, AC3_MAX_FRAME_BYTES>, 2> frame{};
std::array<std::size_t, 2> frame_size = {0, 0};
CacheKey key{};
bool     valid = false;
};

// LRU вместо единственного слота: в VBR-потоке битрейт меняется
// покадрово, и один слот перезапускал бы энкодер на каждый битый фрейм.
// Слотов ровно по числу стандартных битрейтов A/52: VBR-поток
// меняет битрейт покадрово, и 4 слота перезапускали бы энкодер
// на каждый битый кадр. Ключ кэша выводится из kAc3Bitrates.
inline constexpr std::size_t kCacheSlots = kAc3Bitrates.size();
// CLI-only: single caller thread. TLS keeps the span lifetime contract simple
// and contention-free; a shared cache would require shared_ptr/copy-out API.
thread_local std::array<Cache, kCacheSlots> g_cache{};
thread_local std::array<std::uint64_t, kCacheSlots> g_cache_age{};
thread_local std::uint64_t g_cache_tick = 0;

[[nodiscard]] Cache* find_cached(const CacheKey& key) noexcept
{
for (std::size_t i = 0; i < kCacheSlots; ++i) {
if (g_cache[i].valid && g_cache[i].key == key) {
g_cache_age[i] = ++g_cache_tick;
return &g_cache[i];
}
}
return nullptr;
}

// Выбирает жертву LRU, но НЕ портит её содержимое: ключ, размеры и флаг
// valid перезаписываются вызывающим только после успешной генерации.
// Иначе неудачная конфигурация вытесняла бы рабочий шаблон, а простое
// "сохранить valid" отдало бы чужие байты под старым размером.
[[nodiscard]] Cache& acquire_slot() noexcept
{
    std::size_t pick = 0;
    for (std::size_t i = 0; i < kCacheSlots; ++i) {
        if (!g_cache[i].valid) { pick = i; break; }
        if (g_cache_age[i] < g_cache_age[pick]) pick = i;
    }
    g_cache_age[pick] = ++g_cache_tick;
    return g_cache[pick];
}

// Ищет в кэше фрейм заданного размера (hint == 0 — первый доступный).
[[nodiscard]] std::span<const std::uint8_t>
pick_cached(const Cache& c, std::uint32_t hint) noexcept
{
for (std::size_t i = 0; i < 2; ++i) {
const auto sz = c.frame_size[i];
if (sz == 0)
continue;
if (hint == 0 || sz == hint)
return {c.frame[i].data(), sz};
}
return {};
}

// Нулевые сэмплы: 1536 * 6 = 36 КБ на поток, выделяются один раз.
// Выравнивание требуется SIMD-путям libaften (MDCT, apply_a52_window).
thread_local AlignedArray<float> g_zero_samples{
static_cast<std::size_t>(AC3_SAMPLES_PER_FRAME) * AC3_MAX_CHANNELS};
}  // namespace

std::span<const std::uint8_t>
get_silence_frame(std::uint32_t sample_rate,
                  std::uint32_t bitrate_kbps,
                  std::uint32_t channels,
                  std::uint32_t frame_size_hint,
                  std::optional<std::uint8_t> acmod_hint,
                  std::optional<bool> lfe_hint,
                  const Ac3Metadata& meta,
                  std::uint8_t bsmod) noexcept
{
if (channels == 0 || channels > AC3_MAX_CHANNELS)
return {};
if (!is_supported_ac3_rate(sample_rate))
return {};
if (bitrate_kbps != 0 && !is_standard_ac3_bitrate(bitrate_kbps))
return {};
if (acmod_hint.has_value() != lfe_hint.has_value())
return {};

int acmod_int = 0;
int lfe_int   = 0;
if (acmod_hint.has_value()) {
acmod_int = static_cast<int>(*acmod_hint);
lfe_int   = *lfe_hint ? 1 : 0;
if (acmod_int < 0 || acmod_int > 7)
return {};
if (channels_from_acmod_lfe(static_cast<std::uint8_t>(acmod_int),
lfe_int != 0) != channels)
return {};
} else {
if (aften_wav_channels_to_acmod(static_cast<int>(channels), 0xFFFFFFFFu,
&acmod_int, &lfe_int) != 0)
return {};
}
if (!g_zero_samples.ok())
return {};

// Нормализация до доменных значений A/52 — до построения ключа,
// чтобы эквивалентные запросы попадали в один слот.
Ac3Metadata m = meta;
if (m.dialnorm  < 1 || m.dialnorm  > 31) m.dialnorm  = 31;
if (m.dialnorm2 < 1 || m.dialnorm2 > 31) m.dialnorm2 = 31;
m.bsid = (m.bsid == 6) ? 6 : 8;
if (m.xbsi1e || m.xbsi2e) m.bsid = 6;
// Составное присваивание uint8_t &= unsigned даёт неявное
// сужение; явный cast держит -Wconversion молчащим.
m.cmixlev   = static_cast<std::uint8_t>(m.cmixlev   & 0x03u);
m.surmixlev = static_cast<std::uint8_t>(m.surmixlev & 0x03u);
m.dsurmod   = static_cast<std::uint8_t>(m.dsurmod   & 0x03u);
if (acmod_int != A52_ACMOD_STEREO) m.dsurmod = 0;

    // Нормализация нерелевантных полей: энкодер их не пишет, а в ключе
    // кэша они иначе плодили бы эквивалентные, но разные слоты LRU.
    m.dmixmod      = static_cast<std::uint8_t>(m.dmixmod      & 0x03u);
    m.dsurexmod    = static_cast<std::uint8_t>(m.dsurexmod    & 0x03u);
    m.dheadphonmod = static_cast<std::uint8_t>(m.dheadphonmod & 0x03u);
    m.adconvtyp    = static_cast<std::uint8_t>(m.adconvtyp    & 0x01u);
    m.ltrtcmixlev  = static_cast<std::uint8_t>(m.ltrtcmixlev  & 0x07u);
    m.ltrtsmixlev  = static_cast<std::uint8_t>(m.ltrtsmixlev  & 0x07u);
    m.lorocmixlev  = static_cast<std::uint8_t>(m.lorocmixlev  & 0x07u);
    m.lorosmixlev  = static_cast<std::uint8_t>(m.lorosmixlev  & 0x07u);
    if (!m.xbsi1e) {
        m.dmixmod = 0;
        m.ltrtcmixlev = m.ltrtsmixlev = m.lorocmixlev = m.lorosmixlev = 4;
    }
    if (!m.xbsi2e) { m.dsurexmod = 0; m.dheadphonmod = 0; m.adconvtyp = 0; }
    // langcod / audio production info: маска до ширины полей A/52 и
    // обнуление выключенных полей, чтобы эквивалентные запросы попадали
    // в один слот LRU.
    m.mixlevel  = static_cast<std::uint8_t>(m.mixlevel  & 0x1Fu);
    m.roomtyp   = static_cast<std::uint8_t>(m.roomtyp   & 0x03u);
    m.mixlevel2 = static_cast<std::uint8_t>(m.mixlevel2 & 0x1Fu);
    m.roomtyp2  = static_cast<std::uint8_t>(m.roomtyp2  & 0x03u);
    if (!m.langcode)  m.langcod  = 0;
    if (!m.audprodie) { m.mixlevel = 0; m.roomtyp = 0; }
    if (acmod_int != A52_ACMOD_DUAL_MONO) {
        m.dialnorm2  = m.dialnorm;
        m.langcode2  = false; m.langcod2   = 0;
        m.audprodie2 = false; m.mixlevel2  = 0; m.roomtyp2 = 0;
    } else {
        if (!m.langcode2)  m.langcod2 = 0;
        if (!m.audprodie2) { m.mixlevel2 = 0; m.roomtyp2 = 0; }
    }
    const auto mf = acmod_mixlev_fields(
        static_cast<std::uint8_t>(acmod_int));
if (!mf.cmixlev)   m.cmixlev   = 0;
if (!mf.surmixlev) m.surmixlev = 0;
    // Тишина пишется без DRC-слова; флаги наличия не должны плодить
// эквивалентные слоты кэша (включая вторую программу dual mono).
m.compre = m.compre2 = m.dynrnge = m.dynrng2e = false;
CacheKey key{};
key.sr    = sample_rate;
key.br    = bitrate_kbps;
key.ch    = static_cast<std::uint8_t>(channels);
key.acmod = static_cast<std::uint8_t>(acmod_int);
key.bsmod = static_cast<std::uint8_t>(bsmod & 0x07u);
key.lfe   = lfe_int != 0;
key.meta  = m;

if (Cache* hit = find_cached(key))
return pick_cached(*hit, frame_size_hint);

Cache& slot = acquire_slot();
    // Генерация идёт в scratch: жертва LRU остаётся валидной,
    // пока новый шаблон не собран целиком.
    thread_local Cache build{};

AftenContext s{};
aften_set_defaults(&s);
s.samplerate        = static_cast<int>(sample_rate);
s.channels          = static_cast<int>(channels);
s.sample_format     = A52_SAMPLE_FMT_FLT;
s.system.n_threads  = 1;
s.verbose           = 0;
s.acmod             = acmod_int;
s.lfe               = lfe_int;
s.bsmod             = static_cast<int>(key.bsmod);
s.meta.dialnorm     = static_cast<int>(m.dialnorm);
    s.meta.dialnorm2    = static_cast<int>(m.dialnorm2);
    s.meta.copyrightb   = m.copyrightb ? 1 : 0;
    s.meta.origbs       = m.origbs ? 1 : 0;
    s.meta.langcode   = m.langcode ? 1 : 0;
    s.meta.langcod    = static_cast<int>(m.langcod);
    s.meta.audprodie  = m.audprodie ? 1 : 0;
    s.meta.mixlevel   = static_cast<int>(m.mixlevel);
    s.meta.roomtyp    = static_cast<int>(m.roomtyp);
    s.meta.langcode2  = m.langcode2 ? 1 : 0;
    s.meta.langcod2   = static_cast<int>(m.langcod2);
    s.meta.audprodie2 = m.audprodie2 ? 1 : 0;
    s.meta.mixlevel2  = static_cast<int>(m.mixlevel2);
    s.meta.roomtyp2   = static_cast<int>(m.roomtyp2);
    s.meta.bsid         = static_cast<int>(m.bsid);
    s.meta.dsurmod      = static_cast<int>(m.dsurmod);
    s.meta.cmixlev      = static_cast<int>(m.cmixlev);
    s.meta.surmixlev    = static_cast<int>(m.surmixlev);
    // bsid 6 источника сохраняется вместе с полезной нагрузкой xbsi:
    // флаги переключают синтаксис, значения — семантику даунмикса.
    s.meta.xbsi1e       = m.xbsi1e ? 1 : 0;
    s.meta.xbsi2e       = m.xbsi2e ? 1 : 0;
    s.meta.dmixmod      = static_cast<int>(m.dmixmod);
    s.meta.ltrtcmixlev  = static_cast<int>(m.ltrtcmixlev);
    s.meta.ltrtsmixlev  = static_cast<int>(m.ltrtsmixlev);
    s.meta.lorocmixlev  = static_cast<int>(m.lorocmixlev);
    s.meta.lorosmixlev  = static_cast<int>(m.lorosmixlev);
    s.meta.dsurexmod    = static_cast<int>(m.dsurexmod);
    s.meta.dheadphonmod = static_cast<int>(m.dheadphonmod);
    s.meta.adconvtyp    = static_cast<int>(m.adconvtyp);
s.params.encoding_mode  = AFTEN_ENC_MODE_CBR;
s.params.bitrate        = static_cast<int>(bitrate_kbps);
s.params.dynrng_profile = DYNRNG_PROFILE_NONE;

if (aften_encode_init(&s) != 0) {
aften_encode_close(&s);
return {};
}

// Первые кадры после инициализации — прогрев (нулевая история MDCT).
// Для 44.1 кГц ловим оба возможных размера.
constexpr std::size_t kWarmup = 2;
constexpr std::size_t kMaxEncode = 512;
std::array<std::uint8_t, AC3_MAX_FRAME_BYTES> scratch{};
std::array<std::size_t, 2> sizes = {0, 0};
std::size_t kept = 0;
const bool need_both_sizes = (sample_rate == 44100);
    // 48/32 kHz have a single CBR frame size: encoding a second identical
    // template costs an extra frame and buys nothing.
    const std::size_t want_sizes = need_both_sizes ? 2u : 1u;
    for (std::size_t i = 0; i < kMaxEncode && kept < want_sizes; ++i) {
const int n = aften_encode_frame(&s, scratch.data(), g_zero_samples.data());
if (n <= 0 || static_cast<std::size_t>(n) > AC3_MAX_FRAME_BYTES) {
aften_encode_close(&s);
return {};
}
if (i < kWarmup)
continue;
const std::size_t sz = static_cast<std::size_t>(n);
if (kept == 0) {
std::memcpy(build.frame[0].data(), scratch.data(), sz);
sizes[0] = sz;
kept = 1;
} else if (!need_both_sizes || sz != sizes[0]) {
std::memcpy(build.frame[1].data(), scratch.data(), sz);
sizes[1] = sz;
kept = 2;
}
}
aften_encode_close(&s);
if (kept < want_sizes) {
return {};
}
    
    // Publish only CRC-clean templates (verify once at generation; the
    // converter copies bytes verbatim, so per-write re-checks are redundant).
    for (std::size_t i = 0; i < kept; ++i) {
        const auto crc = verify_frame_crc(std::span<const std::uint8_t>(
            build.frame[i].data(), sizes[i]));
        if (!crc.has_value() || !*crc)
            return {};
    }
build.frame_size = sizes;
    build.key        = key;
    build.valid      = true;
    slot = build;              // коммит только при успешной генерации
    return pick_cached(slot, frame_size_hint);
}

std::string_view libaften_version() noexcept
{
    const char* v = aften_get_version();
    return v ? std::string_view(v) : std::string_view{};
}

std::string
libaften_simd_summary()
{
    AftenContext s{};
    aften_set_defaults(&s);
    const auto& a = s.system.available_simd_instructions;
    std::string out;
    const auto add = [&](const char* name, int on) {
        if (!on) return;
        if (!out.empty()) out += ' ';
        out += name;
    };
    add("mmx",   a.mmx);
    add("sse",   a.sse);
    add("sse2",  a.sse2);
    add("sse3",  a.sse3);
    add("ssse3", a.ssse3);
    add("avx",   a.avx);
    add("fma",   a.fma);
    if (out.empty()) out = "none (portable)";
    return out;
}

std::string_view libaften_float_type_name() noexcept
{
    return (aften_get_float_type() == FLOAT_TYPE_DOUBLE)
        ? std::string_view{"double"}
        : std::string_view{"float"};
}

bool
remap_pcm_channels_raw(void* samples,
                       std::uint32_t n_samples,
                       std::uint32_t channels,
                       std::uint8_t acmod,
                       PcmChannelOrder order,
                       PcmSampleFormat format) noexcept
{
    if (!samples || n_samples == 0 || channels == 0 || channels > AC3_MAX_CHANNELS)
        return false;
    if (acmod > 7)
        return false;

    const int ch = static_cast<int>(channels);
    const int n  = static_cast<int>(n_samples);
    const int fmt = [format]() {
        switch (format) {
            case PcmSampleFormat::U8:  return A52_SAMPLE_FMT_U8;
            case PcmSampleFormat::S16: return A52_SAMPLE_FMT_S16;
            case PcmSampleFormat::S20: return A52_SAMPLE_FMT_S20;
            case PcmSampleFormat::S24: return A52_SAMPLE_FMT_S24;
            case PcmSampleFormat::S32: return A52_SAMPLE_FMT_S32;
            case PcmSampleFormat::F32: return A52_SAMPLE_FMT_FLT;
            case PcmSampleFormat::F64: return A52_SAMPLE_FMT_DBL;
        }
        return A52_SAMPLE_FMT_FLT;
    }();

    switch (order) {
        case PcmChannelOrder::Wav:
            aften_remap_wav_to_a52(samples, n, ch,
                                   static_cast<A52SampleFormat>(fmt), acmod);
            return true;
        case PcmChannelOrder::Mpeg:
            aften_remap_mpeg_to_a52(samples, n, ch,
                                    static_cast<A52SampleFormat>(fmt), acmod);
            return true;
    }
    return false;
}

bool
remap_pcm_channels(std::span<float> interleaved,
                   std::uint32_t channels,
                   std::uint8_t acmod,
                   PcmChannelOrder order) noexcept
{
    if (interleaved.empty() || channels == 0)
        return false;
    if (interleaved.size() % channels != 0)
        return false;
    return remap_pcm_channels_raw(
        interleaved.data(),
        static_cast<std::uint32_t>(interleaved.size() / channels),
        channels, acmod, order, PcmSampleFormat::F32);
}



}  // namespace ac3syncer