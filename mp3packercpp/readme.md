# mp3packercpp

> **Lossless MP3 optimizer** — уменьшает размер MP3-файлов без потери качества,
> переупаковывая Huffman-деревья и пересчитывая битовый резервуар.

[![C++23](https://img.shields.io/badge/C%2B%2B-23-blue.svg)](https://en.cppreference.com/w/cpp/23)
[![Platform](https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20Windows-lightgrey.svg)]()
[![License](https://img.shields.io/badge/license-MIT-green.svg)](LICENSE)
[![SIMD](https://img.shields.io/badge/SIMD-SSE4.1%20%7C%20AVX2%20%7C%20AVX--512-orange.svg)]()

[🇷🇺 Русский](#-русская-версия) · [🇬🇧 English](#-english-version)

---

## 🇷🇺 Русская версия

## 📑 Содержание

- [Что это?](#-что-это)
- [Возможности](#-возможности)
- [Скорость и результаты](#-скорость-и-результаты)
- [Установка](#-установка)
  - [Из исходников](#из-исходников)
  - [Готовые бинарники](#готовые-бинарники)
- [Использование](#-использование)
  - [Основные команды](#основные-команды)
  - [Управление битрейтом](#управление-битрейтом)
  - [Пакетная обработка](#пакетная-обработка)
  - [Примеры](#примеры)
- [Архитектура](#-архитектура)
  - [Пайплайн](#пайплайн)
  - [Модули](#модули)
  - [SIMD-диспетчеризация](#simd-диспетчеризация)
- [Сборка](#-сборка)
  - [Требования](#требования)
  - [Опции CMake](#опции-cmake)
  - [Примеры сборки](#примеры-сборки)
- [Troubleshooting](#-troubleshooting)
  - [libstdc++exp и `std::print`](#libstdcexp-и-stdprint)
    - [Прочистка CMake-кэша](#прочистка-cmake-кэша)
- [Тестирование](#-тестирование)
- [Производительность](#-производительность)
- [Ограничения](#-ограничения)
- [API для разработчиков](#-api-для-разработчиков)
- [Лицензия](#-лицензия)
- [Благодарности](#-благодарности)

---

## 💡 Что это?

**mp3packercpp** — современный C++23-порт оригинального
[mp3packer](https://github.com/reedacartwright/mp3packer) (написанного на OCaml).
Утилита выполняет **lossless-оптимизацию** MP3-файлов: она **не перекодирует**
аудио, а переупаковывает существующие данные внутри MPEG-1/2 Layer III
фреймов, добиваясь меньшего размера файла без ухудшения качества звука.

Что делает оптимизатор:

1. **Агрессивная перекомпрессия Хаффмана** — для каждого блока `big_values`
   перебираются все 30 валидных таблиц Хаффмана (4 и 14 отсутствуют)
   коэффициенты короче всего.
2. **Пересчёт битового резервуара** — алгоритм находит оптимальное
   распределение `main_data_begin` между кадрами, устраняя «пустые»
   байты padding.
3. **Конвертация VBR ↔ CBR** — lossless-преобразование переменного битрейта
   в постоянный и обратно.
4. **Управление минимальным битрейтом** — флаг `-b` поднимает нижнюю
   границу битрейта (для совместимости со старыми плеерами).
5. **Управление размещением данных** — флаги `-r` / `-R` настраивают
   агрессивность использования битового резервуара.

Экономия достигается рекомпрессией Хаффмана и **покадровым понижением
битрейта** до минимального слота, в который помещается payload (с
проверкой выполнимости резервуара и откатом при невалидном плане).
Рекомпрессия Хаффмана сама по себе размер не уменьшает. Отключить
понижение можно флагом `--no-shrink`. Величина экономии зависит от
источника; измеряйте на своём корпусе (`--estimate`, `--dry-run`).
Файл на выходе **бит-в-бит декодируется** в тот же PCM, что и вход;
исходный LAME-тег (gapless, ReplayGain, идентификатор энкодера) сохраняется.

---

## ✨ Возможности

### Функциональность

| Возможность | Флаг / API | Статус |
| :--- | :--- | :---: |
| Lossless-оптимизация | `--optimize` (по умолчанию) | ✅ |
| Агрессивная рекомпрессия Хаффмана | `cfg.huffman.brute_force` | ✅ |
| Конвертация VBR → CBR | `--cbr <kbps>` | ✅ |
| Конвертация CBR → VBR | `--vbr` | ✅ |
| Только рекомпрессия | `--recompress` | ✅ |
| Анализ без записи | `--analyze` | ✅ |
| Оценка экономии | `--estimate` | ✅ |
| Минимальный битрейт | `-b <kbps>` | ✅ |
| Placement: forward/backward | `-R` / `-r` | ✅ |
| Пакетная обработка директорий | `<dir>` аргумент | ✅ |
| Многопоточность | `--jobs N` | ✅ |
| Per-granule верификация | `verify_granule_recompression` | ✅ |
| Три региона `table_select` | `recompress_big_values_regions` | ✅ |
| XING / Info заголовки | автоматически | ✅ |
| LAME tag | автоматически | ✅ |
| VBRI | читается и пишется | ✅ |
| ID3v2 / ID3v1 | сохраняются verbatim | ✅ |
| Unicode-пути | `unicode_path.hpp` | ✅ |
| Отмена по Ctrl+C | `SIGINT` handler | ✅ |

### Платформы

| Платформа | Архитектура | SIMD |
| :--- | :--- | :--- |
| Linux | x86_64 | SSE4.1 / AVX2 / AVX-512 |
| macOS | x86_64 | SSE4.1 / AVX2 / AVX-512 |
| macOS | arm64 | Scalar (Rosetta does not expose AVX-512) |
| Windows (GCC/MinGW, Clang) | x86_64 | SSE4.1 / AVX2 / AVX-512 |
| Windows (MSVC) | x86_64 | Scalar (no target attributes; kernels excluded) |
| Любая | ARM64, RISC-V | Scalar (portable) |

---

## ⚡ Скорость и результаты

> **Ориентировочные оценки.** Числа ниже иллюстративные; воспроизводите замеры на своём корпусе и железе (`bench/`, `--estimate`).

### Экономия размера

| Тип файла | Типичная экономия | Примечание |
| :--- | ---: | :--- |
| CBR 128 kbps | **5–15%** | Есть «пустые» кадры |
| CBR 320 kbps | **10–25%** | Много места в padding |
| VBR (LAME) | **0–3%** | Уже оптимизирован |
| ABR (LAME --abr) | **2–5%** | ABR распознаётся по доминирующему
  битрейту (≥ 90% кадров); см. `BitrateMode::ABR` |
| VBR (старые кодеки) | **5–10%** | Неэффективные таблицы |
| Тихие пассажи | **20–40%** | Много нулевых коэффициентов |

### Скорость обработки

| SIMD | 10 МБ файл | Пропускная способность |
| :--- | ---: | ---: |
| Scalar | ~40 мс | ~250 МБ/с |
| SSE4.1 | ~20 мс | ~500 МБ/с |
| AVX2 | ~15 мс | ~660 МБ/с |
| **AVX-512** | **~10 мс** | **~1 ГБ/с** |

На 8-ядерном CPU с NVMe пропускная способность batch-обработки
составляет порядка **1.5 ГиБ/с** (см. таблицу «Пакетная обработка»).

---

## 📥 Установка

### Из исходников

Требуется C++23-компилятор (GCC 14+, Clang 18+, MSVC 19.36+).

```bash
git clone https://github.com/buba5473/mp3packercpp.git
cd mp3packercpp

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel $(nproc)

sudo cmake --install build
```

### Готовые бинарники

Загляните в releases

---

## 🖥 Использование

### Основные команды

```
mp3packer [опции] input.mp3 [-o output.mp3]
mp3packer [опции] /music/library/ [-o /optimized/]
```

| Режим | Описание |
| :--- | :--- |
| `--optimize` | Оптимизация с сохранением раскладки битрейтов (по умолчанию) |
| `--cbr <kbps>` | Конвертация в CBR с указанным битрейтом |
| `--abr <kbps>` | Конвертация в ABR с указанным средним битрейтом |
| `--vbr` | Конвертация в VBR (минимальный размер) |
| `--recompress` | Только рекомпрессия Хаффмана: раскладка битрейтов входа сохраняется; размещение резервуара пересчитывается политикой `-r`/`-R` |
| `--analyze` | Анализ без записи |
| `--estimate` | Оценка экономии без записи |

### Управление битрейтом

| Флаг | Описание |
| :--- | :--- |
| `--no-shrink` | Отключить покадровое понижение битрейта |
| `--shrink` | Включить понижение (по умолчанию) |
| `-b, --min-bitrate N` | Поднять минимальный битрейт до N kbps |
| `-r` | Push-backward: сбрасывать резервуар на каждом кадре (byte-aligned, стримингово-дружелюбно) |
| `-R` | Push-forward: максимизирующее размещение резервуара. Байтовая раскладка совпадает с дефолтом; флаг открывает `--fill-reservoir` |
| `--max-frames N` | Ограничить число обрабатываемых кадров на файл (0 = без лимита) |
| `--dry-run` | Модификатор: выбранный режим без записи результата (сам по себе — как `--estimate`) |

> `--dry-run` с каталогом и `--optimize` выполняет **полный** пайплайн по каждому файлу (`DirProcessorConfig::dry_run`), но ничего не пишет и не удаляет. Одиночный `--dry-run` по-прежнему эквивалентен `--estimate` (быстрая Huffman-оценка).

Флаги `-r` и `-R` взаимоисключающие.

### Пакетная обработка

| Опция | Описание |
| :--- | :--- |
| `--recursive` / `--no-recursive` | Рекурсия в подкаталоги (по умолчанию: да) |
| `--follow-symlinks` | Следовать по симлинкам |
| `--include-hidden` | Обрабатывать скрытые файлы |
| `--jobs N` | Число рабочих потоков |
| `--skip-existing` | Пропускать файлы, для которых output существует |
| `--force, -f` | Перезаписывать существующий output |
| `--delete-input` | Удалить input после успешной обработки |
| `--tolerate-bad-frames`, `--skip-bad-frames` | Терпеть битые кадры: смена 2-канального режима применяется автоматически, остальные битые кадры пропускаются |
| `--debug-parse` | Подробный лог парсера в stderr (также через env `MP3PACKER_DEBUG_PARSE=1`) |

### Примеры

#### Оптимизация одного файла

```bash
$ mp3packer music.mp3
Optimizing music.mp3 (2278496 bytes)...
[100%] 2297/2297 frames  ratio 0.943  0.42s elapsed

─── Input ───────────────────────────────────────────────
  Size              : 2278496 bytes
  Frames            : 2297
  Mode              : CBR
  Avg bitrate       : 128 kbps

─── Output ──────────────────────────────────────────────
  Size              : 2148928 bytes
  Mode              : CBR

─── Savings ─────────────────────────────────────────────
  Bytes saved       : +129568 (5.69%)
  Compression ratio : 0.943

Wrote music.optimized.mp3 (2148928 bytes)
```

#### Конвертация VBR в CBR

```bash
$ mp3packer --cbr 128 vbr_music.mp3 -o cbr_music.mp3
```

#### Пакетная обработка библиотеки в 8 потоков

```bash
$ mp3packer /music/library/ -o /optimized/ --jobs 8
Enumerating /music/library/...

[ 45%] 555/1234 files  saved +5.6 MiB  3.2s
...

─── Batch summary ───────────────────────────────────────
  Files processed   : 1234
  Succeeded         : 1230
  Failed            : 4
  Total input       : 5.60 GiB
  Total output      : 5.10 GiB
  Bytes saved       : +512.4 MiB (8.94%)
  Wall time         : 3m42s
  Throughput        : 5.56 files/s, 1.51 GiB/s
```

#### Быстрая оценка экономии

```bash
$ mp3packer --estimate big_file.mp3
Estimated savings: 3456789 bytes (12.34%)
  Input:  28027904 bytes
  Output: 24571115 bytes (estimated)
```

#### Минимальный битрейт 192 kbps

```bash
$ mp3packer -b 192 -r vbr_file.mp3
```

#### Возобновление прерванной обработки

```bash
$ mp3packer /music/library/ -o /optimized/ --skip-existing
Skipped 850 (output exists).
Processing 384 files...
```

#### Dry-run на директории

```bash
$ mp3packer /music/library/ --dry-run
Estimating savings for 1234 files...
─── Estimate summary ────────────────────────────────
  Files OK          : 1234
  Files failed      : 0
  Total input       : 5.60 GiB
  Estimated savings : +512.4 MiB
  Percent saved     : 8.94%
```

#### Диагностика SIMD

```bash
$ mp3packer --version -v
mp3packercpp 2.0.0
License: MIT
Homepage: https://github.com/buba5473/mp3packercpp

Platform: Linux
SIMD ISA: avx-512
CPU features: avx-512 (512-bit SIMD)
```

---

## 🏗 Архитектура

### Пайплайн

```
┌─────────────────────────────────────────────────────────────────┐
│  Input bytes (MP3-файл)                                         │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  Mp3Parser                                                       │
│    ├── ID3v2 skip                                                │
│    ├── Frame sync scan                                           │
│    ├── Side info parsing                                         │
│    └── Huffman decode → DecodedFrame[]                           │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  HuffmanRecompressor                                             │
│    └── Brute-force 30 таблиц для каждой big_values области       │
│        (ускорено через AVX-512 / AVX2 / SSE4.1)                  │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  OutputMode (Preserve / ForceCbr / ForceVbr / RecompressOnly)   │
│    ├── VbrToCbrConverter                                         │
│    └── CbrToVbrConverter                                         │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  BitrateController (-b, -r, -R)                                  │
│    ├── Bitrate floor (frame-level raise)                         │
│    └── Placement policy (reservoir hint)                         │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  BitReservoirSolver                                              │
│    └── main_data_begin[] для каждого кадра                       │
│        (SIMD prefix sums + O(n) forward pass)                    │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  FramePacker                                                     │
│    ├── Header serialization                                      │
│    ├── Side info serialization                                   │
│    ├── Main data (scalefactors verbatim + Huffman)               │
│    └── CRC (optional)                                            │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  Output assembly                                                 │
│    ├── ID3v2 (verbatim from input)                               │
│    ├── XING / LAME header (VBR output)                           │
│    ├── Frames                                                    │
│    └── ID3v1 (verbatim from input)                               │
└─────────────────────────────────────────────────────────────────┘
```

### Модули

```
src/
├── core/                          Ядро проекта
│   ├── types.hpp                  Общие типы (u8..i64, ByteView, Result)
│   ├── parse.hpp/.cpp             Парсер MP3-потока
│   ├── huffman.hpp/.cpp           Huffman recompression
│   ├── huffman_tables.cpp         таблицы ISO/IEC 11172-3 B.7 + count1
│   ├── bit_reservoir.hpp/.cpp     Bit reservoir solver
│   ├── frame_packer.hpp/.cpp      Frame assembly
│   ├── vbr_cbr.hpp/.cpp           VBR ↔ CBR conversion
│   ├── bitrate_ctrl.hpp/.cpp      -b, -r, -R
│   ├── lame_header.hpp/.cpp       XING / LAME / VBRI
│   └── optimizer.hpp/.cpp         Оркестратор пайплайна
│
├── simd/                          SIMD-ядра
│   ├── dispatch.hpp/.cpp          CPUID detect + runtime dispatch
│   ├── huffman_sse41.hpp/.cpp     SSE4.1 fallback (Penryn..Ivy)
│   ├── huffman_avx2.hpp/.cpp      AVX2 fallback (Haswell..Coffee)
│   └── huffman_avx512.hpp/.cpp    AVX-512 (Skylake-X..Zen 4+)
│
├── platform/                      Платформенная поддержка
│   └── unicode_path.hpp/.cpp      Unicode-safe path handling
│
└── cli/                           CLI-интерфейс
    ├── main.cpp                   Точка входа + парсинг argv
    └── dir_processor.hpp/.cpp     Пакетная обработка директорий
```

### SIMD-диспетчеризация

Каждый SIMD-модуль предоставляет **одинаковый API** для cost-estimation
Huffman-таблиц. Выбор реализации происходит **во время выполнения** через
CPUID-детект:

```
┌──────────────────────────────────────────────────────────────┐
│  simd::detect_isa()   (кэшировано, ~1 загрузка)              │
└──────────────────────────────────────────────────────────────┘
        │
        ├── Isa::Avx512  →  simd::dispatch::compute_region_cost
        │                     (~10× vs scalar)
        │
        ├── Isa::Avx2    →  simd::dispatch::avx2::compute_region_cost
        │                     (~5× vs scalar)
        │
        ├── Isa::Sse41   →  simd::dispatch::sse41::compute_region_cost
        │                     (~2.6× vs scalar)
        │
        └── Isa::Scalar  →  core::compute_region_cost_scalar
                              (~1× baseline)
```

**Ключевая особенность**: обнаружение CPUID проверяет **и** CPU,
**и** OS XSAVE state (XCR0). Это защищает от SIGILL на старых ядрах
Windows и VMs, где CPUID сообщает о поддержке AVX/AVX-512, но
операционная система не сохраняет ZMM/YMM-регистры между контекстами.

См. [`src/simd/dispatch.cpp`](src/simd/dispatch.cpp) для деталей.

---

## 🔧 Сборка

### Требования

| Компонент | Минимум |
| :--- | :--- |
| CMake | 3.28 |
| C++ | C++23 (**GCC 14+**, Clang 18+, MSVC 19.36+) |
| libstdc++exp | Часть GCC 14+; нужна для `std::print`. См. [Troubleshooting](#libstdcexp-и-stdprint) |
| Опционально | minimp3 (для golden tests), GoogleTest, Google Benchmark |

> **GCC 14+** — минимальная поддерживаемая версия; GCC 13 не компилируется (`static_assert(__cplusplus >= 202302L)`).

### Опции CMake

| Опция | По умолчанию | Описание |
| :--- | :---: | :--- |
| `MP3PACKER_BUILD_TESTS` | ON | Собирать тесты (glob-обнаружение файлов) |
| `MP3PACKER_BUILD_BENCHMARKS` | OFF | Собирать бенчмарки (glob) |
| `MP3PACKER_BUILD_CLI` | ON | Собирать CLI |
| `MP3PACKER_ENABLE_LTO` | ON | Link-time optimization |
| `MP3PACKER_ENABLE_NATIVE` | OFF | `-march=native` (не для распространения) |
| `MP3PACKER_BASELINE_MARCH` | x86-64-v2 | Базовый `-march` для всего бинарника (v2 = Nehalem+/Bulldozer+) |
| `MP3PACKER_INSTALL_HEADERS` | ON | Устанавливать публичные заголовки |
| `MP3PACKER_FETCH_MINIMP3` | ON | Авто-загрузка minimp3 для PCM-тестов |
| `MP3PACKER_MINIMP3_DIR` | third_party/minimp3 | Путь к заголовкам minimp3 |
| `MP3PACKER_ENABLE_SSE41` | ON | SSE4.1-ядра |
| `MP3PACKER_ENABLE_AVX2` | ON | AVX2-ядра |
| `MP3PACKER_ENABLE_AVX512` | ON | AVX-512-ядра |
| `MP3PACKER_ENABLE_ASAN` | OFF | ASan из системного тулчейна / пакетов MSYS2 |
| `MP3PACKER_ENABLE_UBSAN` | OFF | UBSan из системного тулчейна / пакетов MSYS2 |
| `MP3PACKER_ENABLE_PGO` | OFF | Profile-Guided Optimization |
| `MP3PACKER_STATIC_RUNTIME` | OFF | Статическая линковка libstdc++ |
| `MP3PACKER_WARNINGS_AS_ERRORS` | OFF | `-Werror` |
| `STDCXXEXP_LIBRARY` | auto | Путь к `libstdc++exp.a` (GCC 14+, для `std::print`). Обычно находится через `find_library`; задаётся вручную, если auto-detect не справился. См. [Troubleshooting](#libstdcexp-и-stdprint) |

### Примеры сборки

**Минимальная Release-сборка:**

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel $(nproc)
```

**Максимальная производительность:**

```bash
cmake -S . -B build-perf \
      -DCMAKE_BUILD_TYPE=Release \
      -DMP3PACKER_ENABLE_NATIVE=ON \
      -DMP3PACKER_BUILD_TESTS=OFF
cmake --build build-perf --parallel $(nproc)
```

**Отладочная сборка:**
```bash
cmake -S . -B build-dbg \
  -DCMAKE_BUILD_TYPE=Debug
cmake --build build-dbg --parallel $(nproc)
ctest --test-dir build-dbg --output-on-failure -j8
```

**PGO (двухстадийная сборка):**

```bash
# Стадия 1: генерация профиля
cmake -S . -B build-pgo -DCMAKE_BUILD_TYPE=Release -DMP3PACKER_ENABLE_PGO=ON
cmake --build build-pgo --parallel
./build-pgo/bin/mp3packer_tests        # прогрев
./build-pgo/bin/mp3packer corpus/*.mp3 # реалистичная нагрузка

# Стадия 2: использование профиля
rm -rf build-pgo/CMakeCache.txt build-pgo/CMakeFiles
cmake -S . -B build-pgo -DCMAKE_BUILD_TYPE=Release -DMP3PACKER_ENABLE_PGO=ON
cmake --build build-pgo --parallel
```

**MSYS2 (среда определяется автоматически: UCRT64 = GCC, CLANG64 = Clang + libc++; ASan / trace):**

```bash
./build_msys2.sh                 # Release        -> build-clang64
./build_msys2.sh --trace         # trace          -> build-clang64-trace
./build_msys2.sh --asan          # ASan           -> build-clang64-asan
./build_msys2.sh --asan-trace    # ASan + trace   -> build-clang64-asan-trace
```

> CI покрывает UCRT64 (GCC); CLANG64-сборка проверяется локально.
> В UCRT64 каталоги сборки — `build-ucrt64` / `build-ucrt64-trace`; примеры выше показаны для CLANG64.
> В UCRT64 `--asan` / `--asan-trace` отвергаются: ASan доступен только в CLANG64 (пакетный compiler-rt) либо на Linux/macOS через `cmake/BuildAsan.cmake`.
> ASan на CLANG64 берётся из пакетного `compiler-rt` (динамический runtime).

**Упаковка (DEB / RPM / TGZ):**

```bash
cd build && cpack -G "TGZ;DEB;RPM"
```

---

## 🛠 Troubleshooting

### libstdc++exp и `std::print`

**Симптом.** Линковка `mp3packer` падает:

```
undefined reference to `std::__open_terminal(_iobuf*)`
undefined reference to `std::__write_to_terminal(void*, std::span<char, ...>)`
```

**Причина.** Начиная с **GCC 14** реализация `std::print` для
терминального вывода вынесена в отдельную экспериментальную
библиотеку **`libstdc++exp.a`**. Заголовок `<print>` объявляет
символы, но их определения живут **не** в `libstdc++.a`, а в
`libstdc++exp`. Без явной линковки компоновщик видит только
объявления.

**Решение.** `CMakeLists.txt` автоматически находит и подключает
`libstdc++exp`, если компилятор — GCC 14+:

```cmake
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
   AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "14")
    find_library(STDCXXEXP_LIBRARY NAMES stdc++exp)
    target_link_libraries(mp3packer PRIVATE ${STDCXXEXP_LIBRARY})
endif()
```

Если библиотека не найдена, **конфигурация CMake падает с явной
подсказкой**, а не с cryptic linker-error:

```
libstdc++exp not found — required by std::print with GCC 16.2.0.
On MSYS2 UCRT64: pacman -S --force mingw-w64-ucrt-x86_64-gcc
On Debian/Ubuntu: apt install g++-16
```

**Ручное указание пути** (если `find_library` не справился,
например из-за нестандартного toolchain):

```bash
cmake -S . -B build-ucrt64 -G Ninja \
    -DSTDCXXEXP_LIBRARY=/ucrt64/lib/gcc/x86_64-w64-mingw32/16.2.0/libstdc++exp.a
```

**Типичные пути по платформам:**

| Платформа | Где искать |
| :--- | :--- |
| MSYS2 UCRT64 | `C:/msys64/ucrt64/lib/gcc/x86_64-w64-mingw32/<ver>/libstdc++exp.a` |
| Debian / Ubuntu | `/usr/lib/gcc/x86_64-linux-gnu/<ver>/libstdc++exp.a` |
| Fedora / RHEL | `/usr/lib/gcc/x86_64-redhat-linux/<ver>/libstdc++exp.a` |
| macOS (Homebrew GCC) | `$(brew --prefix gcc)/lib/gcc/<ver>/libstdc++exp.a` |

**Альтернативы:**

- **Clang 18+ / MSVC 19.36+** — `std::print` реализован иначе, `libstdc++exp` не нужен.
- **GCC 13** — не поддерживается: `static_assert(__cplusplus >= 202302L)` отклоняет его значение `202100L`; `std::print` также лишён терминальной поддержки.
- **Только библиотека** — `-DMP3PACKER_BUILD_CLI=OFF`: ядро `mp3packercore` **не использует** `std::print`, поэтому `libstdc++exp` для него не требуется.

---


### Прочистка CMake-кэша

**Симптом.** После изменения `CMakeLists.txt` (например, обновления
`find_library(STDCXXEXP_LIBRARY)`) поведение не меняется — сборка
по-прежнему падает или, наоборот, использует устаревший путь.

**Причина.** CMake-кэш (`build-*/CMakeCache.txt`) сохраняет
результаты `find_library` и других probe-вызовов. При повторном
`cmake -S . -B build-*` старые значения не перепроверяются.

**Решение.** Полный сброс сборочного каталога:

```bash
rm -rf build-ucrt64
./build_msys2.sh
```

Или точечно:

```bash
cmake -S . -B build-ucrt64 -USTDCXXEXP_LIBRARY
```

Флаг `-U<var>` удаляет переменную из кэша, заставляя `find_library`
выполниться заново.

---

## 🧪 Тестирование

### Unit-тесты

> **Статус покрытия:** `tests/unit`, `tests/cli`, `tests/golden` заполнены;
> таргеты создаются автоматически через `file(GLOB ... CONFIGURE_DEPENDS)`.
> Активный регрессионный слой: встроенная батарея `--self-test`
> (17 инвариантов + синтетический корпус + PCM через minimp3 + fuzz-lite),
> fuzz-таргеты и `scripts/test_*.sh`. CI запускает `--self-test --depth full`.

> **Примечание:** все тестовые файлы из `tests/unit`, `tests/cli`,
> `tests/golden` подхватываются автоматически через
> `file(GLOB ... CONFIGURE_DEPENDS)` — правка сборки при добавлении
> новых тестов не требуется. Fuzz-таргеты собираются только под Clang
> и пропускаются с диагностическим сообщением на других компиляторах.

```bash
cmake --build build --target check
```

Или через ctest:

```bash
ctest --test-dir build --output-on-failure -j8
```

Фильтрация по метке:

```bash
ctest --test-dir build -L unit    # только unit
ctest --test-dir build -L golden  # только golden
```

### Fuzz-тесты

Требуется Clang:

```bash
cmake -S . -B build-fuzz \
      -DCMAKE_BUILD_TYPE=Debug \
      -DCMAKE_CXX_COMPILER=clang++ \
      -DMP3PACKER_BUILD_TESTS=ON
cmake --build build-fuzz --target mp3packer_fuzz_repack

./build-fuzz/bin/mp3packer_fuzz_repack corpus/ -max_total_time=300
```

### Golden-тесты (round-trip verification)

Golden-тесты выполняют **структурную** (покадровую) lossless-
верификацию: `Mp3Optimizer::verify_round_trip` пере-парсит выход
и сравнивает декодированное представление кадров с входом.

PCM-level проверка реализована в `--self-test` (этап PCM)
через обёртку `core/decoder.hpp` (`decode_mp3_to_pcm16`). Без minimp3
тест само-пропускается. Включить авто-загрузку:
`-DMP3PACKER_FETCH_MINIMP3=ON`.

#### Чем `huffman_tables.cpp` отличается от `minimp3`?

Это **разные** вещи, не взаимозаменяемые:

| | `src/core/huffman_tables.{cpp,h}` | `minimp3` |
| :--- | :--- | :--- |
| Что | Статические таблицы кодов Хаффмана (ISO 11172-3 Table B.7) | Полный MP3→PCM декодер |
| Роль | **Данные** для нашего Huffman-кодека | Декодирует всю цепочку до PCM-сэмплов |
| Кто использует | `parse.cpp`, `frame_packer.cpp`, `huffman.cpp` | `core/decoder.cpp` → `--self-test` (этап PCM) |
| Назначение | Переупаковка кадров бит-в-бит | PCM-level verification: `PCM(in) == PCM(out)` |

`huffman_tables.cpp` **не выдаёт PCM** — это лишь коды для Huffman-энкодера
и lookup-таблицы для декодера. Проверка «звук на выходе идентичен входу»
реализована в `--self-test` (этап PCM) через `minimp3`; golden-тесты
используют **структурную** верификацию (сравнение декодированных
Huffman-коэффициентов, side-info и scalefactors между входом и выходом),
что тоже гарантирует lossless-корректность, но на уровне промежуточного
представления, а не PCM.

```bash
ctest --test-dir build -L golden -V
```

### Бенчмарки

```bash
cmake -S . -B build-bench -DMP3PACKER_BUILD_BENCHMARKS=ON \
      -DMP3PACKER_ENABLE_NATIVE=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-bench --parallel
./build-bench/bin/mp3packer_bench --benchmark_format=json > bench.json
```

### Интеграционные тесты (скрипты)

Требуют `lame`, `ffmpeg` и (опционально) `mpg123`/`mp3val`. При их отсутствии скрипт корректно пропускается.

- **`scripts/test_matrix.sh`** — комбинаторный корпус (MPEG version × channel mode × bitrate × CRC × тип сигнала). Для каждого случая — PCM-верификация через ffmpeg и проверка детерминизма `--serial` vs `--jobs N`. Глубина: `MATRIX_DEPTH=quick|default|full`.
- **`scripts/test_regression.sh`** — кросс-декодерная PCM-верификация (ffmpeg, lame, mpg123 одновременно), проверка через `mp3val` и идемпотентность повторной упаковки.
- **`scripts/test_random.sh`** — рандомизированный корпус с воспроизводимым `SEED` и настраиваемым `N_CASES`.

Регистрируются как `ctest`-тесты с метками `integration;test_matrix|test_regression|test_random`
(только на UNIX + `MP3PACKER_BUILD_CLI=ON`).

### Внутренний декодер (minimp3)

`src/core/decoder.hpp` предоставляет `decode_mp3_to_pcm16(ByteView)` —
тонкую обёртку над minimp3, используемую golden-тестами для PCM-верификации.
Это **единственное место** в проекте, где определяется
`MINIMP3_IMPLEMENTATION`; все тесты используют `decode_mp3_to_pcm16()`.

- `-DMP3PACKER_FETCH_MINIMP3=ON` — авто-загрузка minimp3; функция
  возвращает декодированный PCM.
- Без minimp3 — функция возвращает `DecodeError::Unsupported`,
  тест само-пропускается.
- Продакшен (CLI, оптимизатор) не вызывает `decode_mp3_to_pcm16()`.

---

## 📊 Производительность

> **Ориентировочные оценки.** Числа ниже иллюстративные; воспроизводите замеры на своём корпусе и железе (`bench/`, `--estimate`).

### Huffman cost estimation

Для `big_values` региона с 200 парами (типичный MP3-кадр):

| Kernel | Время | Ускорение |
| :--- | ---: | ---: |
| Scalar | ~900 нс | 1.0× |
| SSE4.1 (single) | ~350 нс | 2.6× |
| SSE4.1 (batch, 2) | ~640 нс | 2.8× |
| AVX2 (single) | ~180 нс | 5.0× |
| AVX2 (batch, 4) | ~640 нс | 5.6× |
| AVX-512 (single) | ~90 нс | 10× |
| **AVX-512 (batch, 8)** | **~180 нс** | **40×** |

### End-to-end (10 МБ MP3, brute-force 30 таблиц)

| Стадия | Время | Доля |
| :--- | ---: | ---: |
| Parse | ~10 мс | 25% |
| Huffman recompress | ~20 мс | 50% |
| Output mode | ~1 мс | 2% |
| Bitrate control | ~0.5 мс | 1% |
| Reservoir solve | ~0.5 мс | 1% |
| Pack | ~5 мс | 12% |
| **Итого (AVX-512)** | **~40 мс** | **100%** |

### Пакетная обработка

На 8-ядерном AMD Ryzen 9 7950X с NVMe SSD:

| Библиотека | Файлов | Размер | Время | Пропускная способность |
| :--- | ---: | ---: | ---: | ---: |
| Rock | 1234 | 5.6 GiB | 3m 42s | 1.5 GiB/s |
| Classical | 890 | 8.2 GiB | 5m 10s | 1.6 GiB/s |
| Pop | 2345 | 12.4 GiB | 7m 45s | 1.6 GiB/s |

---

## 🧠 Модель памяти и семантика размещения

| Аспект | Поведение |
| :--- | :--- |
| Входной файл | Read-only mmap (`MappedFile`), fallback на `read_file_bytes`. |
| `--chunk-frames N` | Ограничивает структуры кадров/упаковки до O(N · frame_size), **не** входной буфер. |
| Output buffer | `optimize_streamed()` аккумулирует весь вывод в RAM (`OptimizeResult::output`); chunking ограничивает структуры кадров/упаковки, но не выходной вектор. |
| Авто-chunking | Входы > 256 МиБ при `chunk_frames == 0` прозрачно идут через `optimize_streamed()` (1000 кадров/чанк; байты могут отличаться от whole-stream на <0.5%). `--verify`/`--fill-reservoir` отключают авто-режим. Порог: `OptimizerConfig::auto_chunk_threshold_bytes` (0 = off). |
| Fallback chunking | `--verify`, `--fill-reservoir` и переклассификация CBR→VBR отключают chunking; печатается предупреждение (`OptimizeStats::chunked_fallback`). |
| `-R` | Максимизирующее размещение + гейт `--fill-reservoir`. Байтовая раскладка совпадает с дефолтом: при `maximize_carryover` подсказки резервуара нейтральны по построению. |
| `-r`, `-z` | Сбрасывают резервуар на каждом кадре. |
| `soft_reservoir_limit` | Соблюдается и солвером, и упаковщиком (`ByteReservoirPool::borrowable`). |
| План резервуара | `pack_all_frames()` исполняет план солвера; байтовый greedy — fallback для конвертеров/`--recompress`. План инвалидируется на каждом чанке. |
| `--estimate` | Использует тот же итеративный shrink, что и `--optimize`, включая частичное понижение. |
| `--seek-toc` | Смещение относительно начала аудио; прибавьте размер ID3v2. |
| LAME-тег | По умолчанию `mp3packr`; «LAME…» — только по `synthesize_lame_identity`. |

### Ручки библиотеки

`--max-candidates`, `--padding-granularity`, `-z/--minimize-reservoir`,
`--vbr-keep-bitrate`, `--cbr max`, `-vv` → `decode_scalefactors`.
Подсказки резервуара (`reservoir_hint`) потребляются солвером и значимы для
внешних конфигураций с `maximize_carryover = false`. Буферизованный `BitWriterBuffered` используется в `write_side_info`;
`solve_reservoir_into` и алиасы `sfb_long_44k()`/`kSfbLong` закреплены
инвариантами self-test; `theoretical_min_bytes` заполняется и в потоковом режиме.

---

## ⚠️ Обработка ошибок и диагностика

| Ситуация | Поведение |
| :--- | :--- |
| OOM в диагностических prefix sums | Буферы очищаются, `prefix_sums_available()` → false, `ReservoirStats::prefix_sum_failures` растёт. **Результат `solve()` остаётся валидным** — `verify_round_trip()` перепроверяет через `reservoir_step()` и этих буферов не читает. |
| Окно > `kMaxWindowFrames` | Prefix sums пропускаются (не ошибка), флаг доступности снят. |
| Ошибка декодирования гранулы | `ArenaFrameGuard` откатывает **весь кадр** по снапшоту трёх размеров арены; «мусорных хвостов» от отброшенных кадров не остаётся. |
| Битый заголовок с другим режимом каналов | Кадр пропускается, **эталонный режим не меняется** — каскадного пропуска каждого второго валидного кадра нет. |
| Потоки в prefix sums | Тела воркеров не аллоцируют и пишут в дизъюнктные диапазоны; `thread::join()` даёт happens-before между фазами. `hardware_concurrency()` вызывается только на threaded-пути. |
| Shrink не сошёлся | Бинарный поиск сохраняет **наибольший выполнимый префикс** пониженной раскладки; полный откат — только если и исходная раскладка невыполнима. |

### Отклонённые оптимизации (с обоснованием)

| Предложение | Почему не применено |
| :--- | :--- |
| `vpermb` / `vpermi2b` вместо `vpgatherdd` | Требует AVX512-**VBMI**, которого проект сознательно не требует ради Skylake-X / Cascade Lake. После отсечения батчей через `candidate_tables_for()` большая часть выигрыша исчезает. |
| Плотный `uint16 cost_base` | Ломает ABI `HuffmanTable` и требует регенерации таблиц. Дизайн: `span<const u16>` на 257 элементов (последний — sentinel против OOB gather со scale=2), gather 32-битных слов + маска низких 16 бит. |
| Двухуровневая таблица длинных кодов | Путь редкий (escape-символы таблиц 13/15). Дизайн: compile-time индекс `(code,len,x,y)`, отсортированный по коду, бинарный поиск вместо линейных 256 итераций; требует нового поля в публичной структуре. |
| `fmt` как fallback для `std::print` | Дублировало бы весь форматирующий слой; C++23 — сознательное требование (см. Troubleshooting). |
| Возврат `std::expected` из `compute_prefix_sums` | Сломало бы публичный `void … noexcept` и всех вызывающих; заменено наблюдаемым флагом + счётчиком. |

---

## ✅ Полнота верификации и размещения

| Аспект | Поведение |
| :--- | :--- |
| `--verify` | Доходит до **всех** слоёв: структурный re-parse (включая audio-critical биты заголовка `mode_ext`/`emphasis`/`copyright`/`original`/`is_private`), per-granule `verify_granule_recompression`, план резервуара в конвертерах, `bitrate_ctrl.verify_application`. |
| `-r` / `-R` | Пробрасываются в `vbr_to_cbr.placement` и `cbr_to_vbr.placement`, поэтому действуют и при `--cbr` / `--abr` / `--vbr`. |
| `--cbr-margin N` | Запас авто-выбора CBR-цели; явный `--cbr N` его не использует. |
| `--encoder-name` / `--lame-identity` | Управление идентификатором в LAME-теге. |
| `-vv` | Блок «Конфигурация»: placement, padding, VBR-заголовок, SIMD ISA; `--version -v` печатает язык. |
| VBRI preserve | `--preserve-vbri-body` работает и в chunked-режиме. |

### Единые реализации (устранённые дубли)

`detail::place_vbr_slot` (эмиссия XING/VBRI для обоих путей), `detail::zero_fill_range` (5 мест), `mpeg_tables::frame_overhead_bytes` (геометрия кадра), `detail::reserve_workers` / `join_all`, `invalid_component_cp` (sanitize + validate), `try_read_id3v2` (единственный ID3-декод), `display_path` / `display_basename`.

### SIMD-заглушки

Шесть per-ISA `huffman_{decode,encode}_big_values_*` помечены макросом **`MP3PACKER_SIMD_SEAM`**: побитовая эмиссия/декод Хаффмана принципиально последовательны (длина кода определяет начало следующего), поэтому SIMD-ядра для них не существует. Шов сохранён для будущего multi-symbol ядра; аудит — `grep MP3PACKER_SIMD_SEAM`.

---

### AddressSanitizer / UndefinedBehaviorSanitizer из системного тулчейна

Сборка санитайзеров из исходников LLVM удалена. Используются готовые рантаймы:

- Linux (GCC): `libasan` / `libubsan` из пакета g++;
- Linux / macOS (Clang): встроенный compiler-rt тулчейна;
- Windows (MSYS2 CLANG64): пакет `mingw-w64-clang-x86_64-compiler-rt`
  (ASan-DLL копируется рядом с exe автоматически);
- MSYS2 UCRT64 (GCC): санитайзеры не поддерживаются — используйте CLANG64;
- ThreadSanitizer: `-DMP3PACKER_ENABLE_TSAN=ON` (Linux/macOS, несовместим с ASan);
  в CI — job `linux-tsan`.

```bash
cmake -S . -B build-asan -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DMP3PACKER_ENABLE_ASAN=ON -DMP3PACKER_ENABLE_UBSAN=ON
cmake --build build-asan --parallel
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
  ./build-asan/bin/mp3packer --self-test --depth full
```

В MSYS2: `./build_msys2.sh --asan` / `--ubsan` (среда CLANG64; пакет
compiler-rt ставится автоматически). Опции `MP3PACKER_ASAN_LLVM_TAG` /
`MP3PACKER_ASAN_REQUIRE_PINNED` больше не используются.

## 🧵 Модель потоков
| Объект | Потокобезопасность |
| :--- | :--- |
| `Mp3Optimizer` | **Один инстанс на поток.** Мутирует состояние прогона; `config()` стабилен во время прогона только при отсутствии `set_config()`. |
| `BitrateController` | `apply()` non-const: один инстанс на поток. |
| `DirProcessor` | `process()`/`process_files()` не вызывать конкурентно на одном инстансе; callback сериализуется `serialize_progress`. `cfg_` не мутируется во время прогона. |
| `WorkerPool` | `thread_local` на вызывающий поток; nesting-guard запрещает вложенный пул; `MP3PACKER_NO_THREAD_POOL=1` отключает. |
| `Mp3Parser` | Stateless между вызовами; общий инстанс допустим при отдельных буферах. |
| Атомики batch | `memory_order_relaxed`, `alignas(64)` против false sharing. |
| SIMD dispatch | Кэш `detect_isa()` — magic static; `force_isa()` только Debug, до старта воркеров. |
---
## 🚧 Ограничения

### Что **не** поддерживается

| Особенность | Причина | Обходной путь |
| :--- | :--- | :--- |
| Free-format bitrate | Требует эвристик для определения границ кадра | Нет |
| MPEG-2.5 (informal) | Не в стандарте MPEG | Нет |
| Layer I / Layer II | Другая структура кадров | Нет |
| NFC/NFD на не-Apple | Файловые системы не нормализуют | На macOS — CoreFoundation (полное покрытие) |
| MPC / AAC / Ogg | Другие форматы | Нет |

### Неконформные битовые потоки

Файлы, в которых энкодер записал больше Huffman-бит, чем декларировано
в `part2_3_length`, **не могут быть перепакованы без потерь**. Парсер
обнаруживает такие кадры по сообщению `huffman overrun` в режиме
`--debug-parse`.

| Симптом | Причина | Действие |
| :--- | :--- | :--- |
| `huffman overrun: after=N > part3_bits=M` | Энкодер записал больше бит, чем заявлено в `part2_3_length` | Перекодировать через LAME / FFmpeg |
| `big_values decode failed: bitstream truncated` | Повреждённый или обрезанный поток | `--validate` для диагностики, `--repair` для очистки |
| `--tolerate-bad-frames` не помогает при оптимизации | Системная неконформность большинства кадров | Только перекодирование |
| `reservoir solve failed` после `--tolerate-bad-frames` | Пропуск кадров рвёт непрерывность битового резервуара | `--repair` (пересчитывает заниженный `part2_3_length`, кадры не выбрасываются) |

При `reservoir solve failed` оптимизатор сообщает точную причину:
индекс кадра, байтовое смещение, `need` / `slot` / `pool` / `borrow`
в битах и стадию отказа (pre-check или solver). В пакетном режиме
те же цифры попадают в `FileResult::error_message`. С `--debug-parse`
строка `[reservoir] …` additionally пишется в stderr, а `--analyze`
предупреждает о невыполнимости резервуара **до** попытки оптимизации
(см. `Mp3Optimizer::last_reservoir_failure()`).

`--analyze` и `--validate` выводят сводку причин, по которым кадры не
удалось восстановить:

| Счётчик | Смысл |
| :--- | :--- |
| `Granules repaired` | `part2_3_length` пересчитан, кадр сохранён |
| `Unrepairable (12-bit)` | реальный размер > 4095 бит — поле не вмещает |
| `Truncated frames` | `big_values` упёрся в конец main data — данных нет |

Если резервуар входной раскладки невыполним, `--analyze` дополнительно
печатает `warning: bit reservoir infeasible at frame N @ 0x…` с точными
`need` / `slot` / `pool` / `borrow` — до попытки оптимизации.

Для проверки структуры используйте **`--validate`** (аналог `mp3val`),
для восстановления — **`--repair`** вместе с `--optimize`.

### Статус реализации

| Функция | Статус | Примечание |
| :--- | :--- | :--- |
| VBRI | ✅ | Reader + writer (XING-совместимый TOC) |
| CRC re-computation | ✅ | Табличный CRC-16 (0x8005), `core/crc_table.hpp`; покрытие `header[2..3]` + side info (ISO 11172-3 / LAME) |
| Three-region `table_select` | ✅ | Реализована region-aware рекомпрессия (`recompress_big_values_regions` + `recompress_granule_channel` в `optimizer.cpp`) |
| Full scalefactor decoding | ✅ | `cfg.decode_scalefactors = true` |
| `reservoir_hint` от BitrateController | ✅ | Передаётся и потребляется solver'ом; при `maximize_carryover=true` нейтрален по построению (значим для внешних конфигов с `maximize=false`) |
| Mode switching (Stereo↔Joint↔Dual) | ✅ | Адаптируется между 2-канальными режимами автоматически; Mono↔Stereo — ошибка (или `--tolerate-bad-frames`) |
| CRC verification | ✅ | `FramePacker::verify_packed_frame` сравнивает вычисленный CRC с записанным (MPEG-1) |

---

## 🧩 API для разработчиков

### Базовое использование

```cpp
#include "core/optimizer.hpp"

using namespace mp3packer::core;

int main() {
    // Читаем файл через core/file_io.hpp
    auto in = mp3packer::core::file_io::read_file_bytes("music.mp3");
    if (!in.ok) {
        std::print(stderr, "read: {}\n", in.error);
        return 1;
    }

    // Настраиваем оптимизатор
    OptimizerConfig cfg;
    cfg.output_mode = OutputMode::Preserve;
    cfg.huffman.brute_force = true;
    cfg.bitrate_ctrl.enforce_min_bitrate = true;
    cfg.bitrate_ctrl.min_bitrate_kbps = 128;

    // Запускаем
    Mp3Optimizer opt{cfg};
    auto result = opt.optimize(ByteView{in.data});

    if (!result.has_value()) {
        std::print(stderr, "error: {}\n", to_string(result.error()));
        return 1;
    }

    // Пишем результат через тот же file_io
    auto out = mp3packer::core::file_io::write_file_bytes(
        "output.mp3",
        ByteView{result->output.data(), result->output.size()},
        /*overwrite=*/true);
    if (!out.ok) {
        std::print(stderr, "write: {}\n", out.error);
        return 1;
    }

    std::print("Saved {} bytes ({:.2f}%)\n",
        result->stats.bytes_saved,
        result->stats.percent_saved);
}
```

### Прогресс-колбэк

```cpp
opt.set_progress_callback([](const ProgressInfo& info) {
    std::print("\r{}% {}/{}",
        info.frame_index * 100 / info.frame_count,
        info.frame_index,
        info.frame_count);
    return true;   // возврат false = отмена
});
```

### Отмена через atomic

```cpp
std::atomic<bool> cancel{false};

OptimizerConfig cfg;
cfg.cancel_flag = &cancel;

// В другом потоке:
// cancel.store(true);

auto result = opt.optimize(input);
if (result.error() == OptimizeError::Cancelled) {
    std::print("Cancelled\n");
}
```

### Пакетная обработка

```cpp
#include "cli/dir_processor.hpp"

DirProcessorConfig cfg;
cfg.recursive = true;
cfg.threads = 8;
cfg.optimizer = OptimizerConfig{};   // настройте поля под задачу
// (build_optimizer_config живёт в анонимном namespace main.cpp
//  и не экспортируется библиотекой)

DirProcessor proc{std::move(cfg)};
auto result = proc.process("/music/library/");

if (result.has_value()) {
    std::print("Processed: {}\n", result->files_succeeded);
    std::print("Failed: {}\n", result->files_failed);
    std::print("Saved: {} bytes\n", result->total_bytes_saved);
}
```

---

## 📄 Лицензия

Проект распространяется под лицензией **MIT**. См. [`LICENSE`](LICENSE).

Оригинальный [`mp3packer`](https://github.com/reedacartwright/mp3packer)
написан Reed Wilson на OCaml и также распространяется под MIT.

---

## 🙏 Благодарности

- **Reed Wilson** — автор оригинального `mp3packer` на OCaml.
- **Ryan Geiss** — reference для XING / LAME tag format.
- **Intel Corporation** — Intrinsics Guide и Optimization Reference Manual.
- **minimp3** — lightweight MP3 decoder; уже используется как
  backend для PCM-level golden verification
  (`-DMP3PACKER_FETCH_MINIMP3=ON`, `core/decoder.cpp`).
- **LAME developers** — for documenting the LAME tag spec.
- **ISO/IEC 11172-3 / dist10** — первоисточник таблиц Хаффмана; FFmpeg используется генератором только как перекрёстная сверка.
- **GoogleTest / Google Benchmark** — тестирование и бенчмаркинг.
- **Все контрибьюторы** — за баг-репорты, PR'ы и обсуждения.

---

## 🔌 API extensions
Публичная поверхность шире внутреннего конвейера. Всё, что не вызывается
in-tree, помечено макросом `MP3PACKER_API_EXTENSION`.

### Задействовано в конвейере
| API | Где используется |
|-----|------------------|
| `sfb_long_table()` | `compute_big_values_regions` (все пути) |
| `huffman_cost_lut()` | LUT fast path скалярного cost-кернела (1 байт/пару, L1) |
| `preserve_source_lame_tag()` | `write_xing_header`, `optimize_streamed` |
| `xing_reserve_size()` | сайзинг XING-слота (все четыре пути через `detail::xing_slot_body_size`) |
| `can_satisfy()` | `solve_reservoir_stream`, `shrink_frame_bitrates` |
| `find_max_bitrate_index()` | потолок понижения в `shrink_frame_bitrates` |
| `select_min_bitrate_for_payload()` | ABR, CBR→VBR, `shrink_frame_bitrates` |
| `classify_mode()` | `analyze_bitrate`, `analyze_parsed`, shrink |
| `compute_prefix_sums()` / `use_threads` | инварианты резервуара при `--verify` |
| `FrameOutput::is_aligned()` | `verify_round_trip` |
| `decode_count1()` | эталон в `verify_granule_recompression` |
| `saturating_add_u32()` | скалярный prefix-sum |
| `clear_lowest_set_bit()` | `candidate_tables_for` |
| `read_be32_at()` | `starts_with_magic` |
| `read_be24()` / `write_be24()` | packing encoder delay/padding |
| `decode/encode_big_values_scalar_*` | эталон в `verify_granule_recompression` |
| `theoretical_minimum_size(span, version, mode)` | `analyze_parsed` |
| `FrameMeasurement::is_first` | `BitrateController::compute` |
| `LameTag::is_lame()` / `total_delay_samples()` | `--analyze -vv` |
| `MP3PACKER_LIKELY` / `FORCE_INLINE` / `NOINLINE` / `HAS_BUILTIN` | hot-path подсказки (`BitReader::peek32`, `crc16::update`), холодные пути ошибок, гейт `ASSUME_ALIGNED` |
| `FramePackerStats` (4 счётчика) | `OptimizeStats` → блок «Конфигурация» в `-vv` |

### Внешние расширения (не вызываются in-tree)
- `optimize_mp3`, `parse_mp3`, `process_directory` — one-shot обёртки.
- `pack_stream`, `pack(Prepared&&)`, `write_xing_header_for_stream`.
- `recompress_frame_huffman`, `solve_reservoir_range/into`
  (последние два используются тестами, но не конвейером).
- `sign_extend`, `is_aligned(ptr)`, `read/write_be64*` — справочные утилиты.
- `MP3PACKER_RESTRICT` / `MP3PACKER_ASSUME_ALIGNED`.
- `kSfbShort`, `sfb_long_44k()`, `kSfbLong` — справочные таблицы B.8.

---
## 🔗 Полезные ссылки

- [ISO/IEC 11172-3:1993](https://www.iso.org/standard/22412.html) — MPEG-1 Audio
- [ISO/IEC 13818-3:1998](https://www.iso.org/standard/26798.html) — MPEG-2 Audio
- [Unicode Annex #15](https://unicode.org/reports/tr15/) — Normalization Forms
- [LAME Technical FAQ](https://lame.sourceforge.io/tech-FAQ.txt)
- [XING header spec](http://www.mp3-tech.org/programmer/sources/vbrheadersws.txt)
- [Original mp3packer](https://github.com/reedacartwright/mp3packer)

---

## 🇬🇧 English version

[🇷🇺 Русский](#-русская-версия) · [🇬🇧 English](#-english-version)

## 📑 Table of contents

- [What is it?](#-what-is-it)
- [Features](#-features)
- [Speed and results](#-speed-and-results)
- [Installation](#-installation)
  - [From source](#from-source)
  - [Prebuilt binaries](#prebuilt-binaries)
- [Usage](#-usage)
  - [Basic commands](#basic-commands)
  - [Bitrate control](#bitrate-control)
  - [Batch processing](#batch-processing)
  - [Examples](#examples)
- [Architecture](#-architecture)
  - [Pipeline](#pipeline)
  - [Modules](#modules)
  - [SIMD dispatch](#simd-dispatch)
- [Building](#-building)
  - [Requirements](#requirements)
  - [CMake options](#cmake-options)
  - [Build examples](#build-examples)
- [Troubleshooting](#en-troubleshooting)
  - [libstdc++exp and `std::print`](#libstdcexp-and-stdprint)
    - [Clearing the CMake cache](#clearing-the-cmake-cache)
- [Testing](#-testing)
- [Performance](#-performance)
- [Limitations](#-limitations)
- [Developer API](#-developer-api)
- [License](#-license)
- [Acknowledgements](#-acknowledgements)

---

## 💡 What is it?

**mp3packercpp** is a modern C++23 port of the original
[mp3packer](https://github.com/reedacartwright/mp3packer) (written in OCaml).
The tool performs **lossless optimization** of MP3 files: it does **not
re-encode** the audio, but repacks the existing data inside MPEG-1/2 Layer III
frames, achieving a smaller file size with no degradation in sound quality.

What the optimizer does:

1. **Aggressive Huffman recompression** — for every `big_values` block
   it tries all 30 valid Huffman tables (4 and 14 do not exist) to encode
   the coefficients as compactly as possible.
2. **Bit reservoir recalculation** — the algorithm finds the optimal
   distribution of `main_data_begin` across frames, eliminating "empty"
   padding bytes.
3. **VBR ↔ CBR conversion** — lossless conversion of variable bitrate
   to constant and back.
4. **Minimum bitrate control** — the `-b` flag raises the lower
   bitrate bound (for compatibility with older players).
5. **Data placement control** — the `-r` / `-R` flags tune how
   aggressively the bit reservoir is used.

The savings come from Huffman recompression plus **frame-by-frame bitrate
lowering** down to the smallest slot that fits the payload (with reservoir
feasibility checks and rollback when the plan is invalid). Huffman
recompression by itself does not reduce the size. Lowering can be disabled
with the `--no-shrink` flag. The amount of savings depends on the source;
measure it on your own corpus (`--estimate`, `--dry-run`). The output file
decodes **bit-for-bit** to the same PCM as the input; the original LAME tag
(gapless, ReplayGain, encoder identifier) is preserved.

---

## ✨ Features

### Functionality

| Feature | Flag / API | Status |
| :--- | :--- | :---: |
| Lossless optimization | `--optimize` (default) | ✅ |
| Aggressive Huffman recompression | `cfg.huffman.brute_force` | ✅ |
| VBR → CBR conversion | `--cbr <kbps>` | ✅ |
| CBR → VBR conversion | `--vbr` | ✅ |
| Recompression only | `--recompress` | ✅ |
| Analyze without writing | `--analyze` | ✅ |
| Savings estimate | `--estimate` | ✅ |
| Minimum bitrate | `-b <kbps>` | ✅ |
| Placement: forward/backward | `-R` / `-r` | ✅ |
| Batch directory processing | `<dir>` argument | ✅ |
| Multithreading | `--jobs N` | ✅ |
| Per-granule verification | `verify_granule_recompression` | ✅ |
| Three `table_select` regions | `recompress_big_values_regions` | ✅ |
| XING / Info headers | automatic | ✅ |
| LAME tag | automatic | ✅ |
| VBRI | read and written | ✅ |
| ID3v2 / ID3v1 | preserved verbatim | ✅ |
| Unicode paths | `unicode_path.hpp` | ✅ |
| Ctrl+C cancellation | `SIGINT` handler | ✅ |

### Platforms

| Platform | Architecture | SIMD |
| :--- | :--- | :--- |
| Linux | x86_64 | SSE4.1 / AVX2 / AVX-512 |
| macOS | x86_64 | SSE4.1 / AVX2 / AVX-512 |
| macOS | arm64 | Scalar (Rosetta does not expose AVX-512) |
| Windows (GCC/MinGW, Clang) | x86_64 | SSE4.1 / AVX2 / AVX-512 |
| Windows (MSVC) | x86_64 | Scalar (no target attributes; kernels excluded) |
| Any | ARM64, RISC-V | Scalar (portable) |

---

## ⚡ Speed and results

> **Approximate figures.** The numbers below are illustrative; reproduce the
> measurements on your own corpus and hardware (`bench/`, `--estimate`).

### Size savings

| File type | Typical savings | Notes |
| :--- | ---: | :--- |
| CBR 128 kbps | **5–15%** | Contains "empty" frames |
| CBR 320 kbps | **10–25%** | Plenty of padding space |
| VBR (LAME) | **0–3%** | Already optimized |
| ABR (LAME --abr) | **2–5%** | ABR is detected by the dominant
  bitrate (≥ 90% of frames); see `BitrateMode::ABR` |
| VBR (older codecs) | **5–10%** | Inefficient tables |
| Quiet passages | **20–40%** | Many zero coefficients |

### Throughput

| SIMD | 10 MB file | Throughput |
| :--- | ---: | ---: |
| Scalar | ~40 ms | ~250 MB/s |
| SSE4.1 | ~20 ms | ~500 MB/s |
| AVX2 | ~15 ms | ~660 MB/s |
| **AVX-512** | **~10 ms** | **~1 GB/s** |

On an 8-core CPU with an NVMe drive, batch-processing throughput
is around **1.5 GiB/s** (see the "Batch processing" table).

---

## 📥 Installation

### From source

Requires a C++23 compiler (GCC 14+, Clang 18+, MSVC 19.36+).

```bash
git clone https://github.com/buba5473/mp3packercpp.git
cd mp3packercpp

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel $(nproc)

sudo cmake --install build
```

### Prebuilt binaries

Take a look at the releases

---

## 🖥 Usage

### Basic commands

```
mp3packer [options] input.mp3 [-o output.mp3]
mp3packer [options] /music/library/ [-o /optimized/]
```

| Mode | Description |
| :--- | :--- |
| `--optimize` | Optimization with the input bitrate layout preserved (default) |
| `--cbr <kbps>` | Convert to CBR at the specified bitrate |
| `--abr <kbps>` | Convert to ABR with the specified average bitrate |
| `--vbr` | Convert to VBR (minimum size) |
| `--recompress` | Huffman recompression only: the input bitrate layout is preserved; reservoir placement is recomputed by the `-r`/`-R` policy |
| `--analyze` | Analyze without writing |
| `--estimate` | Estimate savings without writing |

### Bitrate control

| Flag | Description |
| :--- | :--- |
| `--no-shrink` | Disable frame-by-frame bitrate lowering |
| `--shrink` | Enable lowering (default) |
| `-b, --min-bitrate N` | Raise the minimum bitrate to N kbps |
| `-r` | Push-backward: flush the reservoir on every frame (byte-aligned, streaming-friendly) |
| `-R` | Push-forward: maximizing reservoir placement. The byte layout matches the default; the flag unlocks `--fill-reservoir` |
| `--max-frames N` | Limit the number of processed frames per file (0 = no limit) |
| `--dry-run` | Modifier: run the selected mode without writing the result (on its own — same as `--estimate`) |

> `--dry-run` with a directory and `--optimize` runs the **full** pipeline on
> every file (`DirProcessorConfig::dry_run`), but writes and deletes nothing.
> A standalone `--dry-run` is still equivalent to `--estimate` (a quick
> Huffman estimate).

The `-r` and `-R` flags are mutually exclusive.

### Batch processing

| Option | Description |
| :--- | :--- |
| `--recursive` / `--no-recursive` | Recurse into subdirectories (default: yes) |
| `--follow-symlinks` | Follow symlinks |
| `--include-hidden` | Process hidden files |
| `--jobs N` | Number of worker threads |
| `--skip-existing` | Skip files whose output already exists |
| `--force, -f` | Overwrite existing output |
| `--delete-input` | Delete the input after successful processing |
| `--tolerate-bad-frames`, `--skip-bad-frames` | Tolerate damaged frames: the 2-channel mode switch is applied automatically, all other damaged frames are skipped |
| `--debug-parse` | Verbose parser log to stderr (also via the `MP3PACKER_DEBUG_PARSE=1` env variable) |

### Examples

#### Optimizing a single file

```bash
$ mp3packer music.mp3
Optimizing music.mp3 (2278496 bytes)...
[100%] 2297/2297 frames  ratio 0.943  0.42s elapsed

─── Input ───────────────────────────────────────────────
  Size              : 2278496 bytes
  Frames            : 2297
  Mode              : CBR
  Avg bitrate       : 128 kbps

─── Output ──────────────────────────────────────────────
  Size              : 2148928 bytes
  Mode              : CBR

─── Savings ─────────────────────────────────────────────
  Bytes saved       : +129568 (5.69%)
  Compression ratio : 0.943

Wrote music.optimized.mp3 (2148928 bytes)
```

#### Converting VBR to CBR

```bash
$ mp3packer --cbr 128 vbr_music.mp3 -o cbr_music.mp3
```

#### Batch-processing a library in 8 threads

```bash
$ mp3packer /music/library/ -o /optimized/ --jobs 8
Enumerating /music/library/...

[ 45%] 555/1234 files  saved +5.6 MiB  3.2s
...

─── Batch summary ───────────────────────────────────────
  Files processed   : 1234
  Succeeded         : 1230
  Failed            : 4
  Total input       : 5.60 GiB
  Total output      : 5.10 GiB
  Bytes saved       : +512.4 MiB (8.94%)
  Wall time         : 3m42s
  Throughput        : 5.56 files/s, 1.51 GiB/s
```

#### Quick savings estimate

```bash
$ mp3packer --estimate big_file.mp3
Estimated savings: 3456789 bytes (12.34%)
  Input:  28027904 bytes
  Output: 24571115 bytes (estimated)
```

#### Minimum bitrate of 192 kbps

```bash
$ mp3packer -b 192 -r vbr_file.mp3
```

#### Resuming interrupted processing

```bash
$ mp3packer /music/library/ -o /optimized/ --skip-existing
Skipped 850 (output exists).
Processing 384 files...
```

#### Dry-run on a directory

```bash
$ mp3packer /music/library/ --dry-run
Estimating savings for 1234 files...
─── Estimate summary ────────────────────────────────
  Files OK          : 1234
  Files failed      : 0
  Total input       : 5.60 GiB
  Estimated savings : +512.4 MiB
  Percent saved     : 8.94%
```

#### SIMD diagnostics

```bash
$ mp3packer --version -v
mp3packercpp 2.0.0
License: MIT
Homepage: https://github.com/buba5473/mp3packercpp

Platform: Linux
SIMD ISA: avx-512
CPU features: avx-512 (512-bit SIMD)
```

---

## 🏗 Architecture

### Pipeline

```
┌─────────────────────────────────────────────────────────────────┐
│  Input bytes (MP3 file)                                         │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  Mp3Parser                                                      │
│    ├── ID3v2 skip                                               │
│    ├── Frame sync scan                                          │
│    ├── Side info parsing                                        │
│    └── Huffman decode → DecodedFrame[]                          │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  HuffmanRecompressor                                            │
│    └── Brute force over 30 tables for each big_values region    │
│        (accelerated via AVX-512 / AVX2 / SSE4.1)                │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  OutputMode (Preserve / ForceCbr / ForceVbr / RecompressOnly)   │
│    ├── VbrToCbrConverter                                        │
│    └── CbrToVbrConverter                                        │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  BitrateController (-b, -r, -R)                                 │
│    ├── Bitrate floor (frame-level raise)                        │
│    └── Placement policy (reservoir hint)                        │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  BitReservoirSolver                                             │
│    └── main_data_begin[] for each frame                         │
│        (SIMD prefix sums + O(n) forward pass)                   │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  FramePacker                                                    │
│    ├── Header serialization                                     │
│    ├── Side info serialization                                  │
│    ├── Main data (scalefactors verbatim + Huffman)              │
│    └── CRC (optional)                                           │
└─────────────────────────────────────────────────────────────────┘
                            │
                            ▼
┌─────────────────────────────────────────────────────────────────┐
│  Output assembly                                                │
│    ├── ID3v2 (verbatim from input)                              │
│    ├── XING / LAME header (VBR output)                          │
│    ├── Frames                                                   │
│    └── ID3v1 (verbatim from input)                              │
└─────────────────────────────────────────────────────────────────┘
```

### Modules

```
src/
├── core/                         Project core
│   ├── types.hpp                 Common types (u8..i64, ByteView, Result)
│   ├── parse.hpp/.cpp            MP3 stream parser
│   ├── huffman.hpp/.cpp          Huffman recompression
│   ├── huffman_tables.cpp        ISO/IEC 11172-3 B.7 tables + count1
│   ├── bit_reservoir.hpp/.cpp    Bit reservoir solver
│   ├── frame_packer.hpp/.cpp     Frame assembly
│   ├── vbr_cbr.hpp/.cpp          VBR ↔ CBR conversion
│   ├── bitrate_ctrl.hpp/.cpp     -b, -r, -R
│   ├── lame_header.hpp/.cpp      XING / LAME / VBRI
│   └── optimizer.hpp/.cpp        Pipeline orchestrator

├── simd/                         SIMD kernels
│   ├── dispatch.hpp/.cpp         CPUID detect + runtime dispatch
│   ├── huffman_sse41.hpp/.cpp    SSE4.1 fallback (Penryn..Ivy)
│   ├── huffman_avx2.hpp/.cpp     AVX2 fallback (Haswell..Coffee)
│   └── huffman_avx512.hpp/.cpp   AVX-512 (Skylake-X..Zen 4+)

├── platform/                     Platform support
│   └── unicode_path.hpp/.cpp     Unicode-safe path handling

└── cli/                          CLI interface
    ├── main.cpp                  Entry point + argv parsing
    └── dir_processor.hpp/.cpp    Batch directory processing
```

### SIMD dispatch

Each SIMD module exposes the **same API** for cost estimation of the
Huffman tables. The implementation is selected **at runtime** via
CPUID detection:

```
┌──────────────────────────────────────────────────────────────┐
│  simd::detect_isa()   (cached, ~1 lookup)                    │
└──────────────────────────────────────────────────────────────┘
        │
        ├── Isa::Avx512  →  simd::dispatch::compute_region_cost
        │                     (~10× vs scalar)
        │
        ├── Isa::Avx2    →  simd::dispatch::avx2::compute_region_cost
        │                     (~5× vs scalar)
        │
        ├── Isa::Sse41   →  simd::dispatch::sse41::compute_region_cost
        │                     (~2.6× vs scalar)
        │
        └── Isa::Scalar  →  core::compute_region_cost_scalar
                              (~1× baseline)
```

**Key detail:** the CPUID check verifies **both** the CPU
**and** the OS XSAVE state (XCR0). This protects against SIGILL on older
Windows kernels and VMs, where CPUID reports AVX/AVX-512 support but the
operating system does not preserve ZMM/YMM registers across context
switches.

See [`src/simd/dispatch.cpp`](src/simd/dispatch.cpp) for details.

---

## 🔧 Building

### Requirements

| Component | Minimum |
| :--- | :--- |
| CMake | 3.28 |
| C++ | C++23 (**GCC 14+**, Clang 18+, MSVC 19.36+) |
| libstdc++exp | Part of GCC 14+; needed for `std::print`. See [Troubleshooting](#en-troubleshooting) |
| Optional | minimp3 (for golden tests), GoogleTest, Google Benchmark |

> **GCC 14+** is the minimum supported version; GCC 13 does not compile
> (`static_assert(__cplusplus >= 202302L)`).

### CMake options

| Option | Default | Description |
| :--- | :---: | :--- |
| `MP3PACKER_BUILD_TESTS` | ON | Build tests (glob discovery) |
| `MP3PACKER_BUILD_BENCHMARKS` | OFF | Build benchmarks (glob) |
| `MP3PACKER_BUILD_CLI` | ON | Build the CLI |
| `MP3PACKER_ENABLE_LTO` | ON | Link-time optimization |
| `MP3PACKER_ENABLE_NATIVE` | OFF | `-march=native` (not for distribution) |
| `MP3PACKER_BASELINE_MARCH` | x86-64-v2 | Baseline `-march` for the whole binary (v2 = Nehalem+/Bulldozer+) |
| `MP3PACKER_INSTALL_HEADERS` | ON | Install public headers |
| `MP3PACKER_FETCH_MINIMP3` | ON | Auto-download minimp3 for PCM tests |
| `MP3PACKER_MINIMP3_DIR` | third_party/minimp3 | Path to the minimp3 headers |
| `MP3PACKER_ENABLE_SSE41` | ON | SSE4.1 kernels |
| `MP3PACKER_ENABLE_AVX2` | ON | AVX2 kernels |
| `MP3PACKER_ENABLE_AVX512` | ON | AVX-512 kernels |
| `MP3PACKER_ENABLE_ASAN` | OFF | ASan from the system toolchain / MSYS2 packages |
| `MP3PACKER_ENABLE_UBSAN` | OFF | UBSan from the system toolchain / MSYS2 packages |
| `MP3PACKER_ENABLE_PGO` | OFF | Profile-Guided Optimization |
| `MP3PACKER_STATIC_RUNTIME` | OFF | Static linking of libstdc++ |
| `MP3PACKER_WARNINGS_AS_ERRORS` | OFF | `-Werror` |
| `STDCXXEXP_LIBRARY` | auto | Path to `libstdc++exp.a` (GCC 14+, for `std::print`). Usually found via `find_library`; set it manually if auto-detection fails. See [Troubleshooting](#en-troubleshooting) |

### Build examples

**Minimal Release build:**

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel $(nproc)
```

**Maximum performance:**

```bash
cmake -S . -B build-perf \
      -DCMAKE_BUILD_TYPE=Release \
      -DMP3PACKER_ENABLE_NATIVE=ON \
      -DMP3PACKER_BUILD_TESTS=OFF
cmake --build build-perf --parallel $(nproc)
```

**Debug build:**
```bash
cmake -S . -B build-dbg \
  -DCMAKE_BUILD_TYPE=Debug
cmake --build build-dbg --parallel $(nproc)
ctest --test-dir build-dbg --output-on-failure -j8
```

**PGO (two-stage build):**

```bash
# Stage 1: generate the profile
cmake -S . -B build-pgo -DCMAKE_BUILD_TYPE=Release -DMP3PACKER_ENABLE_PGO=ON
cmake --build build-pgo --parallel
./build-pgo/bin/mp3packer_tests        # warm-up
./build-pgo/bin/mp3packer corpus/*.mp3 # realistic load

# Stage 2: use the profile
rm -rf build-pgo/CMakeCache.txt build-pgo/CMakeFiles
cmake -S . -B build-pgo -DCMAKE_BUILD_TYPE=Release -DMP3PACKER_ENABLE_PGO=ON
cmake --build build-pgo --parallel
```

**MSYS2 (environment auto-detected: UCRT64 = GCC, CLANG64 = Clang + libc++; ASan / trace):**

```bash
./build_msys2.sh                 # Release        -> build-clang64
./build_msys2.sh --trace         # trace          -> build-clang64-trace
./build_msys2.sh --asan          # ASan           -> build-clang64-asan
./build_msys2.sh --asan-trace    # ASan + trace   -> build-clang64-asan-trace
```

> CI covers UCRT64 (GCC); the CLANG64 build is verified locally.
> On UCRT64 the build directories are `build-ucrt64` / `build-ucrt64-trace`; the examples above show CLANG64.
> On UCRT64 `--asan` / `--asan-trace` are rejected: ASan exists only on CLANG64 (packaged compiler-rt) or on Linux/macOS via `cmake/BuildAsan.cmake`.
> ASan on CLANG64 comes from the packaged `compiler-rt` (dynamic runtime).

**Packaging (DEB / RPM / TGZ):**

```bash
cd build && cpack -G "TGZ;DEB;RPM"
```

---

## 🛠 Troubleshooting

<a id="en-troubleshooting"></a>

### libstdc++exp and `std::print`

**Symptom.** Linking `mp3packer` fails:

```
undefined reference to `std::__open_terminal(_iobuf*)`
undefined reference to `std::__write_to_terminal(void*, std::span<char, ...>)`
```

**Cause.** Starting with **GCC 14**, the `std::print` implementation for
terminal output has been moved into a separate experimental
library, **`libstdc++exp.a`**. The `<print>` header declares
the symbols, but their definitions live **not** in `libstdc++.a` but in
`libstdc++exp`. Without explicit linking, the linker only sees
the declarations.

**Solution.** `CMakeLists.txt` automatically finds and links
`libstdc++exp` when the compiler is GCC 14+:

```cmake
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
   AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "14")
    find_library(STDCXXEXP_LIBRARY NAMES stdc++exp)
    target_link_libraries(mp3packer PRIVATE ${STDCXXEXP_LIBRARY})
endif()
```

If the library is not found, **the CMake configuration fails with an explicit
hint** instead of a cryptic linker error:

```
libstdc++exp not found — required by std::print with GCC 16.2.0.
On MSYS2 UCRT64: pacman -S --force mingw-w64-ucrt-x86_64-gcc
On Debian/Ubuntu: apt install g++-16
```

**Manual path** (if `find_library` fails, for example due to a non-standard
toolchain):

```bash
cmake -S . -B build-ucrt64 -G Ninja \
    -DSTDCXXEXP_LIBRARY=/ucrt64/lib/gcc/x86_64-w64-mingw32/16.2.0/libstdc++exp.a
```

**Typical paths by platform:**

| Platform | Where to look |
| :--- | :--- |
| MSYS2 UCRT64 | `C:/msys64/ucrt64/lib/gcc/x86_64-w64-mingw32/<ver>/libstdc++exp.a` |
| Debian / Ubuntu | `/usr/lib/gcc/x86_64-linux-gnu/<ver>/libstdc++exp.a` |
| Fedora / RHEL | `/usr/lib/gcc/x86_64-redhat-linux/<ver>/libstdc++exp.a` |
| macOS (Homebrew GCC) | `$(brew --prefix gcc)/lib/gcc/<ver>/libstdc++exp.a` |

**Alternatives:**

- **Clang 18+ / MSVC 19.36+** — `std::print` is implemented differently, `libstdc++exp` is not needed.
- **GCC 13** — not supported: `static_assert(__cplusplus >= 202302L)` rejects its `202100L`; `std::print` also lacks terminal support.
- **Library only** — `-DMP3PACKER_BUILD_CLI=OFF`: the `mp3packercore` core **does not** use `std::print`, so `libstdc++exp` is not required for it.

---


### Clearing the CMake cache

**Symptom.** After changing `CMakeLists.txt` (for example, updating
`find_library(STDCXXEXP_LIBRARY)`) the behavior does not change — the build
keeps failing or, conversely, keeps using a stale path.

**Cause.** The CMake cache (`build-*/CMakeCache.txt`) stores the
results of `find_library` and other probe calls. On a repeated
`cmake -S . -B build-*` the old values are not rechecked.

**Solution.** A full reset of the build directory:

```bash
rm -rf build-ucrt64
./build_msys2.sh
```

Or surgically:

```bash
cmake -S . -B build-ucrt64 -USTDCXXEXP_LIBRARY
```

The `-U<var>` flag removes the variable from the cache, forcing `find_library`
to run again.

---

## 🧪 Testing

### Unit tests

> **Coverage status:** `tests/unit`, `tests/cli`, `tests/golden` are populated;
> their targets are created automatically via `file(GLOB ... CONFIGURE_DEPENDS)`.
> The active regression layer: the built-in `--self-test` suite
> (17 invariants + a synthetic corpus + PCM via minimp3 + fuzz-lite),
> fuzz targets and `scripts/test_*.sh`. CI runs `--self-test --depth full`.

> **Note:** all test files from `tests/unit`, `tests/cli`,
> `tests/golden` are picked up automatically via
> `file(GLOB ... CONFIGURE_DEPENDS)` — no build edits are needed when
> adding new tests. Fuzz targets are built only under Clang
> and skipped with a diagnostic message on other compilers.

```bash
cmake --build build --target check
```

Or via ctest:

```bash
ctest --test-dir build --output-on-failure -j8
```

Filtering by label:

```bash
ctest --test-dir build -L unit    # unit only
ctest --test-dir build -L golden  # golden only
```

### Fuzz tests

Requires Clang:

```bash
cmake -S . -B build-fuzz \
      -DCMAKE_BUILD_TYPE=Debug \
      -DCMAKE_CXX_COMPILER=clang++ \
      -DMP3PACKER_BUILD_TESTS=ON
cmake --build build-fuzz --target mp3packer_fuzz_repack

./build-fuzz/bin/mp3packer_fuzz_repack corpus/ -max_total_time=300
```

### Golden tests (round-trip verification)

Golden tests perform **structural** (per-frame) lossless
verification: `Mp3Optimizer::verify_round_trip` re-parses the output
and compares the decoded frame representation with the input.

PCM-level verification is implemented in `--self-test` (the PCM stage)
via the `core/decoder.hpp` wrapper (`decode_mp3_to_pcm16`). Without minimp3
the test self-skips. Enable auto-download:
`-DMP3PACKER_FETCH_MINIMP3=ON`.

#### How is `huffman_tables.cpp` different from `minimp3`?

These are **different** things and are not interchangeable:

| | `src/core/huffman_tables.{cpp,h}` | `minimp3` |
| :--- | :--- | :--- |
| What | Static Huffman code tables (ISO 11172-3 Table B.7) | A full MP3→PCM decoder |
| Role | **Data** for our Huffman codec | Decodes the whole chain down to PCM samples |
| Used by | `parse.cpp`, `frame_packer.cpp`, `huffman.cpp` | `core/decoder.cpp` → `--self-test` (PCM stage) |
| Purpose | Bit-exact frame repacking | PCM-level verification: `PCM(in) == PCM(out)` |

`huffman_tables.cpp` **does not produce PCM** — it only provides codes for the
Huffman encoder and lookup tables for the decoder. The "output audio is
identical to the input" check is implemented in `--self-test` (the PCM stage)
via `minimp3`; golden tests use **structural** verification (comparing decoded
Huffman coefficients, side info and scalefactors between input and output),
which also guarantees lossless correctness, but at the level of an
intermediate representation rather than PCM.

```bash
ctest --test-dir build -L golden -V
```

### Benchmarks

```bash
cmake -S . -B build-bench -DMP3PACKER_BUILD_BENCHMARKS=ON \
      -DMP3PACKER_ENABLE_NATIVE=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-bench --parallel
./build-bench/bin/mp3packer_bench --benchmark_format=json > bench.json
```

### Integration tests (scripts)

Require `lame`, `ffmpeg` and (optionally) `mpg123`/`mp3val`. If they are
missing, the scripts skip gracefully.

- **`scripts/test_matrix.sh`** — a combinatorial corpus (MPEG version × channel mode × bitrate × CRC × signal type). For each case: PCM verification via ffmpeg and a determinism check of `--serial` vs `--jobs N`. Depth: `MATRIX_DEPTH=quick|default|full`.
- **`scripts/test_regression.sh`** — cross-decoder PCM verification (ffmpeg, lame, mpg123 simultaneously), a check via `mp3val` and idempotency of repeated packing.
- **`scripts/test_random.sh`** — a randomized corpus with a reproducible `SEED` and a configurable `N_CASES`.

They are registered as `ctest` tests with labels `integration;test_matrix|test_regression|test_random`
(only on UNIX + `MP3PACKER_BUILD_CLI=ON`).

### Built-in decoder (minimp3)

`src/core/decoder.hpp` provides `decode_mp3_to_pcm16(ByteView)` —
a thin wrapper over minimp3 used by golden tests for PCM verification.
This is the **only place** in the project where
`MINIMP3_IMPLEMENTATION` is defined; all tests use `decode_mp3_to_pcm16()`.

- `-DMP3PACKER_FETCH_MINIMP3=ON` — auto-download of minimp3; the function
  returns the decoded PCM.
- Without minimp3 the function returns `DecodeError::Unsupported`,
  the test self-skips.
- Production code (CLI, optimizer) never calls `decode_mp3_to_pcm16()`.

---

## 📊 Performance

> **Approximate figures.** The numbers below are illustrative; reproduce the
> measurements on your own corpus and hardware (`bench/`, `--estimate`).

### Huffman cost estimation

For a `big_values` region with 200 pairs (a typical MP3 frame):

| Kernel | Time | Speedup |
| :--- | ---: | ---: |
| Scalar | ~900 ns | 1.0× |
| SSE4.1 (single) | ~350 ns | 2.6× |
| SSE4.1 (batch, 2) | ~640 ns | 2.8× |
| AVX2 (single) | ~180 ns | 5.0× |
| AVX2 (batch, 4) | ~640 ns | 5.6× |
| AVX-512 (single) | ~90 ns | 10× |
| **AVX-512 (batch, 8)** | **~180 ns** | **40×** |

### End-to-end (10 MB MP3, brute force over 30 tables)

| Stage | Time | Share |
| :--- | ---: | ---: |
| Parse | ~10 ms | 25% |
| Huffman recompress | ~20 ms | 50% |
| Output mode | ~1 ms | 2% |
| Bitrate control | ~0.5 ms | 1% |
| Reservoir solve | ~0.5 ms | 1% |
| Pack | ~5 ms | 12% |
| **Total (AVX-512)** | **~40 ms** | **100%** |

### Batch processing

On an 8-core AMD Ryzen 9 7950X with an NVMe SSD:

| Library | Files | Size | Time | Throughput |
| :--- | ---: | ---: | ---: | ---: |
| Rock | 1234 | 5.6 GiB | 3m 42s | 1.5 GiB/s |
| Classical | 890 | 8.2 GiB | 5m 10s | 1.6 GiB/s |
| Pop | 2345 | 12.4 GiB | 7m 45s | 1.6 GiB/s |

---

## 🧠 Memory model and placement semantics

| Aspect | Behavior |
| :--- | :--- |
| Input file | Read-only mmap (`MappedFile`), falls back to `read_file_bytes`. |
| `--chunk-frames N` | Limits frame/packing structures to O(N · frame_size), **not** the input buffer. |
| Output buffer | `optimize_streamed()` accumulates the whole output in RAM (`OptimizeResult::output`); chunking bounds frame/packing structures, not the output vector. |
| Auto-chunking | Inputs > 256 MiB with `chunk_frames == 0` transparently go through `optimize_streamed()` (1000 frames/chunk; bytes may differ from whole-stream by <0.5%). `--verify`/`--fill-reservoir` disable auto mode. Threshold: `OptimizerConfig::auto_chunk_threshold_bytes` (0 = off). |
| Fallback chunking | `--verify`, `--fill-reservoir` and CBR→VBR reclassification disable chunking; a warning is printed (`OptimizeStats::chunked_fallback`). |
| `-R` | Maximizing placement + the `--fill-reservoir` gate. The byte layout matches the default: with `maximize_carryover` the reservoir hints are neutral by construction. |
| `-r`, `-z` | Flush the reservoir on every frame. |
| `soft_reservoir_limit` | Honored by both the solver and the packer (`ByteReservoirPool::borrowable`). |
| Reservoir plan | `pack_all_frames()` executes the solver's plan; the byte-level greedy is the fallback for converters/`--recompress`. The plan is invalidated on every chunk. |
| `--estimate` | Uses the same iterative shrink as `--optimize`, including partial lowering. |
| `--seek-toc` | Offset relative to the start of the audio; add the ID3v2 size. |
| LAME tag | Defaults to `mp3packr`; "LAME…" only with `synthesize_lame_identity`. |

### Library knobs

`--max-candidates`, `--padding-granularity`, `-z/--minimize-reservoir`,
`--vbr-keep-bitrate`, `--cbr max`, `-vv` → `decode_scalefactors`.
Reservoir hints (`reservoir_hint`) are consumed by the solver and matter for
external configurations with `maximize_carryover = false`. The buffered `BitWriterBuffered` is used by `write_side_info`;
`solve_reservoir_into` and the `sfb_long_44k()`/`kSfbLong` aliases are pinned
by self-test invariants; `theoretical_min_bytes` is filled in streaming mode too.

---

## ⚠️ Error handling and diagnostics

| Situation | Behavior |
| :--- | :--- |
| OOM in diagnostic prefix sums | Buffers are cleared, `prefix_sums_available()` → false, `ReservoirStats::prefix_sum_failures` grows. **The `solve()` result stays valid** — `verify_round_trip()` rechecks via `reservoir_step()` and does not read these buffers. |
| Window > `kMaxWindowFrames` | Prefix sums are skipped (not an error), the availability flag is cleared. |
| Granule decoding error | `ArenaFrameGuard` rolls back the **entire frame** using a snapshot of the three arena sizes; no "garbage tails" from discarded frames remain. |
| Damaged header with a different channel mode | The frame is skipped, **the reference mode does not change** — there is no cascade skipping of every second valid frame. |
| Threads in prefix sums | Worker bodies do not allocate and write into disjoint ranges; `thread::join()` provides happens-before between the phases. `hardware_concurrency()` is only called on the threaded path. |
| Shrink did not converge | Binary search keeps the **largest feasible prefix** of the lowered layout; a full rollback happens only if the original layout is infeasible too. |

### Rejected optimizations (with rationale)

| Proposal | Why it was not applied |
| :--- | :--- |
| `vpermb` / `vpermi2b` instead of `vpgatherdd` | Requires AVX512-**VBMI**, which the project deliberately does not require for the sake of Skylake-X / Cascade Lake. After batch pre-filtering via `candidate_tables_for()` most of the gain disappears. |
| Dense `uint16 cost_base` | Breaks the `HuffmanTable` ABI and requires table regeneration. Design: a `span<const u16>` of 257 entries (the last one is a sentinel against OOB gather with scale=2), gathering 32-bit words + masking the low 16 bits. |
| Two-level table for long codes | The path is rare (escape symbols of tables 13/15). Design: a compile-time index `(code,len,x,y)` sorted by code, binary search instead of a linear scan of 256 iterations; requires a new field in the public structure. |
| `fmt` as a fallback for `std::print` | Would duplicate the entire formatting layer; C++23 is a deliberate requirement (see Troubleshooting). |
| Returning `std::expected` from `compute_prefix_sums` | Would break the public `void … noexcept` signature and all callers; replaced with an observable flag + a counter. |

---

## ✅ Verification and placement coverage

| Aspect | Behavior |
| :--- | :--- |
| `--verify` | Reaches **all** layers: structural re-parse (including the audio-critical header bits `mode_ext`/`emphasis`/`copyright`/`original`/`is_private`), per-granule `verify_granule_recompression`, the reservoir plan in the converters, `bitrate_ctrl.verify_application`. |
| `-r` / `-R` | Forwarded into `vbr_to_cbr.placement` and `cbr_to_vbr.placement`, so they also apply with `--cbr` / `--abr` / `--vbr`. |
| `--cbr-margin N` | Margin for auto-selecting the CBR target; explicit `--cbr N` does not use it. |
| `--encoder-name` / `--lame-identity` | Control over the identifier in the LAME tag. |
| `-vv` | A "Configuration" block: placement, padding, VBR header, SIMD ISA; `--version -v` prints the language. |
| VBRI preserve | `--preserve-vbri-body` works in chunked mode too. |

### Unified implementations (duplicates removed)

`detail::place_vbr_slot` (XING/VBRI emission for both paths), `detail::zero_fill_range` (5 places), `mpeg_tables::frame_overhead_bytes` (frame geometry), `detail::reserve_workers` / `join_all`, `invalid_component_cp` (sanitize + validate), `try_read_id3v2` (the single ID3 decode), `display_path` / `display_basename`.

### SIMD stubs

The six per-ISA `huffman_{decode,encode}_big_values_*` functions are marked
with the **`MP3PACKER_SIMD_SEAM`** macro: bit-by-bit Huffman emission/decoding
is inherently sequential (the code length determines where the next one
starts), so no SIMD kernel exists for it. The seam is kept for a future
multi-symbol kernel; audit via `grep MP3PACKER_SIMD_SEAM`.

---

### AddressSanitizer / UndefinedBehaviorSanitizer from the system toolchain

The LLVM-source sanitizer build has been removed. Ready-made runtimes are used:

- Linux (GCC): `libasan` / `libubsan` shipped with g++;
- Linux / macOS (Clang): the toolchain's built-in compiler-rt;
- Windows (MSYS2 CLANG64): the `mingw-w64-clang-x86_64-compiler-rt` package
  (the ASan DLL is copied next to the exe automatically);
- MSYS2 UCRT64 (GCC): sanitizers are not supported — use CLANG64;
- ThreadSanitizer: `-DMP3PACKER_ENABLE_TSAN=ON` (Linux/macOS, mutually exclusive
  with ASan); CI job `linux-tsan`.

```bash
cmake -S . -B build-asan -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DMP3PACKER_ENABLE_ASAN=ON -DMP3PACKER_ENABLE_UBSAN=ON
cmake --build build-asan --parallel
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
  ./build-asan/bin/mp3packer --self-test --depth full
```

On MSYS2: `./build_msys2.sh --asan` / `--ubsan` (CLANG64; the compiler-rt
package is installed automatically). The `MP3PACKER_ASAN_LLVM_TAG` /
`MP3PACKER_ASAN_REQUIRE_PINNED` options are no longer used.

## 🧵 Threading model
| Object | Thread safety |
| :--- | :--- |
| `Mp3Optimizer` | **One instance per thread.** Mutates run state; `config()` is stable during a run unless `set_config()` is called. |
| `BitrateController` | `apply()` is non-const: one instance per thread. |
| `DirProcessor` | No concurrent `process()` on one instance; callbacks serialized via `serialize_progress`. `cfg_` is not mutated during a run. |
| `WorkerPool` | `thread_local` per calling thread; nesting guard; `MP3PACKER_NO_THREAD_POOL=1` disables. |
| `Mp3Parser` | Stateless between calls; shareable with separate buffers. |
| Batch atomics | `memory_order_relaxed`, `alignas(64)` against false sharing. |
| SIMD dispatch | `detect_isa()` cache is a magic static; `force_isa()` Debug-only, before workers start. |
---
## 🚧 Limitations

### What is **not** supported

| Feature | Reason | Workaround |
| :--- | :--- | :--- |
| Free-format bitrate | Requires heuristics to find the frame boundaries | None |
| MPEG-2.5 (informal) | Not part of the MPEG standard | None |
| Layer I / Layer II | A different frame structure | None |
| NFC/NFD on non-Apple | File systems do not normalize | On macOS — CoreFoundation (full coverage) |
| MPC / AAC / Ogg | Different formats | None |

### Non-conformant bitstreams

Files in which the encoder wrote more Huffman bits than declared in
`part2_3_length` **cannot be repacked losslessly**. The parser
detects such frames by the `huffman overrun` message in the
`--debug-parse` mode.

| Symptom | Cause | Action |
| :--- | :--- | :--- |
| `huffman overrun: after=N > part3_bits=M` | The encoder wrote more bits than declared in `part2_3_length` | Re-encode via LAME / FFmpeg |
| `big_values decode failed: bitstream truncated` | A damaged or truncated stream | `--validate` for diagnostics, `--repair` for cleanup |
| `--tolerate-bad-frames` does not help during optimization | Systemic non-conformity of most frames | Re-encoding only |
| `reservoir solve failed` after `--tolerate-bad-frames` | Skipping frames breaks bit-reservoir continuity | `--repair` (recomputes the understated `part2_3_length`, no frames are discarded) |

When `reservoir solve failed` occurs, the optimizer reports the exact cause:
the frame index, the byte offset, `need` / `slot` / `pool` / `borrow`
in bits, and the failure stage (pre-check or solver). In batch mode
the same figures end up in `FileResult::error_message`. With `--debug-parse`
a `[reservoir] …` line is additionally written to stderr, and `--analyze`
warns about reservoir infeasibility **before** attempting optimization
(see `Mp3Optimizer::last_reservoir_failure()`).

`--analyze` and `--validate` print a summary of the reasons why the frames
could not be repaired:

| Counter | Meaning |
| :--- | :--- |
| `Granules repaired` | `part2_3_length` was recomputed, the frame was kept |
| `Unrepairable (12-bit)` | the actual size is > 4095 bits — the field cannot hold it |
| `Truncated frames` | `big_values` ran into the end of main data — there is no data |

If the reservoir of the input layout is infeasible, `--analyze` additionally
prints `warning: bit reservoir infeasible at frame N @ 0x…` with exact
`need` / `slot` / `pool` / `borrow` — before attempting optimization.

To check the structure use **`--validate`** (an `mp3val` analogue),
for recovery use **`--repair`** together with `--optimize`.

### Implementation status

| Feature | Status | Notes |
| :--- | :--- | :--- |
| VBRI | ✅ | Reader + writer (XING-compatible TOC) |
| CRC re-computation | ✅ | Table-driven CRC-16 (0x8005), `core/crc_table.hpp`; covers `header[2..3]` + side info (ISO 11172-3 / LAME) |
| Three-region `table_select` | ✅ | Region-aware recompression implemented (`recompress_big_values_regions` + `recompress_granule_channel` in `optimizer.cpp`) |
| Full scalefactor decoding | ✅ | `cfg.decode_scalefactors = true` |
| `reservoir_hint` from BitrateController | ✅ | Passed to and consumed by the solver; with `maximize_carryover=true` it is neutral by construction (matters for external configs with `maximize=false`) |
| Mode switching (Stereo↔Joint↔Dual) | ✅ | Adapts between the 2-channel modes automatically; Mono↔Stereo is an error (or `--tolerate-bad-frames`) |
| CRC verification | ✅ | `FramePacker::verify_packed_frame` compares the computed CRC with the recorded one (MPEG-1) |

---

## 🧩 Developer API

### Basic usage

```cpp
#include "core/optimizer.hpp"

using namespace mp3packer::core;

int main() {
    // Read the file via core/file_io.hpp
    auto in = mp3packer::core::file_io::read_file_bytes("music.mp3");
    if (!in.ok) {
        std::print(stderr, "read: {}\n", in.error);
        return 1;
    }

    // Configure the optimizer
    OptimizerConfig cfg;
    cfg.output_mode = OutputMode::Preserve;
    cfg.huffman.brute_force = true;
    cfg.bitrate_ctrl.enforce_min_bitrate = true;
    cfg.bitrate_ctrl.min_bitrate_kbps = 128;

    // Run it
    Mp3Optimizer opt{cfg};
    auto result = opt.optimize(ByteView{in.data});

    if (!result.has_value()) {
        std::print(stderr, "error: {}\n", to_string(result.error()));
        return 1;
    }

    // Write the result through the same file_io
    auto out = mp3packer::core::file_io::write_file_bytes(
        "output.mp3",
        ByteView{result->output.data(), result->output.size()},
        /*overwrite=*/true);
    if (!out.ok) {
        std::print(stderr, "write: {}\n", out.error);
        return 1;
    }

    std::print("Saved {} bytes ({:.2f}%)\n",
        result->stats.bytes_saved,
        result->stats.percent_saved);
}
```

### Progress callback

```cpp
opt.set_progress_callback([](const ProgressInfo& info) {
    std::print("\r{}% {}/{}",
        info.frame_index * 100 / info.frame_count,
        info.frame_index,
        info.frame_count);
    return true;   // returning false = cancel
});
```

### Cancellation via atomic

```cpp
std::atomic<bool> cancel{false};

OptimizerConfig cfg;
cfg.cancel_flag = &cancel;

// In another thread:
// cancel.store(true);

auto result = opt.optimize(input);
if (result.error() == OptimizeError::Cancelled) {
    std::print("Cancelled\n");
}
```

### Batch processing

```cpp
#include "cli/dir_processor.hpp"

DirProcessorConfig cfg;
cfg.recursive = true;
cfg.threads = 8;
cfg.optimizer = OptimizerConfig{};   // configure the fields for your task
// (build_optimizer_config lives in the anonymous namespace of main.cpp
//  and is not exported by the library)

DirProcessor proc{std::move(cfg)};
auto result = proc.process("/music/library/");

if (result.has_value()) {
    std::print("Processed: {}\n", result->files_succeeded);
    std::print("Failed: {}\n", result->files_failed);
    std::print("Saved: {} bytes\n", result->total_bytes_saved);
}
```

---

## 📄 License

The project is distributed under the **MIT** license. See [`LICENSE`](LICENSE).

The original [`mp3packer`](https://github.com/reedacartwright/mp3packer)
was written by Reed Wilson in OCaml and is also distributed under MIT.

---

## 🙏 Acknowledgements

- **Reed Wilson** — author of the original OCaml `mp3packer`.
- **Ryan Geiss** — reference for the XING / LAME tag format.
- **Intel Corporation** — the Intrinsics Guide and the Optimization Reference Manual.
- **minimp3** — a lightweight MP3 decoder; already used as
  the backend for PCM-level golden verification
  (`-DMP3PACKER_FETCH_MINIMP3=ON`, `core/decoder.cpp`).
- **LAME developers** — for documenting the LAME tag spec.
- **ISO/IEC 11172-3 / dist10** — the primary source of the Huffman tables; FFmpeg is used by the generator only as a cross-check.
- **GoogleTest / Google Benchmark** — testing and benchmarking.
- **All contributors** — for bug reports, PRs and discussions.

---

## 🔌 API extensions

The public surface is wider than the internal pipeline. Everything that is not
called in-tree is marked with the `MP3PACKER_API_EXTENSION` macro.

### Used by the pipeline

| API | Where it is used |
|-----|------------------|
| `sfb_long_table()` | `compute_big_values_regions` (all paths) |
| `huffman_cost_lut()` | scalar cost kernel LUT fast path (1 byte/pair, L1) |
| `preserve_source_lame_tag()` | `write_xing_header`, `optimize_streamed` |
| `xing_reserve_size()` | XING slot sizing (all four paths via `detail::xing_slot_body_size`) |
| `can_satisfy()` | `solve_reservoir_stream`, `shrink_frame_bitrates` |
| `find_max_bitrate_index()` | the lowering ceiling in `shrink_frame_bitrates` |
| `select_min_bitrate_for_payload()` | ABR, CBR→VBR, `shrink_frame_bitrates` |
| `classify_mode()` | `analyze_bitrate`, `analyze_parsed`, shrink |
| `compute_prefix_sums()` / `use_threads` | reservoir invariants under `--verify` |
| `FrameOutput::is_aligned()` | `verify_round_trip` |
| `decode_count1()` | the reference in `verify_granule_recompression` |
| `saturating_add_u32()` | the scalar prefix-sum |
| `clear_lowest_set_bit()` | `candidate_tables_for` |
| `read_be32_at()` | `starts_with_magic` |
| `read_be24()` / `write_be24()` | packing encoder delay/padding |
| `decode/encode_big_values_scalar_*` | the reference in `verify_granule_recompression` |
| `theoretical_minimum_size(span, version, mode)` | `analyze_parsed` |
| `FrameMeasurement::is_first` | `BitrateController::compute` |
| `LameTag::is_lame()` / `total_delay_samples()` | `--analyze -vv` |
| `MP3PACKER_LIKELY` / `FORCE_INLINE` / `NOINLINE` / `HAS_BUILTIN` | hot-path подсказки (`BitReader::peek32`, `crc16::update`), холодные пути ошибок, гейт `ASSUME_ALIGNED` |
| `FramePackerStats` (4 счётчика) | `OptimizeStats` → блок «Конфигурация» в `-vv` |

### External extensions (not called in-tree)
- `optimize_mp3`, `parse_mp3`, `process_directory` — one-shot wrappers.
- `pack_stream`, `pack(Prepared&&)`, `write_xing_header_for_stream`.
- `recompress_frame_huffman`, `solve_reservoir_range/into`
  (the last two are used by tests, but not by the pipeline).
- `sign_extend`, `is_aligned(ptr)`, `read/write_be64*` — reference utilities.
- `MP3PACKER_RESTRICT` / `MP3PACKER_ASSUME_ALIGNED`.
- `kSfbShort`, `sfb_long_44k()`, `kSfbLong` — reference B.8 tables.

---

## 🔗 Useful links

- [ISO/IEC 11172-3:1993](https://www.iso.org/standard/22412.html) — MPEG-1 Audio
- [ISO/IEC 13818-3:1998](https://www.iso.org/standard/26798.html) — MPEG-2 Audio
- [Unicode Annex #15](https://unicode.org/reports/tr15/) — Normalization Forms
- [LAME Technical FAQ](https://lame.sourceforge.io/tech-FAQ.txt)
- [XING header spec](http://www.mp3-tech.org/programmer/sources/vbrheadersws.txt)
- [Original mp3packer](https://github.com/reedacartwright/mp3packer)


---

**Made with ❤️ for the MP3 preservation community.**