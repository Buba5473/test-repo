# 🎛️ af10 / libaften — форк Aften A/52

🇷🇺 **Русский** · [🇬🇧 English](#-af10--libaften-aften-fork-english)

Форк **Aften 0.0.8** (A/52 audio encoder) в составе **AC3Syncer 2.1.1**.
Библиотека используется движком AC3Syncer (`--encode`, генерация тишины в
`--repair`) и собирается как самостоятельный консольный энкодер **`af10`**.

- Лицензия: **LGPL-2.1-or-later** (`COPYING`), MDCT — **BSD-3-Clause** (производное от libvorbis).
- Оригинал: Copyright © 2006–2007 Justin Ruggles, © 2005–2007 Prakash Punnoor.
- Изменения форка: Copyright © 2024 AC3Syncer contributors.

## 📑 Содержание

- [Что это](#-что-это)
- [Быстрый старт](#-быстрый-старт)
- [CLI af10](#-cli-af10)
- [Отличия af10 от AC3Syncer --encode](#-отличия-af10-от-ac3syncer---encode)
- [Библиотечный API](#-библиотечный-api)
- [Параметры и метаданные](#-параметры-и-метаданные)
- [Сборка и конфигурация](#-сборка-и-конфигурация)
- [Архитектура](#-архитектура)
- [Изменения относительно Aften 0.0.8](#-изменения-относительно-aften-008)
- [Верификация](#-верификация)
- [Ограничения](#-ограничения)
- [Маркеры расширяемости](#-маркеры-расширяемости)
- [Лицензии и LGPL §6](#-лицензии-и-lgpl-6)

## 🧩 Что это

Два артефакта из одного исходного дерева:

| Артефакт | Что это | Зависимости |
|---|---|---|
| `libaften.a` | статическая библиотека A/52-энкодера + PCM/WAV-ридер | C99, pthreads **или** Win32 threads |
| `af10` | самостоятельный CLI-энкодер (`af10.c`) | только `libaften` — **без C++ и без модулей AC3Syncer** |

`af10` — референсный фронтенд: он доказывает, что форк самодостаточен и
перелинковываем (LGPL-2.1 §6). Полноценный конвейер с UTF-8-путями, атомарной
записью, i18n и комбо-режимом живёт в `src/encode.cpp` (`AC3Syncer --encode`).

Общие таблицы имён (`cli_tables.h`) исключают расхождение поверхностей C и C++:

```
third_party/libaften/cli_tables.h
        ├── src/pcm_format.hpp              → kRawFormats     (CLI AC3Syncer)
        ├── src/encode.hpp                  → kDrcProfiles, kMaxSegmentMs
        ├── src/ac3.hpp                     → kAc3Bitrates, AC3_SYNCWORD
        ├── third_party/libaften/a52.h      → объявление a52_bitratetab
        ├── third_party/libaften/a52enc.c   → a52_bitratetab, syncword кадра
        ├── third_party/libaften/bitalloc.c → границы frmsizetab
        └── third_party/libaften/af10.c     → raw/DRC-имена, --skip/--limit-ms
```

Коды в списках — значения `PcmSampleFormat` / `DynRngProfile`;
`src/encode.cpp` сверяет их `static_assert`'ами на этапе компиляции.
Из того же файла выводятся производные константы A/52:
`AC3SYNCER_AC3_BITRATE_COUNT`, `…_FRMSIZECOD_COUNT` / `…_FRMSIZECOD_MAX`,
`AC3SYNCER_AC3_SYNCWORD`, `AC3SYNCER_MAX_SEGMENT_MS`. Таблицы размеров
кадра дополнительно кросс-сверяются `--selftest` через
`a52_frame_size_bits()`.

## 🚀 Быстрый старт

### Сборка через CMake

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DAC3SYNCER_BUILD_AF10=ON
cmake --build build --target af10 -j
```

Результат: `build/af10` (`build/af10.exe` на Windows).

> Цель `af10` — чистый C. С `-DAC3SYNCER_BUILD_MAIN=OFF` корневой CMake
> включает только язык C, и C++-компилятор не требуется вовсе.

```bash
cmake -S . -B b10 -DAC3SYNCER_BUILD_MAIN=OFF -DAC3SYNCER_BUILD_AF10=ON
cmake --build b10 --target af10 -j
```

### Сборка в MSYS2 UCRT64 (статическая поставка)

```bash
./build_ucrt64.sh --af10          # AC3Syncer + af10 → dist/
./build_ucrt64.sh --af10-only     # только af10 (быстрее)
./build_ucrt64.sh --af10 --arch x86-64-v2 --no-lto
```

Скрипт проверяет статичность обоих бинарников через `ntldd` и копирует их в `dist/`.

### Кодирование

```bash
af10 --bitrate 448 --threads 4 in.wav out.ac3
af10 -q 300 --drc film-standard in.wav out.ac3
af10 --raw-format s24le --raw-channels 6 --raw-rate 48000 in.pcm out.ac3
cat in.wav | af10 - out.ac3
```

## ⌨️ CLI af10

```
af10 [options] <input.wav|-> <output.ac3>
```

Вход — WAV (автоопределение) или сырой PCM; `-` читает stdin.
Выход — elementary stream AC-3. `--` завершает разбор опций.

### Режим битрейта

| Опция | Диапазон | По умолчанию | Описание |
|---|---|---|---|
| `-b`, `--bitrate <kbps>` | 0, 32…640 (стандартные AC-3) | `0` | CBR; `0` = авто по числу каналов |
| `--vbr` / `--cbr` | — | `--cbr` | Режим кодирования |
| `-q`, `--quality <n>` | 0…1023 | `240` | Целевое качество VBR; **подразумевает `--vbr`** |
| `--bwcode <n>` | −2…60 | `−1` | −1 адаптивный, −2 переменный по кадрам, 0…60 фиксированный |
| `--min-bwcode` / `--max-bwcode <n>` | 0…60 | `0` / `60` | Границы для `--bwcode -2` |

Стандартные битрейты AC-3 (19 значений): 32, 40, 48, 56, 64, 80, 96, 112, 128,
160, 192, 224, 256, 320, 384, 448, 512, 576, 640 кбит/с.

Автобитрейт CBR (`bitrate=0`) по числу полнополосных каналов (`channels − lfe`):
1→96, 2→192, 3→256, 4→384, 5→448 кбит/с. То есть 5.1 (6 каналов с LFE) → 448.

### Фильтры

| Опция | Диапазон | По умолчанию | Описание |
|---|---|---|---|
| `--dc-filter` | — | выкл. | DC-блокер: однополюсный ФВЧ 3 Гц |
| `--bw-filter` | — | выкл. | Bandwidth low-pass |
| `--bw-filter-fir <n>` | 0, 3…4096 | `0` | Линейно-фазный FIR (Hamming) вместо Butterworth; подразумевает `--bw-filter` |
| `--bw-filter-order <1\|2>` | 1, 2 | `2` | 1 = истинный первый порядок (−20 дБ/дек), 2 = каскадный второй (−40 дБ/дек) |
| `--bw-filter-df <1\|2>` | 1, 2 | `2` | Direct Form биквада: DF-I / DF-II |
| `--lfe-filter` | — | выкл. | LFE low-pass 120 Гц (требует LFE-канал) |
| `--block-switching` | — | выкл. | Адаптивное переключение блоков по транзиентам |
| `--hum-filter <Hz>` | 0, 20…500 | `0` | Режекторный фильтр сетевого фона |
| `--hum-width <Hz>` | 0, 2…1000 | `0` (=8 Гц) | Ширина режектора −3 дБ; требует `--hum-filter` |

Частота среза bandwidth-фильтра выводится из кода полосы:
`cutoff = ((bwcode × 3 + 73) × rate) / 512`; если результат < 4000 Гц,
фильтр отключается автоматически.

### Качество и скорость

| Опция | Описание |
|---|---|
| `--bitalloc-fast` | Быстрое, менее точное распределение бит |
| `--expstr-fast` | Фиксированная стратегия экспонент (быстрее, ниже качество) |
| `--expstr-best` | Максимально точные экспоненты: все блоки D15 (set 0). Несовместим с `--expstr-fast`; LFE всегда set 1 |
| `--no-rematrixing` | Отключить стерео-рематриксинг |
| `-t`, `--threads <n>` | 0…32; `0` = автоопределение числа CPU |
| `--no-simd` | Отключить runtime SIMD-диспетчеризацию (портативные кернелы) |

### Вход и метаданные

| Опция | Диапазон | По умолчанию | Описание |
|---|---|---|---|
| `--raw-format <fmt>` | см. ниже | `s16le` | Формат сырого PCM (игнорируется для WAV) |
| `--raw-channels <n>` | 1…6 | `2` | Каналов в сыром PCM |
| `--raw-rate <Hz>` | 32000, 44100, 48000 | `48000` | Частота сырого PCM |
| `--raw-order <wav\|mpeg>` | — | `wav` | Порядок каналов сырого PCM |
| `--skip-ms <n>` | 0…2147483647 | `0` | Начать с этой позиции PCM |
| `--limit-ms <n>` | 0…2147483647 | `0` | Кодировать не более N мс PCM |
| `--drc <profile>` | см. ниже | `none` | Профиль DRC |
| `--dialnorm <n>` | 1…31 | `31` | Нормализация диалога |
| `--bsmod <n>` | 0…7 | `0` | Bit stream mode |
| `--bsid <6\|8>` | 6, 8 | `8` | 6 = alternate bit stream syntax |

**Форматы PCM:** `u8`, `s16le`, `s16be`, `s20le`, `s20be`, `s24le`, `s24be`,
`s32le`, `s32be`, `f32le`, `f32be`, `f64le`, `f64be`.
`s20`/`s24` — упакованные 3 байта на сэмпл (как в WAV), в памяти
разворачиваются в `int32`.

**DRC-профили:** `none`, `film-light`, `film-standard`, `music-light`,
`music-standard`, `speech`.

### Служебные

| Опция | Описание |
|---|---|
| `-v`, `--verbose` | Прогресс в stderr + формат входа и установленное семейство фильтра |
| `-h`, `--help` | Справка |
| `--version` | Версия libaften, точность `FLOAT`, обнаруженные наборы SIMD |
| `--` | Конец опций: далее только позиционные аргументы |

### Коды возврата

| Код | Значение |
|---|---|
| `0` | Успех |
| `1` | Ошибка времени выполнения (не открывается вход, ошибка чтения/записи, отказ инициализации энкодера) |
| `2` | Ошибка аргументов командной строки |

### Проверки конфликтов

- `--vbr` + `--bitrate` → ошибка;
- `--expstr-fast` + `--expstr-best` → ошибка;
- `--bwcode -2` + `--vbr` → ошибка;
- `--hum-width` без `--hum-filter` → ошибка;
- `--bsid` вне {6, 8} → ошибка.

Часть диапазонов af10 делегирует библиотеке (например, `--hum-filter 10`
пройдёт разбор CLI, но `aften_encode_init()` вернёт отказ с сообщением
`invalid hum filter frequency`). `AC3Syncer --encode` валидирует такие
значения заранее и выдаёт точную диагностику.

## 🔀 Отличия af10 от AC3Syncer --encode

| Возможность | `af10` | `AC3Syncer --encode` |
|---|---|---|
| Язык интерфейса | английский | ru/en, автоопределение + `--lang` |
| Пути на Windows | ANSI code page (`fopen`) | UTF-8 (`_wfopen`, `CommandLineToArgvW`) |
| Запись выхода | прямой `fopen("wb")` | приватный temp + атомарная замена |
| Прерванный прогон | остаётся частичный файл | temp удаляется, цель не тронута |
| Перезапись существующего | всегда | требует `--force` |
| Проверка путей (каталог / тот же файл) | нет | `check_output_path()` |
| Метаданные A/52 | базовые (`--dialnorm`, `--bsmod`, `--bsid`) | полный набор (см. ниже) |
| Комбо encode + convert | нет | `--from`/`--to` |
| Встроенный регрессионный набор | нет | `--selftest` |
| Зависимости | только libaften (C99) | + модули AC3Syncer (C++23) |

**Метаданные, доступные только через API или `AC3Syncer --encode`:**
`dsurmod`, `cmixlev`, `surmixlev`, `dmixmod`, `ltrtcmixlev`/`ltrtsmixlev`,
`lorocmixlev`/`lorosmixlev`, `dsurexmod`, `dheadphonmod`, `adconvtyp`,
`dialnorm2`, `langcode`/`langcod`, `audprodie`/`mixlevel`/`roomtyp`
(и вторая программа dual mono), `copyrightb`, `origbs`, флаги `xbsi1e`/`xbsi2e`.

`af10 --bsid 6` включает alternate syntax **без** полезной нагрузки xbsi;
чтобы записать downmix-предпочтения, нужен API или `AC3Syncer --encode`.

## 📚 Библиотечный API

Публичный заголовок — `aften.h`. Минимальный конвейер (ядро `af10.c`):

```c
#include <stdio.h>
#include <string.h>
#include "aften.h"
#include "pcm/pcm.h"

int main(void)
{
    FILE *in  = fopen("in.wav", "rb");
    FILE *out = fopen("out.ac3", "wb");
    PcmFile pf = {0};
    AftenContext s = {0};
    unsigned char frame[A52_MAX_CODED_FRAME_SIZE];
    float pcm[A52_SAMPLES_PER_FRAME * AFTEN_MAX_CHANNELS];
    int acmod, lfe, n;

    if (!in || !out) return 1;
    if (pcmfile_init(&pf, in, PCM_SAMPLE_FMT_FLT, PCM_FORMAT_UNKNOWN) != 0) return 1;
    if (aften_wav_channels_to_acmod(pf.channels, pf.ch_mask, &acmod, &lfe) != 0) return 1;

    aften_set_defaults(&s);
    s.samplerate    = pf.sample_rate;
    s.channels      = pf.channels;
    s.acmod         = acmod;
    s.lfe           = lfe;
    s.sample_format = A52_SAMPLE_FMT_FLT;
    s.verbose       = 0;
    s.params.bitrate = 192;
    if (aften_encode_init(&s) != 0) { aften_encode_close(&s); return 1; }

    for (;;) {
        const int got = pcmfile_read_samples(&pf, pcm, A52_SAMPLES_PER_FRAME);
        if (got <= 0) break;
        if (got < A52_SAMPLES_PER_FRAME)
            memset(pcm + (size_t)got * pf.channels, 0,
                   (size_t)(A52_SAMPLES_PER_FRAME - got) * pf.channels * sizeof(float));
        aften_remap_wav_to_a52(pcm, A52_SAMPLES_PER_FRAME, pf.channels,
                               A52_SAMPLE_FMT_FLT, acmod);
        n = aften_encode_frame(&s, frame, pcm);
        if (n < 0) break;                       /* фатально */
        if (n > 0) fwrite(frame, 1, (size_t)n, out);
    }
    /* Слив конвейера обязателен: без него теряются последние N кадров. */
    while ((n = aften_encode_frame(&s, frame, NULL)) > 0)
        fwrite(frame, 1, (size_t)n, out);

    aften_encode_close(&s);
    pcmfile_close(&pf);
    fclose(in); fclose(out);
    return 0;
}
```

### Функции

| Функция | Назначение |
|---|---|
| `aften_get_version()` | Версия библиотеки (`"0.0.8"`) |
| `aften_set_defaults(AftenContext*)` | Значения по умолчанию + детекция SIMD |
| `aften_encode_init(AftenContext*)` | Валидация, аллокация, фильтры, воркеры. `0` = успех |
| `aften_encode_frame(ctx, out, samples)` | Кодирует кадр. `>0` — байты, `0` — прогрев/конец слива, `<0` — фатально |
| `aften_encode_close(AftenContext*)` | Слив воркеров, освобождение ресурсов; идемпотентна |
| `aften_wav_channels_to_acmod(ch, mask, *acmod, *lfe)` | Раскладка каналов → `acmod` + LFE |
| `aften_remap_wav_to_a52(buf, n, ch, fmt, acmod)` | Перестановка WAV → A/52 |
| `aften_remap_mpeg_to_a52(buf, n, ch, fmt, acmod)` | Перестановка MPEG → A/52 |
| `aften_get_float_type()` | `FLOAT_TYPE_FLOAT` / `FLOAT_TYPE_DOUBLE` |
| `aften_mdct_selftest()` | Проверка wiring MDCT + SIMD bit-exactness; `0` = успех |

`pcmfile_read_samples()` возвращает число **сэмплов на канал**; `n` в
функциях ремапа — то же значение. Порядок каналов постоянен для всего потока.

### Контракт `aften_encode_frame()`

1. **Прогрев.** Многопоточный конвейер буферизует по кадру на воркер:
   первые вызовы возвращают `0`. Это не ошибка.
2. **Слив.** После конца входа вызывать с `samples == NULL`, пока не вернётся
   `0`. Повторный слив после EOF безопасен (флаг `drain_done`).
3. **Фатальные ошибки.** `<0` «залипает» в контексте: последующие вызовы тоже
   вернут `<0`.
4. **Вызов до `init`** отклоняется с диагностикой (проверка `private_context != NULL`).
5. **Размер буфера выхода** — не менее `A52_MAX_CODED_FRAME_SIZE` (3840 байт).

### PCM-ридер (`pcm/pcm.h`)

| Функция | Назначение |
|---|---|
| `pcmfile_init(pf, fp, read_format, file_format)` | Проба формата (WAV/RAW), позиционирование на данные |
| `pcmfile_read_samples(pf, buf, n)` | Чтение с конвертацией в `read_format`; ≤ `PCM_MAX_READ` |
| `pcmfile_seek_set(pf, byte_offset)` | 64-битный seek; для непозиционируемых — чтение вперёд |
| `pcmfile_seek_samples(pf, off, whence)` | `PCM_SEEK_SET/CUR/END`, отрицательные offset допустимы |
| `pcmfile_seek_time_ms(pf, ms, whence)` | То же в миллисекундах |
| `pcmfile_position(pf)` / `pcmfile_position_time_ms(pf)` | Позиция; `(uint64_t)-1` при ошибке |
| `pcmfile_print(pf, stream)` | Описание формата (диагностика) |
| `pcmfile_close(pf)` | Освобождение буферов |

Поля `pf.raw_format` / `raw_channels` / `raw_rate` / `raw_byte_order` задаются
**до** `pcmfile_init()`; нули выбирают безопасные умолчания (S16LE, 2 канала,
48000 Гц). Для WAV они игнорируются.

### Хуки для хоста (не частью стабильного ABI)

| Заголовок | Символ | Назначение |
|---|---|---|
| `bitalloc.h` | `a52_frame_size_bits(frmsizecod, fscod)` | Размер кадра в битах — кросс-сверка таблиц A/52 |
| `mdct.h` | `mdct_post_reference()`, `mdct_post_matches_reference()` | Эталон пост-поворота + harness побитовой сверки |
| `exponent.h` | `exponent_extract_matches_reference()` | Harness для SSE2-извлечения экспонент |
| `filter.h` | `filter_name(const FilterContext*)` | Наблюдаемость выбранного семейства фильтра |
| `coupling.h` | `a52_cpl_leak(code)` | Leak-термы возбуждения coupling |

## 🎚️ Параметры и метаданные

### Константы (`aften-types.h`, `a52.h`, `pcm/*.h`)

| Константа | Значение |
|---|---|
| `A52_MAX_CODED_FRAME_SIZE` | 3840 байт (1920 слов × 2) |
| `A52_SAMPLES_PER_FRAME` | 1536 (6 блоков × 256) |
| `A52_NUM_BLOCKS` | 6 |
| `AFTEN_MAX_CHANNELS` | 6 (5.1) |
| `A52_MAX_VBR_QUALITY` | 1023 |
| `A52_MAX_BWCODE` | 60 |
| `MAX_NUM_THREADS` | 32 (PUBLIC-define из CMake) |
| `BYTEIO_BUFFER_SIZE` | 16384 |
| `PCM_MAX_READ` | 240000 (5 с при 48 кГц) |

### `AftenEncParams` — значения по умолчанию

| Поле | По умолчанию | Диапазон / смысл |
|---|---|---|
| `encoding_mode` | `CBR` | `CBR` / `VBR` |
| `bitrate` | `0` | 0 = авто; стандартные битрейты AC-3 |
| `quality` | `240` | 0…1023 (VBR) |
| `bwcode` | `−1` | −2…60 |
| `min_bwcode` / `max_bwcode` | `0` / `60` | границы для `bwcode = −2` |
| `use_rematrixing` | `1` | стерео-рематриксинг |
| `use_block_switching` | `0` | принудительно 0 при rate ≤ 16 кГц |
| `use_dc_filter` | `0` | ФВЧ 3 Гц |
| `use_bw_filter` | `0` | несовместим с `bwcode = −2` |
| `bw_filter_fir_taps` | `0` | 0 = Butterworth; иначе 3…4096 (нечётное) |
| `bw_filter_order` | `2` | 1 = ONEPOLE, 2 = каскад |
| `bw_filter_df` | `2` | DF-I / DF-II |
| `use_lfe_filter` | `0` | требует LFE |
| `use_hum_filter` | `0` | режектор |
| `hum_filter_hz` | `0` | 20…rate/2 при включении |
| `hum_filter_width` | `0` | 0 = 8 Гц |
| `bitalloc_fast` | `0` | скорость / точность |
| `expstr_fast` / `expstr_best` | `0` / `0` | взаимоисключающи |
| `dynrng_profile` | `NONE` | 6 профилей |

### `AftenMetadata` — значения по умолчанию

`dialnorm=31`, `dialnorm2=0` (зеркалит `dialnorm`), `dsurmod=0`, `cmixlev=0`,
`surmixlev=0`, `dmixmod=0`, `ltrt*=4`, `loro*=4`, `dsurexmod=0`,
`dheadphonmod=0`, `adconvtyp=0`, `langcode=0`, `langcod=0`, `audprodie=0`,
`mixlevel=0`, `roomtyp=0` (и поля второй программы), `copyrightb=0`,
`origbs=1`, `bsid=8`.

Поля второй программы (`*2`) пишутся только при `acmod == 0` (dual mono).
`bsid = 6` включается явно либо флагами `xbsi1e`/`xbsi2e`.

### Форматы сэмплов

`A52_SAMPLE_FMT_U8`, `S16`, `S20`, `S24`, `S32`, `FLT`, `DBL`.
`S20`/`S24` используют 32-битные контейнеры. Плавающий вход нормализуется:
`NaN`/`Inf` → 0, значения вне [−1, 1] обрезаются (`fmt_sanitize`).

### Раскладка каналов

- `acmod`: 0 = 1+1 (dual mono), 1 = 1/0, 2 = 2/0, 3 = 3/0, 4 = 2/1,
  5 = 3/1, 6 = 2/2, 7 = 3/2. LFE — отдельным флагом.
- WAV → A/52: перестановка `{0, 2, 1, 4, 5, 3}` для 6 каналов; для
  3/4/5 каналов меняются местами C и R.
- MPEG → A/52: первые два канала меняются местами при нечётном `acmod`.
- Маска WAVE по умолчанию (`pcm_default_ch_mask`): 1→`0x04`, 2→`0x03`,
  3→`0x07`, 4→`0x107`, 5→`0x37`, 6→`0x3F`; >6 → «unspecified».
  Сырой PCM при >2 каналах намеренно сообщает «unspecified», чтобы
  использовалась таблица по числу каналов, а не угаданная раскладка.

## 🔧 Сборка и конфигурация

### CMake-опции

| Опция | По умолчанию | Эффект |
|---|---|---|
| `AC3SYNCER_BUILD_AF10` | `OFF` | Собирает цель `af10` |
| `AC3SYNCER_BUILD_MAIN` | `ON` | C++-фронтенд AC3Syncer; `OFF` = только af10, язык CXX не включается |
| `AC3SYNCER_DOUBLE` | `OFF` | `FLOAT = double`; **меняет layout структур**, SIMD-кернелы отключаются |
| `AC3SYNCER_ENABLE_LTO` | `ON` | LTO для библиотеки и целей |
| `AC3SYNCER_WARNINGS_AS_ERRORS` | `OFF` | `-Werror` / `/WX` (для CI) |

### PUBLIC-дефиниции (наследуются всеми потребителями)

`AFTEN_STATIC`, `MAX_NUM_THREADS=32`, `HAVE_POSIX_THREADS` **или**
`HAVE_WINDOWS_THREADS`, `CONFIG_DOUBLE` (при опции),
`_WIN32_WINNT=0x0A00`/`WINVER` на Windows.

> ⚠️ Конфигурация обязана совпадать во всех TU. `A52Context` встраивает
> `A52GlobalThreadSync` только при включённом бэкенде потоков; рассинхрон
> сдвигает каждое смещение поля. `threading.h` содержит `#error` при обоих
> бэкендах одновременно, а `src/selftest.cpp` — при отсутствии обоих.

### Потоки

- Ровно один бэкенд: POSIX (`pthread`) или Win32 (`CreateThread` +
  auto-reset events + `CRITICAL_SECTION`).
- Без бэкенда определяется `NO_THREADS`, `n_threads` принудительно = 1.
- Иерархия блокировок: `enter_mutex` > `samples_mutex`/`samples_cs` > `confirm_mutex`.
- `shutdown` публикуется под samples-локом; `aften_encode_close()` освобождает
  его **до** захвата `enter_mutex` (иначе deadlock).
- Windows: heap-thunk трамплин согласует `int(*)(void*)` с
  `DWORD WINAPI (*)(LPVOID)` — прямой каст был бы UB на 32-битном x86.
- Общие таблицы строятся один раз на процесс под статически
  инициализированным локом (`PTHREAD_MUTEX_INITIALIZER` / `SRWLOCK_INIT`).
- `thread_join` выполняется до освобождения MDCT-таблиц и фильтров.

### SIMD

| Стадия | Портативно | SSE2 | SSE3 | AVX |
|---|---|---|---|---|
| Оконная функция | ✔ | ✔ (SSE, 4 float) | — | ✔ (8 float) |
| MDCT пост-поворот | ✔ | ✔ (add + shuffle) | ✔ (haddps/hsubps) | — |
| Извлечение экспонент | ✔ | ✔ | — | — |

- Детекция — runtime CPUID (`x86_cpu_caps.c`), кэшируется под локом;
  AVX требует `OSXSAVE` и `XCR0[2:1] = 11b`.
- Кернел ставится **только после побитовой сверки** с портативным эталоном
  (`mdct_post_matches_reference`, `exponent_extract_matches_reference`).
- `-ffp-contract=off` обязателен: FMA-контракция меняет округление `a*b + c*d`
  и ломает bit-exactness.
- `ssse3`/`fma` детектируются и показываются в `--version`, но кернелов не
  имеют (резерв).
- Отключение: `--no-simd` / обнуление `system.wanted_simd_instructions`.

### Статическая линковка (MinGW)

`af10` получает `-static-libgcc` и whole-archive `libwinpthread.a` через общую
CMake-функцию `ac3syncer_static_winpthread()`. VERSIONINFO-ресурс принадлежит
`AC3Syncer.exe`; у `af10` ресурса нет, поэтому конфликта `.rsrc` не возникает.

### Плавающая точность

При `AC3SYNCER_DOUBLE=ON` рабочий буфер PCM должен быть `double`
(`PCM_SAMPLE_FMT_DBL` / `A52_SAMPLE_FMT_DBL`), иначе точность теряется до
входа в энкодер. `af10` и `encode.cpp` выбирают формат по
`aften_get_float_type()` автоматически.

## 🗂️ Архитектура

### Библиотека (21 TU)

| Файл | Роль |
|---|---|
| `a52enc.c` | Ядро: init/frame/close, воркеры, конвертация форматов, квантование, вывод кадра |
| `bitalloc.c` | Таблицы PSD/mask/band/frmsize; CBR/VBR/VBW-поиск SNR offset |
| `bitio.c` | `BitWriter` с проверкой границ (`eof`) |
| `crc.c` | CRC-16 (полином `0x18005`), `crc16_zero()` |
| `dynrng.c` | DRC-профили, таблица scale → dynrng-код |
| `window.c` | KBD-окно (α=5, 512, 50 итераций), выбор кернела |
| `mdct.c` | MDCT 512/256 (libvorbis), selftest wiring |
| `exponent.c` | Стратегии экспонент, группировка, SSE2-диспетчеризация |
| `exponent_common.c` | Include-only: общая логика экспонент (не отдельный TU) |
| `filter.c` | Биквад I/II, Butterworth I/II, ONEPOLE, FIR |
| `util.c` | Раскладка/ремап каналов, `log2tab`, тип `FLOAT` |
| `x86_cpu_caps.c` | CPUID-детекция (MMX…AVX/FMA, OSXSAVE) |
| `sse_window.c`, `avx_window.c` | Векторное оконное умножение |
| `sse_mdct.c`, `sse3_mdct.c` | Векторный пост-поворот MDCT |
| `sse_exponent.c` | Векторное извлечение экспонент |
| `pcm/byteio.c` | Буферизованный байтовый ридер (16 КиБ) |
| `pcm/convert.c` | 49 кернелов конвертации форматов (7×7) |
| `pcm/pcm.c` | Ридер: seek/position, нормализация порядка байт, 24-бит разворот |
| `pcm/raw.c` | Проба/инициализация сырого PCM |
| `pcm/wav.c` | RIFF/WAVE-парсер, extensible-маска каналов |

### Фронтенд и общие таблицы

| Файл | Роль |
|---|---|
| `af10.c` | CLI-энкодер (`main()`), реестровый разбор опций |
| `cli_tables.h` | Макрос-списки имён raw-форматов и DRC-профилей (C ↔ C++) |

### Ключевые инварианты

- **Окадрирование.** `frame_size_min = bitrate × 96000 / rate` (в 16-битных
  словах); на 44.1 кГц CBR чередует два соседних размера через накопители
  `bit_cnt`/`sample_cnt`.
- **CRC1/CRC2.** Граница CRC1: `fs58 = (words >> 1) + (words >> 3)`.
  CRC1 обнуляется обратным полиномом (`crc16_zero`), CRC2 покрывает остаток кадра.
- **Полоса.** `ncoefs = bwcode × 3 + 73` (максимум 253); LFE всегда 7
  коэффициентов. `bap[]` валиден для бинов 0…252.
- **Конвертация форматов.** 25 целочисленных кернелов генерируются двумя
  макросами (`DEFINE_CONVERT_COPY` / `DEFINE_CONVERT_SHIFT`), 24 float/double
  написаны явно (разное масштабирование и обрезка). Все левые сдвиги —
  на беззнаковых значениях.
- **WAV.** Выравнивание нечётных RIFF-чанков, guard 4096 чанков, белый список
  разрядностей {8,16,20,24,32,64}, clamp `data_size` по размеру файла;
  64-битный integer не поддерживается.

## 🔩 Изменения относительно Aften 0.0.8

Полный аннотированный список — в `README.md` проекта (раздел
«Изменения и оптимизации libaften»). Ниже — сводка по категориям.

### Исправления корректности

- **Целостность кадра.** `output_frame_end()` проверяет `BitWriter.eof`;
  `bitwriter_flushbits()`/`writebits()` проверяют границу буфера. Усечённый
  кадр с валидным CRC больше не записывается.
- **Учёт бит.** `count_frame_bits()` учитывает xbsi только при `bsid == 6`,
  добавляет слова `langcod`/`mixlevel`+`roomtyp` для обеих программ.
  Проверка бит-баланса перед записью.
- **Диапазоны.** `CLIP(23 − log2i(v), 0, 24)` при извлечении экспонент
  (|coef| ≥ 1 индексировал `psdtab[]` за границей); `snroffst` ограничен
  0…1023 после оценочных прыжков; `ncmax ≤ 252` в VBW.
- **UB сдвигов.** Все левые сдвиги выполняются на беззнаковых значениях
  (`convert.c`, `pcm.c`, `asym_quant`).
- **Нормализация входа.** `fmt_sanitize()` обрезает `NaN`/`Inf`/перегруз
  плавающего входа.
- **DC-блокер.** Однополюсный ФВЧ переписан: учитывает предыдущий вход,
  полюс считается в double через `sin(ω/2)` (float-формула схлопывалась
  в `p == 1` на 3 Гц).
- **Teardown.** `shutdown` публикуется под samples-локом, `thread_join`
  выполняется до освобождения MDCT-таблиц и фильтров; флаги
  `ts_ready`/`thread_started` защищают разбор при OOM.
- **Позиционирование.** 64-битные `pcm_fseek`/`pcm_ftell`; поддержка
  потокового ввода; отрицательные offset от `CUR`/`END`; проверки
  переполнения произведений.
- **WAV.** Выравнивание нечётных RIFF-чанков, guard 4096 чанков, белый список
  разрядностей, clamp `data_size` по размеру файла.
- **Детекция CPU.** Все флаги сбрасываются перед детекцией (не остаётся
  устаревших AVX/FMA).
- **Прочее.** `filter_init()` сбрасывает слот при отказе генератора (повтор
  допустим); `filter_run()`/`aften_encode_frame()` защищены от NULL;
  `drain_done` против повторного слива; `dynrng` для цифровой тишины
  ограничен 96 дБ.

### Оптимизации

- Макро-генерация кернелов: `DEFINE_CONVERT_COPY`/`DEFINE_CONVERT_SHIFT`
  (25 целочисленных), `DEFINE_FMT_CONVERT`, `DEFINE_REMAP_WAV`/`MPEG`.
- Постоянный буфер чтения PCM вместо `calloc`/`free` на каждый вызов.
- FIR: два прямых прогона вместо ветвления на каждом отводе; кольцо пишется
  в обратную сторону.
- Общий RBJ-фронтенд (`rbj_setup`) и `biquad_prepare()` для всех биквад-семейств.
- Удалён `mdct_butterfly_first` (дублировал generic со страйдом 4); общий
  макрос `AFT_SWAP_PAIRS`.
- Runtime-выбор порядка байт вместо четырёх `#ifdef WORDS_BIGENDIAN`.
- SIMD-кернелы с побитовыми harness'ами; однократная инициализация общих таблиц.

### Новое в форке

- Фильтры: `FILTER_ID_ONEPOLE` (истинный 1-й порядок), `FILTER_ID_FIR`
  (оконный sinc, 3…4096 отводов), типы `BANDPASS`/`BANDSTOP`/`ALLPASS`
  с конечной Q.
- Управление: `bw_filter_order`, `bw_filter_df`, `bw_filter_fir_taps`,
  `expstr_best`, режекторный фильтр с шириной.
- Метаданные: `dialnorm2`, `langcode`/`langcod`,
  `audprodie`/`mixlevel`/`roomtyp` (+ вторая программа), `copyrightb`,
  `origbs`, явный `bsid`.
- Наблюдаемость и верификация: `aften_mdct_selftest()`,
  `mdct_post_matches_reference()`, `exponent_extract_matches_reference()`,
  `a52_frame_size_bits()`, `filter_name()`.
- Инфраструктура: `x86_cpu_caps.c` (AVX/FMA/OSXSAVE), `avx_window.c`,
  `sse_exponent.c`, `sse3_mdct.c`, `coupling.h`, `cli_tables.h`, `af10.c`.

## ✅ Верификация

`af10` не содержит встроенного тестового набора. Проверка форка выполняется
со стороны AC3Syncer:

```bash
AC3Syncer --selftest              # весь регрессионный набор
AC3Syncer --selftest=threaded     # многопоточный конвейер
AC3Syncer --selftest=CRC          # границы CRC1, потоки с CRC
AC3Syncer --selftest=filter       # все семейства фильтров
AC3Syncer --selftest=convert      # окадрирование, repair, resync
```

Что покрыто: ремап каналов во всех 7 форматах, шаблоны тишины + CRC,
чередование размеров 44.1 кГц, VBR-окадрирование, прогрев/слив/teardown
конвейера, seek/position PCM, таблицы A/52 (кросс-сверка с
`a52_frame_size_bits`), побитовая идентичность SIMD и портативного пути,
целостность каталогов i18n и полнота реестров CLI.

Смоук-тест связки «энкодер → верификатор»:

```bash
af10 --bitrate 448 --threads 4 in.wav out.ac3
AC3Syncer --info --repair out.ac3     # полный CRC-скан всего файла
```

Ожидаемо: `CRC: N/N valid (0 failed)`, `CRC scan: 0 re-sync(s)`.

## ⚠️ Ограничения

- **Channel coupling не реализован.** Каждый блок пишется с `cplinu = 0` —
  это легально по A/52 §5.4.2.4. Полный список требований — в `coupling.h`.
- **Delta bit allocation не пишется** (`deltbae = 0`); код подготовки
  зарезервирован.
- **Только AC-3, не E-AC-3.**
- **Частоты.** `af10` и `AC3Syncer --encode` ограничены 32/44.1/48 кГц.
  Библиотека допускает half-rate (DolbyNet, `bsid` 9/10) через
  24/22.05/16 кГц, но парсер AC3Syncer отвергает `bsid > 8`, поэтому такие
  потоки не перепаковываются.
- **VBR** всегда ограничен 640 кбит/с; `--vbr` несовместим с `--bitrate`.
- **stdin** не поддерживает перемотку назад: `--skip-ms` работает только вперёд.
- **Многопоточный CBR.** Поиск стартует с состояния своего воркера
  (кадр `N − n_threads`), поэтому побитовое совпадение с последовательным
  прогоном на динамичном материале не гарантируется. Оба результата
  корректны по спецификации; это не гонка данных.
- **`--limit-ms`.** Лимит считается в сэмплах точно, но неполный последний
  кадр дополняется нулями до 1536 сэмплов: выход может превышать лимит
  менее чем на 32 мс.
- **`af10` пишет выход напрямую.** Прерванный прогон оставляет частичный
  файл; атомарная замена есть только у `AC3Syncer --encode`.
- **Пути на Windows** в `af10` используют ANSI code page процесса.

## 🧭 Маркеры расширяемости

Единственный маркер — `AC3SYNCER-API-RESERVE:` (только комментарий).
Он помечает код, который реализован и покрыт тестами, но не выбирается ни
одним внутренним пресетом. Живой, задействованный код маркеров не несёт.

Места указываются файлом, а не номером строки: точные позиции
находятся командой `grep -rn 'AC3SYNCER-API-RESERVE:' third_party/libaften`
(девять совпадений). Номера строк намеренно не приводятся — они
устаревают при любой правке.

| Место | Резерв | Условие активации |
|---|---|---|
| `coupling.h` | Полный channel coupling | Появление bit-exact harness против референсного декодера |
| `coupling.h` | `A52_CPL_MAX_BANDS` | Реализация coupling-раскладки полос |
| `a52.h` | `cplfleak` / `cplsleak` | Читаются только coupling-веткой |
| `bitalloc.c` | Возбуждение coupling-канала | `bndstrt != 0` (сейчас всегда 0) |
| `bitalloc.c` | Delta bit allocation | `deltnseg > 0` и ненулевые указатели |
| `filter.h` | `BANDPASS`, `ALLPASS` | Пресет, выбирающий эти типы |
| `aften-types.h` | `ssse3`, `fma` | Кернел + доказанная bit-exactness |
| `threading.h` | `windows_event_reset()` | Переход на manual-reset события |
| `threading.h` | `thread_create` при `NO_THREADS` | Снятие clamp'а `n_threads = 1` |

Задействовано и маркеров **не несёт**: `str_predef[0]` (`--expstr-best`),
`FILTER_ID_FIR` + `taps` (`--bw-filter-fir`), `FILTER_ID_ONEPOLE`
(`--bw-filter-order 1`), `FILTER_ID_BUTTERWORTH_I` (`--bw-filter-df 1`),
`BANDSTOP` (`--hum-filter`), `a52_cpl_leak()` (проверяется `--selftest`).

## 📜 Лицензии и LGPL §6

- Форк — **LGPL-2.1-or-later**, полный текст в `COPYING`.
- `mdct.c`, `mdct.h` — производные от libvorbis, **BSD-3-Clause**
  (Copyright © 2002 Xiph.org Foundation). Условия сохранены в шапках файлов
  и обязательны к воспроизведению при бинарном распространении.
- Сводка уведомлений — в `NOTICE` проекта.

**§2b (заметки об изменениях).** Файлы, изменённые форком, несут SPDX-шапку
`LGPL-2.1-or-later` и указание на AC3Syncer contributors; сводка изменений —
в разделе выше и в `README.md`.

**§6 / §6a (перелинковка).** `build_ucrt64.sh` упаковывает полный исходник в
`dist/AC3Syncer-<version>-src.tar.gz`, включая `third_party/` целиком — то есть
`af10.c`, `cli_tables.h` и этот документ. Получатель может пересобрать
`libaften.a` и перелинковать `af10`/`AC3Syncer` стандартными целями CMake:

```bash
tar xzf AC3Syncer-2.1.1-src.tar.gz
cmake -S . -B build -DAC3SYNCER_BUILD_AF10=ON
cmake --build build --target af10 -j
```

---

# 🎛️ af10 / libaften (Aften fork) — English

[🇷🇺 Русский](#-af10--libaften--форк-aften-a52) · 🇬🇧 **English**

A fork of **Aften 0.0.8** shipped with **AC3Syncer 2.1.1**. The library powers
AC3Syncer (`--encode`, silence generation in `--repair`) and also builds as a
standalone console encoder, **`af10`**.

- Licence: **LGPL-2.1-or-later** (`COPYING`); MDCT is **BSD-3-Clause**
  (libvorbis-derived).
- Upstream: © 2006–2007 Justin Ruggles, © 2005–2007 Prakash Punnoor.
- Fork changes: © 2024 AC3Syncer contributors.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DAC3SYNCER_BUILD_AF10=ON
cmake --build build --target af10 -j
```

MSYS2 UCRT64 static delivery: `./build_ucrt64.sh --af10` (both binaries) or
`--af10-only`.

`af10` links **only** `libaften` — pure C99, no C++ and no AC3Syncer modules.
It is the reference front-end proving the fork is self-contained and
relinkable (LGPL §6). The full-featured pipeline (UTF-8 paths, atomic replace,
i18n, encode+convert combo) lives in `AC3Syncer --encode`.

Note: the `af10` target is pure C; with `-DAC3SYNCER_BUILD_MAIN=OFF` the
root CMake enables only C and no C++ compiler is required.

```bash
cmake -S . -B build-c -DAC3SYNCER_BUILD_MAIN=OFF -DAC3SYNCER_BUILD_AF10=ON
cmake --build build-c --target af10 -j
```

## Usage

```
af10 [options] <input.wav|-> <output.ac3>
```

```bash
af10 --bitrate 448 --threads 4 in.wav out.ac3
af10 -q 300 --drc film-standard in.wav out.ac3
af10 --raw-format s24le --raw-channels 6 --raw-rate 48000 in.pcm out.ac3
cat in.wav | af10 - out.ac3
```

Exit codes: `0` success, `1` runtime error, `2` command-line error.
The complete option table, ranges and defaults are in the Russian section
above; `af10 --help` prints the same surface.

Key modes: CBR (`-b`, standard AC-3 rates, `0` = auto per channel count) or
VBR (`-q`, 0…1023, implies `--vbr`, capped at 640 kbps). Filters: DC blocker,
bandwidth low-pass (Butterworth order 1/2, DF-I/DF-II, or linear-phase FIR),
LFE low-pass, mains-hum notch, transient block switching. Metadata exposed by
`af10` is the basic set (`--dialnorm`, `--bsmod`, `--bsid`); the full A/52
metadata surface is available through the API or `AC3Syncer --encode`.

## Library API

`aften.h`: `aften_set_defaults`, `aften_encode_init`, `aften_encode_frame`,
`aften_encode_close`, `aften_wav_channels_to_acmod`,
`aften_remap_{wav,mpeg}_to_a52`, `aften_get_float_type`, `aften_get_version`,
`aften_mdct_selftest`. The PCM reader lives in `pcm/pcm.h`.

Contract of `aften_encode_frame()`:

1. Returns `0` while the threaded pipeline primes (one frame per worker) —
   not an error.
2. **Drain with `samples == NULL` until it returns `0`**, otherwise the last
   N frames are lost. Repeated drain after EOF is safe (`drain_done`).
3. A negative return is sticky: the context stays fatal.
4. Calling before `init` is rejected with a diagnostic.
5. Output buffer must be at least `A52_MAX_CODED_FRAME_SIZE` (3840 bytes).

A complete minimal C pipeline is given in the Russian section.

## Configuration

- Exactly one thread backend (`HAVE_POSIX_THREADS` xor `HAVE_WINDOWS_THREADS`);
  these are **PUBLIC** defines because `A52Context` embeds the sync primitives
  — a mismatch shifts every field offset. Lock hierarchy:
  `enter_mutex` > `samples_mutex`/`samples_cs` > `confirm_mutex`.
- Runtime CPUID dispatch (SSE2/SSE3 MDCT post-rotation, SSE/AVX window, SSE2
  exponent extraction). Every SIMD kernel is installed **only after a
  bit-exact check** against the portable reference; `-ffp-contract=off` is
  mandatory. `ssse3`/`fma` are detected but have no kernels (reserve).
- `AC3SYNCER_DOUBLE=ON` switches `FLOAT` to double and disables all SIMD
  kernels; the PCM working buffer must then be `double` as well.
- On MinGW, `af10` gets `-static-libgcc` and a whole-archive `libwinpthread.a`
  via the shared `ac3syncer_static_winpthread()` CMake function. It carries no
  VERSIONINFO resource, so there is no `.rsrc` conflict with `AC3Syncer.exe`.

## Verification

`af10` has no built-in suite; the fork is exercised by `AC3Syncer --selftest`
(channel remap in all 7 formats, silence templates + CRC, 44.1 kHz size
alternation, VBR framing, threaded prime/drain/teardown, PCM seek, A/52 table
cross-lock, SIMD bit-exactness).

Encoder → verifier smoke test:

```bash
af10 --bitrate 448 in.wav out.ac3
AC3Syncer --info --repair out.ac3    # full-file CRC scan
```

Expected: `CRC: N/N valid (0 failed)`, `CRC scan: 0 re-sync(s)`.

## Limitations

Channel coupling and delta bit allocation are not emitted (`cplinu = 0`,
`deltbae = 0` — both spec-legal). No E-AC-3. `af10` accepts 32/44.1/48 kHz only;
the library also supports half-rate DolbyNet (`bsid` 9/10), which AC3Syncer's
parser rejects (`bsid > 8`). Threaded CBR output is not guaranteed
bit-identical to serial on dynamic material — both are spec-legal. A partial
final frame is zero-padded, so `--limit-ms` may be exceeded by under 32 ms.
`af10` writes the output directly (no atomic replace), uses the ANSI code page
for Windows paths, and cannot seek backwards on stdin.

## Extension markers

A single marker is used: `AC3SYNCER-API-RESERVE:` — a comment only. Live, wired
code carries no marker. Nine reserved sites: full channel coupling and its
band-count macro (`coupling.h`), coupling leak codes (`a52.h`), coupling
excitation and delta bit allocation branches (`bitalloc.c`), `BANDPASS` /
`ALLPASS` filter types (`filter.h`), `ssse3`/`fma` (`aften-types.h`),
`windows_event_reset()` and the `NO_THREADS` `thread_create` guard
(`threading.h`). Each states the reason and the activation condition.

## Licence

LGPL-2.1-or-later for the fork, BSD-3-Clause for `mdct.c`/`mdct.h`. The §6a
source tarball produced by `build_ucrt64.sh` includes `third_party/` in full —
`af10.c`, `cli_tables.h` and this document — so recipients can rebuild and
relink. The full annotated change list is in the project's `README.md` and in
the Russian section above.
