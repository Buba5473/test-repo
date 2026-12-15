# mp3packercpp

> **Lossless MP3 optimizer** — уменьшает размер MP3-файлов без потери качества,
> переупаковывая Huffman-деревья и пересчитывая битовый резервуар.

[![C++23](https://img.shields.io/badge/C%2B%2B-23-blue.svg)](https://en.cppreference.com/w/cpp/23)
[![Platform](https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20Windows-lightgrey.svg)]()
[![License](https://img.shields.io/badge/license-MIT-green.svg)](LICENSE)
[![SIMD](https://img.shields.io/badge/SIMD-SSE4.1%20%7C%20AVX2%20%7C%20AVX--512-orange.svg)]()

---

## Содержание

- [Что это?](#что-это)
- [Возможности](#возможности)
- [Скорость и результаты](#скорость-и-результаты)
- [Установка](#установка)
  - [Из исходников](#из-исходников)
  - [Готовые бинарники](#готовые-бинарники)
- [Использование](#использование)
  - [Основные команды](#основные-команды)
  - [Управление битрейтом](#управление-битрейтом)
  - [Пакетная обработка](#пакетная-обработка)
  - [Примеры](#примеры)
- [Архитектура](#архитектура)
  - [Пайплайн](#пайплайн)
  - [Модули](#модули)
  - [SIMD-диспетчеризация](#simd-диспетчеризация)
- [Сборка](#сборка)
  - [Требования](#требования)
  - [Опции CMake](#опции-cmake)
  - [Примеры сборки](#примеры-сборки)
- [Troubleshooting](#troubleshooting)
  - [libstdc++exp и `std::print`](#libstdcxxexp-и-stdprint)
  - [CMake Warning (unused-cli)](#cmake-warning-unused-cli)
  - [Прочистка CMake-кэша](#прочистка-cmake-кэша)
- [Тестирование](#тестирование)
- [Производительность](#производительность)
- [Ограничения](#ограничения)
- [API для разработчиков](#api-для-разработчиков)
- [Участие в разработке](#участие-в-разработке)
- [Лицензия](#лицензия)
- [Благодарности](#благодарности)

---

## Что это?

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

## Возможности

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

## Скорость и результаты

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

## Установка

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

## Использование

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

## Архитектура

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
│    └── Brute-force 32 таблиц для каждой big_values области       │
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
        ├── Isa::Avx2    →  simd::dispatch_avx2::compute_region_cost
        │                     (~5× vs scalar)
        │
        ├── Isa::Sse41   →  simd::dispatch_sse41::compute_region_cost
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

## Сборка

### Требования

| Компонент | Минимум |
| :--- | :--- |
| CMake | 3.28 |
| C++ | C++23 (**GCC 14+**, Clang 18+, MSVC 19.36+) |
| libstdc++exp | Часть GCC 14+; нужна для `std::print`. См. [Troubleshooting](#libstdcxxexp-и-stdprint) |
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
| `MP3PACKER_FETCH_MINIMP3` | OFF | Авто-загрузка minimp3 для PCM-тестов |
| `MP3PACKER_MINIMP3_DIR` | third_party/minimp3 | Путь к заголовкам minimp3 |
| `MP3PACKER_ENABLE_SSE41` | ON | SSE4.1-ядра |
| `MP3PACKER_ENABLE_AVX2` | ON | AVX2-ядра |
| `MP3PACKER_ENABLE_AVX512` | ON | AVX-512-ядра |
| `MP3PACKER_ENABLE_SANITIZERS` | OFF | ASan + UBSan (Debug) |
| `MP3PACKER_ENABLE_PGO` | OFF | Profile-Guided Optimization |
| `MP3PACKER_STATIC_RUNTIME` | OFF | Статическая линковка libstdc++ |
| `MP3PACKER_WARNINGS_AS_ERRORS` | OFF | `-Werror` |
| `STDCXXEXP_LIBRARY` | auto | Путь к `libstdc++exp.a` (GCC 14+, для `std::print`). Обычно находится через `find_library`; задаётся вручную, если auto-detect не справился. См. [Troubleshooting](#libstdcxxexp-и-stdprint) |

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

**Debug с санитайзерами:**

```bash
cmake -S . -B build-dbg \
      -DCMAKE_BUILD_TYPE=Debug \
      -DMP3PACKER_ENABLE_SANITIZERS=ON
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

**Упаковка (DEB / RPM / TGZ):**

```bash
cd build && cpack -G "TGZ;DEB;RPM"
```

---

## Troubleshooting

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

### CMake Warning (unused-cli)

**Status:** resolved — `build_ucrt64.sh` no longer passes
`-DCMAKE_C_COMPILER` / `-DCMAKE_C_FLAGS_RELEASE`.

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
./build_ucrt64.sh
```

Или точечно:

```bash
cmake -S . -B build-ucrt64 -USTDCXXEXP_LIBRARY
```

Флаг `-U<var>` удаляет переменную из кэша, заставляя `find_library`
выполниться заново.

---

## Тестирование

### Unit-тесты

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

PCM-level проверка реализована в `tests/golden/test_pcm_roundtrip.cpp`
через обёртку `core/decoder.hpp` (`decode_mp3_to_pcm16`). Без minimp3
тест само-пропускается. Включить авто-загрузку:
`-DMP3PACKER_FETCH_MINIMP3=ON`.

#### Чем `huffman_tables.cpp` отличается от `minimp3`?

Это **разные** вещи, не взаимозаменяемые:

| | `src/core/huffman_tables.{cpp,h}` | `minimp3` |
| :--- | :--- | :--- |
| Что | Статические таблицы кодов Хаффмана (ISO 11172-3 Table B.7) | Полный MP3→PCM декодер |
| Роль | **Данные** для нашего Huffman-кодека | Декодирует всю цепочку до PCM-сэмплов |
| Кто использует | `parse.cpp`, `frame_packer.cpp`, `huffman.cpp` | `core/decoder.cpp` → `tests/golden/test_pcm_roundtrip.cpp` |
| Назначение | Переупаковка кадров бит-в-бит | PCM-level verification: `PCM(in) == PCM(out)` |

`huffman_tables.cpp` **не выдаёт PCM** — это лишь коды для Huffman-энкодера
и lookup-таблицы для декодера. Проверка «звук на выходе идентичен входу»
реализована в `tests/golden/test_pcm_roundtrip.cpp` через `minimp3`; golden-тесты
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

Регистрируются как `ctest`-тесты с метками `integration;matrix|regression|random`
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

## Производительность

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

### End-to-end (10 МБ MP3, brute-force 32 таблицы)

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

## Модель памяти и семантика размещения

| Аспект | Поведение |
| :--- | :--- |
| Входной файл | Читается в память целиком (`read_file_bytes`). |
| `--chunk-frames N` | Ограничивает структуры кадров/упаковки до O(N · frame_size), **не** входной буфер. |
| Fallback chunking | `--verify`, `--fill-reservoir` и переклассификация CBR→VBR отключают chunking; печатается предупреждение (`OptimizeStats::chunked_fallback`). |
| `-R` | Максимизирующее размещение + гейт `--fill-reservoir`. Байтовая раскладка совпадает с дефолтом: при `maximize_carryover` подсказки резервуара нейтральны по построению. |
| `-r`, `-z` | Сбрасывают резервуар на каждом кадре. |
| `soft_reservoir_limit` | Соблюдается и солвером, и упаковщиком (`ByteReservoirPool::borrowable`). |
| План резервуара | `pack_all_frames()` исполняет план солвера; байтовый greedy — fallback для конвертеров/`--recompress`. План инвалидируется на каждом чанке. |
| `--estimate` | Использует тот же итеративный shrink, что и `--optimize`, включая частичное понижение. |
| `--seek-toc` | Смещение относительно начала аудио; прибавьте размер ID3v2. |
| LAME-тег | По умолчанию `mp3packr`; «LAME…» — только по `synthesize_lame_identity`. |

### Реанимированные ручки библиотеки

`--max-candidates`, `--padding-granularity`, `-z/--minimize-reservoir`,
`--vbr-keep-bitrate`, `--cbr max`, `-vv` → `decode_scalefactors`.
Подсказки резервуара (`reservoir_hint`) потребляются солвером и значимы для
внешних конфигураций с `maximize_carryover = false`.

---

## Обработка ошибок и диагностика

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

## Полнота верификации и размещения (stage 4)

| Аспект | Поведение |
| :--- | :--- |
| `--verify` | Доходит до **всех** слоёв: структурный re-parse, per-granule `verify_granule_recompression`, план резервуара в конвертерах, `bitrate_ctrl.verify_application`. |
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

## Ограничения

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

## API для разработчиков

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

## Лицензия

Проект распространяется под лицензией **MIT**. См. [`LICENSE`](LICENSE).

Оригинальный [`mp3packer`](https://github.com/reedacartwright/mp3packer)
написан Reed Wilson на OCaml и также распространяется под MIT.

---

## Благодарности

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

## API extensions
Публичная поверхность шире внутреннего конвейера. Всё, что не вызывается
in-tree, помечено макросом `MP3PACKER_API_EXTENSION`.

### Задействовано в конвейере
| API | Где используется |
|-----|------------------|
| `sfb_long_table()` | `compute_big_values_regions` (все пути) |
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

### Внешние расширения (не вызываются in-tree)
- `optimize_mp3`, `parse_mp3`, `process_directory` — one-shot обёртки.
- `pack_stream`, `pack(Prepared&&)`, `write_xing_header_for_stream`.
- `recompress_frame_huffman`, `solve_reservoir_range/into`
  (последние два используются тестами, но не конвейером).
- `checked_add_u32` / `checked_mul_u32` / `align_down` / `sign_extend`.
- `kSfbShort`, `sfb_long_44k()`, `kSfbLong` — справочные таблицы B.8.

---
## Полезные ссылки

- [ISO/IEC 11172-3:1993](https://www.iso.org/standard/22412.html) — MPEG-1 Audio
- [ISO/IEC 13818-3:1998](https://www.iso.org/standard/26798.html) — MPEG-2 Audio
- [Unicode Annex #15](https://unicode.org/reports/tr15/) — Normalization Forms
- [LAME Technical FAQ](https://lame.sourceforge.io/tech-FAQ.txt)
- [XING header spec](http://www.mp3-tech.org/programmer/sources/vbrheadersws.txt)
- [Original mp3packer](https://github.com/reedacartwright/mp3packer)

---

**Made with ❤️ for the MP3 preservation community.**