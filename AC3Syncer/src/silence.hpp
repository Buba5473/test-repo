// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// silence.hpp — «тихие» AC3-фреймы для режима --repair.
//
// Фрейм генерируется libaften (статически вкомпилирован, см.
// third_party/libaften) и кэшируется per-thread. Поддерживаются все
// валидные конфигурации AC-3: 48/44.1/32 кГц, 1..6 каналов, любой
// стандартный битрейт из kAc3Bitrates (cli_tables.h).
// ---------------------------------------------------------------------------

#pragma once

#include <cstdint>
#include "ac3.hpp"
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace ac3syncer {

// Возвращает корректный «тихий» AC3-фрейм для заданной конфигурации
// потока. Первый вызов для данной конфигурации запускает libaften-энкодер;
// повторные — возвращают закэшированный буфер.
//
// ВРЕМЯ ЖИЗНИ SPAN: возвращённый span указывает на thread_local
// кэш и действителен, пока конфигурация не вытеснена из LRU
// (слотов по числу стандартных битрейтов A/52) или пока жив поток. Вызывающий
// код ДОЛЖЕН скопировать данные в собственный буфер, если
// собирается хранить их дольше одного вызова. converter.cpp
// соблюдает этот контракт (std::copy в локальный frame).
//
// Возвращает пустой span, если:
//   * конфигурация невалидна (channels вне 1..6, неизвестная sample_rate);
//   * libaften не смог инициализироваться или закодировать фрейм.
//
// acmod_hint и lfe_hint позволяют явно задать раскладку каналов
// (AC-3 acmod + LFE-флаг), определённую из заголовка исходного
// потока: для dual mono (2ch), 2/1 (3ch) и других не-дефолтных
// конфигураций aften_wav_channels_to_acmod() даёт неверный acmod.
// Оба параметра должны быть либо оба заданы, либо оба — std::nullopt.
//
// Для 44.1 кГц размер AC-3 фрейма принимает одно из двух значений между двумя соседними
// значениями (ATSC A/52, Table 5.18).  Параметр frame_size_hint
// задаёт ожидаемый размер; кэш хранит оба варианта и возвращает
// подходящий.  При frame_size_hint == 0 возвращается первый
// доступный вариант.
// meta и bsmod наследуются от исходного фрейма: без них замена
// меняла бы dialnorm/bsmod/bsid и слышалась как скачок уровня.
// Значения по умолчанию воспроизводят прежнее поведение (dialnorm 31,
// bsmod 0, bsid 8), поэтому существующие вызовы остаются корректными.
[[nodiscard]] std::span<const std::uint8_t>
get_silence_frame(std::uint32_t sample_rate,
                  std::uint32_t bitrate_kbps,
                  std::uint32_t channels,
                  std::uint32_t frame_size_hint = 0,
                  std::optional<std::uint8_t> acmod_hint = std::nullopt,
                  std::optional<bool> lfe_hint = std::nullopt,
                  const Ac3Metadata& meta = Ac3Metadata{},
                  std::uint8_t bsmod = 0) noexcept;

// Возвращает версию libaften (например "0.0.8") или пустую
// строку, если libaften её не сообщил. Используется в --version
// для диагностики.
[[nodiscard]] std::string_view libaften_version() noexcept;
// Возвращает имя типа с плавающей точкой, с которым собран
// libaften: "float" или "double". Входной формат silence-фреймов
// всегда A52_SAMPLE_FMT_FLT (float), независимо от внутренней
// точности; функция носит информационный характер (--version).
[[nodiscard]] std::string_view libaften_float_type_name() noexcept;
// Перечисляет наборы инструкций, обнаруженные libaften на этом CPU.
[[nodiscard]] std::string libaften_simd_summary();

// Порядок каналов во входном interleaved PCM-буфере.
//
// Используется в remap_pcm_channels_raw() (и её F32-обёртке
// remap_pcm_channels), в --encode (encode.cpp) и в --selftest.
enum class PcmChannelOrder : std::uint8_t { Wav, Mpeg };

// Формат сэмплов во входном буфере. Соответствует A52SampleFormat;
// S20/S24 используют 32-битные контейнеры, как и в libaften.
enum class PcmSampleFormat : std::uint8_t { U8, S16, S20, S24, S32, F32, F64 };

// Формат-agnostic ремап: единая реализация для всех форматов.
// float-версия ниже — тонкая обёртка над ней (без дублирования).
// samples указывает на interleaved буфер из n_samples * channels сэмплов.
[[nodiscard]] bool
remap_pcm_channels_raw(void* samples,
                       std::uint32_t n_samples,
                       std::uint32_t channels,
                       std::uint8_t acmod,
                       PcmChannelOrder order,
                       PcmSampleFormat format) noexcept;

// Переупорядочивает interleaved PCM-буфер из заданного порядка в A/52.
// Реэкспорт aften_remap_wav_to_a52/aften_remap_mpeg_to_a52.
//
// Convenience-обёртка над remap_pcm_channels_raw() для F32-буфера.
// Продакшен-путь --encode (encode.cpp) вызывает raw-версию напрямую:
// формат буфера там выбирается в рантайме (F32/F64 вслед за FLOAT
// libaften), поэтому span<float> не подходит. Обёртка вызывается из
// --selftest (check_remap) и сохранена как публичный API для внешних
// вызывающих с float-буфером.
[[nodiscard]] bool
remap_pcm_channels(std::span<float> interleaved,
                   std::uint32_t channels,
                   std::uint8_t acmod,
                   PcmChannelOrder order) noexcept;

// Регрессионные проверки этого модуля — в src/selftest.cpp (--selftest).

}  // namespace ac3syncer