# 🎬 AC3Syncer

🇷🇺 **Русский** · [🇬🇧 English](#-ac3syncer-english)

Быстрое изменение длительности AC3-файла без перекодирования.

Утилита перепаковывает AC3-фреймы фиксированного размера, дублируя или
выбрасывая отдельные фреймы так, чтобы согласовать звук, сведённый для
одной частоты кадров, с видео другой частоты. Типичный сценарий —
преобразование PAL ↔ NTSC-film: длительность меняется на ~4.27% за доли
секунды вместо получаса полного ресемплинга.

## 📑 Содержание

- [✨ Возможности](#-возможности)
- [🔨 Сборка](#-сборка)
  - [📋 Требования](#-требования)
  - [⌨️ Команды](#-команды)
  - [⚙️ Опции CMake](#-опции-cmake)
  - [📦 Установка](#-установка)
- [🚀 Использование](#-использование)
  - [📝 Базовый синтаксис](#-базовый-синтаксис)
  - [🎛️ Опции](#-опции)
  - [🎞️ Форматы частот кадров](#-форматы-частот-кадров)
- [💡 Примеры](#-примеры)
- [🧮 Алгоритм](#-алгоритм)
  - [💡 Основная идея](#-основная-идея)
  - [⚖️ Распределение дублей и пропусков](#-распределение-дублей-и-пропусков)
- [📏 Определение размера фрейма](#-определение-размера-фрейма)
- [⚠️ Ограничения](#-ограничения)
- [📊 Сравнение с оригиналом](#-сравнение-с-оригиналом)
- [🔢 Коды возврата](#-коды-возврата)
- [🗂️ Структура проекта](#-структура-проекта)
- [📜 Лицензия](#-лицензия)
- [🔗 Ссылки](#-ссылки)

## ✨ Возможности

- **Без перекодирования.** Аудио не декодируется и не кодируется заново —
  только перепаковка готовых фреймов.
- **Автоопределение размера фрейма.** Размер берётся из AC3-заголовка
  (ATSC A/52, Table 5.18). Ручной ввод `Bytes per Frame` из delaycut
  больше не требуется.
- **Точная арифметика.** Частоты кадров хранятся как рациональные дроби
  (`24000/1001`, а не `23.976`), коэффициент растяжения вычисляется
  целочисленно, накопление ошибки исключено.
- **Любые частоты кадров.** Не только зашитые 25/23.976, но и любые
  целые, десятичные и рациональные значения, плюс алиасы
  `pal`, `ntsc`, `film`, `ntsc-film`.
- **Потоковая обработка.** Память O(frame_size), файлы любого размера.
- **Валидация.** Проверяются входной файл, AC3-заголовок, частоты,
  конфликт путей и существование выходного файла.
- **Режим `--info`.** Просмотр параметров AC3 без конвертации.
- **CRC-верификация.** В режиме `--info` проверяется CRC1/CRC2
  первого фрейма; в режиме `--repair` — каждого. При расхождении
  фрейм считается повреждённым.
- **Восстановление через тишину.** В `--repair` повреждённые
  фреймы заменяются на «тихие» AC3-фреймы того же размера,
  генерируемые встроенным libaften. Поддерживаются 48/44.1/32 кГц,
  1–6 каналов и все стандартные битрейты AC-3 — длительность
  потока сохраняется на любой конфигурации.
- **Кодирование WAV/PCM → AC-3.** Режим `--encode` использует
  встроенный libaften: CBR/VBR, DRC-профили, DC/bandwidth/LFE-фильтры,
  block switching, многопоточность и отключаемый SIMD.
  Вход может быть файлом или `-` (stdin); `--from`/`--to`
  в паре с `--encode` перепаковывают закодированный AC-3
  под целевую частоту кадров без повторного кодирования.

## 🔨 Сборка

### 📋 Требования

- Компилятор с поддержкой C++23 и `<print>`:
  - GCC 14+
  - Clang 17+ с libc++
  - MSVC 19.35+ (Visual Studio 2022 17.5+)
- CMake 3.20+

### ⌨️ Команды

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Готовый бинарник — `build/AC3Syncer` (или `build/AC3Syncer.exe` на Windows).

### ⚙️ Опции CMake

| Опция | По умолчанию | Описание |
|---|---|---|
| `AC3SYNCER_WARNINGS_AS_ERRORS` | `OFF` | Считать предупреждения ошибками (для CI) |
| `AC3SYNCER_ENABLE_LTO` | `ON` | Включить link-time optimization в Release |
| `CMAKE_BUILD_TYPE` | `Release` | Тип сборки |

Пример жёсткой сборки для CI:

```bash
cmake -S . -B build-release \
      -DCMAKE_BUILD_TYPE=Release \
      -DAC3SYNCER_WARNINGS_AS_ERRORS=ON
cmake --build build-release -j
```

### 📦 Установка

```bash
cmake --install build --prefix /usr/local
```

## 🚀 Использование

### 📝 Базовый синтаксис

```
AC3Syncer --from <fps> --to <fps> [options] <input.ac3> <output.ac3>
AC3Syncer --info [options] <input.ac3>
AC3Syncer --encode [options] [--from <fps> --to <fps>] <input.wav|-> <output.ac3>
```

### 🎛️ Опции

| Опция | Описание |
|---|---|
| `--from <fps>` | Исходная частота кадров (для которой сведён звук) |
| `--to <fps>` | Целевая частота кадров |
| `--frame-size <N>` | Явно задать размер AC3-фрейма в байтах |
| `--repair` | Проверять syncword и CRC1/CRC2 каждого фрейма. При потере синхрослова поток всегда ресинхронизируется до следующего `0x0B77`; пропущенный фрейм заменяется тихим шаблоном того же размера, а при отсутствии шаблона — просто отбрасывается |
| `-i`, `--info` | Только показать параметры файла |
| `--lang <code>` | Язык вывода: `en` или `ru`. По умолчанию — автоопределение из локали системы |
| `-v`, `--verbose` | Печатать прогресс |
| `-f`, `--force` | Перезаписать выходной файл |
| `-h`, `--help` | Справка |
| `--version` | Версия |

Поддерживаются обе формы записи значения: `--from 25` и `--from=25`.

### 🎙️ Кодирование (--encode)

Режим `--encode` кодирует WAV/PCM в AC-3 через встроенный
libaften. Это единственный режим, в котором используются
параметры кодировщика.

| Опция | Описание |
|---|---|
| `--encode` | Включить кодирование (WAV/PCM → AC-3) |
| `--bitrate <kbps>` | CBR-битрейт (32..640); 0 = авто |
| `--vbr` | VBR (несовместим с `--bitrate`) |
| `--quality <0..1023>` | Целевое качество VBR (по умолчанию 240) |
| `--drc-profile <p>` | `none` (по умолчанию), `film-light`, `film-standard`, `music-light`, `music-standard`, `speech` |
| `--channels <N>` | Ожидаемое число каналов (1..6); проверяет заголовок, не переопределяет |
| `--dc-filter` | Включить DC high-pass |
| `--bw-filter` | Включить bandwidth low-pass |
| `--lfe-filter` | Включить LFE low-pass |
| `--block-switching` | Включить адаптивное переключение блоков |
| `--threads <N>` | Потоки кодировщика: 0 = авто, 1..32 |
| `--no-simd` | Отключить runtime SIMD dispatch |
| `--raw-format <fmt>` | Формат сырого PCM: `s16le` (по умолчанию), `s16be`, `s24le`, `s24be`, `s32le`, `s32be`, `f32le`, `f32be` |
| `--raw-channels <N>` | Каналов в сыром PCM (по умолчанию 2) |
| `--raw-rate <Hz>` | Частота сырого PCM (по умолчанию 48000) |

Флаги `--raw-*` используются только если WAV-заголовок не
обнаружен. Флаги кодировщика несовместимы с `--info`, `--repair`
и `--frame-size`. Пара `--from`/`--to` разрешена для комбо-режима
encode + convert (см. ниже).

Примеры:

```bash
AC3Syncer --encode --bitrate 448 --threads 4 in.wav out.ac3
AC3Syncer --encode --vbr --quality 300 --drc-profile film-standard in.wav out.ac3
AC3Syncer --encode --raw-format s24le --raw-channels 6 --raw-rate 48000 in.pcm out.ac3
```

### 📥 stdin и комбо-режим

`--encode` принимает `-` как имя входного файла —
WAV/PCM читается из stdin. Флаги `--from`/`--to` можно
указать в паре с `--encode`: свежезакодированный AC-3
сразу перепаковывается под целевую частоту кадров
(без повторного кодирования).

```bash
# WAV из stdin → AC-3
cat in.wav | AC3Syncer --encode - out.ac3

# WAV из stdin → AC-3 → перепаковка под 23.976
cat pal.wav | AC3Syncer --encode --from pal --to ntsc-film - out.ac3

# Файл → AC-3 → перепаковка
AC3Syncer --encode --from pal --to ntsc-film in.wav out.ac3
```

Промежуточный AC-3 пишется в `<output>.encode.tmp`, затем
`convert()` перепаковывает его в `<output>` (атомарно через
свой `.tmp` и `.bak` при `--force`), после чего
`.encode.tmp` удаляется.

**Ограничения:** stdout как выход не поддерживается; пустой
stdin — ошибка; `--repair` и `--frame-size` несовместимы с
`--encode`.

### 🎞️ Форматы частот кадров

| Форма | Пример | Комментарий |
|---|---|---|
| Целое | `25` | PAL, film |
| Десятичное | `23.976` | Преобразуется в `23976/1000` |
| Рациональное | `24000/1001` | Точно, без потери точности |
| Алиас | `pal`, `film`, `ntsc`, `ntsc-film` | См. таблицу ниже |

| Алиас | Значение | Пример использования |
|---|---|---|
| `pal` | `25/1` | Европейское видео |
| `film` | `24/1` | Киноплёнка |
| `ntsc` | `30000/1001` ≈ 29.97 | Американское ТВ |
| `ntsc-film` | `24000/1001` ≈ 23.976 | Кино, телесин на NTSC |

## 💡 Примеры

### 🔍 Просмотр параметров файла

```bash
AC3Syncer --info movie.ac3
```

Вывод:

```
File:         movie.ac3
Frame size:   1792 bytes
Frames:       41847
Sample rate:  48000 Hz
Bitrate:      448 kbps
Channels:     6
Duration:     1339.104 s
    CRC:          valid
```

### 🔄 PAL → NTSC-film

```bash
AC3Syncer --from pal --to ntsc-film movie_pal.ac3 movie_ntsc.ac3
```

Звук удлиняется примерно на 4.27%: `25 / 23.976 ≈ 1.0427`. Длительность
вырастет с 1339.1 с до 1396.3 с.

### 🔄 NTSC-film → PAL

```bash
AC3Syncer --from ntsc-film --to pal movie_ntsc.ac3 movie_pal.ac3
```

Обратное преобразование: звук укорачивается на ~4.1%.

### 📊 С прогрессом и перезаписью

```bash
AC3Syncer -v -f --from 25 --to 23.976 in.ac3 out.ac3
```

Вывод в stderr:

```
  0/41847 frames (0 out)
  2092/41847 frames (2182 out)
  4184/41847 frames (4364 out)
  ...
```

### 🧩 Явное указание размера фрейма

Если файл повреждён или нестандартный и заголовок не парсится:

```bash
AC3Syncer --from 25 --to 23.976 --frame-size 1792 broken.ac3 fixed.ac3
```

Программа предупредит:

```
warning: no valid AC3 sync header in 'broken.ac3', using --frame-size 1792
```

## 🧮 Алгоритм

### 💡 Основная идея

AC3-файл — это последовательность фреймов фиксированного размера
(например, 1792 байта для 448 kbps 5.1 при 48 кГц). В каждом фрейме
ровно 1536 сэмплов. Чтобы изменить длительность, достаточно изменить
число фреймов:

- если исходная частота кадров `from` **больше** целевой `to`,
  звук нужно **удлинить** — часть фреймов дублируется;
- если `from` **меньше** `to`, звук нужно **укоротить** — часть
  фреймов выбрасывается.

Коэффициент растяжения: `E = from / to`.

### ⚖️ Распределение дублей и пропусков

Наивный подход «продублировать каждый N-й фрейм» даёт неравномерность
на границах. Вместо этого используется целочисленный накопитель
(Bresenham-подобный счётчик):

```
E = from / to = exp_num / exp_den     (несократимая дробь)

acc = 0
for each input frame:
    acc += exp_num
    while acc >= exp_den:
        write(frame)
        acc -= exp_den
```

Дубли и пропуски распределяются равномерно по всему файлу, а не
собираются в начале или конце. Целочисленная арифметика исключает
накопление ошибки округления даже на миллионах фреймов.

### 🔢 Пример: PAL → NTSC-film

`from = 25`, `to = 24000/1001`. Тогда:

```
E = 25 / (24000/1001) = 25 * 1001 / 24000 = 25025 / 24000 = 1001 / 960
```

То есть на каждые 960 входных фреймов выдаётся 1001 выходной. Из 960
фреймов 41 дублируется, распределяясь равномерно.

## 📏 Определение размера фрейма

Размер AC3-фрейма однозначно определяется двумя полями заголовка:

- `fscod` (2 бита) — частота дискретизации: 48, 44.1 или 32 кГц;
- `frmsizecod` (6 бит, 0..37) — индекс скорости передачи.

Комбинация `(fscod, frmsizecod)` даёт размер в 16-битных словах по
таблице A/52 (Table 5.18). Полный размер в байтах — `words * 2`,
включая 2-байтовый синхрословный префикс.

Если `fscod == 3`, `frmsizecod > 37` или `bsid > 8` (E-AC3), заголовок
считается невалидным.

## ⚠️ Ограничения

- **Только AC3, не E-AC3.** Формат E-AC3 (Dolby Digital Plus, `bsid > 8`)
  имеет переменный размер фрейма и не поддерживается.
- **CRC читается, но не пишется.** CRC1/CRC2 первого фрейма
  проверяются в `--info`; в `--repair` проверяется каждый фрейм.
  При дублировании и выбрасывании байты фрейма не меняются,
  поэтому сохранённые CRC остаются валидными. Пересчёт CRC при
  модификации содержимого (VBR→CBR patching, как в оригинале)
  не реализован.
- **Не time-stretch.** Дублирование и выбрасывание целых фреймов
  (~32 мс каждый) даёт приемлемый результат для сдвига скорости
  на 4%, но при больших коэффициентах могут быть слышны артефакты.
  Для качественного изменения длительности нужен полноценный
  ресемплинг/time-stretch (например, `sox`, `ffmpeg`).

- **Шаблоны тишины — 48/44.1/32 кГц, 1–6 каналов.** В режиме
  `--repair` повреждённые фреймы заменяются тишиной, которую
  динамически генерирует встроенный libaften (AC-3 энкодер).
  Поддерживаются все стандартные конфигурации AC-3: 48/44.1/32 кГц,
  1–6 каналов, любой стандартный битрейт. Если libaften по
  какой-то причине не смог закодировать фрейм, он отбрасывается,
  а поток ресинхронизируется по следующему синхрослову.
- **`--from == --to`.** При совпадении частот кадров
  выходной файл становится побайтовой копией входа; в stderr
  выводится соответствующее предупреждение.

## 📊 Сравнение с оригиналом

| Аспект | Оригинал (Java) | AC3Syncer 2.1 (C++23) |
|---|---|---|
| Размер фрейма | Вручную из delaycut | Автоматически из заголовка |
| FPS | Зашитые значения | Любые целые/дробные/рациональные |
| Точность | Плавающая точка | Целочисленная арифметика |
| Память | Весь файл | O(frame_size), потоковая обработка |
| CLI | GUI (Swing + JGoodies) | CLI с `--from`/`--to`/`--info` |
| Валидация | Минимальная | Полная (заголовок, пути, параметры) |
| Размер бинарника | ~92 KB + JRE | ~350–500 KB (libaften + CRC) |
| Зависимости | JGoodies Forms, JRE | libaften (LGPL-2.1), стандартная библиотека |
| VERSIONINFO (Windows) | нет | FileVersion/ProductName в свойствах exe |
| Язык интерфейса | только английский | ru/en, автоопределение + `--lang` |

## 🔢 Коды возврата

| Код | Значение |
|---|---|
| `0` | Успех |
| `1` | Ошибка времени выполнения (файл не найден, не AC3, ошибка записи) |
| `2` | Ошибка в аргументах командной строки |

## 🗂️ Структура проекта

```
AC3Syncer/
├── CMakeLists.txt
├── build_ucrt64.sh
├── README.md
├── LICENSE
├── src/
│   ├── main.cpp          — точка входа, диспетчер режимов
│   ├── cli.hpp/cpp       — разбор аргументов командной строки
│   ├── rational.hpp      — точное представление частоты кадров
│   ├── ac3.hpp/cpp       — разбор заголовка AC3 (ATSC A/52)
│   ├── crc.hpp/cpp       — CRC16-верификация (ATSC A/52 §5.4.3)
│   ├── silence.hpp/cpp   — генерация тихих AC3-фреймов через libaften
│   ├── i18n.hpp/cpp      — двуязычный интерфейс (en/ru)
│   ├── bitread.hpp       — big-endian примитивы чтения
│   ├── converter.hpp/cpp — анализ и конвертация
│   └── mem.hpp           — выравненный malloc и AlignedArray<T>
└── third_party/
    └── libaften/         — AC-3 энкодер (LGPL-2.1-or-later)
```

## 📜 Лицензия

Проект распространяется под лицензией **GNU Lesser General Public
License, версия 2.1** (LGPL-2.1) или, по вашему выбору, под любой
более поздней версией. Полный текст — в файле `LICENSE`.

Каждый исходный файл содержит SPDX-идентификатор
`LGPL-2.1-or-later`.

### 🧩 Третьесторонние компоненты

`third_party/libaften/` — Aften: A/52 audio encoder
(Copyright © 2006–2007 Justin Ruggles, Prakash Punnoor и др.),
распространяется под LGPL-2.1-or-later; полный текст — в
`third_party/libaften/COPYING`.

### ❓ Почему LGPL-2.1

После интеграции libaften вшитые таблицы тишины и GPLv2-код из AC3
Cutter были удалены: `src/silence.cpp` теперь использует libaften
(LGPL-2.1) для динамической генерации фреймов, а модуль CRC
переписан как независимая реализация публичной спецификации
ATSC A/52. Остальные модули AC3Syncer — оригинальный код
участников проекта, ранее распространявшийся под GPL-2.0-or-later;
авторы сочли возможным перелицензировать его под LGPL-2.1-or-later.

### 🔗 Статическая линковка libaften и LGPL §6

AC3Syncer статически линкует libaften (LGPL-2.1-or-later).
Согласно §6 LGPL-2.1, распространение бинарника требует
предоставить получателю возможность перелинковать приложение
с модифицированной версией libaften. Это обеспечивается
публикацией полного исходного кода проекта (включая
`third_party/libaften/`) под той же лицензией: получатель
может пересобрать `libaften.a` и перелинковать `AC3Syncer`,
используя стандартные CMake-цели (`cmake --build`).

## 🔗 Ссылки

- [ATSC A/52 — Digital Audio Compression Standard (AC-3, E-AC-3)](https://www.atsc.org/standards/)
- [FFmpeg AC3 decoder](https://ffmpeg.org/) — для проверки результата
- [delaycut](https://github.com/dsp2001/delaycut) — утилита для работы
  с задержками AC3

---

# 🎬 AC3Syncer (English)

[🇷🇺 Русский](#-ac3syncer) · 🇬🇧 **English**

Fast AC-3 duration conversion without re-encoding.

The tool re-packs AC-3 frames of a fixed size, duplicating or dropping
individual frames so that audio mixed for one framerate matches video at
another framerate. The typical scenario is PAL ↔ NTSC-film conversion:
duration changes by ~4.27% in a fraction of a second instead of a full
half-hour resample.

## 📑 Table of Contents

- [✨ Features](#-features)
- [🔨 Building](#-building)
  - [📋 Requirements](#-requirements)
  - [⌨️ Commands](#-commands)
  - [⚙️ CMake options](#-cmake-options)
  - [📦 Installation](#-installation)
- [🚀 Usage](#-usage)
  - [📝 Basic syntax](#-basic-syntax)
  - [🎛️ Options](#-options)
  - [🎞️ Framerate formats](#-framerate-formats)
- [💡 Examples](#-examples)
- [🧮 Algorithm](#-algorithm)
  - [💡 Basic idea](#-basic-idea)
  - [⚖️ Distribution of duplicates and drops](#-distribution-of-duplicates-and-drops)
- [📏 Frame size detection](#-frame-size-detection)
- [⚠️ Limitations](#-limitations)
- [📊 Comparison with the original](#-comparison-with-the-original)
- [🔢 Exit codes](#-exit-codes)
- [🗂️ Project layout](#-project-layout)
- [📜 License](#-license)
- [🔗 References](#-references)

## ✨ Features

- **No re-encoding.** Audio is neither decoded nor re-encoded — only
  ready-made frames are re-packed.
- **Automatic frame size detection.** The size is taken from the AC-3
  header (ATSC A/52, Table 5.18). Manual `Bytes per Frame` input from
  delaycut is no longer required.
- **Exact arithmetic.** Framerate is stored as a rational fraction
  (`24000/1001`, not `23.976`); the expansion ratio is computed with
  integers, so rounding error cannot accumulate.
- **Any framerate.** Not only the hard-coded 25/23.976, but any integer,
  decimal, or rational value, plus the aliases
  `pal`, `ntsc`, `film`, `ntsc-film`.
- **Streaming processing.** Memory usage is O(frame_size); files of any
  size are supported.
- **Validation.** The input file, AC-3 header, framerates, path conflicts,
  and output-file existence are all checked.
- **`--info` mode.** Inspect AC-3 parameters without converting.
- **CRC verification.** In `--info` mode CRC1/CRC2 of the first frame are
  verified; in `--repair` mode — every frame. On mismatch the frame is
  considered corrupted.
- **Recovery via silence.** In `--repair` mode corrupted frames are
  replaced with "silent" AC-3 frames of the same size, generated by the
  bundled libaften. Supported: 48/44.1/32 kHz, 1–6 channels, and all
  standard AC-3 bitrates — the stream duration is preserved for any
  configuration.
- **WAV/PCM → AC-3 encoding.** The `--encode` mode uses the bundled
  libaften: CBR/VBR, DRC profiles, DC/bandwidth/LFE filters,
  block switching, multithreading, and optional SIMD.
  The input may be a file or `-` (stdin); `--from`/`--to`
  paired with `--encode` re-pack the freshly-encoded AC-3 to
  the target framerate without re-encoding.

## 🔨 Building

### 📋 Requirements

- A compiler with C++23 and `<print>` support:
  - GCC 14+
  - Clang 17+ with libc++
  - MSVC 19.35+ (Visual Studio 2022 17.5+)
- CMake 3.20+

### ⌨️ Commands

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

The resulting binary is `build/AC3Syncer` (or `build/AC3Syncer.exe` on
Windows).

### ⚙️ CMake options

| Option | Default | Description |
|---|---|---|
| `AC3SYNCER_WARNINGS_AS_ERRORS` | `OFF` | Treat warnings as errors (for CI) |
| `AC3SYNCER_ENABLE_LTO` | `ON` | Enable link-time optimization in Release |
| `CMAKE_BUILD_TYPE` | `Release` | Build type |

Strict CI build:

```bash
cmake -S . -B build-release \
      -DCMAKE_BUILD_TYPE=Release \
      -DAC3SYNCER_WARNINGS_AS_ERRORS=ON
cmake --build build-release -j
```

### 📦 Installation

```bash
cmake --install build --prefix /usr/local
```

## 🚀 Usage

### 📝 Basic syntax

```
AC3Syncer --from <fps> --to <fps> [options] <input.ac3> <output.ac3>
AC3Syncer --info [options] <input.ac3>
AC3Syncer --encode [options] [--from <fps> --to <fps>] <input.wav|-> <output.ac3>
```

### 🎛️ Options

| Option | Description |
|---|---|
| `--from <fps>` | Source framerate (audio was mixed for this rate) |
| `--to <fps>` | Target framerate |
| `--frame-size <N>` | Explicit AC-3 frame size in bytes |
| `--repair` | Verify the syncword and CRC1/CRC2 of every frame. On syncword loss the stream is always re-synced to the next `0x0B77`; a missing frame is replaced with a silent template of the same size, and if no template is available — simply dropped |
| `-i`, `--info` | Print file parameters only |
| `--lang <code>` | Output language: `en` or `ru`. Default: auto-detect from the system locale |
| `-v`, `--verbose` | Print progress |
| `-f`, `--force` | Overwrite the output file |
| `-h`, `--help` | Show help |
| `--version` | Show version |

Both value forms are supported: `--from 25` and `--from=25`.

### 🎙️ Encoding (--encode)

The `--encode` mode encodes WAV/PCM to AC-3 via the bundled
libaften. It is the only mode that uses the encoder parameters.

| Option | Description |
|---|---|
| `--encode` | Enable encoding (WAV/PCM → AC-3) |
| `--bitrate <kbps>` | CBR bitrate (32..640); 0 = auto |
| `--vbr` | VBR (conflicts with `--bitrate`) |
| `--quality <0..1023>` | VBR quality target (default: 240) |
| `--drc-profile <p>` | `none` (default), `film-light`, `film-standard`, `music-light`, `music-standard`, `speech` |
| `--channels <N>` | Expected channel count (1..6); validates the header, does not override |
| `--dc-filter` | Enable DC high-pass |
| `--bw-filter` | Enable bandwidth low-pass |
| `--lfe-filter` | Enable LFE low-pass |
| `--block-switching` | Enable transient-adaptive block switching |
| `--threads <N>` | Encoder threads: 0 = auto, 1..32 |
| `--no-simd` | Disable runtime SIMD dispatch |
| `--raw-format <fmt>` | Raw PCM format: `s16le` (default), `s16be`, `s24le`, `s24be`, `s32le`, `s32be`, `f32le`, `f32be` |
| `--raw-channels <N>` | Raw PCM channel count (default: 2) |
| `--raw-rate <Hz>` | Raw PCM sample rate (default: 48000) |

The `--raw-*` flags are only used when the WAV header is not
detected. Encoder flags conflict with `--info`, `--repair` and
`--frame-size`. `--from`/`--to` are allowed for the encode +
convert combo (see below).

Examples:

```bash
AC3Syncer --encode --bitrate 448 --threads 4 in.wav out.ac3
AC3Syncer --encode --vbr --quality 300 --drc-profile film-standard in.wav out.ac3
AC3Syncer --encode --raw-format s24le --raw-channels 6 --raw-rate 48000 in.pcm out.ac3
```

### 📥 stdin and combo mode

`--encode` accepts `-` as the input filename — WAV/PCM is
read from stdin. `--from`/`--to` may be paired with
`--encode`: the freshly-encoded AC-3 is immediately
re-packed to the target framerate (no re-encoding).

```bash
# WAV from stdin → AC-3
cat in.wav | AC3Syncer --encode - out.ac3

# WAV from stdin → AC-3 → re-pack to 23.976
cat pal.wav | AC3Syncer --encode --from pal --to ntsc-film - out.ac3

# File → AC-3 → re-pack
AC3Syncer --encode --from pal --to ntsc-film in.wav out.ac3
```

The intermediate AC-3 is written to `<output>.encode.tmp`,
then `convert()` re-packs it into `<output>` (atomically via
its own `.tmp` and `.bak` when `--force`), and `.encode.tmp`
is deleted.

**Limitations:** stdout as output is not supported; empty
stdin is an error; `--repair` and `--frame-size` conflict
with `--encode`.

### 🎞️ Framerate formats

| Form | Example | Note |
|---|---|---|
| Integer | `25` | PAL, film |
| Decimal | `23.976` | Converted to `23976/1000` |
| Rational | `24000/1001` | Exact, no precision loss |
| Alias | `pal`, `film`, `ntsc`, `ntsc-film` | See the table below |

| Alias | Value | Typical use |
|---|---|---|
| `pal` | `25/1` | European video |
| `film` | `24/1` | Cinema film |
| `ntsc` | `30000/1001` ≈ 29.97 | American TV |
| `ntsc-film` | `24000/1001` ≈ 23.976 | Cinema, telecined to NTSC |

## 💡 Examples

### 🔍 Inspect file parameters

```bash
AC3Syncer --info movie.ac3
```

Output:

```
File:         movie.ac3
Frame size:   1792 bytes
Frames:       41847
Sample rate:  48000 Hz
Bitrate:      448 kbps
Channels:     6
Duration:     1339.104 s
    CRC:          valid
```

### 🔄 PAL → NTSC-film

```bash
AC3Syncer --from pal --to ntsc-film movie_pal.ac3 movie_ntsc.ac3
```

Audio is lengthened by roughly 4.27%: `25 / 23.976 ≈ 1.0427`. Duration
grows from 1339.1 s to 1396.3 s.

### 🔄 NTSC-film → PAL

```bash
AC3Syncer --from ntsc-film --to pal movie_ntsc.ac3 movie_pal.ac3
```

The inverse transform: audio is shortened by ~4.1%.

### 📊 With progress and overwrite

```bash
AC3Syncer -v -f --from 25 --to 23.976 in.ac3 out.ac3
```

Output on stderr:

```
  0/41847 frames (0 out)
  2092/41847 frames (2182 out)
  4184/41847 frames (4364 out)
  ...
```

### 🧩 Explicit frame size

If the file is corrupted or non-standard and the header cannot be parsed:

```bash
AC3Syncer --from 25 --to 23.976 --frame-size 1792 broken.ac3 fixed.ac3
```

The program will warn:

```
warning: no valid AC3 sync header in 'broken.ac3', using --frame-size 1792
```

## 🧮 Algorithm

### 💡 Basic idea

An AC-3 file is a sequence of fixed-size frames (e.g., 1792 bytes at
448 kbps 5.1 / 48 kHz). Each frame holds exactly 1536 samples. To change
duration, it is enough to change the number of frames:

- if the source framerate `from` is **greater** than the target `to`,
  the audio must be **lengthened** — some frames are duplicated;
- if `from` is **less** than `to`, the audio must be **shortened** — some
  frames are dropped.

Expansion ratio: `E = from / to`.

### ⚖️ Distribution of duplicates and drops

A naive "duplicate every Nth frame" approach produces uneven output near
the boundaries. Instead, an integer accumulator (Bresenham-like counter)
is used:

```
E = from / to = exp_num / exp_den     (irreducible fraction)

acc = 0
for each input frame:
    acc += exp_num
    while acc >= exp_den:
        write(frame)
        acc -= exp_den
```

Duplicates and drops are spread evenly across the whole file rather than
clustered at the beginning or the end. Integer arithmetic prevents any
rounding error accumulation even over millions of frames.

### 🔢 Example: PAL → NTSC-film

`from = 25`, `to = 24000/1001`. Then:

```
E = 25 / (24000/1001) = 25 * 1001 / 24000 = 25025 / 24000 = 1001 / 960
```

That is, for every 960 input frames, 1001 output frames are produced. Of
960 frames, 41 are duplicated, distributed evenly.

## 📏 Frame size detection

The AC-3 frame size is uniquely determined by two header fields:

- `fscod` (2 bits) — sample rate: 48, 44.1, or 32 kHz;
- `frmsizecod` (6 bits, 0..37) — bitrate index.

The `(fscod, frmsizecod)` pair yields the size in 16-bit words via the
A/52 table (Table 5.18). The full size in bytes is `words * 2`, including
the 2-byte syncword prefix.

If `fscod == 3`, `frmsizecod > 37`, or `bsid > 8` (E-AC3), the header is
considered invalid.

## ⚠️ Limitations

- **AC-3 only, no E-AC3.** The E-AC3 format (Dolby Digital Plus,
  `bsid > 8`) uses variable frame sizes and is not supported.
- **CRC is read but not written.** CRC1/CRC2 of the first frame are
  verified in `--info`; every frame is verified in `--repair`. When
  duplicating or dropping, the frame bytes are not modified, so the
  stored CRCs remain valid. Recomputing CRCs after modifying the payload
  (VBR→CBR patching, as in the original) is not implemented.
- **Not a time-stretch.** Duplicating and dropping whole frames
  (~32 ms each) is acceptable for a ~4% speed shift, but at larger
  ratios artifacts may become audible. For high-quality duration change,
  a full resampler/time-stretch (e.g., `sox`, `ffmpeg`) is required.
- **Silence templates — 48/44.1/32 kHz, 1–6 channels.** In `--repair`
  mode corrupted frames are replaced with silence generated dynamically
  by the bundled libaften (AC-3 encoder). All standard AC-3
  configurations are supported: 48/44.1/32 kHz, 1–6 channels, any
  standard bitrate. If libaften fails to encode a frame for some reason,
  the frame is dropped and the stream is re-synced to the next syncword.
- **`--from == --to`.** When framerates match, the output file becomes a
  byte-for-byte copy of the input; a corresponding warning is printed on
  stderr.

## 📊 Comparison with the original

| Aspect | Original (Java) | AC3Syncer 2.1 (C++23) |
|---|---|---|
| Frame size | Manual, from delaycut | Auto-detected from the header |
| FPS | Hard-coded values | Any integer/decimal/rational |
| Precision | Floating point | Integer arithmetic |
| Memory | Whole file | O(frame_size), streaming |
| CLI | GUI (Swing + JGoodies) | CLI with `--from`/`--to`/`--info` |
| Validation | Minimal | Full (header, paths, parameters) |
| Binary size | ~92 KB + JRE | ~350–500 KB (libaften + CRC) |
| Dependencies | JGoodies Forms, JRE | libaften (LGPL-2.1), standard library |
| VERSIONINFO (Windows) | no | FileVersion/ProductName in exe properties |
| UI language | English only | ru/en, auto-detect + `--lang` |

## 🔢 Exit codes

| Code | Meaning |
|---|---|
| `0` | Success |
| `1` | Runtime error (file not found, not AC-3, write error) |
| `2` | Command-line argument error |

## 🗂️ Project layout

```
AC3Syncer/
├── CMakeLists.txt
├── build_ucrt64.sh
├── README.md
├── LICENSE
├── src/
│   ├── main.cpp          — entry point, mode dispatcher
│   ├── cli.hpp/cpp       — command-line argument parser
│   ├── rational.hpp      — exact framerate representation
│   ├── ac3.hpp/cpp       — AC-3 header parser (ATSC A/52)
│   ├── crc.hpp/cpp       — CRC16 verification (ATSC A/52 §5.4.3)
│   ├── silence.hpp/cpp   — silent AC-3 frame generator (via libaften)
│   ├── i18n.hpp/cpp      — bilingual interface (en/ru)
│   ├── bitread.hpp       — big-endian read primitives
│   ├── converter.hpp/cpp — analysis and conversion
│   └── mem.hpp           — aligned malloc and AlignedArray<T>
└── third_party/
    └── libaften/         — AC-3 encoder (LGPL-2.1-or-later)
```

## 📜 License

This project is distributed under the **GNU Lesser General Public
License, version 2.1** (LGPL-2.1) or, at your option, any later version.
Full text in the `LICENSE` file.

Every source file carries the SPDX identifier `LGPL-2.1-or-later`.

### 🧩 Third-party components

`third_party/libaften/` — Aften: A/52 audio encoder
(Copyright © 2006–2007 Justin Ruggles, Prakash Punnoor and others),
distributed under LGPL-2.1-or-later; full text in
`third_party/libaften/COPYING`.

### ❓ Why LGPL-2.1

After integrating libaften, the hard-coded silence tables and the GPLv2
code from AC3 Cutter were removed: `src/silence.cpp` now uses libaften
(LGPL-2.1) to generate frames dynamically, and the CRC module is an
independent implementation of the public ATSC A/52 specification. The
rest of AC3Syncer is original code by the project contributors,
previously distributed under GPL-2.0-or-later; the authors considered it
possible to relicense it under LGPL-2.1-or-later.

### 🔗 Static linking of libaften and LGPL §6

AC3Syncer statically links libaften (LGPL-2.1-or-later).
Under LGPL-2.1 §6, distributing the binary requires giving
the recipient the ability to relink the application against a
modified version of libaften. This is satisfied by publishing
the complete source code of the project (including
`third_party/libaften/`) under the same license: the recipient
can rebuild `libaften.a` and relink `AC3Syncer` using the
standard CMake targets (`cmake --build`).

## 🔗 References

- [ATSC A/52 — Digital Audio Compression Standard (AC-3, E-AC-3)](https://www.atsc.org/standards/)
- [FFmpeg AC3 decoder](https://ffmpeg.org/) — for result verification
- [delaycut](https://github.com/dsp2001/delaycut) — utility for working
  with AC-3 delays
