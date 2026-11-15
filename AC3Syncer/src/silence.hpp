// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// silence.hpp — «тихие» AC3-фреймы для режима --repair.
//
// Фрейм генерируется libaften (статически вкомпилирован, см.
// third_party/libaften) и кэшируется per-thread. Поддерживаются все
// валидные конфигурации AC-3: 48/44.1/32 кГц, 1..6 каналов, любой
// стандартный битрейт из a52_bitratetab[19].
// ---------------------------------------------------------------------------

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace ac3syncer {

// Возвращает корректный «тихий» AC3-фрейм для заданной конфигурации
// потока. Первый вызов для данной конфигурации запускает libaften-энкодер;
// повторные — возвращают закэшированный буфер.
//
// ВРЕМЯ ЖИЗНИ SPAN: возвращённый span указывает на thread_local
// кэш и действителен до следующего вызова get_silence_frame()
// с другой конфигурацией (или до завершения потока). Вызывающий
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
// В этом случае вызывающий код должен отбросить повреждённый фрейм с
// ресинхронизацией по следующему синхрослову.
//
// Для 44.1 кГц размер AC-3 фрейма чередуется между двумя соседними
// значениями (ATSC A/52, Table 5.18).  Параметр frame_size_hint
// задаёт ожидаемый размер; кэш хранит оба варианта и возвращает
// подходящий.  При frame_size_hint == 0 возвращается первый
// доступный вариант.
[[nodiscard]] std::span<const std::uint8_t>
get_silence_frame(std::uint32_t sample_rate,
                  std::uint32_t bitrate_kbps,
                  std::uint32_t channels,
                  std::uint32_t frame_size_hint = 0,
                  std::optional<std::uint8_t> acmod_hint = std::nullopt,
                  std::optional<bool> lfe_hint = std::nullopt) noexcept;

// Возвращает версию libaften (например "0.0.8") или пустую
// строку, если libaften её не сообщил. Используется в --version
// для диагностики.
[[nodiscard]] std::string_view libaften_version() noexcept;
// Возвращает имя типа с плавающей точкой, с которым собран
// libaften: "float" или "double". Входной формат silence-фреймов
// всегда A52_SAMPLE_FMT_FLT (float), независимо от внутренней
// точности; функция носит информационный характер (--version).
[[nodiscard]] std::string_view libaften_float_type_name() noexcept;

// Порядок каналов во входном interleaved PCM-буфере.
//
// Используется в remap_pcm_channels(), в --encode (encode.cpp)
// и в libaften_selftest().
enum class PcmChannelOrder : std::uint8_t { Wav, Mpeg };

// Переупорядочивает interleaved PCM-буфер из заданного порядка в A/52.
// Реэкспорт aften_remap_wav_to_a52/aften_remap_mpeg_to_a52.
//
// Используется в --encode (encode.cpp) для перестановки каналов
// WAV→A/52 и в libaften_selftest() как проверка целостности.
[[nodiscard]] bool
remap_pcm_channels(std::span<float> interleaved,
                   std::uint32_t channels,
                   std::uint8_t acmod,
                   PcmChannelOrder order) noexcept;

// Проверка целостности libaften: (1) ремап нулевого 5.1-буфера
// должен вернуть нули; (2) кодирование тихого стерео-фрейма должно
// дать корректный AC-3 размер (768 байт при 48 кГц / 192 kbps) и
// парсящийся заголовок. Вызывается из --version (main.cpp).
[[nodiscard]] bool libaften_selftest() noexcept;

}  // namespace ac3syncer
