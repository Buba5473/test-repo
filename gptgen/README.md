README for gptgen v1.3.8 - ported and optimized gptgen 1.3 (https://github.com/xorangekiller/gptgen) to C++23
========================

## 1. Introduction

Gptgen converts hard drives partitioned with the MSDOS-style "MBR" scheme to the
GPT (GUID partition table) scheme while retaining all data on the disk.
Extended/logical partitions are supported; GPT does not distinguish primary from
logical partitions, so after conversion every partition is de facto primary.

Version 1.3.8 is the C++23 port of 1.3 with restored sources, hardened writes and a
read-only `--verify-only` audit.

## 2. Caveats

* MBR types do not map one-to-one onto GPT types. Where a type code is ambiguous
  (e.g. 0xAF is used by both macOS HFS/HFS+ and ShagOS swap) gptgen assumes the
  most common meaning. Double-check the resulting type GUIDs for rare filesystems.
* Unknown MBR types get the generic GUID `{1575DA16-F2E2-40DE-B715-C6E376663Bxx}`
  where `xx` is the MBR type ID. Do not rely on it for new partitions.
* Administrator privileges are required: an elevated prompt on Windows, `sudo`
  on Linux.
* **Minimum disk size.** Both GPT copies must fit without overlapping and still
  leave a non-empty usable range (`FirstUsableLBA <= LastUsableLBA`), so the disk
  needs at least `2*(ceil(entry_count*128/block_size) + 2)` blocks: **68** blocks
  for 128 entries on 512-byte sectors, **12** blocks on 4096-byte sectors. On 4Kn
  the first usable LBA is `table_len+2` (6 for 128 entries), not 34. Zero-length,
  mutually overlapping and metadata-overlapping partitions are rejected.
* Converting a boot drive may render it unbootable. For BIOS booting you need a
  BIOS boot partition and a GPT-aware boot loader (GRUB 2.02 or later).
* Partitions with overlay/hibernation types (0x44, 0x54, 0x55, 0x84) produce a
  warning and require confirmation: they may rely on geometry translation or keep
  metadata in the last sectors, where the backup GPT is written.

* A medium that already carries a GPT primary header at LBA 1 is refused; use
  `--verify-only` to audit it instead of converting it again.
* **`EndingLBA` is inclusive.** A one-sector partition (`start == end`) is legal and
  is converted as such; only `end < start` is rejected as degenerate.
* MBR stores start/length in **32-bit** fields, so a single MBR partition cannot
  exceed 2^32 logical sectors; that limit is a property of the source scheme.
* The primary GPT (and protective MBR) is written **before** the backup copy: an
  interrupted write leaves a usable primary header that tools can rebuild from.
* Partitions that are not 4KiB-aligned produce a performance warning; an EBR
  sector found inside a partition is reported as an inconsistent table.
* On Windows the volumes are locked and dismounted **only after** confirmation,
  so an aborted run leaves them mounted. Spanned/RAID volumes are matched through
  `IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS`.
* An image file opened for writing is shared (`FILE_SHARE_READ|WRITE`): do not
  convert an image that is simultaneously mounted through ImDisk/Dokan.
* The MBR backup is written to a temporary file, fsynced and atomically renamed,
  so a power loss cannot leave a half-written backup behind.
* EBR slots 2/3 must be empty, and an extended container of length 0 holding
  logical partitions is rejected as corrupt.

* `--block-size` must be at least the logical sector size reported by the device
  and a multiple of it; a smaller value would produce unaligned raw writes.
* On a **block device** `--block-size` must be exactly the logical sector size the
  device reports; a larger value is allowed for regular files/images only, because
  otherwise every LBA would land at the wrong byte offset.
* `--verify-only` takes the disk length from the primary header's `AlternateLBA`,
  not from the OS: `--capacity` must agree with the header unless `--force` is given.
* A medium whose **last block** already carries a backup GPT header is refused as
  well, unless `--force` is given.
* On Windows a volume that cannot be locked aborts the write; `--force` downgrades
  this to a warning. Mounted volumes are reported with their mount points.
* Conflicting options are rejected: `--progress` with `--no-progress`, and
  `--verify-only` with `-w`, `-n`, `-b`, `-m`, `-D`, `-c`, `--disk-guid`,
  `--linux-guid`, `--no-verify` or `--output-dir`. `--dry-run` overrides `--write`
  with an explicit note.
  and a multiple of it; a smaller value would produce unaligned raw writes.
* `--verify-only` re-opens the medium read-only and audits both GPT copies, both
  entry arrays and the protective MBR without writing anything.
* Volume locks on Windows are released before the OS is asked to re-read the
  partition table, so the rescan is not refused because of our own locks.

* The progress bar is drawn on **stderr**, so the plan on stdout stays
  machine-readable. Without a terminal only log milestones are emitted unless
  `--progress` forces percentage lines; `--quiet` and `--no-progress` silence it.
* Verification reports seven stages: `geometry`, `primary header`,
  `backup header`, `disk GUID`, `primary entries`, `backup entries`,
  `boot sector`. A failure names the stage, e.g.
  `verification failed at stage 'backup header': ... CRC32 mismatch`.
  Both `-w` and `--verify-only` print one `[ok]`/`[FAIL]` line per stage.
* `--output-dir` cannot be combined with `-w` or `--verify-only`; the log file
  may not be the target, the MBR backup or an output image.

* A backup or a log file must be a **regular file**: a device node, a directory
  or a FIFO is refused, so `-b /dev/sdX` cannot rename a device node away.
* `-k` never waits on a prompt it cannot answer: when the block size or the
  capacity cannot be probed, the run fails and names the option to pass.
* A verification stage with nothing to compare is printed as `[skip]`, not as
  `[ok]`: image mode with `-m` writes no sector 0, and `--verify-only` on a
  kept/hybrid MBR has no second copy to compare against.
* On Windows a volume whose owning disk cannot be determined aborts the write
  unless `--force`; spanned volumes are resolved through a growing extent buffer.
* The core keeps process-wide log/quiet state: one process drives one conversion.

* Output images are written through the same durable path as the MBR backup:
  temporary file, `fsync`, atomic rename. A power loss cannot leave a
  half-written `primary.img`, and `--force -b` replaces an existing backup on
  Windows as well (`std::filesystem::rename` has POSIX semantics there).
* A disk with **no Windows volumes** (a pure Linux disk, an unpartitioned one)
  is a normal case: nothing is locked and the run continues. Only a failure to
  *enumerate* volumes is treated as an error.
* Every audit-log line carries a UTC ISO-8601 timestamp.
* Once the first write has landed, **any** failure prints the recovery
  instructions, not just a read-back verification failure.
* `--disk-guid` accepts the strict 8-4-4-4-12 form only; the braced `{...}`
  form is deliberately rejected.

* On **macOS** the post-write rescan only issues `DKIOCSYNCHRONIZECACHE`: it drops
  the cached view but does not ask the kernel to re-read the partition table.
  Run `diskutil unmountDisk` and re-mount (or re-attach the medium) to see the
  new table; on platforms with no rescan interface at all gptgen says so.
* The GPT layout arithmetic (`FirstUsableLBA`, `LastUsableLBA`, the backup-entry
  LBA and the minimum medium size) lives in four accessors in `gptgen_core.hpp`;
  the boot signature and the extended-type predicate are shared the same way.

* On MinGW the executable links **statically by default**: a dynamic build
  loads `libstdc++-6.dll`, `libgcc_s_seh-1.dll` and `libwinpthread-1.dll` from
  whichever directory wins on `PATH`, which can be an unrelated toolchain.
  Every Windows build ends with a PE-import gate (`check_imports.py`); pass
  `-DBUILD_STATIC=OFF` / `--no-static` to downgrade it to a warning for
  runtime diagnostics.

## 3. Usage
gptgen [<options>] <device_path>

`\\.\physicaldriveX` on Windows, `/dev/sda` on Linux, `/dev/disk0` on macOS.
Without `-w` the tables are written to `primary.img` and `secondary.img` in the
current directory; with `-w` they are written to the medium itself.

Options accept `-c 128`, `--count 128` and `--count=128`. Combining short flags
(`-wm`) is not supported.

| Option | Meaning |
| --- | --- |
| `-w`, `--write` | write to the medium instead of image files |
| `-m`, `--keepmbr` | keep the existing MBR, do not write a protective MBR |
| `-b`, `--backup <file>` | back up the original MBR (never the target itself, never `primary.img`/`secondary.img`) |
| `-c`, `--count <n>` | GPT entries, 1..16384 (default 128) |
| `-D`, `--deterministic` | derive GUIDs from the disk content |
| `-n`, `--dry-run` | validate and print the plan, write nothing (including the backup) |
| `-k`, `--keep-going` | non-interactive: assume yes at every prompt |
| `--block-size <n>` | power of two in 512..65536 |
| `--capacity <n>` | medium length in logical blocks; must agree with the OS unless `--force` |
| `--disk-guid <uuid>` | reuse a known disk GUID (the all-zero GUID is rejected) |
| `--linux-guid` | map Linux MBR types to `0FC63DAF-8483-4772-8E79-3D69D8477DE4` |
| `--force` | allow overwriting an existing backup or backup GPT, a mismatching `--capacity`, and a Windows volume that cannot be locked or identified |
| `--no-verify` | skip the read-back verification after `-w` |
| `--no-rescan` | skip asking the OS to re-read the partition table |
| `--verify-only` | audit an existing GPT (both copies, entry arrays, protective MBR), write nothing |
| `--quiet` | suppress warnings and notes (errors are still printed) |
| `--output-dir <path>` | directory for `primary.img`/`secondary.img`; created when writing |
| `--log-file <path>` | append an audit trail: warnings, operations, progress, verify stages |
| `--progress` | force the progress bar on (percentage lines when stderr is redirected) |
| `--no-progress` | force the progress bar off |
| `-h`, `--help`, `--usage` | help |
| `--version` | print the version and exit |

`-w` asks for confirmation before touching the disk. On Unix every write claims
the device exclusively and synchronously, mounted filesystems are reported, and
`BLKFLSBUF` flushes the device cache. On Windows the volumes belonging to the
disk are enumerated and locked for the whole write. On macOS a full rescan may
additionally need `diskutil unmountDisk` and re-mounting.

Combining `-D` with `--disk-guid` fixes the disk GUID and derives the partition
GUIDs deterministically from it, which is reproducible as well. Avoid `-D` when
cloning disks: identical images would carry identical GUIDs.

## 4. Building

gptgen 1.3.8 requires **C++23** and a standard library with `std::print`,
`std::expected` and `std::byteswap`:

| Toolchain | Minimum |
| --- | --- |
| GCC | 14 |
| Clang | 18 (with libc++ 18) |
| MSVC | 19.40 (Visual Studio 17.10) |
| CMake | 3.25 |

**Linux / macOS:**
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
sudo cmake --install build
```

This installs gptgen to `<prefix>/sbin` on Unix and `<prefix>/bin` on Windows.
Use `-DCMAKE_INSTALL_PREFIX=<prefix>` to relocate, and `DESTDIR` for staging.

**Windows (MSVC, from a Developer Command Prompt):**

```bat
cmake -S . -B build -G Ninja
cmake --build build
```


Run `vcvarsall.bat x86_amd64` from your Visual Studio installation first if you
are not already in a developer prompt.

**Windows (MinGW, MSYS2 shell):** `cmake -S . -B build && cmake --build build`.

Useful switches: `-DBUILD_TESTING=OFF` (distributions), `-DBUILD_STATIC=ON`
(not supported on macOS), `-DUSE_ASAN=ON`, `-DCMAKE_BUILD_TYPE=Debug`.

## 5. Testing

Core logic (CRC32, endianness, GUIDs, EBR parsing, geometry and header
validation, CLI parsing) is covered by dependency-free unit tests. Disk-level
behaviour is covered by `test.sh`, which needs `dd`, `wc`, `tr`, `awk`, `od`,
`grep`, `md5sum` or `md5`, and GNU Parted for the partitioned-image scenarios.
The regression block builds its images with `dd` alone and needs no Parted.

```bash
ctest --test-dir build --output-on-failure
sh test.sh
./build/gptgen
```

`test.sh` accepts the binary path as its first argument (that is how CTest
`check_consistency.py` cross-verifies the versions, the
`Opt`/`cli_options`/`parse_args`/README chain, declaration-definition pairing,
`@api-extension` test coverage, `test.sh` cleanup and the absence of patch
markers; CTest runs it as the `consistency` test when Python 3 is available.

Windows builds define `NOMINMAX` (the `min`/`max` macros otherwise break
`std::min` call sites). `-DGPTGEN_NATIVE_IO=ON` replaces the remaining CRT
tty/flush calls with WinAPI; `build-msys2.sh` passes it instead of editing sources.
invokes it) and aborts if a hash or size helper produces no output instead of
silently comparing empty strings. `HEXDUMP_DISK=1` dumps images with `xxd`;
`SKIP_CLEANUP=1` leaves them behind for inspection with `parted` or `gdisk`
(use `v` in gdisk to verify the produced table).

## 6. Recovery

The conversion writes the primary GPT first and the backup copy second, so an
interrupted run leaves a usable primary header. If the read-back verification
fails, restore the original MBR **before** using the disk:

```bash
# the backup taken with -b holds the whole original LBA 0
dd if=mbr.img of=/dev/sdX bs=512 count=1 conv=notrunc
blockdev --rereadpt /dev/sdX          # or: partprobe /dev/sdX
```

On Windows use an equivalent raw-sector writer from an elevated prompt, then
refresh the disk in Disk Management. Without -b no backup exists: recover the
table with testdisk, or rebuild it from the primary GPT with gdisk (v to
verify, b to save a binary copy of the metadata).
Audit an existing table at any time without writing anything:

```bash
gptgen --verify-only /dev/sdX
```
