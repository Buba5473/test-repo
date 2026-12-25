#!/usr/bin/env python3
# ============================================================================
#  generate_huffman_minimp3.py — MP3 Huffman table generator
#  ---------------------------------------------------------------------------
#  Создает самодостаточную пару файлов в директории src/core/ (автоматически):
#
#      huffman_tables.cpp — «сырые» данные + публичный C ABI + адаптер constexpr для C++
#      huffman_tables.h   — объявления extern "C" (публичный C ABI)
#
#  Также обеспечивает добавление файла `src/core/huffman_tables.cpp` в список исходных файлов
#  для `add_library(mp3packercore STATIC ...)` в файле CMakeLists.txt (если не передан флаг --no-cmake-patch).
#
#  Представление данных (в стиле minimp3, упакованное)
#  --------------------------------------
#  Каждая исходная таблица Хаффмана представлена ровно один раз в виде трех локальных для файла массивов:
#  code (каноническое кодовое слово, uint32_t), len (длина в битах, uint8_t)
#  и val (упакованные значения |x|/|y|, uint8_t; старшая тетрада — x, младшая тетрада — y).
#
#  Таблицы 16–23 используют общую исходную таблицу 13, а таблицы 24–31 — общую исходную таблицу 14.
#  Различаются только значения linbits, которые хранятся в структуре Mp3HuffTableMeta.
#
#  Таблицы count1: НЕ являются каноническими
#  ----------------------------
#  В FFmpeg таблицы count1 представлены в точном соответствии с таблицей B.7 из стандарта ISO 11172-3;
#  эти кодовые слова НЕ являются каноническими. Генератор копирует их «как есть» и проверяет выполнение двух инвариантов:
#
#    * Неравенство Крафта выполняется как равенство (Kraft = 1.0) — код является полным.
#    * Набор пар (code, len) обладает свойством префиксности (ни одно кодовое слово не является префиксом другого).
#
#  Символ для значений (1, 1, 1, 1) (индекс 15) в таблице A декодируется как (code=0x0001, len=6) —
#  именно этот вариант используется в основной ветке FFmpeg. В более старых версиях встречался вариант (0x000E, 4),
#  который нарушает неравенство Крафта. «Исправления», внесенные вручную:
#  (0x000F, 6) конфликтует с префиксом элемента A[12] = (0x0007, 5). Оба случая
#  выявляются функцией _validate_count1() и статической проверкой static_assert
#  в файле huffman_tables.cpp.
#
#  Шаблонизация: использование маркеров @NAME@ и метода str.replace()
#  -------------------------------------------------------------
#  Документирующие строки (docstrings) на C++ или в формате Markdown, содержащиеся
#  в генерируемых шаблонах, включают фигурные скобки — например, `{code, len, val}`
#  или `extern "C" { ... }`. При использовании метода str.format() эти скобки
#  воспринимались бы как заполнители (placeholders), что приводило бы к ошибке KeyError.
#  Поэтому мы используем маркеры вида `@NAME@` в сочетании с методом str.replace();
#  такой подход не реагирует на фигурные скобки и исключает подобные ошибки.
#
#  Определение пути для вывода (--dest / -o / автоматическое определение)
#  --------------------------------------------------------------------
#      --dest DIR     запись файлов в DIR/huffman_tables.{cpp,h}
#      -o FILE        запись в указанный файл FILE (а также в соответствующий
#                     заголовочный файл .h, если не задан параметр --header-out)
#      (без аргументов) автоматический поиск директории src/core/ относительно
#                     текущей рабочей директории (CWD) или ее родительской папки;
#                     при отсутствии совпадений выводится диагностическое сообщение,
#                     а файлы сохраняются в текущую рабочую директорию (CWD)
#
#  Все пути приводятся к абсолютному виду. Успешная запись проверяется с помощью
#  вызовов stat() и read_bytes(), после чего выводится явное сообщение «OK: ...»,
#  поэтому ситуацию, когда файл был создан, но не скопирован, невозможно пропустить.
#  При использовании флага --dry-run в начале и конце вывода отображаются
#  заметные уведомления, а запись файлов на диск не производится.
#
#  Примечание о символах переноса строки в Windows
#  ----------------------------------------------
#  В ОС Windows метод Path.write_text() при значении newline=None преобразует
#  символы «\n» в «\r\n». Это приводило к увеличению размера файла на 1 байт
#  на каждой строке, что нарушало проверку размера (52910 байт вместо 51647).
#  Мы используем метод write_bytes(text.encode("utf-8")), что гарантирует
#  идентичность байтового содержимого файла независимо от операционной системы. #
#  Публичный C ABI
#  ---------------
#  Символы `mp3packer_mp3_*` объявлены как `extern "C" inline constexpr`
#  (стандарт C++20). При использовании в коде на языке C выполняется компоновка
#  с модулем трансляции (TU) на C++ и подключение заголовочного файла `huffman_tables.h`.
#  Префикс `mp3packer_mp3_` и макросы `MP3PACKER_MP3_HUFF_VAL_X/Y` позволяют
#  избежать конфликтов ODR (правила одного определения) при совместном использовании с `minimp3`.
#
#  Сверка с FFmpeg
#  ---------------
#  Если исходный код содержит `mpa_huffcodes` (в более старых версиях), выполняется
#  проверка канонических кодов на соответствие им. Усечение значений до `uint16`
#  для таблиц 13 и 15 вызывает предупреждение; любые другие расхождения
#  считаются критической ошибкой. В современных версиях FFmpeg эта проверка отсутствует.
#
#  Кэш
#  ---
#  Загруженный исходный код FFmpeg сохраняется в текущей рабочей директории
#  под именем `ffmpeg_<ref>_mpegaudiodec_common.c`.
#  Используйте флаг `--refresh` для принудительной повторной загрузки.
#
#  Использование
#  -----
#      python3 tools/generate_huffman_minimp3.py
#      python3 tools/generate_huffman_minimp3.py -i local.c
#      python3 tools/generate_huffman_minimp3.py --dest src/core
#      python3 tools/generate_huffman_minimp3.py -o build/ht.cpp --header-out build/ht.h
#      python3 tools/generate_huffman_minimp3.py --no-cmake-patch
#      python3 tools/generate_huffman_minimp3.py --dry-run
# ============================================================================

from __future__ import annotations

import argparse
import re
import sys
import urllib.request
from dataclasses import dataclass
from pathlib import Path


# ---------------------------------------------------------------------------
#  Configuration
# ---------------------------------------------------------------------------

FFMPEG_REF = "master"
FFMPEG_URL = (
    f"https://raw.githubusercontent.com/FFmpeg/FFmpeg/{FFMPEG_REF}/"
    "libavcodec/mpegaudiodec_common.c"
)

# ISO 11172-3 Tables B.7/B.9 cap codewords at 19 bits, and
# decode_pair()'s long-code fallback only handles length <= 19.
# Accepting 32 here would emit tables the decoder cannot read.
MAX_CODE_BITS = 19

# Output (ISO) table id -> (raw index, max_x, max_y, linbits).
BIG_TABLE_MAP: dict[int, tuple[int, int, int, int]] = {
    0: (0, 1, 1, 0),  # output 0 -> raw 0 (valid ISO table)
    1: (0, 1, 1, 0), 2: (1, 2, 2, 0), 3: (2, 2, 2, 0),
    5: (3, 3, 3, 0), 6: (4, 3, 3, 0), 7: (5, 5, 5, 0),
    8: (6, 5, 5, 0), 9: (7, 5, 5, 0),
    10: (8, 7, 7, 0), 11: (9, 7, 7, 0), 12: (10, 7, 7, 0),
    13: (11, 15, 15, 0), 15: (12, 15, 15, 0),
    16: (13, 15, 15, 1), 17: (13, 15, 15, 2), 18: (13, 15, 15, 3),
    19: (13, 15, 15, 4), 20: (13, 15, 15, 6), 21: (13, 15, 15, 8),
    22: (13, 15, 15, 10), 23: (13, 15, 15, 13),
    24: (14, 15, 15, 4), 25: (14, 15, 15, 5), 26: (14, 15, 15, 6),
    27: (14, 15, 15, 7), 28: (14, 15, 15, 8), 29: (14, 15, 15, 9),
    30: (14, 15, 15, 11), 31: (14, 15, 15, 13),
}

NUM_TABLE_SLOTS = 32

assert set(BIG_TABLE_MAP) == (set(range(NUM_TABLE_SLOTS)) - {4, 14}), \
    f"BIG_TABLE_MAP must cover indices 0..{NUM_TABLE_SLOTS - 1} except 4 and 14"

# Pinned count1 endpoints: the values FFmpeg master ships.
COUNT1_A_LAST  = (0x0001, 6)
COUNT1_B_FIRST = (0x000F, 4)


# ---------------------------------------------------------------------------
#  Parsing
# ---------------------------------------------------------------------------

SYMBOLS_RE    = re.compile(r"mpa_huffsymbols\s*\[\s*\]\s*=\s*\{(.*?)\};", re.DOTALL)
LENS_RE       = re.compile(r"mpa_hufflens\s*\[\s*\]\s*=\s*\{(.*?)\};", re.DOTALL)
CODES_RE      = re.compile(r"mpa_huffcodes\s*\[\s*(?:HTABLES_SIZE\s*)?\]\s*=\s*\{(.*?)\};", re.DOTALL)
SIZES_RE      = re.compile(r"mpa_huff_sizes_minus_one\s*\[\s*\]\s*=\s*\{(.*?)\};", re.DOTALL)
HUFF_DATA_RE  = re.compile(r"ff_mpa_huff_data\s*\[\s*32\s*\]\s*\[\s*2\s*\]\s*=\s*\{(.*?)\};", re.DOTALL)
QUAD_CODES_RE = re.compile(r"mpa_quad_codes\s*\[\s*2\s*\]\s*\[\s*16\s*\]\s*=\s*\{(.*?)\};", re.DOTALL)
QUAD_BITS_RE  = re.compile(r"mpa_quad_bits\s*\[\s*2\s*\]\s*\[\s*16\s*\]\s*=\s*\{(.*?)\};", re.DOTALL)


def _clean_body(body: str) -> str:
    body = re.sub(r"//[^\n]*", "", body)
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.DOTALL)
    return body


def _parse_ints(body: str) -> list[int]:
    body = _clean_body(body)
    body = body.replace("{", " ").replace("}", " ")
    out: list[int] = []
    for tok in body.split(","):
        tok = tok.strip()
        if not tok:
            continue
        try:
            out.append(int(tok, 0))
        except ValueError:
            raise ValueError(f"cannot parse integer token: {tok!r}")
    return out


def _require(pattern: re.Pattern[str], name: str, text: str) -> str:
    m = pattern.search(text)
    if not m:
        raise ValueError(f"pattern for {name} not found in source")
    return m.group(1)


def _optional(pattern: re.Pattern[str], text: str) -> str | None:
    m = pattern.search(text)
    return m.group(1) if m else None


@dataclass
class RawSource:
    symbols: list[int]
    lengths: list[int]
    codes: list[int] | None
    sizes_m1: list[int]
    huff_data: list[tuple[int, int]]
    quad_codes: tuple[list[int], list[int]]
    quad_bits: tuple[list[int], list[int]]


def parse_ffmpeg_source(text: str) -> RawSource:
    symbols  = _parse_ints(_require(SYMBOLS_RE, "mpa_huffsymbols", text))
    lengths  = _parse_ints(_require(LENS_RE, "mpa_hufflens", text))
    sizes_m1 = _parse_ints(_require(SIZES_RE, "mpa_huff_sizes_minus_one", text))

    codes_body = _optional(CODES_RE, text)
    codes: list[int] | None = _parse_ints(codes_body) if codes_body is not None else None

    huff_flat = _parse_ints(_require(HUFF_DATA_RE, "ff_mpa_huff_data", text))
    if len(huff_flat) != 64:
        raise ValueError(
            f"ff_mpa_huff_data must have 64 integers, got {len(huff_flat)}"
        )
    huff_data = [(huff_flat[i], huff_flat[i + 1]) for i in range(0, 64, 2)]

    qc_flat = _parse_ints(_require(QUAD_CODES_RE, "mpa_quad_codes", text))
    if len(qc_flat) != 32:
        raise ValueError(f"mpa_quad_codes must have 32 integers, got {len(qc_flat)}")
    quad_codes = (qc_flat[:16], qc_flat[16:32])

    qb_flat = _parse_ints(_require(QUAD_BITS_RE, "mpa_quad_bits", text))
    if len(qb_flat) != 32:
        raise ValueError(f"mpa_quad_bits must have 32 integers, got {len(qb_flat)}")
    quad_bits = (qb_flat[:16], qb_flat[16:32])

    for i, s in enumerate(sizes_m1):
        if s < 0:
            raise ValueError(f"mpa_huff_sizes_minus_one[{i}] = {s} is negative")

    expected = sum(s + 1 for s in sizes_m1)
    if expected != len(symbols):
        raise ValueError(
            f"sum(sizes_m1 + 1) = {expected} != "
            f"len(mpa_huffsymbols) = {len(symbols)}"
        )
    if expected != len(lengths):
        raise ValueError(
            f"sum(sizes_m1 + 1) = {expected} != "
            f"len(mpa_hufflens) = {len(lengths)}"
        )
    if codes is not None and expected != len(codes):
        raise ValueError(
            f"sum(sizes_m1 + 1) = {expected} != "
            f"len(mpa_huffcodes) = {len(codes)}"
        )

    for i, s in enumerate(symbols):
        if s < 0 or s >= 256:
            raise ValueError(
                f"mpa_huffsymbols[{i}] = 0x{s:X}: does not fit in packed "
                f"(x<<4)|y byte (x,y in 0..15)"
            )

    return RawSource(
        symbols=symbols, lengths=lengths, codes=codes, sizes_m1=sizes_m1,
        huff_data=huff_data, quad_codes=quad_codes, quad_bits=quad_bits,
    )


# ---------------------------------------------------------------------------
#  Canonical Huffman code construction (big_values only)
# ---------------------------------------------------------------------------

def canonical_codes(lengths: list[int]) -> list[int]:
    if not lengths:
        return []
    max_len = max(lengths)
    bl_count = [0] * (max_len + 1)
    for l in lengths:
        if l > 0:
            bl_count[l] += 1

    next_code = [0] * (max_len + 1)
    code = 0
    for bits in range(1, max_len + 1):
        code = (code + bl_count[bits - 1]) << 1
        next_code[bits] = code

    codes = [0] * len(lengths)
    for i, l in enumerate(lengths):
        if l > 0:
            codes[i] = next_code[l]
            next_code[l] += 1
    return codes


# ---------------------------------------------------------------------------
#  Raw table construction + validation
# ---------------------------------------------------------------------------

@dataclass
class RawTable:
    raw_idx: int
    codes: list[int]
    lens: list[int]
    vals_packed: list[int]


def _check_max_code_len(lens: list[int], desc: str) -> None:
    ml = max(lens) if lens else 0
    if ml > MAX_CODE_BITS:
        raise ValueError(
            f"{desc}: max code length {ml} exceeds MAX_CODE_BITS={MAX_CODE_BITS}. "
            f"Raise MAX_CODE_BITS and widen the C++ codeword type accordingly."
        )


def _check_kraft(lens: list[int], desc: str) -> None:
    """Verify Kraft EQUALITY — the same strictness self-test applies.

    An incomplete code (sum < 1) is not a valid ISO table; accepting it
    here would emit data that check_huffman_tables() later rejects.
    """
    if not lens:
        return
    max_len = max(lens)
    used = sum(1 << (max_len - l) for l in lens if l > 0)
    total = 1 << max_len
    if used != total:
        raise ValueError(
            f"{desc}: Kraft equality violated "
            f"(Σ 2^(−len) = {used}/{total} != 1); not a complete ISO code"
        )


def _check_prefix_free(codes: list[int], lens: list[int], desc: str) -> None:
    """Verify that the (code, len) pairs are prefix-free.

    Kraft equality is necessary but not sufficient: two codes can satisfy
    Kraft and still collide if a shorter code is a prefix of a longer one.
    """
    entries = sorted(
        ((code, length) for code, length in zip(codes, lens) if length > 0),
        key=lambda e: (e[1], e[0]),
    )
    for i, (ci, li) in enumerate(entries):
        for cj, lj in entries[i + 1:]:
            if lj < li:
                continue
            if (cj >> (lj - li)) == ci:
                raise ValueError(
                    f"{desc}: prefix violation: code {ci:#x}/{li} is a "
                    f"prefix of {cj:#x}/{lj}"
                )


def _verify_codes_against_ffmpeg(
    ours: list[int], ff: list[int], lens: list[int], desc: str,
) -> None:
    if ours == ff:
        return
    n = len(ours)
    diffs = [(i, ours[i], ff[i], lens[i]) for i in range(n) if ours[i] != ff[i]]
    truncated_only = all(f == (o & 0xFFFF) for _, o, f, _ in diffs)
    any_overflow = any(o > 0xFFFF for _, o, _, _ in diffs)

    if truncated_only and any_overflow:
        print(
            f"warning: {desc}: {len(diffs)} of {n} codes exceed 16 bits "
            f"and are truncated in FFmpeg's uint16_t mpa_huffcodes. "
            f"Using full 32-bit canonical codes instead.",
            file=sys.stderr,
        )
        return

    sample = diffs[:5]
    raise ValueError(
        f"{desc}: canonical codes do not match FFmpeg mpa_huffcodes "
        f"({len(diffs)} of {n} entries differ). "
        f"First mismatches (idx, ours, ff, len): {sample}. "
        f"Check MAX_CODE_BITS, code bit order, or the FFmpeg revision."
    )


def build_raw_tables(src: RawSource) -> dict[int, RawTable]:
    max_raw_idx = len(src.sizes_m1) - 1
    for out_idx, (raw_idx, _, _, _) in BIG_TABLE_MAP.items():
        if not (0 <= raw_idx <= max_raw_idx):
            raise ValueError(
                f"BIG_TABLE_MAP[{out_idx}]: raw_idx={raw_idx} out of range "
                f"0..{max_raw_idx}"
            )

    if len(src.huff_data) != NUM_TABLE_SLOTS:
        raise ValueError(
            f"ff_mpa_huff_data must have {NUM_TABLE_SLOTS} rows, "
            f"got {len(src.huff_data)}"
        )

    for out_idx, (raw_idx, _, _, _) in BIG_TABLE_MAP.items():
        ff_raw, _ff_secondary = src.huff_data[out_idx]
        if ff_raw not in (raw_idx, raw_idx + 1):
            raise ValueError(
                f"BIG_TABLE_MAP[{out_idx}]: raw_idx={raw_idx} (0-based) "
                f"but ff_mpa_huff_data[{out_idx}] has raw={ff_raw}. "
                f"BIG_TABLE_MAP may be out of sync with this FFmpeg revision."
            )

    offsets: list[int] = []
    cursor = 0
    for s in src.sizes_m1:
        offsets.append(cursor)
        cursor += s + 1

    referenced_raw = sorted({raw for (raw, _, _, _) in BIG_TABLE_MAP.values()})
    raw_tables: dict[int, RawTable] = {}
    for raw_idx in referenced_raw:
        n = src.sizes_m1[raw_idx] + 1
        off = offsets[raw_idx]
        lens = src.lengths[off:off + n]
        syms = src.symbols[off:off + n]
        _check_max_code_len(lens, f"raw table {raw_idx}")
        _check_kraft(lens, f"raw table {raw_idx}")

        ours = canonical_codes(lens)
        if src.codes is not None:
            ff = src.codes[off:off + n]
            _verify_codes_against_ffmpeg(ours, ff, lens, f"raw table {raw_idx}")

        raw_tables[raw_idx] = RawTable(
            raw_idx=raw_idx, codes=ours, lens=lens, vals_packed=list(syms),
        )

    for out_idx, (raw_idx, max_x, max_y, _) in BIG_TABLE_MAP.items():
        raw = raw_tables[raw_idx]
        for packed in raw.vals_packed:
            vx = (packed >> 4) & 0xF
            vy = packed & 0xF
            if vx > max_x or vy > max_y:
                raise ValueError(
                    f"table {out_idx}: symbol ({vx},{vy}) exceeds declared "
                    f"max ({max_x},{max_y})"
                )

    raw_to_outputs: dict[int, list[int]] = {}
    for out_idx, (raw_idx, _, _, _) in BIG_TABLE_MAP.items():
        raw_to_outputs.setdefault(raw_idx, []).append(out_idx)
    for raw_idx, outs in raw_to_outputs.items():
        mxy = {(BIG_TABLE_MAP[o][1], BIG_TABLE_MAP[o][2]) for o in outs}
        if len(mxy) > 1:
            raise ValueError(
                f"raw table {raw_idx} is shared by outputs with different "
                f"(max_x, max_y): {sorted(mxy)}"
            )

    return raw_tables


def _validate_count1(
    codes: list[int],
    bits: list[int],
    name: str,
    *,
    expected_first: tuple[int, int] | None = None,
    expected_last: tuple[int, int] | None = None,
) -> None:
    if len(codes) != len(bits):
        raise ValueError(f"{name}: len(codes)={len(codes)} != len(bits)={len(bits)}")
    if not codes:
        raise ValueError(f"{name}: empty table")
    for code, length in zip(codes, bits):
        if length <= 0 or length > MAX_CODE_BITS:
            raise ValueError(f"{name}: bad code length {length} (1..{MAX_CODE_BITS})")
        if code >= (1 << length):
            raise ValueError(f"{name}: code 0x{code:X} does not fit in {length} bits")
    _check_kraft(bits, name)
    _check_prefix_free(codes, bits, name)

    if expected_first is not None:
        got = (codes[0], bits[0])
        if got != expected_first:
            raise ValueError(
                f"{name}: first entry {got!r} != pinned {expected_first!r} "
                f"(ISO 11172-3 Table B.7)"
            )
    if expected_last is not None:
        got = (codes[-1], bits[-1])
        if got != expected_last:
            raise ValueError(
                f"{name}: last entry {got!r} != pinned {expected_last!r} "
                f"(ISO 11172-3 Table B.7)"
            )


# ---------------------------------------------------------------------------
#  C++ adapter template — embedded verbatim into huffman_tables.cpp
# ---------------------------------------------------------------------------

CPP_ADAPTER_BODY = r'''
// ============================================================================
//  C++ constexpr adapter over the mp3packer_mp3_* raw data.
// ============================================================================

#include "core/huffman.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <tuple>

namespace mp3packer::core {

namespace {

template <std::uint8_t T>
constexpr std::size_t _entry_count() noexcept {
    return static_cast<std::size_t>(mp3packer_mp3_huff_table_size[T]);
}

template <std::uint8_t T>
constexpr std::size_t _grid_size() noexcept {
    const auto& m = mp3packer_mp3_huff_table_meta[T];
    return (static_cast<std::size_t>(m.max_x) + 1u)
         * (static_cast<std::size_t>(m.max_y) + 1u);
}

template <std::uint8_t T>
constexpr auto _build_fast() noexcept {
    if constexpr (mp3packer_mp3_huff_code_ptr[T] == nullptr) {
        return std::array<HuffmanEntry, 0>{};
    } else {
        std::array<HuffmanEntry, kFastLookupSize> fast{};
        const auto* code = mp3packer_mp3_huff_code_ptr[T];
        const auto* len  = mp3packer_mp3_huff_len_ptr[T];
        const auto* val  = mp3packer_mp3_huff_val_ptr[T];
        const std::size_t n = _entry_count<T>();
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint8_t rlen = len[i];
            const std::uint8_t rax  = static_cast<std::uint8_t>(
                (val[i] >> 4) & 0x0Fu);
            const std::uint8_t ray  = static_cast<std::uint8_t>(
                 val[i]       & 0x0Fu);
            if (rlen > kFastLookupBits) {
                fast[code[i] >> (rlen - kFastLookupBits)].length = 0xFF;
                continue;
            }
            const std::uint32_t base = code[i] << (kFastLookupBits - rlen);
            const std::uint32_t span = 1u << (kFastLookupBits - rlen);
            for (std::uint32_t j = 0; j < span; ++j) {
                auto& e = fast[base + j];
                e.length = rlen;
                e.x      = static_cast<std::int8_t>(rax);
                e.y      = static_cast<std::int8_t>(ray);
            }
        }
        return fast;
    }
}

template <std::uint8_t T>
constexpr auto _build_encode() noexcept {
    if constexpr (mp3packer_mp3_huff_code_ptr[T] == nullptr) {
        return std::array<HuffmanEncodeEntry, 0>{};
    } else {
        std::array<HuffmanEncodeEntry, _grid_size<T>()> enc{};
        const auto* code = mp3packer_mp3_huff_code_ptr[T];
        const auto* len  = mp3packer_mp3_huff_len_ptr[T];
        const auto* val  = mp3packer_mp3_huff_val_ptr[T];
        const auto& m    = mp3packer_mp3_huff_table_meta[T];
        const std::size_t n      = _entry_count<T>();
        const std::size_t stride = static_cast<std::size_t>(m.max_y) + 1u;
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint8_t rax = static_cast<std::uint8_t>(
                (val[i] >> 4) & 0x0Fu);
            const std::uint8_t ray = static_cast<std::uint8_t>(
                 val[i]       & 0x0Fu);
            const std::size_t idx = static_cast<std::size_t>(rax) * stride
                                  + static_cast<std::size_t>(ray);
            if (idx >= enc.size()) continue;
            auto& e = enc[idx];
            if (e.length == 0 || len[i] < e.length) {
                e.code    = code[i];
                e.length  = len[i];
                e.linbits = (m.linbits > 0)
                    ? static_cast<std::uint8_t>(
                          ((rax == m.max_x) ? m.linbits : 0u)
                        + ((ray == m.max_y) ? m.linbits : 0u))
                    : 0u;
            }
        }
        return enc;
    }
}

template <std::uint8_t T, std::size_t NF, std::size_t NE>
constexpr HuffmanTable _make_view(
    const std::array<HuffmanEntry, NF>&       fast,
    const std::array<HuffmanEncodeEntry, NE>& enc) noexcept
{
    HuffmanTable v{};
    if constexpr (NF > 0) {
        const auto& m = mp3packer_mp3_huff_table_meta[T];
        v.max_x   = m.max_x;
        v.max_y   = m.max_y;
        v.linbits = m.linbits;
        v.decode = std::span<const HuffmanEntry>{fast.data(), fast.size()};
        v.encode = std::span<const HuffmanEncodeEntry>{enc.data(), enc.size()};
    }
    return v;
}

template <std::uint8_t AorB>
constexpr auto _build_count1_fast() noexcept {
    std::array<HuffmanEntry, kFastLookupSize> fast{};
    const auto* code = mp3packer_mp3_count1_code_ptr[AorB];
    const auto* len  = mp3packer_mp3_count1_len_ptr[AorB];
    for (std::uint32_t i = 0; i < 16; ++i) {
        const std::uint8_t l = len[i];
        if (l == 0 || l > kFastLookupBits) continue;
        const std::uint32_t base = code[i] << (kFastLookupBits - l);
        const std::uint32_t span = 1u << (kFastLookupBits - l);
        for (std::uint32_t j = 0; j < span; ++j) {
            auto& e = fast[base + j];
            e.length = l;
            e.x      = static_cast<std::int8_t>(i);
            e.y      = 0;
        }
    }
    return fast;
}

template <std::uint8_t AorB>
constexpr auto _build_count1_encode() noexcept {
    std::array<HuffmanEncodeEntry, 16> enc{};
    const auto* code = mp3packer_mp3_count1_code_ptr[AorB];
    const auto* len  = mp3packer_mp3_count1_len_ptr[AorB];
    for (std::uint32_t i = 0; i < 16; ++i) {
        enc[i].code    = code[i];
        enc[i].length  = len[i];
        enc[i].linbits = 0;
    }
    return enc;
}

constexpr HuffmanTable _make_count1_view(
    const std::array<HuffmanEntry, kFastLookupSize>& fast,
    const std::array<HuffmanEncodeEntry, 16>&        enc) noexcept
{
    HuffmanTable v{};
    v.max_x   = 15;
    v.max_y   = 0;
    v.linbits = 0;
    v.decode = std::span<const HuffmanEntry>{fast.data(), fast.size()};
    v.encode = std::span<const HuffmanEncodeEntry>{enc.data(), enc.size()};
    return v;
}

__STORAGE_DECLS__

// ---- Compile-time expansion via index_sequence ----
//
//  The original generator emitted:
//      inline constexpr auto g_tables = std::array<HuffmanTable, kNumHuffmanTables>{
//          _make_view< 0>(g_fast_0,  g_encode_0),
//          _make_view< 1>(g_fast_1,  g_encode_1),
//          ...  (32 lines)
//          _make_count1_view(g_count1_fast_A, g_count1_encode_A),
//          _make_count1_view(g_count1_fast_B, g_count1_encode_B),
//      };
//
//  The compact form uses std::index_sequence to expand the 32
//  _make_view<N> calls at compile time, then appends the two
//  count1 tables at indices 32 and 33.
//
template <std::size_t... Is>
constexpr auto make_tables_array(std::index_sequence<Is...>) noexcept {
return std::array<HuffmanTable, 32>{
_make_view<Is>(std::get<Is>(g_fast_all), std::get<Is>(g_encode_all))...
};
}
inline constexpr auto g_tables = []() constexpr {
auto t32 = make_tables_array(std::make_index_sequence<32>{});
    std::array<HuffmanTable, kNumHuffmanTables> out{};
    for (std::size_t i = 0; i < 32; ++i) out[i] = t32[i];
    out[32] = _make_count1_view(g_count1_fast_A, g_count1_encode_A);
    out[33] = _make_count1_view(g_count1_fast_B, g_count1_encode_B);
    return out;
}();


// ---- Compile-time per-pair cost LUTs (tables 0..31) ----
// cost(cx,cy) = length + linbits + sign bits at clamped indices.
template <std::uint8_t T>
constexpr std::array<std::uint8_t, 256> _build_cost_lut() noexcept {
    std::array<std::uint8_t, 256> lut{};
    const auto& enc = std::get<T>(g_encode_all);
    if constexpr (enc.size() != 0) {
        const auto& m = mp3packer_mp3_huff_table_meta[T];
        const std::size_t stride = static_cast<std::size_t>(m.max_y) + 1u;
        for (std::size_t cx = 0; cx <= m.max_x; ++cx) {
            for (std::size_t cy = 0; cy <= m.max_y; ++cy) {
                const auto& e = enc[cx * stride + cy];
                if (e.length == 0) continue;
                const std::uint32_t cost = static_cast<std::uint32_t>(e.length)
                    + e.linbits + (cx != 0 ? 1u : 0u) + (cy != 0 ? 1u : 0u);
                lut[cx * 16 + cy] = static_cast<std::uint8_t>(cost);
            }
        }
    }
    return lut;
}
template <std::size_t... Is>
constexpr auto make_cost_luts(std::index_sequence<Is...>) noexcept {
    return std::array<std::array<std::uint8_t, 256>, 32>{{
        _build_cost_lut<Is>()...
    }};
}
inline constexpr auto g_cost_luts =
    make_cost_luts(std::make_index_sequence<32>{});
static_assert(g_cost_luts[1][0] == 1,
              "table1 (0,0): 1-bit code, no sign bits");
static_assert(g_cost_luts[1][1 * 16 + 1] == 3 + 2,
              "table1 (1,1): 3-bit code + 2 sign bits (ISO B.7)");

[[nodiscard]] const HuffmanTable& _missing_table() noexcept {
    static constexpr HuffmanTable empty{};
    return empty;
}

} // anonymous namespace

const HuffmanTable& get_huffman_table(std::uint8_t index) noexcept {
    if (index >= kNumHuffmanTables) return _missing_table();
    return g_tables[index];
}

const std::array<std::uint8_t, 256>*
huffman_cost_lut(const HuffmanTable& table) noexcept {
    // Pointer identity against the canonical array: well-defined ==
    // comparison, no address-range arithmetic on unrelated objects.
    // 32 entries, found early for the hot tables; count1 / external
    // tables fall through and return nullptr.
    for (std::size_t i = 0; i < 32; ++i) {
        if (&table == &g_tables[i]) return &g_cost_luts[i];
    }
    return nullptr;
}

// Count1 A[15] = (0x0001, 6): Kraft=1.0, prefix-free, FFmpeg master.
// Not (0x000E, 4) — violates Kraft. Not (0x000F, 6) — prefix-collides
// with A[12] = (0x0007, 5).
static_assert(mp3packer_mp3_count1_code_ptr[0][15] == 0x0001 &&
              mp3packer_mp3_count1_len_ptr [0][15] == 6,
    "count1 A[15] must be (0x0001, 6) — ISO 11172-3 Table B.7");
static_assert(mp3packer_mp3_count1_code_ptr[1][ 0] == 0x000F &&
              mp3packer_mp3_count1_len_ptr [1][ 0] == 4,
    "count1 B[0] must be (0x000F, 4) — ISO 11172-3 Table B.7");

} // namespace mp3packer::core
'''


def _adapter_storage_decls() -> str:
# ---- Template-metaprogrammed instantiation (replaces 64 repetitive lines) ----
#
#  The original generator emitted:
#      inline constexpr auto g_fast_0   = _build_fast<0>();
#      inline constexpr auto g_fast_1   = _build_fast<1>();
#      ...  (32 lines)
#      inline constexpr auto g_encode_0 = _build_encode<0>();
#      ...  (32 lines)
#
#  The compact form uses std::index_sequence to expand at compile time.
#  The generated C++ is functionally identical; only the source form
#  differs. Regenerating with `python3 tools/generate_huffman_minimp3.py`
#  produces the compact output.
#
    return """\
template <std::size_t... Is>
constexpr auto make_fast_array(std::index_sequence<Is...>) noexcept {
    return std::tuple{_build_fast<Is>()...};
}
template <std::size_t... Is>
constexpr auto make_encode_array(std::index_sequence<Is...>) noexcept {
    return std::tuple{_build_encode<Is>()...};
}
inline constexpr auto g_fast_all = make_fast_array(std::make_index_sequence<32>{});
inline constexpr auto g_encode_all = make_encode_array(std::make_index_sequence<32>{});

inline constexpr auto g_count1_fast_A   = _build_count1_fast<0>();
inline constexpr auto g_count1_fast_B   = _build_count1_fast<1>();
inline constexpr auto g_count1_encode_A = _build_count1_encode<0>();
inline constexpr auto g_count1_encode_B = _build_count1_encode<1>();
"""
# ---------------------------------------------------------------------------
#  C++ emission
# ---------------------------------------------------------------------------

def _fmt_int_list(values, formatter=str, per_line=8, indent="    ") -> str:
    lines = []
    for i in range(0, len(values), per_line):
        chunk = values[i:i + per_line]
        lines.append(indent + ", ".join(formatter(v) for v in chunk) + ",")
    return "\n".join(lines)


def _emit_raw_table(raw: RawTable) -> str:
    r = raw.raw_idx
    parts: list[str] = []
    parts.append(f"// ---- raw table {r} (shared by multiple output tables) ----\n")
    parts.append(f"static constexpr uint32_t huff_code_r{r}[] = {{\n")
    parts.append(_fmt_int_list(raw.codes, lambda v: f"0x{v:04X}"))
    parts.append("\n};\n\n")
    parts.append(f"static constexpr uint8_t huff_len_r{r}[] = {{\n")
    parts.append(_fmt_int_list(raw.lens))
    parts.append("\n};\n\n")
    parts.append(
        f"// packed: high nibble = |x|, low nibble = |y| (x = v >> 4, y = v & 0x0F)\n"
    )
    parts.append(f"static constexpr uint8_t huff_val_r{r}[] = {{\n")
    parts.append(_fmt_int_list(raw.vals_packed, lambda v: f"0x{v:02X}"))
    parts.append("\n};\n\n")
    return "".join(parts)


def _emit_count1(name: str, codes: list[int], bits: list[int]) -> str:
    parts: list[str] = []
    parts.append(f"// ---- count1 table {name} ----\n")
    if name == "A":
        parts.append(
            "// The (1,1,1,1) magnitude symbol (index 15) MUST be (0x0001, 6):\n"
            "// Kraft = 1.0, prefix-free, and matches FFmpeg master\n"
            "// mpa_quad_codes[0] / mpa_quad_bits[0]. Historical copies with\n"
            "// (0x000E, 4) violate Kraft; hand-edited (0x000F, 6) collides\n"
            "// with A[12] = (0x0007, 5)'s prefix.\n"
        )
    parts.append(f"static constexpr uint32_t huff_count1_code_{name}[] = {{\n")
    parts.append(_fmt_int_list(codes, lambda v: f"0x{v:04X}"))
    parts.append("\n};\n\n")
    parts.append(f"static constexpr uint8_t huff_count1_len_{name}[] = {{\n")
    parts.append(_fmt_int_list(bits))
    parts.append("\n};\n\n")
    return "".join(parts)


# NOTE: @PLACEHOLDER@ markers are substituted via str.replace(), not
# str.format(). Do NOT change to .format() — the C++/Markdown docstrings
# below contain literal braces (e.g. "{code, len, val}", "extern \"C\" {")
# that .format() would misinterpret as placeholders and crash with KeyError.

CPP_FILE_HEADER = '''\
/*
 * @FILE_NAME@ — MP3 Huffman tables (minimp3-style packed data + C++ adapter)
 *
 * Generated by generate_huffman_minimp3.py
 * Source: FFmpeg @FFMPEG_REF@, libavcodec/mpegaudiodec_common.c
 *
 * Layout
 * ------
 * Three sections:
 *
 *   1. Raw data — one set of {code, len, val} arrays per raw table.
 *      Tables 16..23 share raw table 13; 24..31 share raw table 14.
 *      Absent output tables (4, 14) have nullptr entries. Table 0 is valid (raw 0).
 *
 *   2. Public C ABI — `mp3packer_mp3_*` pointer / metadata arrays,
 *      declared `extern "C" inline constexpr`. `constexpr` lets the C++
 *      adapter use them at compile time; `extern "C"` keeps the ABI
 *      stable for C consumers.
 *
 *   3. C++ constexpr adapter — builds HuffmanTable views (fast[1024] +
 *      encode[] grid) at compile time. No runtime heap allocations,
 *      no std::call_once, no init order dependencies.
 *
 * Codewords are uint32_t: tables 13 and 15 contain codes up to 19 bits
 * (ISO/IEC 11172-3, Tables B.7 and B.9), i.e. up to 2^19 - 1, which does
 * not fit in uint16_t.
 *
 * Packed value layout:
 *     byte = (|x| << 4) | |y|,   |x|,|y| in 0..15
 *     |x| = (byte >> 4) & 0x0F
 *     |y| =  byte       & 0x0F
 *
 * Escape handling
 * ---------------
 * When a decoded value equals max_x (or max_y) and linbits > 0, the
 * decoder must additionally read `linbits` bits. The tables only store
 * codewords and packed |x|/|y|; linbits is exposed via Mp3HuffTableMeta.
 *
 * Requires C++20 (for `extern "C" inline constexpr`).
 */
'''


def _emit_ptr_array(decl: str, name: str, entries: list[tuple[str, str]]) -> str:
    out = [f"{decl} {name}[{NUM_TABLE_SLOTS}] = {{\n"]
    for value, comment in entries:
        out.append(f"    {value},  // {comment}\n")
    out.append("};\n\n")
    return "".join(out)


def _fill_cpp_header(file_name: str) -> str:
    return (CPP_FILE_HEADER
            .replace("@FILE_NAME@", file_name)
            .replace("@FFMPEG_REF@", FFMPEG_REF))


def generate_cpp(src: RawSource, header_name: str, file_name: str) -> str:
    raw_tables = build_raw_tables(src)
    _validate_count1(src.quad_codes[0], src.quad_bits[0], "count1 A",
                     expected_last=COUNT1_A_LAST)
    _validate_count1(src.quad_codes[1], src.quad_bits[1], "count1 B",
                     expected_first=COUNT1_B_FIRST)

    parts: list[str] = []
    parts.append(_fill_cpp_header(file_name))
    parts.append(f'#include "{header_name}"\n\n')

    parts.append("// ===========================================================\n")
    parts.append("//  Internal tables (one set per raw table; shared by outputs)\n")
    parts.append("// ===========================================================\n\n")

    for raw_idx in sorted(raw_tables):
        parts.append(_emit_raw_table(raw_tables[raw_idx]))

    parts.append(_emit_count1("A", src.quad_codes[0], src.quad_bits[0]))
    parts.append(_emit_count1("B", src.quad_codes[1], src.quad_bits[1]))

    parts.append("// ===========================================================\n")
    parts.append("//  Exported pointer / metadata arrays (C linkage)\n")
    parts.append("// ===========================================================\n\n")
    parts.append('extern "C" {\n\n')

    def _entry_value(i: int, raw: str) -> tuple[str, str]:
        m = BIG_TABLE_MAP.get(i)
        if m is None:
            return "nullptr", f"{i}: absent (output table)"
        return f"huff_{raw}_r{m[0]}", f"{i} (raw {m[0]})"

    parts.append(_emit_ptr_array(
        "inline constexpr const uint32_t* const",
        "mp3packer_mp3_huff_code_ptr",
        [_entry_value(i, "code") for i in range(NUM_TABLE_SLOTS)],
    ))
    parts.append(_emit_ptr_array(
        "inline constexpr const uint8_t* const",
        "mp3packer_mp3_huff_len_ptr",
        [_entry_value(i, "len") for i in range(NUM_TABLE_SLOTS)],
    ))
    parts.append(_emit_ptr_array(
        "inline constexpr const uint8_t* const",
        "mp3packer_mp3_huff_val_ptr",
        [_entry_value(i, "val") for i in range(NUM_TABLE_SLOTS)],
    ))

    parts.append(
        f"inline constexpr int "
        f"mp3packer_mp3_huff_table_size[{NUM_TABLE_SLOTS}] = {{\n"
    )
    for i in range(NUM_TABLE_SLOTS):
        m = BIG_TABLE_MAP.get(i)
        if m is None:
            parts.append(f"    0,  // {i}: absent (output table)\n")
        else:
            parts.append(f"    {len(raw_tables[m[0]].codes)},  // {i} (raw {m[0]})\n")
    parts.append("};\n\n")

    parts.append(
        f"inline constexpr Mp3HuffTableMeta "
        f"mp3packer_mp3_huff_table_meta[{NUM_TABLE_SLOTS}] = {{\n"
    )
    for i in range(NUM_TABLE_SLOTS):
        m = BIG_TABLE_MAP.get(i)
        if m is None:
            parts.append(f"    {{0, 0, 0}},  // {i}: absent (output table)\n")
        else:
            _, mx, my, lb = m
            parts.append(f"    {{{mx}, {my}, {lb}}},  // {i}\n")
    parts.append("};\n\n")

    parts.append(
        "inline constexpr const uint32_t* const "
        "mp3packer_mp3_count1_code_ptr[2] = {\n"
    )
    parts.append("    huff_count1_code_A,  // 0: count1table_select = 0\n")
    parts.append("    huff_count1_code_B,  // 1: count1table_select = 1\n")
    parts.append("};\n\n")

    parts.append(
        "inline constexpr const uint8_t* const "
        "mp3packer_mp3_count1_len_ptr[2] = {\n"
    )
    parts.append("    huff_count1_len_A,  // 0\n")
    parts.append("    huff_count1_len_B,  // 1\n")
    parts.append("};\n\n")

    parts.append('}  // extern "C"\n')

    parts.append(CPP_ADAPTER_BODY.replace(
        "__STORAGE_DECLS__", _adapter_storage_decls()))

    return "".join(parts)


HEADER_FILE_HEADER = '''\
/*
 * @FILE_NAME@ — MP3 Huffman tables (public C API)
 *
 * Generated by generate_huffman_minimp3.py
 * Source: FFmpeg @FFMPEG_REF@, libavcodec/mpegaudiodec_common.c
 *
 * Per-table arrays are file-local in @CPP_NAME@; only the pointer and
 * metadata arrays below are exposed. The companion C++ adapter in
 * @CPP_NAME@ builds compile-time HuffmanTable views over the same data.
 *
 * Codeword type
 * -------------
 * Codewords are uint32_t: MP3 tables 13 and 15 contain codes up to 19 bits
 * (ISO/IEC 11172-3, Tables B.7 and B.9), i.e. up to 2^19 - 1, which does
 * not fit in uint16_t.
 *
 * Layout
 * ------
 * Index range is 0..@LAST_IDX@. Slot i is nullptr (size 0) iff OUTPUT
 * table i does not exist. Output tables 4 and 14 are absent;
 * output table 0 is valid (raw 0). Output
 * tables 16..23 point at the same data as output table 16 (raw table 13);
 * output tables 24..31 point at the same data as output table 24 (raw
 * table 14). Only linbits differs — see mp3packer_mp3_huff_table_meta.
 *
 * Packed value format
 * -------------------
 *     uint8_t v = mp3packer_mp3_huff_val_ptr[t][i];
 *     uint8_t x = (v >> 4) & 0x0F;   // |x|
 *     uint8_t y =  v       & 0x0F;   // |y|
 *
 * Escape handling
 * ---------------
 * If a decoded |x| equals meta.max_x (or |y| equals meta.max_y) and
 * meta.linbits > 0, the decoder must read linbits more bits and combine
 * them with the value. This is not stored in the tables.
 *
 * The companion @CPP_NAME@ requires C++20 (for `extern "C" inline
 * constexpr`). C consumers only need C99 for this header.
 */

#pragma once
#ifndef MP3PACKER_CORE_HUFFMAN_TABLES_H
#define MP3PACKER_CORE_HUFFMAN_TABLES_H

#include <stdint.h>

typedef struct {
    uint8_t max_x;   /* inclusive max for |x|, 0..15 */
    uint8_t max_y;   /* inclusive max for |y|, 0..15 */
    uint8_t linbits; /* extra bits to read on escape; 0 = none */
} Mp3HuffTableMeta;

/* Convenience unpackers for mp3packer_mp3_huff_val_ptr entries.
 * Prefixed to avoid ODR conflicts with minimp3 (which defines
 * MP3_HUFF_VAL_X / MP3_HUFF_VAL_Y without a prefix). */
#define MP3PACKER_MP3_HUFF_VAL_X(packed) ((uint8_t)(((packed) >> 4) & 0x0F))
#define MP3PACKER_MP3_HUFF_VAL_Y(packed) ((uint8_t)( (packed)       & 0x0F))

#ifdef __cplusplus
extern "C" {
#endif

/* Canonical codewords per output table. nullptr for absent tables. */
extern const uint32_t* const mp3packer_mp3_huff_code_ptr[@N@];

/* Codeword bit lengths per output table. nullptr for absent tables. */
extern const uint8_t* const mp3packer_mp3_huff_len_ptr[@N@];

/* Packed |x|/|y| per output table. nullptr for absent tables. */
extern const uint8_t* const mp3packer_mp3_huff_val_ptr[@N@];

/* Number of codewords per table; 0 for absent tables. */
extern const int mp3packer_mp3_huff_table_size[@N@];

/* Per-table escape metadata; {0,0,0} for absent tables. */
extern const Mp3HuffTableMeta mp3packer_mp3_huff_table_meta[@N@];

/* count1: indexed directly by count1table_select (0 or 1). */
extern const uint32_t* const mp3packer_mp3_count1_code_ptr[2];
extern const uint8_t*  const mp3packer_mp3_count1_len_ptr[2];

#ifdef __cplusplus
}
#endif

#endif /* MP3PACKER_CORE_HUFFMAN_TABLES_H */
'''


def _fill_header(file_name: str, cpp_name: str) -> str:
    return (HEADER_FILE_HEADER
            .replace("@FILE_NAME@", file_name)
            .replace("@CPP_NAME@", cpp_name)
            .replace("@FFMPEG_REF@", FFMPEG_REF)
            .replace("@LAST_IDX@", str(NUM_TABLE_SLOTS - 1))
            .replace("@N@", str(NUM_TABLE_SLOTS)))


def generate_header(file_name: str, cpp_name: str) -> str:
    return _fill_header(file_name, cpp_name)


# ---------------------------------------------------------------------------
#  Layout detection + CMakeLists.txt integration
# ---------------------------------------------------------------------------

def _looks_like_project_core(d: Path) -> bool:
    """Heuristic: does `d` look like src/core/?

    Checked markers cover:
      - pre-migration state (huffman.hpp / huffman.cpp)
      - post-migration state (huffman_tables.cpp / .h)
      - core foundation files that always exist in a real project
    """
    markers = (
        "huffman.hpp", "huffman.cpp",
        "huffman_tables.cpp", "huffman_tables.h",
        "parse.hpp", "parse.cpp",
        "frame_packer.hpp", "frame_packer.cpp",
        "types.hpp",
    )
    return any((d / name).exists() for name in markers)


def resolve_output_paths(
    out_arg: Path | None,
    hdr_arg: Path | None,
    dest_arg: Path | None = None,
) -> tuple[Path, Path]:
    """Resolve output/header paths. Always returns absolute, resolved paths.

    Priority:
        1. --dest DIR            → DIR/<out>  (explicit override)
        2. -o FILE               → FILE       (resolved against CWD)
        3. auto-detect           → CWD/src/core, CWD.parent/src/core
        4. CWD fallback          → with a loud diagnostic on stderr
    """
    # ---- 1. Explicit --dest ----
    if dest_arg is not None:
        dest = dest_arg.resolve()
        out_name = out_arg.name if out_arg else "huffman_tables.cpp"
        if not out_name.endswith((".cpp", ".cxx", ".cc", ".c++")):
            out_name = out_name.rsplit(".", 1)[0] + ".cpp"
        hdr_name = hdr_arg.name if hdr_arg else out_name.rsplit(".", 1)[0] + ".h"
        return (dest / out_name).resolve(), (dest / hdr_name).resolve()

    # ---- 2. Explicit -o ----
    if out_arg is not None:
        out = out_arg
        if out.suffix == "":
            out = out.with_suffix(".cpp")
        if not out.is_absolute():
            out = Path.cwd() / out
        out = out.resolve()

        if hdr_arg is not None:
            hdr = hdr_arg if hdr_arg.is_absolute() else Path.cwd() / hdr_arg
            hdr = hdr.resolve()
        else:
            hdr = out.with_suffix(".h")
        return out, hdr

    # ---- 3. Auto-detect ----
    here = Path.cwd().resolve()
    candidates = [
        here / "src" / "core",
        here.parent / "src" / "core",
    ]
    for cand in candidates:
        if cand.is_dir() and _looks_like_project_core(cand):
            out = (cand / "huffman_tables.cpp").resolve()
            if hdr_arg is not None:
                hdr = hdr_arg if hdr_arg.is_absolute() else here / hdr_arg
                hdr = hdr.resolve()
            else:
                hdr = (cand / "huffman_tables.h").resolve()
            return out, hdr

    # ---- 4. CWD fallback with full diagnostics ----
    # The previous version silently fell back to CWD, which is how the
    # file ended up in tools/ on the first run. Print every path we
    # checked, which marker files exist there, and how to override.
    print("warning: could not auto-detect 'src/core/'. Checked:", file=sys.stderr)
    for cand in candidates:
        print(f"         {cand}", file=sys.stderr)
        if not cand.is_dir():
            print(f"           (does not exist)", file=sys.stderr)
            continue
        found = [n for n in (
            "huffman.hpp", "huffman.cpp",
            "huffman_tables.cpp", "huffman_tables.h",
            "parse.hpp", "parse.cpp",
            "frame_packer.hpp", "frame_packer.cpp",
            "types.hpp",
        ) if (cand / n).exists()]
        print(f"           marker files present: {found or '<none>'}",
              file=sys.stderr)
    print(f"         Falling back to CWD: {here}", file=sys.stderr)
    print(f"         Pass --dest <dir> to override (e.g. --dest src/core)",
          file=sys.stderr)
    print(file=sys.stderr)

    out = (here / "huffman_tables.cpp").resolve()
    hdr = (
        (hdr_arg if hdr_arg.is_absolute() else here / hdr_arg).resolve()
        if hdr_arg is not None else
        (here / "huffman_tables.h").resolve()
    )
    return out, hdr


def find_project_root(start: Path) -> Path | None:
    p = start.resolve()
    for cand in [p, *p.parents]:
        if (cand / "CMakeLists.txt").exists():
            return cand
    return None


def _verify_written(path: Path, expected_bytes: int) -> bool:
    """Confirm the file exists on disk, is readable, and has the right size.

    Catches silent write failures, stale caches, and path mismatches —
    the three common causes of 'generated but not there'.
    """
    if not path.exists():
        print(f"  ERROR: file does not exist after write: {path}",
              file=sys.stderr)
        return False
    try:
        actual = path.stat().st_size
        data = path.read_bytes()
    except OSError as e:
        print(f"  ERROR: cannot read back {path}: {e}", file=sys.stderr)
        return False
    if actual != expected_bytes or len(data) != expected_bytes:
        print(f"  ERROR: size mismatch for {path}: "
              f"stat={actual} readback={len(data)} expected={expected_bytes}",
              file=sys.stderr)
        return False
    return True


def _warn_legacy_huffman(project_root: Path | None) -> None:
    """Warn about stale huffman_tables.* files at the project root.

    Projects that started from the standalone minimp3 sample often carry
    huffman_tables.cpp / huffman_tables.h at the repo root. Our generator
    writes into src/core/, so the legacy files stay untouched and confuse
    grep / includes / IDE navigation.
    """
    if project_root is None:
        return
    src_core = project_root / "src" / "core"
    for name in ("huffman_tables.cpp", "huffman_tables.h"):
        legacy = project_root / name
        canonical = src_core / name
        if legacy.exists() and legacy != canonical:
            print(f"  warning: legacy file exists at project root: {legacy}",
                  file=sys.stderr)
            print(f"           canonical location is: {canonical}",
                  file=sys.stderr)
            print(f"           consider removing {legacy} "
                  f"(git rm / del)", file=sys.stderr)


def ensure_huffman_tables_in_cmake(
    cmake_path: Path,
    *,
    dry_run: bool = False,
) -> bool:
    if not cmake_path.exists():
        print(f"warning: {cmake_path} not found — skipping CMake patch",
              file=sys.stderr)
        return False

    text = cmake_path.read_text(encoding="utf-8")

    if re.search(r"\bsrc/core/huffman_tables\.cpp\b", text):
        print("CMake: 'src/core/huffman_tables.cpp' already present")
        return True

    m = re.search(
        r"(add_library\s*\(\s*mp3packercore\s+STATIC\b)(.*?)(\n\s*\))",
        text,
        re.DOTALL,
    )
    if not m:
        print(f"warning: 'add_library(mp3packercore STATIC ...)' not found in "
              f"{cmake_path} — skipping CMake patch", file=sys.stderr)
        return False

    head, body, tail = m.group(1), m.group(2), m.group(3)
    insertion = "\n    src/core/huffman_tables.cpp"
    if "src/core/huffman.cpp" in body:
        new_body = re.sub(
            r"(\n\s*src/core/huffman\.cpp\b)",
            r"\1" + insertion,
            body,
            count=1,
        )
    else:
        new_body = body.rstrip() + insertion

    new_text = text[:m.start()] + head + new_body + tail + text[m.end():]

    if dry_run:
        print(f"[dry] would add 'src/core/huffman_tables.cpp' to {cmake_path}")
        return True

    cmake_path.write_text(new_text, encoding="utf-8")
    print(f"CMake: added 'src/core/huffman_tables.cpp' to {cmake_path}")
    return True


# ---------------------------------------------------------------------------
#  Source acquisition (local file, cache in CWD, or download)
# ---------------------------------------------------------------------------

def _load_ffmpeg_source(refresh: bool) -> str | None:
    cache_file = Path.cwd() / f"ffmpeg_{FFMPEG_REF}_mpegaudiodec_common.c"

    if not refresh and cache_file.exists():
        try:
            text = cache_file.read_text(encoding="utf-8", errors="replace")
            print(f"Using cached {cache_file} ({len(text)} bytes)")
            return text
        except OSError as e:
            print(f"warning: cannot read cache {cache_file}: {e}", file=sys.stderr)

    print(f"Downloading {FFMPEG_URL} ...")
    try:
        with urllib.request.urlopen(FFMPEG_URL, timeout=30) as r:
            text = r.read().decode("utf-8", errors="replace")
    except Exception as e:
        if cache_file.exists():
            try:
                text = cache_file.read_text(encoding="utf-8", errors="replace")
                print(
                    f"warning: download failed ({e}); using stale cache "
                    f"{cache_file} ({len(text)} bytes)",
                    file=sys.stderr,
                )
                return text
            except OSError:
                pass
        print(f"error: download failed: {e}", file=sys.stderr)
        return None

    print(f"Downloaded {len(text)} bytes")
    try:
        cache_file.write_text(text, encoding="utf-8")
        print(f"Cached to {cache_file}")
    except OSError as e:
        print(f"warning: cannot write cache {cache_file}: {e}", file=sys.stderr)
    return text


# ---------------------------------------------------------------------------
#  Entry point
# ---------------------------------------------------------------------------

def main() -> int:
    ap = argparse.ArgumentParser(
        description="Generates minimp3-style MP3 Huffman tables as C++ (packed)."
    )
    ap.add_argument("-i", "--input", type=Path, default=None,
                    help="Local mpegaudiodec_common.c (otherwise downloads)")
    ap.add_argument("-o", "--output", type=Path, default=None,
                    help="Output .cpp (default: auto-detect src/core/)")
    ap.add_argument("--header-out", type=Path, default=None,
                    help="Header path (default: same dir as --output)")
    ap.add_argument("--dest", type=Path, default=None,
                    help="Destination directory (overrides auto-detect and -o)")
    ap.add_argument("--cmake", type=Path, default=None,
                    help="CMakeLists.txt to patch (default: auto-detect)")
    ap.add_argument("--no-cmake-patch", action="store_true",
                    help="Skip auto-patching of CMakeLists.txt")
    ap.add_argument("--refresh", action="store_true",
                    help="Re-download the FFmpeg source, ignoring the cache")
    ap.add_argument("--dry-run", action="store_true",
                    help="Report what would change; DON'T write any files")
    args = ap.parse_args()

    if args.dry_run:
        print("=" * 72)
        print("  DRY-RUN mode: NO files will be written. "
              "Re-run without --dry-run to apply.")
        print("=" * 72)
        print()

    output_path, header_path = resolve_output_paths(
        args.output, args.header_out, args.dest)

    print(f"output (absolute): {output_path}")
    print(f"header (absolute): {header_path}")
    print()

    # ---- Read source ----
    if args.input is not None:
        if not args.input.exists():
            print(f"error: {args.input} not found", file=sys.stderr)
            return 1
        text = args.input.read_text(encoding="utf-8", errors="replace")
        print(f"Read local file: {args.input} ({len(text)} bytes)")
    else:
        text = _load_ffmpeg_source(refresh=args.refresh)
        if text is None:
            return 1

    # ---- Parse ----
    try:
        src = parse_ffmpeg_source(text)
    except ValueError as e:
        print(f"error: parse failed: {e}", file=sys.stderr)
        return 1

    print(f"mpa_huffsymbols: {len(src.symbols)} entries")
    print(f"mpa_hufflens:    {len(src.lengths)} entries")
    if src.codes is None:
        print("mpa_huffcodes:   not found (modern FFmpeg); skipping verification")
    else:
        print(f"mpa_huffcodes:   {len(src.codes)} entries")
    print(f"raw tables:      {len(src.sizes_m1)}")
    print()

    # ---- Generate strings ----
    try:
        cpp_text = generate_cpp(src, header_path.name, output_path.name)
        hdr_text = generate_header(header_path.name, output_path.name)
    except ValueError as e:
        print(f"error: generation failed: {e}", file=sys.stderr)
        return 1

    cpp_bytes = len(cpp_text.encode("utf-8"))
    hdr_bytes = len(hdr_text.encode("utf-8"))

    # ---- Dry-run path ----
    if args.dry_run:
        print(f"[dry] would write {output_path} ({cpp_bytes} bytes)")
        print(f"[dry] would write {header_path} ({hdr_bytes} bytes)")
        print()
        print("=" * 72)
        print("  DRY-RUN: NOTHING WAS WRITTEN. "
              "Re-run without --dry-run to apply.")
        print("=" * 72)
        if not args.no_cmake_patch:
            cmake_path = args.cmake
            if cmake_path is None:
                root = find_project_root(output_path.parent)
                if root is not None:
                    cmake_path = root / "CMakeLists.txt"
            if cmake_path is not None and cmake_path.exists():
                ensure_huffman_tables_in_cmake(cmake_path, dry_run=True)
        _warn_legacy_huffman(find_project_root(output_path.parent))
        return 0

    # ---- Actual write path ----
    # Use write_bytes() instead of write_text(): on Windows, write_text()
    # with default newline=None translates "\n" -> "\r\n", adding one byte
    # per line. That broke the size check (52910 vs 51647 bytes). Writing
    # the UTF-8 bytes directly guarantees byte-exact output everywhere.
    try:
        output_path.parent.mkdir(parents=True, exist_ok=True)
        header_path.parent.mkdir(parents=True, exist_ok=True)
        output_path.write_bytes(cpp_text.encode("utf-8"))
        header_path.write_bytes(hdr_text.encode("utf-8"))
    except OSError as e:
        print(f"error: write failed: {e}", file=sys.stderr)
        return 1

    ok_cpp = _verify_written(output_path, cpp_bytes)
    ok_hdr = _verify_written(header_path, hdr_bytes)
    if not (ok_cpp and ok_hdr):
        print("error: write verification failed", file=sys.stderr)
        return 1

    print(f"OK: {output_path} ({cpp_bytes} bytes)")
    print(f"OK: {header_path} ({hdr_bytes} bytes)")
    print()

    # ---- CMake patch ----
    cmake_ok = False
    if not args.no_cmake_patch:
        cmake_path: Path | None = args.cmake
        if cmake_path is None:
            root = find_project_root(output_path.parent)
            if root is not None:
                cmake_path = root / "CMakeLists.txt"
        if cmake_path is not None and cmake_path.exists():
            cmake_ok = ensure_huffman_tables_in_cmake(cmake_path)
        else:
            print("warning: CMakeLists.txt not found — skipping CMake patch",
                  file=sys.stderr)

    # ---- Legacy file warning ----
    _warn_legacy_huffman(find_project_root(output_path.parent))

    # ---- Final checklist ----
    print()
    print("=" * 72)
    print("  SUMMARY")
    print("=" * 72)
    print(f"  CPP source : {output_path}")
    print(f"  Header     : {header_path}")
    print(f"  CMake      : {'OK' if cmake_ok else 'unchanged / skipped'}")
    print(f"  Next       : cmake --build build --parallel")
    print("=" * 72)

    return 0


if __name__ == "__main__":
    sys.exit(main())