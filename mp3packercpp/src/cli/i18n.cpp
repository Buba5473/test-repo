// ============================================================================
//  mp3packercpp — CLI localization (implementation)
//  ---------------------------------------------------------------------------
//  Holds the two string tables (English / Russian) and the runtime
//  detection logic. See i18n.hpp for the design rationale.
//
//  License: MIT
// ============================================================================

#include "cli/i18n.hpp"
#include "platform/unicode_path.hpp"

#include <array>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace mp3packer::cli::i18n {

// ============================================================================
//  String tables
// ============================================================================

namespace {

constexpr std::size_t kStrCount = static_cast<std::size_t>(Str::_Count);

// ---------------------------------------------------------------------------
//  English
// ---------------------------------------------------------------------------

constexpr std::array<std::string_view, kStrCount> kEn = {{
    // ---- HelpText -----------------------------------------------------
    R"HELP(mp3packer — lossless MP3 optimizer

Usage: mp3packer [options] input.mp3 [-o output.mp3]
       mp3packer [options] /music/library/ [-o /optimized/]

Modes (mutually exclusive):
  --optimize          Lossless optimize (default). Recompresses Huffman
                      tables and re-solves the bit reservoir.
  --cbr <kbps>        Convert to CBR at the given bitrate.
  --abr <kbps>        Convert to ABR targeting the given average
                      bitrate. Frames requiring more bits escalate
                      above the target; others stay at target.
  --vbr               Convert to VBR (smallest file; requires XING
                      support in the decoder).
  --recompress        Huffman-only recompression (bitrate unchanged).
  --analyze           Analyze and print statistics; no file is written.
  --estimate          Estimate savings without producing output.
  -t, --test          Alias for --estimate.
  --layout-only       Repack frames only; keep original Huffman
                      tables (faster, smaller savings).
  --smallest-cbr, --ib
                      Print the smallest CBR bitrate the file fits
                      in, then exit (no output written).

Bitrate control:
  -b, --min-bitrate N Enforce a minimum bitrate of N kbps on every frame.
  -r, --push-backward Push-backward: flush the reservoir at each frame
                      (byte-aligned output, streaming-friendly).
  -R, --push-forward  Push-forward: keep as much as possible in the
                      reservoir (smallest output; requires buffering).
  --fill-reservoir    Together with -R: raise bitrate_idx on earlier
                      frames so silent->complex transitions can borrow
                      enough from the reservoir. May enlarge the file
                      slightly; only fires when the solver would fail.
  --fill-reservoir-max-raise N
                      Cap on how many bitrate steps (128->160 is 2)
                      any single donor frame may be raised by
                      --fill-reservoir. Ceiling is relative to the
                      ORIGINAL bitrate_idx of that frame. Default: 2.
                      0 disables raising (fill-reservoir becomes
                      a no-op).

  --no-shrink         Keep the input bitrate layout (disable the
                      per-frame bitrate lowering of --optimize).
  --shrink            Re-enable per-frame bitrate lowering (default).
--max-candidates N  Evaluate at most N candidate Huffman tables per
                    region (1..32) instead of all 30. Faster, marginally
                    larger output. 0 (default) = exhaustive search.
--padding-granularity G
                    slot (default, preserve source) | byte | 2byte.
-z, --minimize-reservoir
                    Drain the reservoir after every frame. Largest
                    output, smallest decoder buffer requirement.
--vbr-keep-bitrate  With --vbr: keep the source bitrate indices.
--cbr max         Match the source's maximum bitrate.
--cbr-margin N    Head-room (bytes) added to the largest payload when
                  AUTO-selecting a CBR target (0..64, default 4).
                  An explicit --cbr N ignores this margin.
--encoder-name S  LAME-tag encoder identifier (1..9 ASCII chars).
--lame-identity   Write "LAME<maj>.<min>" instead of the encoder name.
--vbr-header KIND   VBR metadata flavour for VBR/ABR output:
                    xing (default) | vbri | none.
--no-fill-reservoir Disable the fill-reservoir transform (default).

Notes:
  -R selects the maximizing placement and gates --fill-reservoir; its
  byte layout matches the default. -r and -z flush the reservoir.
  --seek-toc prints an offset relative to the AUDIO start (add the ID3v2
  size for an absolute file offset). The whole input file is read into
  memory; --chunk-frames bounds frame/packing structures, not that buffer.

Output options:
  -o, --output PATH   Output file (single-file mode) or directory (batch).
  -f, --force         Overwrite existing output files.
  --skip-existing     Skip files whose output already exists.
  --delete-input      Delete input file after successful processing.

Directory traversal (when the input is a directory):
  --recursive         Recurse into subdirectories (default).
  --no-recursive      Process only files in the top directory.
  --follow-symlinks   Follow symbolic links to directories.
  --include-hidden    Include hidden files (names starting with '.').
  --jobs N            Number of worker threads (default: auto).
  --threads N         Alias for --jobs.
  --serial            Single-threaded processing (same as --jobs 1).
    --max-frames N      Process at most N frames per file (0 = unlimited).
--chunk-frames N    Pack frames in chunks of N (0 = whole stream,
                    'auto' = 1000). Bounds packing memory, not the
                    input buffer. Forces a reservoir flush at each
                    chunk boundary (<0.5% size cost for N >= 500).
    --dry-run           Modifier: run the selected mode without writing
                        output (alone: same as --estimate).

XING TOC utilities:
  --seek-toc F        Print the byte offset corresponding to
                      fraction F of the stream duration
                      (0.0 .. 1.0). Requires a XING / Info header
                      with a seek TOC.
  --verify-xing       Validate the XING / Info header: flags,
                      declared size, optional LAME extension.
                      Exits non-zero on inconsistency.
--validate          Validate MPEG structure frame-by-frame
                      (like mp3val). Reports corrupted
                      frames, garbage, and tag integrity.
--repair            Superset of --tolerate-bad-frames: skips
                    damaged frames AND re-derives under-reported
                    part2_3_length fields (lossless) before
                    re-solving the reservoir from the survivors.

General options:
  -q, --quiet         Suppress all non-error output.
  -v, --verbose       Verbose output; -vv for per-frame statistics.
  -L, --lang LANG     Output language: auto | en | ru.
                      Defaults to the OS UI locale.
  --no-id3            Drop ID3v2 / ID3v1 tags from the output.
  --no-xing           Do not write a XING header for VBR output.
  --no-crc            Strip the 2-byte CRC field from every frame.
                      The freed bytes join the main-data region;
                      actual size reduction happens only when this
                      also removes a padding bit (<=1 byte per frame).
                      Not applied by --recompress: rewriting side
                      info requires a fresh CRC, so the field stays.
--verify            After processing, re-parse the output and
                      verify structural lossless correctness.
--preserve-vbri-body  When the source carries a VBRI header, re-emit
                      the raw VBRI body (patching only counts)
                      instead of rebuilding. Preserves unknown
                      fields; TOC becomes stale if size changes.
--streamable          Force main_data_begin = 0 on every frame, so a
                      decoder can start at any frame boundary.
--no-padding          Clear the padding bit on every frame.
--verify-crc          Verify each frame CRC-16 while parsing.
--uniform-padding     Use one padding decision for the whole stream.
  --tolerate-bad-frames, --skip-bad-frames
                      Tolerate individual bad frames: adopt
                      2-channel mode switches (Stereo <-> JointStereo
                      <-> DualChannel) silently, skip truly damaged
                      frames, continue with the rest of the stream.
  --debug-parse       Log parser internals to stderr: frame
                      indices, side-info fields, Huffman decode
                      failures. Also settable via the env var
                      MP3PACKER_DEBUG_PARSE=1.
  --version           Print version and exit.
        --              End of options; remaining arguments are inputs.
-h, --help          Print this help and exit.

Self-test / diagnostics:
--self-test [DIR]   Built-in regression checks (no external tools).
                    Without DIR: invariants + synthetic corpus.
                    With DIR: also idempotency and determinism
                    over real .mp3 files.
--depth LEVEL       Self-test depth: quick | full (default: quick).
--seed N            Deterministic seed for the synthetic corpus.
--fuzz-lite N       Run N deterministic garbage-input iterations
                    through the parser (crash-safety smoke).
                    Does not replace scripts/test_*.sh.

Exit codes:
  0  success                5  output file error
  1  invalid arguments      6  cancelled by user
  2  input file error       7  internal error
  3  parse error            8  partial failure (batch mode)
  4  optimization error
)HELP",

    // ---- ErrPrefix ----------------------------------------------------
    "error:",

    // ---- Argparse errors ---------------------------------------------
    "unknown option: '{}'",
    "option '{}' requires a value",
    "mode '{}' conflicts with an earlier mode",
    "missing input (use --help for usage)",
    "invalid CBR bitrate: '{}'",
    "invalid minimum bitrate: '{}'",
    "invalid --jobs value: '{}'",
    "options -r and -R are mutually exclusive",
    "unexpected extra argument: '{}'",
    "unknown language code: '{}' (expected: auto | en | ru)",

    // ---- Runtime errors ----------------------------------------------
    "--min-bitrate exceeds the maximum for this MPEG version "
    "(320 kbps MPEG-1 / 160 kbps MPEG-2 LSF)",
    "input not found: {}",
    "cannot stat input: {}",
    "out of memory",
    "unexpected exception: {}",
    "unknown exception",
    "--analyze requires a single file input (use --estimate for directories)",
    "--output must be a directory in batch mode: {}",
    "Try 'mp3packer --help' for usage.",
    "this mode requires a single file input (not a directory)",

    // ---- --seek-toc --------------------------------------------------
    "input has no XING / Info header; --seek-toc requires one",
    "XING header has no TOC field",
    "TOC interpolation failed: {}",
    "Fraction:     {:.4f}",
    "Total bytes:  {}",
    "Byte offset:  {}",
    "Fraction in:  {:.2f}%",

    // ---- --verify-xing -----------------------------------------------
    "no XING / Info magic found in the first 4 KiB",
    "XING @ offset {}: {}",
    "XING @ offset {}: OK",
    "  magic: Xing",
    "  magic: Info",

    // ---- Full CLI output localization (EN) ---------------------------
    "parse failed: {}",
    "analysis failed: {}",
    "estimate failed: {}",
    "bitrate analysis failed: {}",
    "smallest-CBR analysis failed: {}",
    "optimization failed: {}",
    "{}",
    "Optimizing {} ({} bytes)...",
    "Wrote {} ({} bytes)",
    "Round-trip verification: OK",
    "cancelled by user",
    "Enumerating {}...",
    "Estimating savings for {} files...",
    "Estimated savings: {} bytes ({:.2f}%)",
    "  Input:  {} bytes",
    "  Output: {} bytes (estimated)",
    "Smallest CBR bitrate: {} kbps",
    "  Input frames: {}",
    "  Sample rate : {} Hz",
    "  MPEG version: {}",
    "  MPEG version      : {}",
    "  Sample rate       : {} Hz",
    "  Channel mode      : {}",
    "  ID3v2             : v{}.{} ({} bytes)",
    "  ID3v1             : present (128 bytes)",
    "  XING header       : {} ({} frames, {} bytes)",
    "  VBRI header       : {} frames, {} bytes",
    "mono",
    "stereo",
    "─── Input ───────────────────────────────────────────────",
    "─── Output ──────────────────────────────────────────────",
    "─── Savings ─────────────────────────────────────────────",
    "─── Huffman recompression ───────────────────────────────",
    "─── Bitrate control ─────────────────────────────────────",
    "─── Bit reservoir ───────────────────────────────────────",
    "─── Timing ──────────────────────────────────────────────",
    "─── Stream info ─────────────────────────────────────────",
    "─── Batch summary ───────────────────────────────────────",
    "─── Failures ────────────────────────────────────────────",
    "─── Estimate summary ────────────────────────────────",
    "{} {} — analysis",
    "  Size              : {} bytes",
    "  Frames            : {}",
    "  Mode              : {}",
    "  Avg bitrate       : {} kbps",
    "  Min/Max bitrate   : {} / {} kbps",
    "  Bytes saved       : {} ({:.2f}%)",
    "  Compression ratio : {:.3f}",
    "  Theoretical min   : {} bytes",
    "  Tables switched   : {} frames",
    "  Bits saved        : {} bits ({} bytes)",
    "  Frames raised     : {}",
    "  Padding adjusted  : {}",
    "  Frames borrowed   : {}",
    "  Peak occupancy    : {} bits",
    "  Parse             : {} μs",
    "  Recompress        : {} μs",
    "  Reservoir         : {} μs",
    "  Pack              : {} μs",
    "  Total             : {} μs",
    "  Files processed   : {}",
    "  Succeeded         : {}",
    "  Failed            : {}",
    "  Skipped           : {}",
    "  Total input       : {}",
    "  Total output      : {}",
    "  Bytes saved       : {} ({:.2f}%)",
    "  Compression ratio : {:.3f}",
    "  Wall time         : {}",
    "  Throughput        : {:.2f} files/s, {:.2f} MiB/s",
    "  ... and {} more",
    "  {} : {}",
    "  Files OK          : {}",
    "  Files failed      : {}",
    "  Total input       : {}",
    "  Estimated savings : {}",
    "  Percent saved     : {:.2f}%",

    // ---- --seek-toc fraction validation -------------
    "invalid --seek-toc fraction: '{}' (expected 0.0..1.0)",

    // ---- --fill-reservoir-max-raise / fill stats (EN) ----------
    "invalid --fill-reservoir-max-raise: '{}' (expected 0..14)",
    "  Frames fill-raised  : {}",
    "  Bytes added (fill)  : {}",
    // ---- Additional validation / warnings (EN) -------------------
    "invalid --chunk-frames value: '{}' (expected 0..65536 or 'auto')",
    "invalid --vbr-header value: '{}' (expected: xing | vbri | none)",
    "warning: --fill-reservoir has no effect without -R/--push-forward",
    "warning: {} does not look like an MPEG-1/2 Layer III stream "
    "(no valid sync in the first 4 KiB); continuing, but the result "
    "may be empty",
    "warning: --verify has no effect in the current mode",
    "warning: output path equals input path; the input will be "
    "overwritten (use --force to confirm)",
"Structural validation: {}",
"  MPEG frames       : {}",
"  Valid frames      : {}",
"  Corrupted frames  : {}",
"  Skipped bytes     : {}",
"  XING/Info header  : {}",
"  VBRI header       : {}",
"  ID3v2 tag         : {}",
"  ID3v1 trailer     : {}",
"  APE tag           : {}",
"  Duration          : {}",
"  Bitrate           : {} kbps ({})",
"  Sample rate       : {} Hz",
"  Channel mode      : {}",
"  MPEG version      : {}",
"  Status            : {}",
"OK",
"ERRORS FOUND",
"present",
"absent",
"Frame {}: {}",
"  Trailing garbage  : {} bytes",
"invalid --max-frames value: '{}' (expected a non-negative integer)",
"  APE tag           : {} ({} bytes)",
"  APE items (v2)    : {}",
"  Lyrics3           : {} ({} bytes)",
"  Layer             : {}",
"  Emphasis          : {}",
"  ID3v2 body offset : {}",
"  total input: {}",
"dry-run: {} bytes would be written (no output file created)",
"  Frames skipped    : {}",
"  Granules repaired : {}",
"  Theoretical min   : {} bytes (parsed frames only)",
"  Unrepairable (12-bit): {}",
"  Truncated frames  : {}",
    "--max-frames cannot be combined with --delete-input: the output "
    "would be truncated",
    "warning: --repair/--tolerate-bad-frames may drop damaged frames; "
    "the result is not lossless",
    "  Frames lowered    : {}",
    "  LAME tag          : {} ({}, gapless {} samples)",
    "{} {} — self-test",
    "Platform: {}   SIMD: {}   depth: {}   seed: {}",
    "─── Invariants ─────────────────────────────────────────",
    "─── Corpus ─────────────────────────────────────────────",
    "─── PCM identity ───────────────────────────────────────",
    "─── fuzz-lite ──────────────────────────────────────────",
    "  {:<44} : {}",
    "OK",
    "FAILED",
    "SKIPPED",
    "{} ({})",
    "  cases: {}   passed: {}   failed: {}",
    "  checked: {}   failed: {}",
    "  iterations: {}   failures: {}",
    "self-test: {}",
    "  {} : {}",
    "  corpus: {} ({} files)",
    "no .mp3 files found in {}",
    "invalid --seed value: '{}'",
    "invalid --depth value: '{}' (expected: quick | full)",
    "invalid --fuzz-lite value: '{}' (expected 0..1000000)",
    "invalid ABR bitrate: '{}'",
    "invalid --max-candidates value: '{}' (expected 0..32)",
    "invalid --padding-granularity value: '{}' (expected: slot | byte | 2byte)",
    "warning: --chunk-frames disengaged; the whole stream was buffered "
    "(fill-reservoir look-ahead, --verify, or a CBR->VBR reclassification)",
    "warning: no feasible lowered bitrate layout; the input layout was kept",
    "warning: --fill-reservoir ran out of donor frames or iterations; "
    "the reservoir may still be infeasible",
        "invalid --encoder-name value: '{}' (expected 1..9 printable ASCII)",
        "invalid --cbr-margin value: '{}' (expected 0..64)",
        "─── Configuration ─────────────────────────────────────",
        "  Placement         : {}",
        "  Padding           : {}",
        "  VBR header        : {}",
        "  SIMD ISA          : {}",
        "warning: --skip-existing has no effect together with --force",
        "  Packer            : CRC {} recomputed, {} fallback, {} mdb rewritten, {} padding cleared",
}};

// ---------------------------------------------------------------------------
//  Russian
// ---------------------------------------------------------------------------

constexpr std::array<std::string_view, kStrCount> kRu = {{
    // ---- HelpText -----------------------------------------------------
    R"HELP(mp3packer — lossless-оптимизатор MP3

Использование: mp3packer [опции] input.mp3 [-o output.mp3]
               mp3packer [опции] /music/library/ [-o /optimized/]

Режимы (взаимоисключающие):
  --optimize          Lossless-оптимизация (по умолчанию). Перекомпрессия
                      Huffman-таблиц и пересчёт битового резервуара.
  --cbr <kbps>        Конвертация в CBR с указанным битрейтом.
  --abr <kbps>        Конвертация в ABR с целевым средним битрейтом.
                      Кадры, которым нужно больше бит, поднимаются
                      выше цели; остальные остаются на цели.
  --vbr               Конвертация в VBR (минимальный размер; требуется
                      поддержка XING декодером).
  --recompress        Только рекомпрессия Хаффмана (битрейт не меняется).
  --analyze           Анализ и вывод статистики; файл не записывается.
  --estimate          Оценка экономии без записи результата.
  -t, --test          Синоним --estimate.
  --layout-only       Только перепаковка кадров; без Huffman-поиска
                      (быстрее, экономия меньше).
  --smallest-cbr, --ib
                      Вывести минимальный CBR-битрейт, в который
                      помещается файл, и выйти (без записи).

Управление битрейтом:
  -b, --min-bitrate N Поднять минимальный битрейт до N kbps на каждом кадре.
  -r, --push-backward Push-backward: сбрасывать резервуар на каждом кадре
                      (выравнивание по байтам, удобно для стриминга).
  -R, --push-forward  Push-forward: копить максимум в резервуаре
                      (минимальный размер; требуется буферизация декодером).
  --fill-reservoir    Вместе с -R: поднять bitrate_idx предыдущих
                      кадров, чтобы переходы silent->complex могли
                      занять достаточно бит из резервуара. Может
                      незначительно увеличить файл; срабатывает
                      только когда без него солвер бы упал.
  --fill-reservoir-max-raise N
                      Максимум шагов по битрейту (128->160 — это
                      2 шага), на которые --fill-reservoir может
                      поднять один кадр-донор. Потолок считается
                      от ИСХОДНОГО bitrate_idx этого кадра.
                      По умолчанию: 2. 0 отключает поднятие.

  --no-shrink         Сохранить раскладку битрейтов входа.
  --shrink            Включить покадровое понижение (по умолчанию).
--max-candidates N  Оценивать не более N таблиц-кандидатов Хаффмана
                    на регион (1..32) вместо всех 30. Быстрее, файл
                    чуть больше. 0 (по умолчанию) = полный перебор.
--padding-granularity G
                    slot (по умолчанию, сохранить исходный) | byte | 2byte.
-z, --minimize-reservoir
                    Сбрасывать резервуар после каждого кадра. Файл
                    больше, требования к буферу декодера минимальны.
--vbr-keep-bitrate  С --vbr: сохранить исходные индексы битрейта.
--cbr max         Совпасть с максимальным битрейтом источника.
--cbr-margin N    Запас в байтах к максимальному payload при АВТО-выборе
                  CBR-цели (0..64, по умолчанию 4).
                  Явный --cbr N этот запас не использует.
--encoder-name S  Идентификатор энкодера в LAME-теге (1..9 ASCII).
--lame-identity   Писать "LAME<maj>.<min>" вместо имени энкодера.
--vbr-header KIND   Тип VBR-метаданных для VBR/ABR-вывода:
                    xing (по умолчанию) | vbri | none.
--no-fill-reservoir Отключить transform fill-reservoir (по умолчанию).

Примечания:
  -R выбирает максимизирующее размещение и разрешает --fill-reservoir;
  байтовая раскладка совпадает с режимом по умолчанию. -r и -z
  сбрасывают резервуар. --seek-toc печатает смещение относительно начала
  АУДИО (прибавьте размер ID3v2 для абсолютного смещения). Входной файл
  читается в память целиком; --chunk-frames ограничивает структуры
  кадров/упаковки, но не входной буфер.

Опции вывода:
  -o, --output PATH   Файл вывода (один файл) или каталог (пакетный режим).
  -f, --force         Перезаписывать существующие файлы.
  --skip-existing     Пропускать файлы, для которых выход уже существует.
  --delete-input      Удалить исходный файл после успешной обработки.

Обход каталогов (если вход — каталог):
  --recursive         Рекурсивно обходить подкаталоги (по умолчанию).
  --no-recursive      Обрабатывать только файлы в верхнем каталоге.
  --follow-symlinks   Следовать по символическим ссылкам на каталоги.
  --include-hidden    Включать скрытые файлы (имена начинаются с '.').
  --jobs N            Число рабочих потоков (по умолчанию: авто).
  --threads N         Синоним --jobs.
  --serial            Один поток (эквивалентно --jobs 1).
    --max-frames N      Обработать не более N кадров на файл (0 = без лимита).
--chunk-frames N    Упаковывать кадры чанками по N (0 = весь поток,
                    'auto' = 1000). Ограничивает память упаковки,
                    но не входной буфер. Сбрасывает резервуар на
                    границе чанка (<0.5% размера при N >= 500).
    --dry-run           Модификатор: выбранный режим без записи результата
                        (сам по себе: как --estimate).

Утилиты XING TOC:
  --seek-toc F        Вывести байтовое смещение, соответствующее
                      доле F от длительности потока
                      (0.0 .. 1.0). Требует заголовок XING / Info
                      с seek-TOC.
  --verify-xing       Проверить заголовок XING / Info: флаги,
                      заявленный размер, опциональный LAME-тег.
                      Возвращает ненулевой код при несогласованности.
--validate          Покадровая валидация структуры MPEG
                      (аналог mp3val). Сообщает о битых
                      кадрах, мусоре и целостности тегов.
--repair            Надмножество --tolerate-bad-frames: пропускает
                    битые кадры и losslessly пересчитывает заниженные
                    part2_3_length, затем пересчитывает резервуар
                    по выжившим кадрам.

Общие опции:
  -q, --quiet         Подавить весь вывод, кроме ошибок.
  -v, --verbose       Подробный вывод; -vv — статистика по кадрам.
  -L, --lang LANG     Язык вывода: auto | en | ru.
                      По умолчанию выбирается по локали ОС.
  --no-id3            Удалить теги ID3v2 / ID3v1 из вывода.
  --no-xing           Не записывать заголовок XING для VBR.
  --no-crc            Удалить 2-байтовое поле CRC из каждого кадра.
                      Освободившиеся байты входят в область main data;
                      фактическое уменьшение размера происходит только
                      при снятии padding-бита (<=1 байт на кадр).
                      Не применяется в --recompress: перезапись
                      side info требует свежего CRC, поле остаётся.
--verify            После обработки повторно разобрать выход и
                      проверить структурную lossless-корректность.
--preserve-vbri-body  Если исходник несёт VBRI-заголовок,
                      переиздать сырое тело VBRI (латая только
                      счётчики). Сохраняет неизвестные поля;
                      TOC устаревает при изменении размера.
--streamable          Обнулить main_data_begin в каждом кадре —
                      декодер может начать с любой границы кадра.
--no-padding          Снять бит padding со всех кадров.
--verify-crc          Проверять CRC-16 каждого кадра при разборе.
--uniform-padding     Единое решение по padding для всего потока.
  --tolerate-bad-frames, --skip-bad-frames
                      Терпеть отдельные битые кадры: смена
                      2-канального режима (Stereo/JointStereo/
                      DualChannel) применяется автоматически;
                      действительно битые — пропускаются.
  --debug-parse       Подробный лог парсера в stderr: индексы
                      кадров, поля side-info, ошибки Huffman.
                      Также доступно через MP3PACKER_DEBUG_PARSE=1.
  --version           Показать версию и выйти.
        --              Конец опций; далее только входные пути.
-h, --help          Показать эту справку и выйти.

Самопроверка / диагностика:
--self-test [DIR]   Встроенные регрессионные проверки (без внешних
                    инструментов). Без DIR: инварианты + синтетика.
                    С DIR: также идемпотентность и детерминизм
                    по реальным .mp3 файлам.
--depth LEVEL       Глубина: quick | full (по умолчанию: quick).
--seed N            Воспроизводимый seed синтетического корпуса.
--fuzz-lite N       N детерминированных прогонов мусора через
                    парсер (crash-safety smoke).
                    Не заменяет scripts/test_*.sh.

Коды возврата:
  0  успех                  5  ошибка выходного файла
  1  неверные аргументы     6  отменено пользователем
  2  ошибка входного файла  7  внутренняя ошибка
  3  ошибка разбора         8  частичная ошибка (пакетный режим)
  4  ошибка оптимизации
)HELP",

    // ---- ErrPrefix ----------------------------------------------------
    "ошибка:",

    // ---- Argparse errors ---------------------------------------------
    "неизвестная опция: '{}'",
    "опция '{}' требует значение",
    "режим '{}' конфликтует с ранее указанным режимом",
    "не указан входной файл (используйте --help для справки)",
    "неверный битрейт CBR: '{}'",
    "неверный минимальный битрейт: '{}'",
    "неверное значение --jobs: '{}'",
    "опции -r и -R взаимоисключающие",
    "лишний аргумент: '{}'",
    "неизвестный код языка: '{}' (ожидается: auto | en | ru)",

    // ---- Runtime errors ----------------------------------------------
    "--min-bitrate превышает максимум для этой версии MPEG "
    "(320 kbps MPEG-1 / 160 kbps MPEG-2 LSF)",
    "входной файл не найден: {}",
    "не удалось получить информацию о файле: {}",
    "не хватает памяти",
    "непредвиденное исключение: {}",
    "неизвестное исключение",
    "--analyze требует один файл на входе (для каталогов используйте --estimate)",
    "--output должен указывать на каталог в пакетном режиме: {}",
    "Попробуйте 'mp3packer --help'.",
    "этот режим работает только с одним файлом (не с каталогом)",

    // ---- --seek-toc --------------------------------------------------
    "во входном файле нет заголовка XING / Info; --seek-toc требует его",
    "в заголовке XING нет поля TOC",
    "не удалось выполнить интерполяцию TOC: {}",
    "Фракция:      {:.4f}",
    "Всего байт:   {}",
    "Смещение:     {}",
    "Фракция в:    {:.2f}%",

    // ---- --verify-xing -----------------------------------------------
    "не найден magic XING / Info в первых 4 КиБ",
    "XING @ смещение {}: {}",
    "XING @ смещение {}: OK",
    "  magic: Xing",
    "  magic: Info",

    // ---- Full CLI output localization (RU) ---------------------------
    "разбор не удался: {}",
    "анализ не удался: {}",
    "оценка не удалась: {}",
    "анализ битрейта не удался: {}",
    "анализ минимального CBR не удался: {}",
    "оптимизация не удалась: {}",
    "{}",
    "Оптимизация {} ({} байт)...",
    "Записано {} ({} байт)",
    "Проверка round-trip: OK",
    "отменено пользователем",
    "Сканирование {}...",
    "Оценка экономии для {} файлов...",
    "Оценочная экономия: {} байт ({:.2f}%)",
    "  Вход:   {} байт",
    "  Выход:  {} байт (оценочно)",
    "Минимальный CBR-битрейт: {} kbps",
    "  Кадров на входе: {}",
    "  Частота:    {} Гц",
    "  Версия MPEG: {}",
    "  Версия MPEG       : {}",
    "  Частота           : {} Гц",
    "  Каналы            : {}",
    "  ID3v2             : v{}.{} ({} байт)",
    "  ID3v1             : есть (128 байт)",
    "  Заголовок XING    : {} ({} кадров, {} байт)",
    "  Заголовок VBRI    : {} кадров, {} байт",
    "моно",
    "стерео",
    "─── Вход ───────────────────────────────────────────────",
    "─── Выход ──────────────────────────────────────────────",
    "─── Экономия ───────────────────────────────────────────",
    "─── Huffman-рекомпрессия ───────────────────────────────",
    "─── Управление битрейтом ───────────────────────────────",
    "─── Битовый резервуар ──────────────────────────────────",
    "─── Время ──────────────────────────────────────────────",
    "─── Информация о потоке ────────────────────────────────",
    "─── Итоги пакетной обработки ───────────────────────────",
    "─── Ошибки ─────────────────────────────────────────────",
    "─── Итоги оценки ───────────────────────────────────",
    "{} {} — анализ",
    "  Размер            : {} байт",
    "  Кадров            : {}",
    "  Режим             : {}",
    "  Средний битрейт   : {} kbps",
    "  Мин/Макс битрейт  : {} / {} kbps",
    "  Сэкономлено байт  : {} ({:.2f}%)",
    "  Сжатие            : {:.3f}",
    "  Теорет. минимум   : {} байт",
    "  Таблиц заменено   : {} кадров",
    "  Сэкономлено бит   : {} бит ({} байт)",
    "  Кадров поднято    : {}",
    "  Padding изменён   : {}",
    "  Кадров заимств.   : {}",
    "  Пик резервуара    : {} бит",
    "  Разбор            : {} μs",
    "  Рекомпрессия      : {} μs",
    "  Резервуар         : {} μs",
    "  Упаковка          : {} μs",
    "  Всего             : {} μs",
    "  Файлов обработано : {}",
    "  Успешно           : {}",
    "  Ошибок            : {}",
    "  Пропущено         : {}",
    "  Всего на входе    : {}",
    "  Всего на выходе   : {}",
    "  Сэкономлено байт  : {} ({:.2f}%)",
    "  Сжатие            : {:.3f}",
    "  Общее время       : {}",
    "  Пропускная спос.  : {:.2f} файлов/с, {:.2f} МиБ/с",
    "  ... и ещё {}",
    "  {} : {}",
    "  Файлов OK         : {}",
    "  Файлов с ошибкой  : {}",
    "  Всего на входе    : {}",
    "  Оценочная экономия: {}",
    "  Экономия          : {:.2f}%",

    // ---- --seek-toc fraction validation -------------
    "неверная доля --seek-toc: '{}' (ожидается 0.0..1.0)",

    // ---- --fill-reservoir-max-raise / fill stats (RU) ----------
    "неверное значение --fill-reservoir-max-raise: '{}' (ожидается 0..14)",
    "  Кадров поднято (fill): {}",
    "  Байт добавлено (fill): {}",
    // ---- Additional validation / warnings (RU) -------------------
    "неверное значение --chunk-frames: '{}' (ожидается 0..65536 или 'auto')",
    "неверное значение --vbr-header: '{}' (ожидается: xing | vbri | none)",
    "предупреждение: --fill-reservoir не действует без -R/--push-forward",
    "предупреждение: {} не похож на MPEG-1/2 Layer III поток "
    "(нет валидного sync в первых 4 КиБ); продолжаем, но результат "
    "может быть пустым",
    "предупреждение: --verify не действует в текущем режиме",
    "предупреждение: путь вывода совпадает с входом; входной файл будет "
    "перезаписан (используйте --force для подтверждения)",
"Структурная валидация: {}",
"  Кадров MPEG       : {}",
"  Валидных кадров   : {}",
"  Повреждённых      : {}",
"  Пропущено байт    : {}",
"  Заголовок XING    : {}",
"  Заголовок VBRI    : {}",
"  Тег ID3v2         : {}",
"  Трейлер ID3v1     : {}",
"  Тег APE           : {}",
"  Длительность      : {}",
"  Битрейт           : {} kbps ({})",
"  Частота           : {} Гц",
"  Каналы            : {}",
"  Версия MPEG       : {}",
"  Статус            : {}",
"ОК",
"НАЙДЕНЫ ОШИБКИ",
"присутствует",
"отсутствует",
"Кадр {}: {}",
"  Мусор в конце     : {} байт",
"неверное значение --max-frames: '{}' (ожидается целое >= 0)",
"  Тег APE            : {} ({} байт)",
"  Элементов APE (v2) : {}",
"  Lyrics3           : {} ({} байт)",
"  Слой              : {}",
"  Emphasis          : {}",
"  Смещение тела ID3v2: {}",
"  всего на входе: {}",
"пробный запуск: было бы записано {} байт (файл не создан)",
"  Кадров пропущено  : {}",
"  Гранул исправлено : {}",
"  Теорет. минимум   : {} байт (только разобранные кадры)",
"  Невосстановимо (12 бит): {}",
"  Обрезанных кадров : {}",
    "--max-frames нельзя сочетать с --delete-input: результат был бы "
    "обрезан",
    "предупреждение: --repair/--tolerate-bad-frames может отбросить "
    "повреждённые кадры; результат не является lossless",
    "  Кадров понижено   : {}",
    "  Тег LAME          : {} ({}, gapless {} сэмплов)",
    "{} {} — самопроверка",
    "Платформа: {}   SIMD: {}   глубина: {}   seed: {}",
    "─── Инварианты ─────────────────────────────────────────",
    "─── Корпус ─────────────────────────────────────────────",
    "─── PCM-идентичность ───────────────────────────────────",
    "─── fuzz-lite ──────────────────────────────────────────",
    "  {:<44} : {}",
    "ОК",
    "ОШИБКА",
    "ПРОПУЩЕНО",
    "{} ({})",
    "  кейсов: {}   прошло: {}   ошибок: {}",
    "  проверено: {}   ошибок: {}",
    "  итераций: {}   сбоев: {}",
    "самопроверка: {}",
    "  {} : {}",
    "  корпус: {} ({} файлов)",
    "в {} не найдено .mp3 файлов",
    "неверное значение --seed: '{}'",
    "неверное значение --depth: '{}' (ожидается: quick | full)",
    "неверное значение --fuzz-lite: '{}' (ожидается 0..1000000)",
    "неверный битрейт ABR: '{}'",
    "неверное значение --max-candidates: '{}' (ожидается 0..32)",
    "неверное значение --padding-granularity: '{}' (ожидается: slot | byte | 2byte)",
    "предупреждение: --chunk-frames отключён; поток буферизован целиком "
    "(look-ahead fill-reservoir, --verify или переклассификация CBR->VBR)",
    "предупреждение: выполнимой пониженной раскладки битрейтов нет; "
    "сохранена исходная раскладка",
    "предупреждение: --fill-reservoir исчерпал кадры-доноры или итерации; "
    "резервуар может остаться невыполнимым",
        "неверное значение --encoder-name: '{}' (ожидается 1..9 печатных ASCII)",
        "неверное значение --cbr-margin: '{}' (ожидается 0..64)",
        "─── Конфигурация ──────────────────────────────────────",
        "  Размещение        : {}",
        "  Padding           : {}",
        "  VBR-заголовок     : {}",
        "  SIMD ISA          : {}",
        "предупреждение: --skip-existing не действует вместе с --force",
        "  Упаковка          : CRC {} пересчитан, {} восстановлено, {} mdb изменён, {} padding снят",
}};

static_assert(kEn.size() == kStrCount);
static_assert(kRu.size() == kStrCount);
// Compile-time EN/RU parity: identical placeholder counts per key, so
// trf() cannot silently degrade on one language.
constexpr usize count_placeholders(std::string_view s) noexcept {
    usize n = 0;
    for (usize i = 0; i < s.size(); ++i) {
        if (s[i] == '{') {
            if (i + 1 < s.size() && s[i + 1] == '{') { ++i; }
            else { ++n; }
        }
    }
    return n;
}
constexpr bool tables_placeholder_parity() noexcept {
    for (usize i = 0; i < kStrCount; ++i) {
        if (count_placeholders(kEn[i]) != count_placeholders(kRu[i]))
            return false;
    }
    return true;
}
static_assert(tables_placeholder_parity(),
              "EN/RU string tables differ in placeholder count");

std::atomic<Lang> g_current{Lang::English};

} // anonymous namespace

// ============================================================================
//  Language helpers
// ============================================================================

const char* lang_code(Lang lang) noexcept
{
    switch (lang) {
        case Lang::English: return "en";
        case Lang::Russian: return "ru";
        case Lang::Auto:    return "auto";
    }
    return "auto";
}

std::string_view lang_display_name(Lang lang) noexcept
{
    switch (lang) {
        case Lang::English: return "English";
        case Lang::Russian: return "Русский";
        case Lang::Auto:    return "auto";
    }
    return "auto";
}

std::optional<Lang> parse_lang_code(std::string_view code) noexcept
{
    // Trim surrounding whitespace.
    while (!code.empty() && (code.front() == ' ' || code.front() == '\t')) {
        code.remove_prefix(1);
    }
    while (!code.empty() && (code.back() == ' ' || code.back() == '\t')) {
        code.remove_suffix(1);
    }
    if (code.empty()) return std::nullopt;

    // Lowercase ASCII into a small stack buffer.
    char buf[16] = {};
    const std::size_t n = code.size() < sizeof(buf) - 1
        ? code.size() : sizeof(buf) - 1;
    for (std::size_t i = 0; i < n; ++i) {
        buf[i] = mp3packer::platform::upath::ascii_tolower_char(code[i]);
    }

    // A prefix matches only when followed by end-of-string, '_' or '-', so
    // a bare strncmp("en", "engineering", 2) cannot mis-detect non-locale
    // strings as English.
    auto has_lang_prefix = [&](const char* p) -> bool {
        const std::size_t plen = std::strlen(p);
        if (n < plen) return false;
        if (std::strncmp(buf, p, plen) != 0) return false;
        if (n == plen) return true;
        const char next = buf[plen];
        return next == '\0' || next == '_' || next == '-' || next == ':';
    };

    if (n == 4 && std::strncmp(buf, "auto", 4) == 0) return Lang::Auto;
    if (n == 7 && std::strncmp(buf, "default", 7) == 0) return Lang::Auto;

    if (has_lang_prefix("en") || has_lang_prefix("english")) return Lang::English;
    if (has_lang_prefix("ru") || has_lang_prefix("russian")) return Lang::Russian;

    // Accept only an actual Russian prefix (ru / RU in Cyrillic, any
    // case mix of the two leading letters). Other Cyrillic-prefixed
    // strings (uk, sr, bg, ...) are not Russian and must not be guessed.
    const auto c0 = static_cast<unsigned char>(code[0]);
    const auto c1 = code.size() > 1 ? static_cast<unsigned char>(code[1]) : 0;
    const auto c2 = code.size() > 2 ? static_cast<unsigned char>(code[2]) : 0;
    const auto c3 = code.size() > 3 ? static_cast<unsigned char>(code[3]) : 0;
    const bool ru_lower  = (c0 == 0xD1 && c1 == 0x80 && c2 == 0xD1 && c3 == 0x83);
    const bool ru_upper  = (c0 == 0xD0 && c1 == 0xA0 && c2 == 0xD0 && c3 == 0xA3);
    const bool ru_mixed1 = (c0 == 0xD0 && c1 == 0xA0 && c2 == 0xD1 && c3 == 0x83);
    const bool ru_mixed2 = (c0 == 0xD1 && c1 == 0x80 && c2 == 0xD0 && c3 == 0xA3);
    if (ru_lower || ru_upper || ru_mixed1 || ru_mixed2) {
// Same prefix barrier as the ASCII branch: "руки" is not a locale.
// Accept "ру"/"РУ" alone, with a locale separator, or the full word.
if (code.size() == 4) return Lang::Russian;
const char next = code[4];
if (next == '_' || next == '-' || next == ':' || next == '.'
|| next == ' ') return Lang::Russian;
if (code.size() == 14) {
    // Case-insensitive full-word match: fold Cyrillic
    // U+0410..U+042F to lower case, so "РУССКИЙ" and any mixed
    // spelling are accepted, not just two hand-listed forms.
    char folded[14];
    for (std::size_t i = 0; i + 1 < 14; i += 2) {
        auto b0 = static_cast<unsigned char>(code[i]);
        auto b1 = static_cast<unsigned char>(code[i + 1]);
        if (b0 == 0xD0 && b1 >= 0x90 && b1 <= 0x9F) {
            b1 = static_cast<unsigned char>(b1 + 0x20);
        } else if (b0 == 0xD0 && b1 >= 0xA0 && b1 <= 0xAF) {
            b0 = static_cast<unsigned char>(0xD1);
            b1 = static_cast<unsigned char>(b1 - 0x20);
        }
        folded[i]     = static_cast<char>(b0);
        folded[i + 1] = static_cast<char>(b1);
    }
    if (std::memcmp(folded, "русский", 14) == 0)
        return Lang::Russian;
}
return std::nullopt;
}

    return std::nullopt;
}

Lang detect_os_language() noexcept
{
#if defined(_WIN32)
    const LANGID langid = ::GetUserDefaultUILanguage();
    const WORD primary = static_cast<WORD>(langid & 0x03FFu);
    if (primary == 0x19u) {   // LANG_RUSSIAN
        return Lang::Russian;
    }
    return Lang::English;
#else
    const char* vars[] = { "LC_ALL", "LC_MESSAGES", "LANG", "LANGUAGE" };
    // Префикс засчитывается только если за ним идёт '\0', '_' или '-'
    // (например, "ru_RU", но не "rustler").
    auto lang_prefix = [](const char* v, const char* code) -> bool {
        if (std::strncmp(v, code, 2) != 0) return false;
        const char next = v[2];
        return next == '\0' || next == '_' || next == '-' || next == ':';
    };
    for (const char* name : vars) {
        const char* v = std::getenv(name);
        if (v == nullptr || *v == '\0') continue;
        if (lang_prefix(v, "ru")) return Lang::Russian;
        if (lang_prefix(v, "en")) return Lang::English;
    }
    return Lang::English;
#endif
}

void set_language(Lang lang) noexcept
{
    if (lang == Lang::Auto) {
        lang = detect_os_language();
    }
    g_current.store(lang, std::memory_order_release);
}

Lang current_language() noexcept
{
    return g_current.load(std::memory_order_acquire);
}

// ============================================================================
//  Lookup
// ============================================================================

std::string_view tr(Str key) noexcept
{
    const auto idx = static_cast<std::size_t>(key);
    if (idx >= kStrCount) return "?";
    switch (current_language()) {
        case Lang::Russian: return kRu[idx];
        case Lang::English:
        case Lang::Auto:
        default:            return kEn[idx];
    }
}

} // namespace mp3packer::cli::i18n