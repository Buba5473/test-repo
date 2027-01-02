<a id="top"></a>

# 🧭 lsblk-win32 — PORTING

**Карта замен POSIX → нативный Win32 и принятые проектные решения.**
**POSIX → native Win32 mapping and design decisions.**

[🇷🇺 Русский](#ru) • [🇬🇧 English](#en) • [📖 README](README.md)

---

<a id="ru"></a>

## 🇷🇺 Русский

[⬆️ К выбору языка](#top) • [🇬🇧 Switch to English](#en)

Нативный Win32-бэкенд + рендерер libsmartcols из upstream (политика **zero-patch**: исходники upstream не модифицируются).

### 📑 Содержание

- [🗺️ Нативные слои (без POSIX-вызовов ОС)](#ru-map)
- [🧩 Compat-заголовки (живые, не мёртвые)](#ru-compat)
- [🚫 Сознательно НЕ сделано (обоснование)](#ru-notdone)
- [🔌 API-EXT (вне дефолтной сборки)](#ru-ext)

<a id="ru-map"></a>

### 🗺️ Нативные слои (без POSIX-вызовов ОС)

| Слой | Реализация |
|---|---|
| Перечисление дисков | `CM_Get_Device_Interface_ListW(GUID_DEVINTERFACE_DISK)` |
| Номер/размер/геометрия | `IOCTL_STORAGE_GET_DEVICE_NUMBER` / `DISK_GET_DRIVE_GEOMETRY_EX` / `GET_LENGTH_INFO` |
| Вендор/модель/серийник/шина | `IOCTL_STORAGE_QUERY_PROPERTY` + fallback WMI `MSFT_PhysicalDisk` |
| ROTA/TRIM/выравнивание | SeekPenalty / Trim / AccessAlignment (проверка `got` через `QOK`) |
| RQ-SIZE / MIN-IO | `StorageAdapterProperty` (`MaximumTransferLength` / `AlignmentRequirement`) |
| DISC-GRAN/MAX/ZERO | `StorageDeviceLBProvisioningProperty` (`HAVE_LB_PROVISIONING`; реальные лимиты, не константы) |
| WWN | `StorageDeviceUniqueIdProperty` (VPD 0x83, NAA/EUI64) |
| OWNER/GROUP/MODE | `GetSecurityInfo` (`SE_FILE_OBJECT`, затем `SE_KERNEL_OBJECT`) |
| Разделы | `IOCTL_DISK_GET_DRIVE_LAYOUT_EX` + таблицы имён типов GPT/MBR |
| Тома/точки монтирования | `FindFirstVolumeW` / `GetVolumePathNamesForVolumeNameW` (retry с динамическим буфером) / `GetVolumeInformationW` / `GetDiskFreeSpaceExW` (безусловно, не зависит от успеха перечисления путей) |
| Том → раздел | `IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS` + сопоставление по смещению |
| Storage Spaces | WMI-ассоциаторы `MSFT_VirtualDisk` (общий бюджет времени, баланс COM `S_OK`/`S_FALSE`) |
| Распознавание ФС | `src/w32_probe.c`: одно выровненное bulk-чтение + хвостовые чтения |
| Консоль/UTF-8/VT | `SetConsoleCP/OutputCP` + VT на stdout **и stderr** + манифест |
| Unicode-аргументы | `CommandLineToArgvW` → UTF-8 (`w32_utf8_argv`) |

[⬆️ К содержанию](#ru)

<a id="ru-compat"></a>

### 🧩 Compat-заголовки (живые, не мёртвые)

- 📄 `grp.h` — `c.h` безусловно включает `<grp.h>`; база групп не используется.
- 🔍 `regex.h` — `filter-param.c` из libsmartcols включает `<regex.h>` → статический PCRE2 POSIX.
- 🖥️ `termios.h` — inline-коду `ttyutils.h` нужны константы; рантайм-зависимостей не добавляют.

Помечены `API-EXT`. **Не удалять** и **не превращать в `#error`** — это сломает сборку upstream без патчинга.

[⬆️ К содержанию](#ru)

<a id="ru-notdone"></a>

### 🚫 Сознательно НЕ сделано (обоснование)

- ⌨️ **Замена getopt**: уровень CRT, не системный вызов ОС; замена рискует регрессиями `-T[=col]` / `--filter` при нулевом выигрыше.
- 🔤 **`wcwidth`: суррогаты → −1**: `wchar_t` на Windows 16-битный; astral-символы приходят парой суррогатов, и 1+1=2 — корректная ширина. «Исправление» сломало бы их.
- 🏷️ **LABEL exFAT из boot-сектора**: exFAT хранит метку в корневом каталоге, а не там; берём через `GetVolumeInformationW`.
- 💾 **Сигнатуры ReFS/ZFS**: смещения не проверены на реальном томе — не угадываем и не выводим фейковые данные.
- 🧵 **WMI в рабочем потоке**: зависший COM-вызов нельзя безопасно отменить; вместо потока — общий бюджет времени на весь опрос.
- 🔒 **CRITICAL_SECTION вокруг scratch-буфера probe**: вместо блокировок задокументирован однопоточный контракт (probe вызывается последовательно из `w32_scan`).

[⬆️ К содержанию](#ru)

<a id="ru-ext"></a>

### 🔌 API-EXT (вне дефолтной сборки)

- 🧱 `compat/posix_blk_fd.{h,c}` — виртуальные блочные fd **без глобальных макросов**; задел для будущих портов `wipefs`, `fdisk -l`, `blkid`. Выровненный I/O не дублируется — переиспользует `w32_read_at()`.
- 🧪 `compat/blkid_port.h` + `src/w32_blkid.c` + `-DWITH_BLKID=ON` — полный набор детекторов upstream libblkid как вторая ступень probe (**экспериментально**; шимы применяются только к TU libblkid).
- 📌 Детекторы «только TYPE» (jfs/hfsplus/reiserfs/LUKS2-secondary): смещения LABEL/UUID — TODO, **никогда не угадываются**.

[⬆️ К содержанию](#ru) • [🇬🇧 English version](#en)

---

<a id="en"></a>

## 🇬🇧 English

[⬆️ Back to language switch](#top) • [🇷🇺 Переключиться на русский](#ru)

Native Win32 backend + upstream libsmartcols renderer (**zero-patch** policy: upstream sources are never modified).

### 📑 Table of contents

- [🗺️ Native layers (no POSIX OS syscalls)](#en-map)
- [🧩 Compat headers (LIVE, not dead)](#en-compat)
- [🚫 Deliberately NOT done (rationale)](#en-notdone)
- [🔌 API-EXT (outside default build)](#en-ext)

<a id="en-map"></a>

### 🗺️ Native layers (no POSIX OS syscalls)

| Layer | Implementation |
|---|---|
| Disk enumeration | `CM_Get_Device_Interface_ListW(GUID_DEVINTERFACE_DISK)` |
| Number/size/geometry | `IOCTL_STORAGE_GET_DEVICE_NUMBER` / `DISK_GET_DRIVE_GEOMETRY_EX` / `GET_LENGTH_INFO` |
| Vendor/model/serial/bus | `IOCTL_STORAGE_QUERY_PROPERTY` + WMI `MSFT_PhysicalDisk` fallback |
| ROTA/TRIM/alignment | SeekPenalty / Trim / AccessAlignment (`got`-guarded via `QOK`) |
| RQ-SIZE / MIN-IO | `StorageAdapterProperty` (`MaximumTransferLength` / `AlignmentRequirement`) |
| DISC-GRAN/MAX/ZERO | `StorageDeviceLBProvisioningProperty` (`HAVE_LB_PROVISIONING`; real limits, not constants) |
| WWN | `StorageDeviceUniqueIdProperty` (VPD 0x83, NAA/EUI64) |
| OWNER/GROUP/MODE | `GetSecurityInfo` (`SE_FILE_OBJECT`, then `SE_KERNEL_OBJECT`) |
| Partitions | `IOCTL_DISK_GET_DRIVE_LAYOUT_EX` + GPT/MBR type-name tables |
| Volumes/mountpoints | `FindFirstVolumeW` / `GetVolumePathNamesForVolumeNameW` (retry with dynamic buffer) / `GetVolumeInformationW` / `GetDiskFreeSpaceExW` (unconditional, independent of path-enumeration success) |
| Volume → partition | `IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS` + offset match |
| Storage Spaces | WMI `MSFT_VirtualDisk` associators (total time budget, COM `S_OK`/`S_FALSE` balanced) |
| FS probe | `src/w32_probe.c`: one bulk aligned read + tail reads |
| Console/UTF-8/VT | `SetConsoleCP/OutputCP` + VT on stdout **and stderr** + manifest |
| Unicode argv | `CommandLineToArgvW` → UTF-8 (`w32_utf8_argv`) |

[⬆️ Back to contents](#en)

<a id="en-compat"></a>

### 🧩 Compat headers (LIVE, not dead)

- 📄 `grp.h` — `c.h` unconditionally includes `<grp.h>`; group DB unused by lsblk.
- 🔍 `regex.h` — libsmartcols `filter-param.c` includes `<regex.h>` → static PCRE2 POSIX.
- 🖥️ `termios.h` — `ttyutils.h` inline code needs the constants; no runtime dependency.

Marked `API-EXT`. **Do not delete** and **do not turn them into `#error`** — that would break the unpatched upstream build.

[⬆️ Back to contents](#en)

<a id="en-notdone"></a>

### 🚫 Deliberately NOT done (rationale)

- ⌨️ **getopt replacement**: CRT-level, not an OS syscall; replacing risks `-T[=col]` / `--filter` regressions for zero gain.
- 🔤 **`wcwidth` surrogate → −1**: `wchar_t` is 16-bit on Windows; astral chars arrive as surrogate pairs and 1+1=2 is the correct width. The "fix" would break them.
- 🏷️ **exFAT LABEL from boot sector**: exFAT keeps the label in the root directory, not there; use `GetVolumeInformationW`.
- 💾 **ReFS/ZFS signatures**: offsets unverified against a real volume — not guessed, no fabricated data.
- 🧵 **WMI in a worker thread**: a hung COM call cannot be cancelled safely; a total time budget bounds the whole scan instead.
- 🔒 **CRITICAL_SECTION around the probe scratch buffer**: a single-threaded contract is documented instead (probe runs sequentially from `w32_scan`).

[⬆️ Back to contents](#en)

<a id="en-ext"></a>

### 🔌 API-EXT (outside default build)

- 🧱 `compat/posix_blk_fd.{h,c}` — virtual block fds **without global macros**; groundwork for future `wipefs`, `fdisk -l`, `blkid` ports. Aligned I/O is not duplicated — it reuses `w32_read_at()`.
- 🧪 `compat/blkid_port.h` + `src/w32_blkid.c` + `-DWITH_BLKID=ON` — the full upstream libblkid detector set as a second probe stage (**experimental**; shims are scoped to libblkid TUs only).
- 📌 TYPE-only detectors (jfs/hfsplus/reiserfs/LUKS2-secondary): LABEL/UUID offsets are TODOs, **never guesses**.

[⬆️ Back to contents](#en) • [🇷🇺 Русская версия](#ru)

---

[⬆️ Наверх / Back to top](#top) • [🇷🇺 Русский](#ru) • [🇬🇧 English](#en) • [📖 README](README.md)
