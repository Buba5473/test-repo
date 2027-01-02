# 💽 lsblk-win32

**Нативный порт `lsblk` из util-linux для Windows 10+** — дерево дисков, разделов и томов прямо в `cmd.exe`, PowerShell и Windows Terminal.

[🇷🇺 Русский](#ru) • [🇬🇧 English](#en)

![Platform](https://img.shields.io/badge/platform-Windows%2010%2B-0078D6)
![Arch](https://img.shields.io/badge/arch-x86__64-lightgrey)
![C](https://img.shields.io/badge/C-11-blue)
![Build](https://img.shields.io/badge/build-MSYS2%20UCRT64%20%7C%20CLANG64-2ea44f)

---

<a id="ru"></a>

## 🇷🇺 Русский

[⬆️ К выбору языка](#lsblk-win32) • [🇬🇧 Switch to English](#en)

### 📑 Содержание

- [🧭 О проекте](#ru-about)
- [✨ Возможности](#ru-features)
- [🏗️ Архитектура](#ru-arch)
- [📋 Требования](#ru-req)
- [🚀 Быстрый старт](#ru-build)
- [🛠️ Опции сборки](#ru-build-opts)
- [💡 Использование](#ru-usage)
- [🪟 Отличия от Linux-версии](#ru-diff)
- [🐞 Отладка](#ru-debug)
- [✅ Тестирование](#ru-test)
- [📁 Структура проекта](#ru-layout)
- [🧩 Расширения (API-EXT)](#ru-ext)
- [📜 Лицензии компонентов](#ru-license)

<a id="ru-about"></a>

### 🧭 О проекте

`lsblk-win32` повторяет CLI и вывод оригинального `lsblk` (util-linux **v2.42.4**), но собирает данные **нативными API Windows** — без WSL, без Cygwin/MSYS-рантайма в бинарнике:

- 🌳 дерево дисков → разделов → томов, включая **Storage Spaces**, LDM и многоэкстентные тома;
- 🧱 рендер (дерево, JSON, pairs, raw, export, цвета, фильтры, сортировка) — **немодифицированная upstream-библиотека libsmartcols**;
- 🔎 собственное распознавание ФС по сырым суперблокам (ext2/3/4, XFS, btrfs, NTFS, exFAT, FAT, LUKS, BitLocker, LVM2, swap, MD RAID, f2fs, squashfs, iso9660, UDF и др.);
- 📦 **полностью статический бинарник**: только системные DLL Windows 10+, аудит таблицы импорта встроен в сборку;
- 🔤 UTF-8 «из коробки»: манифест `activeCodePage=UTF-8`, `longPathAware`, VT-псевдографика `├─ └─`.

<a id="ru-features"></a>

### ✨ Возможности

| | Возможность |
|---|---|
| 🌳 | Дерево устройств, обратное дерево (`-s`), группировка (`-M`), список (`-l`) |
| 📤 | Форматы: JSON (`-J`), pairs (`-P`), raw (`-r`), shell-export (`-y`) |
| 🧮 | ~60 колонок: размеры, ФС, UUID/LABEL, топология, discard, WWN, OWNER/GROUP/MODE |
| 🔍 | Фильтры libsmartcols (`-Q 'SIZE > 1024'`) и сортировка (`-x SIZE`) |
| 🎯 | Аргументы-цели: `C:`, `C:\`, `PhysicalDrive0`, `\\.\PhysicalDrive0`, `Volume{GUID}`, точки монтирования |
| 🧠 | Storage Spaces через WMI (`MSFT_VirtualDisk`), отключается `--no-wmi` |
| 🔓 | Без прав администратора — деградация, а не падение: разделы видны, сырой probe ФС требует админа |
| 🎨 | Цвета `--color=auto|always|never`, ASCII-режим `-i` |
| 🪶 | JSON-массивы для `MOUNTPOINTS`/`FSROOTS` (несколько точек монтирования — массив, не строка) |

<a id="ru-arch"></a>

### 🏗️ Архитектура

```text
src/lsblk.c        CLI-фронтенд: ключи, колонки, пресеты — как в upstream lsblk
      │
libsmartcols       рендер upstream v2.42.4 (zero-patch: исходники не правятся)
      │
src/w32_backend.c  CfgMgr32 + IOCTL_STORAGE/DISK/VOLUME + Volume API + WMI
src/w32_probe.c    выровненное чтение сырых секторов + сигнатуры суперблоков
compat/            err/warn, цвета, UTF-8-консоль, размер терминала, POSIX-минимум
```

Upstream скачивается через CMake FetchContent в **персистентный кэш** `.deps-cache/` — переживает очистку каталога сборки, повторные сборки работают офлайн.

<a id="ru-req"></a>

### 📋 Требования

- 🪟 Windows 10 / 11, x86_64 (по умолчанию `-march=x86-64-v2`: нужен CPU с SSE4.2/POPCNT; для старых CPU — `--arch=generic`);
- 🧰 MSYS2, оболочка **UCRT64** (gcc) или **CLANG64** (clang);
- 📦 пакеты (скрипт доустановит сам): `gcc`/`clang`, `cmake`, `ninja`, `binutils`, `pcre2`, `git`, `bison`, `flex`;
- 🌐 сеть при первой конфигурации (клон util-linux `v2.42.4`).

<a id="ru-build"></a>

### 🚀 Быстрый старт

```bash
# в оболочке MSYS2 UCRT64 (или CLANG64):
./build-lsblk-msys2.sh --run
```

Скрипт сам определит окружение по `$MSYSTEM`, доустановит пакеты, сконфигурирует CMake+Ninja, соберёт, обрежет символы и проверит импорты DLL.

Результат: `build-ucrt64/lsblk.exe` (или `build-clang64/lsblk.exe`) — автономный, можно копировать на любую машину с Windows 10+.

<a id="ru-build-opts"></a>

### 🛠️ Опции сборки

| Опция | Назначение |
|---|---|
| `--ref=TAG` | тег/ветка util-linux (по умолчанию `v2.42.4`) |
| `--arch=TARGET` | `generic` \| `x86-64` \| `x86-64-v2` \| `x86-64-v3` \| `x86-64-v4` \| `native` |
| `--jobs=N` | параллелизм сборки |
| `--no-wmi` | собрать без опроса Storage Spaces через WMI |
| `--blkid` | 🧪 экспериментально: upstream libblkid как вторая ступень probe |
| `--debug` | Debug: `-O0 -g3`, трассировка `TR()`, без strip |
| `--ubsan` / `--asan` | санитайзеры — **только CLANG64** |
| `--run` | запустить `lsblk.exe -f` после сборки |
| `--keep-build` | инкрементальная сборка (не очищать каталог) |
| `--yes` / `--no-install` | ставить пакеты без вопроса / только проверить |

<a id="ru-usage"></a>

### 💡 Использование

```powershell
.\lsblk.exe                        # 🌳 дерево всех устройств
.\lsblk.exe -f                     # 💾 файловые системы: FSTYPE, LABEL, UUID, FSUSE%
.\lsblk.exe -d -o NAME,MODEL,SERIAL,SIZE,ROTA,TRAN   # только диски
.\lsblk.exe -J -o NAME,SIZE,FSTYPE,MOUNTPOINTS       # JSON (MOUNTPOINTS — массив)
.\lsblk.exe -l -x SIZE             # 📊 список с сортировкой по размеру
.\lsblk.exe -l -Q 'PARTN > 1'      # 🔍 фильтр libsmartcols
.\lsblk.exe -s C:                  # обратное дерево: том → раздел → диск
.\lsblk.exe C: PhysicalDrive0      # конкретные цели
.\lsblk.exe -t                     # топология: MIN-IO, OPT-IO, сектора
.\lsblk.exe -D                     # discard: DISC-GRAN/MAX/ZERO
.\lsblk.exe -P                     # pairs: key="value"
.\lsblk.exe --color=always         # цвета даже в пайпе
```

Полный список ключей и колонок: `lsblk.exe -h`.

<a id="ru-diff"></a>

### 🪟 Отличия от Linux-версии

- 🔢 **MAJ:MIN синтетический**: `DeviceType : disknum*256 + partition`. Ключи `-e/-I` принимают minor-номера, диапазоны `N-M` и пары `maj:min`.
- 🔓 **Распознавание ФС на несмонтированных томах требует администратора** (сырое чтение диска). Без админа разделы, размеры, модели и точки монтирования всё равно видны; `FSTYPE/LABEL/UUID` могут быть пустыми.
- 🚫 Колонки без аналога в Windows (`SCHED`, `WSAME`, `ZONED`, `DAX`, `MQ`, `RAND`, `RA`) остаются **пустыми** — значения не выдумываются.
- 📏 `DISC-GRAN/MAX/ZERO` берутся из реальных лимитов устройства (LB provisioning), а не констант.
- 🧭 `STATE`: `live` / `offline` (для removable без носителя).
- 🔐 `OWNER/GROUP/MODE` — из security descriptor устройства; `WWN` — из VPD 0x83 (NAA/EUI64).

<a id="ru-debug"></a>

### 🐞 Отладка

```bash
# нативная трассировка (только --debug сборка):
LSBLK_DEBUG=all       ./lsblk.exe -f      # всё
LSBLK_DEBUG=scan,vol  ./lsblk.exe -s C:   # категории: cli=1 scan=2 vol=4 probe=8 wmi=16
LSBLK_DEBUG=0x6       ./lsblk.exe         # числовая маска

# отладка upstream-рендера (работает и в release):
LIBSMARTCOLS_DEBUG=all ./lsblk.exe -J
```

Санитайзеры: `./build-lsblk-msys2.sh --asan` в оболочке **CLANG64** (в UCRT64 отвергаются до начала сборки). В release `TR()` — мёртвый код `if (0)`: аргументы проверяются `-Wformat`, но в бинарник не попадают.

<a id="ru-test"></a>

### ✅ Тестирование

```bash
./syntax_check.sh --strict                  # синтаксис всех .c/.h/.sh/.xml с флагами CMake
./tests/smoke.sh ./build-ucrt64/lsblk.exe   # смоук: дерево, JSON, фильтры, сортировка
```

`smoke.sh` ловит регрессии обхода дерева (таймаут), проверяет валидность JSON, массивы `MOUNTPOINTS`, rawdata-сортировку и фильтры.

<a id="ru-layout"></a>

### 📁 Структура проекта

```text
src/            lsblk.c, w32_backend.c, w32_probe.c, w32_lsblk.h
compat/         forced-include, err.h, цвета/консоль, POSIX-минимум
compat/include/ grp.h, regex.h (→PCRE2), termios.h — живые compat-заголовки
res/            lsblk.manifest (asInvoker, UTF-8, longPathAware)
tests/          smoke.sh
CMakeLists.txt  сборка + генерация парсера фильтров (bison/flex)
build-lsblk-msys2.sh   сборка в один шаг
syntax_check.sh        статический чекер
PORTING.md             карта замен POSIX → Win32 и принятые решения
```

<a id="ru-ext"></a>

### 🧩 Расширения (API-EXT)

Вне дефолтной сборки, помечено `API-EXT` в коде:

- 🧪 `--blkid` / `-DWITH_BLKID=ON` — полный набор детекторов upstream libblkid как вторая ступень probe (экспериментально, через изолированные шимы `compat/blkid_port.h`);
- 🔌 `compat/posix_blk_fd.{h,c}` — виртуальные блочные FD **без глобальных макросов**; задел для будущих портов `wipefs`, `fdisk -l`, `blkid`.

<a id="ru-license"></a>

### 📜 Лицензии компонентов

- 🧱 **libsmartcols** (util-linux) — LGPL-2.1-or-later, используется без модификаций;
- 🔍 **PCRE2** (статически, POSIX-обёртка для фильтров) — BSD;
- 🪟 API Windows — системные import-библиотеки MinGW-w64.

---

<a id="en"></a>

## 🇬🇧 English

[⬆️ Back to language switch](#lsblk-win32) • [🇷🇺 Переключиться на русский](#ru)

### 📑 Table of contents

- [🧭 About](#en-about)
- [✨ Features](#en-features)
- [🏗️ Architecture](#en-arch)
- [📋 Requirements](#en-req)
- [🚀 Quick start](#en-build)
- [🛠️ Build options](#en-build-opts)
- [💡 Usage](#en-usage)
- [🪟 Differences from Linux](#en-diff)
- [🐞 Debugging](#en-debug)
- [✅ Testing](#en-test)
- [📁 Project layout](#en-layout)
- [🧩 Extensions (API-EXT)](#en-ext)
- [📜 Component licenses](#en-license)

<a id="en-about"></a>

### 🧭 About

`lsblk-win32` mirrors the CLI and output of the original `lsblk` (util-linux **v2.42.4**) while collecting data through **native Windows APIs** — no WSL, no Cygwin/MSYS runtime inside the binary:

- 🌳 disk → partition → volume tree, including **Storage Spaces**, LDM and multi-extent volumes;
- 🧱 rendering (tree, JSON, pairs, raw, export, colors, filters, sorting) — the **unmodified upstream libsmartcols**;
- 🔎 built-in filesystem detection from raw superblocks (ext2/3/4, XFS, btrfs, NTFS, exFAT, FAT, LUKS, BitLocker, LVM2, swap, MD RAID, f2fs, squashfs, iso9660, UDF and more);
- 📦 **fully static binary**: only system Windows 10+ DLLs, import-table audit built into the build;
- 🔤 UTF-8 out of the box: `activeCodePage=UTF-8` manifest, `longPathAware`, VT box-drawing `├─ └─`.

<a id="en-features"></a>

### ✨ Features

| | Feature |
|---|---|
| 🌳 | Device tree, inverse tree (`-s`), merge (`-M`), list mode (`-l`) |
| 📤 | Output formats: JSON (`-J`), pairs (`-P`), raw (`-r`), shell export (`-y`) |
| 🧮 | ~60 columns: sizes, filesystems, UUID/LABEL, topology, discard, WWN, OWNER/GROUP/MODE |
| 🔍 | libsmartcols filters (`-Q 'SIZE > 1024'`) and sorting (`-x SIZE`) |
| 🎯 | Target arguments: `C:`, `C:\`, `PhysicalDrive0`, `\\.\PhysicalDrive0`, `Volume{GUID}`, mount points |
| 🧠 | Storage Spaces via WMI (`MSFT_VirtualDisk`), disable with `--no-wmi` |
| 🔓 | Graceful degradation without admin: partitions stay visible; raw FS probing needs elevation |
| 🎨 | Colors `--color=auto|always|never`, ASCII mode `-i` |
| 🪶 | Real JSON arrays for `MOUNTPOINTS`/`FSROOTS` (multiple mount points → array, not a string) |

<a id="en-arch"></a>

### 🏗️ Architecture

```text
src/lsblk.c        CLI frontend: options, columns, presets — same as upstream lsblk
      │
libsmartcols       upstream v2.42.4 renderer (zero-patch: sources untouched)
      │
src/w32_backend.c  CfgMgr32 + IOCTL_STORAGE/DISK/VOLUME + Volume API + WMI
src/w32_probe.c    sector-aligned raw reads + superblock signatures
compat/            err/warn, colors, UTF-8 console, terminal size, minimal POSIX
```

Upstream is fetched via CMake FetchContent into the **persistent** `.deps-cache/` — it survives build-directory wipes, so rebuilds work offline.

<a id="en-req"></a>

### 📋 Requirements

- 🪟 Windows 10 / 11, x86_64 (default `-march=x86-64-v2` requires SSE4.2/POPCNT; use `--arch=generic` for older CPUs);
- 🧰 MSYS2, **UCRT64** (gcc) or **CLANG64** (clang) shell;
- 📦 packages (auto-installed by the script): `gcc`/`clang`, `cmake`, `ninja`, `binutils`, `pcre2`, `git`, `bison`, `flex`;
- 🌐 network on first configure (clones util-linux `v2.42.4`).

<a id="en-build"></a>

### 🚀 Quick start

```bash
# inside an MSYS2 UCRT64 (or CLANG64) shell:
./build-lsblk-msys2.sh --run
```

The script auto-detects the environment from `$MSYSTEM`, installs missing packages, configures CMake+Ninja, builds, strips symbols and audits DLL imports.

Output: `build-ucrt64/lsblk.exe` (or `build-clang64/lsblk.exe`) — self-contained, copy it to any Windows 10+ machine.

<a id="en-build-opts"></a>

### 🛠️ Build options

| Option | Purpose |
|---|---|
| `--ref=TAG` | util-linux tag/branch (default `v2.42.4`) |
| `--arch=TARGET` | `generic` \| `x86-64` \| `x86-64-v2` \| `x86-64-v3` \| `x86-64-v4` \| `native` |
| `--jobs=N` | build parallelism |
| `--no-wmi` | build without WMI Storage Spaces discovery |
| `--blkid` | 🧪 experimental: upstream libblkid as a second probe stage |
| `--debug` | Debug: `-O0 -g3`, `TR()` tracing, no strip |
| `--ubsan` / `--asan` | sanitizers — **CLANG64 only** |
| `--run` | run `lsblk.exe -f` after the build |
| `--keep-build` | incremental build (keep the build directory) |
| `--yes` / `--no-install` | install packages without prompting / check only |

<a id="en-usage"></a>

### 💡 Usage

```powershell
.\lsblk.exe                        # 🌳 full device tree
.\lsblk.exe -f                     # 💾 filesystems: FSTYPE, LABEL, UUID, FSUSE%
.\lsblk.exe -d -o NAME,MODEL,SERIAL,SIZE,ROTA,TRAN   # disks only
.\lsblk.exe -J -o NAME,SIZE,FSTYPE,MOUNTPOINTS       # JSON (MOUNTPOINTS is an array)
.\lsblk.exe -l -x SIZE             # 📊 list sorted by size
.\lsblk.exe -l -Q 'PARTN > 1'      # 🔍 libsmartcols filter
.\lsblk.exe -s C:                  # inverse tree: volume → partition → disk
.\lsblk.exe C: PhysicalDrive0      # specific targets
.\lsblk.exe -t                     # topology: MIN-IO, OPT-IO, sector sizes
.\lsblk.exe -D                     # discard: DISC-GRAN/MAX/ZERO
.\lsblk.exe -P                     # pairs: key="value"
.\lsblk.exe --color=always         # colors even in a pipe
```

Full option and column reference: `lsblk.exe -h`.

<a id="en-diff"></a>

### 🪟 Differences from Linux

- 🔢 **MAJ:MIN is synthetic**: `DeviceType : disknum*256 + partition`. `-e/-I` accept minor numbers, `N-M` ranges and `maj:min` pairs.
- 🔓 **Filesystem detection on unmounted volumes requires administrator rights** (raw disk reads). Without elevation, partitions, sizes, models and mount points are still shown; `FSTYPE/LABEL/UUID` may be empty.
- 🚫 Columns with no Windows counterpart (`SCHED`, `WSAME`, `ZONED`, `DAX`, `MQ`, `RAND`, `RA`) stay **empty** — no fabricated values.
- 📏 `DISC-GRAN/MAX/ZERO` come from real device limits (LB provisioning), not constants.
- 🧭 `STATE`: `live` / `offline` (removable devices without media).
- 🔐 `OWNER/GROUP/MODE` come from the device security descriptor; `WWN` from VPD 0x83 (NAA/EUI64).

<a id="en-debug"></a>

### 🐞 Debugging

```bash
# native tracing (--debug builds only):
LSBLK_DEBUG=all       ./lsblk.exe -f      # everything
LSBLK_DEBUG=scan,vol  ./lsblk.exe -s C:   # categories: cli=1 scan=2 vol=4 probe=8 wmi=16
LSBLK_DEBUG=0x6       ./lsblk.exe         # numeric mask

# upstream renderer debug (works in release too):
LIBSMARTCOLS_DEBUG=all ./lsblk.exe -J
```

Sanitizers: `./build-lsblk-msys2.sh --asan` in a **CLANG64** shell (rejected up front in UCRT64). In release, `TR()` is dead code `if (0)`: arguments are still checked by `-Wformat` but never reach the binary.

<a id="en-test"></a>

### ✅ Testing

```bash
./syntax_check.sh --strict                  # syntax of all .c/.h/.sh/.xml with CMake flags
./tests/smoke.sh ./build-ucrt64/lsblk.exe   # smoke: tree, JSON, filters, sorting
```

`smoke.sh` catches tree-walk regressions (via timeout), validates JSON, `MOUNTPOINTS` arrays, rawdata sorting and filters.

<a id="en-layout"></a>

### 📁 Project layout

```text
src/            lsblk.c, w32_backend.c, w32_probe.c, w32_lsblk.h
compat/         forced-include, err.h, colors/console, minimal POSIX
compat/include/ grp.h, regex.h (→PCRE2), termios.h — live compat headers
res/            lsblk.manifest (asInvoker, UTF-8, longPathAware)
tests/          smoke.sh
CMakeLists.txt  build + filter parser generation (bison/flex)
build-lsblk-msys2.sh   one-step build
syntax_check.sh        static checker
PORTING.md             POSIX → Win32 mapping and design decisions
```

<a id="en-ext"></a>

### 🧩 Extensions (API-EXT)

Outside the default build, marked `API-EXT` in the code:

- 🧪 `--blkid` / `-DWITH_BLKID=ON` — the full upstream libblkid detector set as a second probe stage (experimental, via scoped shims in `compat/blkid_port.h`);
- 🔌 `compat/posix_blk_fd.{h,c}` — virtual block file descriptors **without global macros**; groundwork for future `wipefs`, `fdisk -l`, `blkid` ports.

<a id="en-license"></a>

### 📜 Component licenses

- 🧱 **libsmartcols** (util-linux) — LGPL-2.1-or-later, used unmodified;
- 🔍 **PCRE2** (static, POSIX wrapper for filters) — BSD;
- 🪟 Windows APIs — system import libraries from MinGW-w64.

---

[⬆️ Наверх / Back to top](#lsblk-win32) • [🇷🇺 Русский](#ru) • [🇬🇧 English](#en)
