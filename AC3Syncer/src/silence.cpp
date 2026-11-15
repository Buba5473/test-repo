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
// Результат кэшируется в thread_local: в --repair конфигурация
// фиксирована на весь файл, поэтому энкодер запускается ровно один раз.
// ---------------------------------------------------------------------------

#include "silence.hpp"
#include "ac3.hpp"
#include "mem.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

extern "C" {
#include "aften.h"          // libaften public API
}

namespace ac3syncer {

namespace {

// AC3_MAX_FRAME_BYTES, AC3_SAMPLES_PER_FRAME, AC3_MAX_CHANNELS —
// из ac3.hpp (единый источник истины по ATSC A/52).

// 44.1 кГц использует два чередующихся размера фрейма (ATSC A/52,
// Table 5.18), поэтому кэшируем оба варианта.  Ключ 64-битный —
// поля не пересекаются: sr(16) | br(16) | ch(8).
struct Cache {
    std::array<std::array<std::uint8_t, AC3_MAX_FRAME_BYTES>, 2> frame{};
    std::array<std::size_t, 2> frame_size = {0, 0};
    std::uint64_t key   = 0;
    bool          valid = false;
};

// Один кэш на поток: избегаем синхронизации и гонок.
// ВАЖНО: возвращаемые get_silence_frame() span'ы указывают
// внутрь этого кэша; они инвалидируются при следующем вызове
// с другой конфигурацией.
thread_local Cache g_cache;

// Ищет в кэше фрейм заданного размера (hint == 0 — первый доступный).
// Возвращает пустой span, если подходящего варианта нет.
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

// Нулевые сэмплы — 1536 * 6 = 36 КБ, статически, без динамики.
// Выравнивание по kAlignedMallocAlignment (16 байт) нужно
// для SIMD-путей libaften: MDCT и apply_a52_window ожидают
// выровненные FLOAT-буферы (см. ALIGN16 в common.h и mem.hpp).
thread_local AlignedArray<float> g_zero_samples{
    static_cast<std::size_t>(AC3_SAMPLES_PER_FRAME) * AC3_MAX_CHANNELS};

[[nodiscard]] constexpr std::uint64_t
make_key(std::uint32_t sr, std::uint32_t br, std::uint32_t ch,
         std::uint8_t acmod, bool lfe) noexcept
{
    // Упаковываем без пересечений:
    //   sr (16) | br (16) | ch (8) | acmod (8) | lfe (1)
    return (static_cast<std::uint64_t>(sr)    << 40)
         | (static_cast<std::uint64_t>(br)    << 24)
         | (static_cast<std::uint64_t>(ch)    << 16)
         | (static_cast<std::uint64_t>(acmod) <<  8)
         | (lfe ? 1ull : 0ull);
}

[[nodiscard]] constexpr bool
sample_rate_is_valid(std::uint32_t sr) noexcept
{
    return sr == 48000u || sr == 44100u || sr == 32000u;
}

// Valid CBR bitrates per ATSC A/52, Table 5.4.
[[nodiscard]] constexpr bool
is_valid_cbr_bitrate(std::uint32_t kbps) noexcept
{
    return is_standard_ac3_bitrate(kbps);
}

}  // namespace

std::span<const std::uint8_t>
get_silence_frame(std::uint32_t sample_rate,
                  std::uint32_t bitrate_kbps,
                  std::uint32_t channels,
                  std::uint32_t frame_size_hint,
                  std::optional<std::uint8_t> acmod_hint,
                  std::optional<bool> lfe_hint) noexcept
{
    if (channels == 0 || channels > AC3_MAX_CHANNELS)
        return {};
    if (!sample_rate_is_valid(sample_rate))
        return {};
    if (bitrate_kbps != 0 && !is_valid_cbr_bitrate(bitrate_kbps))
        return {};

    // acmod/lfe hints must be supplied together (both or neither).
    if (acmod_hint.has_value() != lfe_hint.has_value())
        return {};

    int acmod_int = 0;
    int lfe_int   = 0;
    if (acmod_hint.has_value()) {
        acmod_int = static_cast<int>(*acmod_hint);
        lfe_int   = *lfe_hint ? 1 : 0;
        if (acmod_int < 0 || acmod_int > 7)
            return {};
        const std::uint32_t layout_channels =
            channels_from_acmod_lfe(
                static_cast<std::uint8_t>(acmod_int), lfe_int != 0);
        if (layout_channels != channels)
            return {};
    } else {
        if (aften_wav_channels_to_acmod(static_cast<int>(channels), 0xFFFFFFFFu,
                                        &acmod_int, &lfe_int) != 0)
            return {};
    }

    if (!g_zero_samples.ok())
        return {};
    const std::uint64_t key = make_key(
        sample_rate, bitrate_kbps, channels,
        static_cast<std::uint8_t>(acmod_int), lfe_int != 0);
    if (g_cache.valid && g_cache.key == key)
        return pick_cached(g_cache, frame_size_hint);

    AftenContext s;
    aften_set_defaults(&s);
    s.samplerate        = static_cast<int>(sample_rate);
    s.channels          = static_cast<int>(channels);
    s.sample_format     = A52_SAMPLE_FMT_FLT;
    s.system.n_threads  = 1;
    s.verbose           = 0;

    s.acmod             = acmod_int;
    s.lfe               = lfe_int;

    s.params.encoding_mode  = AFTEN_ENC_MODE_CBR;
    s.params.bitrate        = static_cast<int>(bitrate_kbps);
    s.params.dynrng_profile = DYNRNG_PROFILE_NONE;

    if (aften_encode_init(&s) != 0)
        return {};

    // Для 48/32 кГц оба фрейма получатся одного размера; для 44.1 кГц —
    // чередующиеся размеры (ATSC A/52, Table 5.18).  Кодируем два
    // фрейма подряд, чтобы получить оба варианта.
    std::array<std::size_t, 2> sizes = {0, 0};
    for (std::size_t i = 0; i < 2; ++i) {
        const int n = aften_encode_frame(&s, g_cache.frame[i].data(),
                                         g_zero_samples.data());
        if (n <= 0 || static_cast<std::size_t>(n) > AC3_MAX_FRAME_BYTES) {
            aften_encode_close(&s);
            g_cache.valid = false;
            return {};
        }
        sizes[i] = static_cast<std::size_t>(n);
    }
    aften_encode_close(&s);

    g_cache.frame_size = sizes;
    g_cache.key        = key;
    g_cache.valid      = true;

    return pick_cached(g_cache, frame_size_hint);
}

std::string_view libaften_version() noexcept
{
    const char* v = aften_get_version();
    return v ? std::string_view(v) : std::string_view{};
}

std::string_view libaften_float_type_name() noexcept
{
    return (aften_get_float_type() == FLOAT_TYPE_DOUBLE)
        ? std::string_view{"double"}
        : std::string_view{"float"};
}

bool
remap_pcm_channels(std::span<float> interleaved,
                   std::uint32_t channels,
                   std::uint8_t acmod,
                   PcmChannelOrder order) noexcept
{
    if (interleaved.empty() || channels == 0 || channels > AC3_MAX_CHANNELS)
        return false;
    if (acmod > 7)
        return false;
    if (interleaved.size() % channels != 0)
        return false;

    const int ch        = static_cast<int>(channels);
    const int n_samples = static_cast<int>(interleaved.size() / channels);
    if (n_samples <= 0)
        return false;

    switch (order) {
        case PcmChannelOrder::Wav:
            aften_remap_wav_to_a52(interleaved.data(), n_samples, ch,
                                   A52_SAMPLE_FMT_FLT, acmod);
            return true;
        case PcmChannelOrder::Mpeg:
            aften_remap_mpeg_to_a52(interleaved.data(), n_samples, ch,
                                    A52_SAMPLE_FMT_FLT, acmod);
            return true;
    }
    return false;
}

bool
libaften_selftest() noexcept
{
    // 1. Перестановка нулей должна давать нули — базовая проверка,
    //    что libaften корректно собран и remap-функции работают.
    std::array<float, 12> wav_zeros{};
    if (!remap_pcm_channels(std::span<float>(wav_zeros), 6, 7,
                            PcmChannelOrder::Wav))
        return false;
    for (float v : wav_zeros) {
        if (v != 0.0f) return false;
    }
    std::array<float, 12> mpeg_zeros{};
    if (!remap_pcm_channels(std::span<float>(mpeg_zeros), 6, 7,
                            PcmChannelOrder::Mpeg))
        return false;
    for (float v : mpeg_zeros) {
        if (v != 0.0f) return false;
    }

    // 2. Полная проверка энкодера: тихий фрейм 48 кГц / 192 kbps /
    //    2.0 stereo должен иметь размер 768 байт (A/52 Table 5.18:
    //    frmsizecod=20, words=384), а его заголовок должен парситься
    //    нашим собственным парсером. Расчёт: 192000 бит/с / 8 =
    //    24000 байт/с; 48000/1536 = 31.25 фреймов/с; 24000/31.25 =
    //    768 байт/фрейм.
    const auto frame = get_silence_frame(48000, 192, 2, 0, 2, false);
    if (frame.empty())
        return false;
    if (frame.size() != 768u)
        return false;

    const auto parsed = parse_ac3_header(frame);
    if (!parsed)
        return false;
    if (parsed->sample_rate != 48000u)
        return false;
    if (parsed->bitrate_kbps != 192u)
        return false;
    if (parsed->frame_size != frame.size())
        return false;

    return true;
}

}  // namespace ac3syncer
