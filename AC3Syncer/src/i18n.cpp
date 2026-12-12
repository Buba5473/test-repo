// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// i18n.cpp — каталог переводов и определение языка системы.
//
// Каталог — constexpr-массив строк на язык. Размер выводится из
// инициализаторов и сверяется с Msg::_Count на этапе компиляции.
//
// Все format-строки должны иметь одинаковое количество и тип
// placeholder'ов в обоих языках, а также корректные фигурные скобки.
// Это проверяется validate_catalogs() при каждом запуске и повторно
// встроенным --selftest.
// ---------------------------------------------------------------------------

#include "i18n.hpp"
#include "rational.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cctype>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include <string_view>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace ac3syncer::i18n {

namespace {

static Lang g_lang = Lang::En;

constexpr std::size_t kMsgCount = static_cast<std::size_t>(Msg::_Count);
// Размер каталогов выводится из инициализаторов (std::to_array ниже).

// ---------------------------------------------------------------------------
// English catalog
// ---------------------------------------------------------------------------
constexpr std::string_view kEnData[] = {
    // --- HelpBody ---
    R"HELP(AC3Syncer — fast AC3 framerate conversion without re-encoding.

Usage:
  AC3Syncer --from <fps> --to <fps> [options] <input.ac3> <output.ac3>
  AC3Syncer --info [options] <input.ac3>
  AC3Syncer --encode [options] [--from <fps> --to <fps>] <input.wav|-> <output.ac3>

Options:
  --from <fps>         Source framerate (audio was mixed for this rate)
  --to   <fps>         Target framerate
  --frame-size <N>     Explicit AC3 frame size in bytes
                       (by default detected from the AC3 header)
  -i, --info           Print file info and exit
                       (CRC column shows the first frame only;
                        combine with --repair for a full-file CRC scan)
  -v, --verbose        Verbose output (conversion progress)
  -f, --force          Overwrite existing output file
      --repair         Verify syncword and CRC1/CRC2 of every frame;
                       replace corrupted frames with a "silent" AC3
                       template of the same size; if no template is
                       available — drop the frame and resync.
                       In --info mode, performs a full-file CRC scan
                       without writing an output file.
      --lang <code>    Output language: en (English) or ru (Russian).
                       Default: auto-detect from the system locale.
  -h, --help           Show this help and exit
      --version        Show version and exit
      --selftest[=<s>] Run built-in self-test and exit.
                   Optional name filter MUST use '=': --selftest=<s>
                   (a space-separated filter is rejected)

Encode mode (--encode):
  --encode             Encode WAV/PCM to AC-3 elementary stream
  --bitrate <kbps>     CBR bitrate (32..640, standard AC-3 rates;
                       0 = auto per channel count)
  --vbr                Variable bitrate (conflicts with --bitrate)
  --quality <0..1023>  VBR quality target (default: 240)
  --drc-profile <p>    Dynamic range compression profile:
                       none (default), film-light, film-standard,
                       music-light, music-standard, speech
  --channels <N>       Expected channel count (1..6); validates
                       the input header (does not override)
  --dc-filter          Enable DC high-pass filter
  --bw-filter          Enable bandwidth low-pass filter
--bw-filter-fir <N>  Linear-phase FIR bandwidth filter, 3..4096 taps
(0 = off, default; implies --bw-filter)
  --bw-filter-order <1|2>  Butterworth order for --bw-filter (default 2;
                       1 = first-order, gentler slope)
--bw-filter-df <1|2>     Direct Form of the Butterworth biquad (default 2;
                         1 = DF-I, lower coefficient sensitivity;
                         ignored with --bw-filter-fir)
  --lfe-filter         Enable LFE low-pass filter
  --block-switching    Enable transient-adaptive block switching
  --threads <N>        Encoder threads (0 = auto, 1..32)
    --bwcode <N>         Bandwidth code: -1 adaptive (default),
                         -2 variable per frame, 0..60 fixed
    --min-bwcode <N>     Minimum bandwidth code (requires --bwcode -2)
    --max-bwcode <N>     Maximum bandwidth code (requires --bwcode -2)
    --bitalloc-fast      Faster, less accurate bit allocation
    --expstr-fast        Fixed exponent strategy (faster, lower quality)
--expstr-best        Maximum-accuracy exponents (all blocks D15;
                     conflicts with --expstr-fast)
    --no-rematrixing     Disable stereo rematrixing
    --dialnorm <N>       Dialog normalization code 1..31 (default 31)
    --dsurmod <N>        Dolby Surround mode for stereo 0..3 (default 0)
    --no-simd            Disable runtime SIMD dispatch
    --raw-format <fmt>   Raw PCM input: u8, s16le (default), s16be,
                         s20le, s20be, s24le, s24be, s32le, s32be,
                         f32le, f32be, f64le, f64be
                         (s20/s24 = packed 3 bytes per sample, as in WAV)

--raw-channels <N>   Raw PCM channel count (default: 2)
  --raw-rate <Hz>      Raw PCM sample rate: 32000, 44100, 48000
                       (default: 48000)
  --raw-order <o>      Raw PCM channel order: wav (default), mpeg

  With --encode, --from/--to (both or neither) re-pack the
  freshly-encoded AC-3 to the target framerate (encode +
  convert combo). Use '-' as <input.wav> to read WAV/PCM
  from stdin.

  --skip-ms <N>        Start encoding at this PCM position (milliseconds)
  --limit-ms <N>       Encode at most this many milliseconds of PCM
  --hum-filter <Hz>    Notch (band-stop) filter, 20..500 Hz; 0 = off (default)
--hum-width <Hz>     Notch -3 dB width, 2..1000 Hz (0 = default 8 Hz;
                     requires --hum-filter)
  --bsmod <0..7>       Bit stream mode (default 0)
  --cmixlev <0..3>     Center mix level
  --surmixlev <0..3>   Surround mix level
  --dmixmod <0..3>     Preferred downmix mode (enables xbsi1)
  --ltrt-cmixlev <0..7>, --ltrt-smixlev <0..7>   LtRt mix levels
  --loro-cmixlev <0..7>, --loro-smixlev <0..7>   LoRo mix levels
  --dsurexmod <0..3>   Dolby Surround EX mode (enables xbsi2)
  --dheadphonmod <0..3> Dolby Headphone mode (enables xbsi2)
  --adconvtyp <0..1>   A/D converter type (enables xbsi2)

  --dialnorm2 <0..31>  Dialog normalization of the second dual-mono
                       program (0 = mirror --dialnorm)
  --copyright <0|1>    Copyright bit (default 0)
  --origbs <0|1>       Original bit stream flag (default 1)
  --bsid <6|8>         Bit stream id (6 = alternate syntax;
                       xbsi flags also select 6)
Framerate formats:
  25              integer
  23.976          decimal fraction
  24000/1001      exact rational
  pal, film, ntsc, ntsc-film
                  predefined aliases

  pal       = 25
  film      = 24
  ntsc      = 30000/1001 ~= 29.97
  ntsc-film = 24000/1001 ~= 23.976

Logic:
  Expansion ratio = from/to.
    from > to  -- audio is extended (frames are duplicated);
    from < to  -- audio is shortened (frames are dropped).

  For example, --from pal --to ntsc-film extends audio by ~4.27%
  so PAL audio matches NTSC video.

Examples:
  AC3Syncer --from pal --to ntsc-film movie_pal.ac3 movie_ntsc.ac3
  AC3Syncer --from 25 --to 24000/1001 in.ac3 out.ac3
  AC3Syncer --info movie.ac3
  AC3Syncer --lang ru --help
  AC3Syncer -v -f --from ntsc-film --to pal in.ac3 out.ac3

Exit codes:
  0 — success
  1 — runtime error (file not found, not AC3, etc.)
  2 — command-line argument error
)HELP",

    // --- CLI errors ---
    "unknown option: {}",
    "missing value for {}",
    "invalid --from value: {}",
    "invalid --to value: {}",
    "invalid --frame-size: {}",
    "option {} does not take a value",
"--selftest filter must use the '=' form: --selftest=<filter>",
"--from/--to cannot be combined with --info",
    "warning: full CRC scan stopped early at frame {}; {} byte(s) were not scanned",
    "--info expects exactly one input file, got {}",
    "expected <input.ac3> and <output.ac3>, got {} positional argument(s)",
    "--from is required",
    "--to is required",
    "invalid --lang value: {} (expected 'en' or 'ru')",

    // --- info ---
    "File:         {}",
    "Frame size:   {} bytes",
    "Frames:       {}",
    "Sample rate:  {} Hz",
    "Bitrate:      {} kbps",
    "Channels:     {}",
    "Duration:     {:.3f} s",
    "CRC:          {}",
    "valid",
    "invalid",

    // --- result ---
    "input frames:  {}",
    "output frames: {}",
    "skipped:       {}",
    "silenced:      {}",
    "duration in:   {:.3f} s",
    "duration out:  {:.3f} s",
    "ratio:         {:.6f}",

    // --- main ---
    "error: {}",
    "try 'AC3Syncer --help'",
    "fatal: {}",
    "internal — missing --from/--to after successful parse",

    // --- converter warnings ---
    "warning: skipping {} leading byte(s) before first AC3 syncword",
    "warning: --frame-size {} overrides AC3 header value {}",
    "warning: frame size from AC3 header ({}) differs from distance between syncwords ({}); file may be corrupt",
    "warning: no valid AC3 sync header in '{}', using --frame-size {}",
    "warning: file size {} is not a multiple of frame size {}; {} trailing byte(s) will be ignored",
    "warning: --from == --to, output will be a plain copy",
    "warning: no silence template for {} Hz / {} kbps / {} channel(s); corrupted frames will be skipped",
    "  frame {}: lost sync",
    "  frame {}: CRC mismatch",
    "  {}/{} frames ({} out)",
    "framerate:    {} -> {}",
    "language:     {}",

    // --- converter errors ---
    "cannot open input file: {}",
    "cannot create output file: {}",
    "input file does not exist: {}",
    "input is not a regular file: {}",
    "cannot stat '{}': {}",
    "input file is too small to be AC3: {}",
    "input file too small to contain AC3 header",
    "input does not start with a valid AC3 sync frame: {}",
    "invalid frame size: {}",
    "no complete AC3 frames in input",
    "cannot seek to first AC3 syncword at offset {}",
    "output path is a directory: {}",
    "output already exists (use --force): {}",
    "input and output refer to the same file: {}",
    "cannot compare input/output paths: {}",
    "I/O error at frame {}",
    "write error at frame {}",
    "write error while flushing output",
    "invalid --from framerate",
    "invalid --to framerate",
    "framerate ratio overflows int64_t",
    "invalid framerate ratio",
    "framerate ratio too large for the accumulator (would overflow int64_t)",
    "memory allocation failed: {}",
    "cannot rename temporary file to '{}': {}",
    "warning: --frame-size {} on 44.1 kHz stream; AC-3 frame sizes alternate, conversion may lose sync",
    "  frame {}: invalid AC-3 header",
    "Frames:       ~{} (estimated; frame size assumed constant)",
    "framerate:    {:.6f} -> {:.6f}",
    "cannot read input file '{}'",
    // --- encode mode ---
    "--encode expects <input.wav> and <output.ac3>, got {} positional argument(s)",
    "--encode cannot be combined with --repair or --frame-size",
    "invalid --bitrate: {}",
    "invalid --quality: {} (expected 0..1023)",
    "invalid --drc-profile: {}",
    "invalid --threads: {} (expected 0..32)",
    "invalid --raw-rate: {} (expected 32000, 44100 or 48000)",
    "invalid --channels: {} (expected 1..6)",
    "invalid --raw-order: {} (expected 'wav' or 'mpeg')",
    "--encode cannot be combined with --info",
    "encode-only flags ({}) require --encode",
    "--vbr cannot be combined with --bitrate",
    "--quality requires --vbr",
    "invalid --raw-format: {} (expected u8, s16le/be, s20le/be, s24le/be, s32le/be, f32le/be, f64le/be)",
    "cannot read input for encoding: {}",
    "unsupported channel count for AC-3: {}",
    "libaften encoder initialization failed",
    "error reading PCM samples",
    "libaften frame encoding failed",
    "channel remapping failed",
    "unknown DRC profile: {}",
    "  encoded {} frame(s)",
    "encoded frames: {}",
    "duration:       {:.3f} s",
    "bitrate:        {} kbps",
    // --- full-scan CRC (--info --repair) ---
    "CRC:          {}/{} valid ({} failed)",
    "warning: full CRC scan requested but AC-3 header missing; falling back to first-frame CRC only",
    "invalid AC-3 header at frame {} (use --repair to skip)",
    "unsupported sample rate for AC-3: {} Hz (expected 32000, 44100 or 48000)",
    "CRC:          {} frame(s) could not be verified",
    "CRC scan:     {} re-sync(s)",
    "lost on re-sync: {}",
    "warning: --frame-size {} is not a legal AC-3 frame size for {} Hz",
    "self-test: ok",
    "self-test: FAILED",
    "invalid --bwcode: {} (expected -2, -1 or 0..60)",
    "invalid --min-bwcode/--max-bwcode: {} (expected 0..60, min <= max)",
    "--min-bwcode/--max-bwcode require --bwcode -2",
    "invalid --dialnorm: {} (expected 1..31)",
    "invalid --dsurmod: {} (expected 0..3)",
"lost AC-3 sync at frame {} (use --repair to resynchronise)",
"input has {} channel(s), but --channels {} was requested",
"--lfe-filter requires an LFE channel; the input has none",
"--dsurmod requires a 2/0 stereo stream (acmod = 2)",
"cannot seek in PCM input: the stream is not seekable",
"--bwcode -2 (variable bandwidth) cannot be combined with --vbr",
"--bw-filter cannot be combined with --bwcode -2",
"invalid value for {}: {} (expected {}..{})",
"invalid {} value: {} (expected 0..2147483647 milliseconds)",
"invalid --hum-filter: {} (expected 0, or 20..500 Hz)",
"cannot back up '{}': {}",
"; backup preserved at '{}': {}",
"warning: {} trailing byte(s) after the last complete AC-3 frame were ignored",
"warning: variable AC-3 frame size detected; per-frame framing is used",
"Frames:       ~{} (estimated; variable frame size)",
"  PCM position: {} ms",
// --- формат и возможности сборщика ---
"Bitstream:    bsid {}, bsmod {}, acmod {}, LFE {}",
"Trailing:     {} byte(s) after the last complete frame",
"libaften SIMD: {}",
    // --- режим точности экспонент, наблюдаемость статуса ---
    "--expstr-fast and --expstr-best are mutually exclusive",
    "  frame {}: quality {}, bwcode {}",
    "warning: could not remove backup '{}': {}",
// --- метаданные, VBR-диагностика, линейно-фазный FIR ---
"Bitrate:      {} kbps (first frame; variable bitrate)",
"Dialnorm:     {}",
"  {}/~{} frames ({} out)",
"invalid --bw-filter-fir: {} (expected 0, or 3..4096 taps)",
"stream:        {} Hz, {} ch",
    "  CRC scan: {} frames ({} failed)",
    "DRC:          {} (first frame)",
    "present",
    "absent",
    "invalid --bw-filter-order: {} (expected 1 or 2)",
"stdout is not supported as output; '-' is input-only",
"invalid --hum-width: {} (expected 0, or 2..1000 Hz)",
"--hum-width requires --hum-filter",
"warning: stream config changes at frame {} ({} Hz, "
"{} channel(s)); duration uses the first frame",
"--force cannot be combined with --info",
"cannot allocate a unique temporary file name next to '{}'",
"invalid --bsid: {} (expected 6 or 8)",
    "invalid --bw-filter-df: {} (expected 1 or 2)",
    "--bw-filter-df cannot be combined with --bw-filter-fir",
    "warning: source bsid {} is neither 6 nor 8; silence is written as bsid 8",
"warning: could not remove temporary file '{}': {}",
"--frame-size cannot be combined with --encode",
"  frame {}: truncated body ({} of {} bytes), replaced with silence",
"hint: run --info --repair for a full-file CRC and VBR scan",
};

// ---------------------------------------------------------------------------
// Russian catalog
// ---------------------------------------------------------------------------
constexpr std::string_view kRuData[] = {
    // --- HelpBody ---
    R"HELP(AC3Syncer — быстрое изменение длительности AC3 без перекодирования.

Использование:
  AC3Syncer --from <fps> --to <fps> [options] <input.ac3> <output.ac3>
  AC3Syncer --info [options] <input.ac3>
  AC3Syncer --encode [options] [--from <fps> --to <fps>] <input.wav|-> <output.ac3>

Опции:
  --from <fps>         Исходная частота кадров (для которой сведён звук)
  --to   <fps>         Целевая частота кадров
  --frame-size <N>     Явно задать размер AC3-фрейма в байтах
                       (по умолчанию определяется из AC3-заголовка)
  -i, --info           Только вывести информацию о файле и выйти
                       (CRC — только первого фрейма;
                        для полной проверки добавьте --repair)
  -v, --verbose        Подробный вывод (прогресс конвертации)
  -f, --force          Перезаписать существующий выходной файл
      --repair         Проверять syncword и CRC1/CRC2 каждого фрейма;
                       повреждённые заменять на «тихий» AC3-шаблон
                       того же размера; если шаблона нет — фрейм
                       отбрасывается с ресинхронизацией.
                       В режиме --info выполняет полную CRC-проверку
                       без записи выходного файла.
      --lang <code>    Язык вывода: en (английский) или ru (русский).
                       По умолчанию — автоопределение из локали системы.
  -h, --help           Показать эту справку и выйти
      --version        Показать версию и выйти
      --selftest[=<s>] Прогнать self-test. Необязательный фильтр
                   по имени задаётся ТОЛЬКО через '=': --selftest=<s>
                   (форма с пробелом отклоняется)

Режим кодирования (--encode):
  --encode             Кодировать WAV/PCM в AC-3 elementary stream
  --bitrate <kbps>     CBR-битрейт (32..640, стандартные AC-3;
                       0 = авто по числу каналов)
  --vbr                VBR (несовместим с --bitrate)
  --quality <0..1023>  Целевое качество VBR (по умолчанию 240)
  --drc-profile <p>    DRC-профиль:
                       none (по умолчанию), film-light, film-standard,
                       music-light, music-standard, speech
  --channels <N>       Ожидаемое число каналов (1..6); проверяет
                       заголовок входа (не переопределяет)
  --dc-filter          Включить DC high-pass фильтр
  --bw-filter          Включить bandwidth low-pass фильтр
--bw-filter-fir <N>  Линейно-фазный FIR, 3..4096 отводов
(0 = выключено; включает --bw-filter)
--bw-filter-order <1|2>  Порядок Butterworth (по умолчанию 2;
                     1 — более пологий спад)
--bw-filter-df <1|2>     Форма реализации биквада (по умолчанию 2;
                         1 — DF-I, меньше чувствительность к округлению;
                         игнорируется с --bw-filter-fir)
  --lfe-filter         Включить LFE low-pass фильтр
  --block-switching    Включить адаптивное переключение блоков
  --threads <N>        Потоки кодировщика (0 = авто, 1..32)
    --bwcode <N>         Код полосы: -1 адаптивный (по умолчанию),
                         -2 переменный по фреймам, 0..60 фиксированный
    --min-bwcode <N>     Минимальный код полосы (требует --bwcode -2)
    --max-bwcode <N>     Максимальный код полосы (требует --bwcode -2)
    --bitalloc-fast      Быстрое, менее точное распределение бит
    --expstr-fast        Фиксированная стратегия экспонент (быстрее)
--expstr-best        Максимально точные экспоненты (все блоки D15;
                     несовместим с --expstr-fast)
    --no-rematrixing     Отключить стерео-рематриксинг
    --dialnorm <N>       Код нормализации диалога 1..31 (по умолчанию 31)
    --dsurmod <N>        Режим Dolby Surround для стерео 0..3 (по умолчанию 0)
    --no-simd            Отключить runtime SIMD dispatch
    --raw-format <fmt>   Формат сырого PCM: u8, s16le (по умолчанию),
                         s16be, s20le, s20be, s24le, s24be, s32le,
                         s32be, f32le, f32be, f64le, f64be
                         (s20/s24 = упакованные 3 байта на сэмпл, как в WAV)

--raw-channels <N>   Число каналов в сыром PCM (по умолчанию 2)
  --raw-rate <Hz>      Частота дискретизации сырого PCM:
                       32000, 44100, 48000 (по умолчанию 48000)
  --raw-order <o>      Порядок каналов сырого PCM: wav (по умолчанию), mpeg

  В режиме --encode --from/--to (оба или ни одного)
  перепаковывают свежезакодированный AC-3 под целевую
  частоту кадров (encode + convert). '-' вместо
  <input.wav> — читать WAV/PCM из stdin.

  --skip-ms <N>        Начать кодирование с этой позиции PCM (миллисекунды)
  --limit-ms <N>       Закодировать не более указанного числа миллисекунд PCM
  --hum-filter <Hz>    Режекторный фильтр 20..500 Гц; 0 = выключен
--hum-width <Hz>     Ширина режектора -3 дБ, 2..1000 Гц (0 = 8 Гц;
                     требует --hum-filter)
  --bsmod <0..7>       Bit stream mode (по умолчанию 0)
  --cmixlev <0..3>     Уровень подмешивания центра
  --surmixlev <0..3>   Уровень подмешивания тыла
  --dmixmod <0..3>     Предпочитаемый режим даунмикса (включает xbsi1)
  --ltrt-cmixlev <0..7>, --ltrt-smixlev <0..7>   Уровни LtRt
  --loro-cmixlev <0..7>, --loro-smixlev <0..7>   Уровни LoRo
  --dsurexmod <0..3>   Режим Dolby Surround EX (включает xbsi2)
  --dheadphonmod <0..3> Режим Dolby Headphone (включает xbsi2)
  --adconvtyp <0..1>   Тип АЦП (включает xbsi2)

  --dialnorm2 <0..31>  Нормализация диалога второй программы
                       dual mono (0 = зеркалит --dialnorm)
  --copyright <0|1>    Флаг copyright (по умолчанию 0)
  --origbs <0|1>       Флаг original bit stream (по умолчанию 1)
  --bsid <6|8>         Версия синтаксиса (6 = alternate;
                       xbsi-флаги тоже переключают 8 -> 6)
Форматы fps:
  25              целое число
  23.976          десятичная дробь
  24000/1001      точная рациональная дробь
  pal, film, ntsc, ntsc-film
                  предустановленные значения

  pal       = 25
  film      = 24
  ntsc      = 30000/1001 ~= 29.97
  ntsc-film = 24000/1001 ~= 23.976

Логика:
  Коэффициент растяжения равен from/to.
    from > to  — звук удлиняется (фреймы дублируются);
    from < to  — звук укорачивается (фреймы выбрасываются).

  Например, --from pal --to ntsc-film удлинит звук примерно на 4.27%
  чтобы PAL-аудио совпало с NTSC-video.

Примеры:
  AC3Syncer --from pal --to ntsc-film movie_pal.ac3 movie_ntsc.ac3
  AC3Syncer --from 25 --to 24000/1001 in.ac3 out.ac3
  AC3Syncer --info movie.ac3
  AC3Syncer --lang en --help
  AC3Syncer -v -f --from ntsc-film --to pal in.ac3 out.ac3

Выход:
  0 — успех
  1 — ошибка во время выполнения (файл не найден, не AC3 и т.п.)
  2 — ошибка в аргументах командной строки
)HELP",

    // --- CLI errors ---
    "неизвестная опция: {}",
    "отсутствует значение для {}",
    "некорректное значение --from: {}",
    "некорректное значение --to: {}",
    "некорректный --frame-size: {}",
    "опция {} не принимает значение",
"фильтр --selftest задаётся через '=': --selftest=<фильтр>",
"--from/--to нельзя использовать вместе с --info",
    "предупреждение: полный CRC-скан остановлен на фрейме {}; {} байт(а) не просканировано",
    "--info ожидает ровно один входной файл, получено {}",
    "ожидались <input.ac3> и <output.ac3>, получено {} позиционных аргументов",
    "требуется --from",
    "требуется --to",
    "некорректное значение --lang: {} (ожидается 'en' или 'ru')",

    // --- info ---
    "Файл:         {}",
    "Размер фрейма: {} байт",
    "Фреймов:      {}",
    "Частота:      {} Гц",
    "Битрейт:      {} kbps",
    "Каналов:      {}",
    "Длительность: {:.3f} с",
    "CRC:          {}",
    "корректен",
    "некорректен",

    // --- result ---
    "входных фреймов:  {}",
    "выходных фреймов: {}",
    "пропущено:        {}",
    "заменено тишиной: {}",
    "длительность вх:  {:.3f} с",
    "длительность вых: {:.3f} с",
    "коэффициент:      {:.6f}",

    // --- main ---
    "ошибка: {}",
    "попробуйте 'AC3Syncer --help'",
    "фатальная ошибка: {}",
    "внутренняя ошибка — отсутствуют --from/--to после успешного разбора",

    // --- converter warnings ---
    "предупреждение: пропущено {} ведущих байт(а) перед первым AC3 syncword",
    "предупреждение: --frame-size {} переопределяет значение из AC3-заголовка {}",
    "предупреждение: размер фрейма из AC3-заголовка ({}) не совпадает с расстоянием между синхрословами ({}); файл может быть повреждён",
    "предупреждение: в '{}' нет валидного AC3 sync-заголовка, используется --frame-size {}",
    "предупреждение: размер файла {} не кратен размеру фрейма {}; {} завершающих байт(а) будут проигнорированы",
    "предупреждение: --from == --to, выходной файл будет побайтовой копией",
    "предупреждение: нет шаблона тишины для {} Гц / {} kbps / {} канал(ов); повреждённые фреймы будут пропущены",
    "  фрейм {}: потерян sync",
    "  фрейм {}: несовпадение CRC",
    "  {}/{} фреймов ({} записано)",
    "частота кадров: {} -> {}",
    "язык:         {}",

    // --- converter errors ---
    "не удаётся открыть входной файл: {}",
    "не удаётся создать выходной файл: {}",
    "входной файл не существует: {}",
    "входной путь не является обычным файлом: {}",
    "не удаётся получить размер '{}': {}",
    "входной файл слишком мал для AC3: {}",
    "входной файл слишком мал, чтобы содержать AC3-заголовок",
    "входной файл не начинается с валидного AC3 sync-фрейма: {}",
    "некорректный размер фрейма: {}",
    "во входном файле нет полных AC3-фреймов",
    "не удаётся перейти к первому AC3 syncword по смещению {}",
    "выходной путь — каталог: {}",
    "выходной файл уже существует (используйте --force): {}",
    "входной и выходной пути указывают на один файл: {}",
    "не удаётся сравнить входной/выходной пути: {}",
    "ошибка ввода-вывода на фрейме {}",
    "ошибка записи на фрейме {}",
    "ошибка записи при сбросе выходного буфера",
    "некорректный --from framerate",
    "некорректный --to framerate",
    "коэффициент частоты кадров переполняет int64_t",
    "некорректный коэффициент частоты кадров",
    "коэффициент частоты кадров слишком велик для аккумулятора (переполнение int64_t)",
    "ошибка выделения памяти: {}",
    "не удаётся переименовать временный файл в '{}': {}",
    "предупреждение: --frame-size {} для потока 44.1 кГц; размеры фреймов чередуются, возможна рассинхронизация",
    "  фрейм {}: некорректный AC-3 заголовок",
    "Фреймов:      ~{} (оценка; размер фрейма принят постоянным)",
    "частота кадров: {:.6f} -> {:.6f}",
    "не удаётся прочитать входной файл '{}'",
    // --- encode mode ---
    "--encode ожидает <input.wav> и <output.ac3>, получено {} позиционных аргументов",
    "--encode нельзя использовать вместе с --repair или --frame-size",
    "некорректный --bitrate: {}",
    "некорректный --quality: {} (ожидается 0..1023)",
    "некорректный --drc-profile: {}",
    "некорректный --threads: {} (ожидается 0..32)",
    "некорректный --raw-rate: {} (ожидается 32000, 44100 или 48000)",
    "некорректный --channels: {} (ожидается 1..6)",
    "некорректный --raw-order: {} (ожидается 'wav' или 'mpeg')",
    "--encode нельзя использовать вместе с --info",
    "флаги кодирования ({}) требуют --encode",
    "--vbr несовместим с --bitrate",
    "--quality требует --vbr",
    "некорректный --raw-format: {} (ожидается u8, s16le/be, s20le/be, s24le/be, s32le/be, f32le/be, f64le/be)",
    "не удаётся прочитать входной файл для кодирования: {}",
    "неподдерживаемое число каналов для AC-3: {}",
    "ошибка инициализации кодировщика libaften",
    "ошибка чтения PCM-сэмплов",
    "ошибка кодирования фрейма libaften",
    "ошибка перестановки каналов",
    "неизвестный DRC-профиль: {}",
    "  закодировано {} фрейм(ов)",
    "закодировано фреймов: {}",
    "длительность:  {:.3f} с",
    "битрейт:       {} kbps",
    // --- full-scan CRC (--info --repair) ---
    "CRC:          {}/{} корректных ({} с ошибкой)",
    "предупреждение: запрошена полная CRC-проверка, но AC-3 заголовок отсутствует; проверяется только первый фрейм",
    "некорректный AC-3 заголовок на фрейме {} (используйте --repair для пропуска)",
    "неподдерживаемая частота дискретизации для AC-3: {} Гц (ожидается 32000, 44100 или 48000)",
    "CRC:          {} фрейм(ов) не удалось проверить",
    "CRC-скан:     {} ресинхронизаций",
    "потеряно при ресинхронизации: {}",
    "предупреждение: --frame-size {} не является допустимым размером AC-3 фрейма для {} Гц",
    "self-test: ok",
    "self-test: ПРОВАЛ",
    "некорректный --bwcode: {} (ожидается -2, -1 или 0..60)",
    "некорректный --min-bwcode/--max-bwcode: {} (ожидается 0..60, min <= max)",
    "--min-bwcode/--max-bwcode требуют --bwcode -2",
    "некорректный --dialnorm: {} (ожидается 1..31)",
    "некорректный --dsurmod: {} (ожидается 0..3)",
"потерян AC-3 sync на фрейме {} (используйте --repair для ресинхронизации)",
"во входе {} канал(ов), но запрошено --channels {}",
"--lfe-filter требует LFE-канал; во входе его нет",
"--dsurmod требует стерео 2/0 (acmod = 2)",
"не удаётся выполнить seek во входном PCM: поток не поддерживает позиционирование",
"--bwcode -2 (переменная полоса) несовместим с --vbr",
"--bw-filter несовместим с --bwcode -2",
"некорректное значение {}: {} (ожидается {}..{})",
"некорректное значение {}: {} (ожидается 0..2147483647 миллисекунд)",
"некорректный --hum-filter: {} (ожидается 0 или 20..500 Гц)",
"не удаётся создать резервную копию '{}': {}",
"; резервная копия сохранена в '{}': {}",
"предупреждение: {} завершающих байт(а) после последнего полного AC-3 фрейма проигнорированы",
"предупреждение: обнаружен переменный размер AC-3 фрейма; используется покадровое окадрирование",
"Фреймов:      ~{} (оценка; переменный размер фрейма)",
"  позиция PCM: {} мс",
// --- формат и возможности сборщика ---
"Поток:        bsid {}, bsmod {}, acmod {}, LFE {}",
"Хвост:        {} байт(а) после последнего полного фрейма",
"libaften SIMD: {}",
    // --- режим точности экспонент, наблюдаемость статуса ---
    "--expstr-fast и --expstr-best взаимоисключающи",
    "  фрейм {}: качество {}, bwcode {}",
    "предупреждение: не удалось удалить резервную копию '{}': {}",
// --- метаданные, VBR-диагностика, линейно-фазный FIR ---
"Битрейт:      {} kbps (первый фрейм; переменный битрейт)",
"Диалогнорм:   {}",
"  {}/~{} фреймов ({} записано)",
"некорректный --bw-filter-fir: {} (ожидается 0 или 3..4096 отводов)",
"поток:        {} Гц, {} канал(ов)",
    "  CRC-скан: {} фреймов ({} с ошибкой)",
    "DRC:          {} (первый фрейм)",
    "есть",
    "нет",
    "некорректный --bw-filter-order: {} (ожидается 1 или 2)",
"stdout не поддерживается как выход; '-' только вход",
"некорректный --hum-width: {} (0 или 2..1000 Гц)",
"--hum-width требует --hum-filter",
"предупреждение: конфигурация потока меняется на фрейме {} ({} Гц, {} канал(ов)); "
"длительность считается по первому кадру",
"--force нельзя использовать вместе с --info",
"не удалось подобрать уникальное имя временного файла рядом с '{}'",
"некорректный --bsid: {} (ожидается 6 или 8)",
    "некорректный --bw-filter-df: {} (ожидается 1 или 2)",
    "--bw-filter-df несовместим с --bw-filter-fir",
    "предупреждение: bsid источника {} не 6 и не 8; тишина пишется как bsid 8",
"предупреждение: не удалось удалить временный файл '{}': {}",
"--frame-size нельзя использовать вместе с --encode",
"  фрейм {}: усечённое тело ({} из {} байт), заменён тишиной",
"подсказка: --info --repair выполнит полную CRC-проверку и VBR-скан всего файла",
};

// std::to_array выводит размер из инициализатора, поэтому пропущенная
// строка становится ошибкой компиляции, а не пустым string_view.
constexpr auto kEn = std::to_array(kEnData);
constexpr auto kRu = std::to_array(kRuData);
using Cat = decltype(kEn);

static_assert(kEn.size() == kMsgCount, "EN catalog size mismatch");
static_assert(kRu.size() == kMsgCount, "RU catalog size mismatch");

constexpr std::array<const Cat*, 2> kCatalog = {{ &kEn, &kRu }};

// Отрезает локальный суффикс (_RU, .UTF-8, @euro, -US) от кода языка.
[[nodiscard]] std::string_view
strip_locale_suffix(std::string_view s) noexcept
{
    if (auto p = s.find_first_of("._@-"); p != std::string_view::npos)
        return s.substr(0, p);
    return s;
}

}  // namespace

Lang detect_system_lang() noexcept {
    auto parse_env = [](const char* v) -> std::optional<Lang> {
        if (!v || !*v) return std::nullopt;
        std::string_view s{v};
        s = strip_locale_suffix(s);
        if (s == "ru") return Lang::Ru;
        if (s == "en") return Lang::En;
        return std::nullopt;
    };

    if (auto l = parse_env(std::getenv("LC_ALL")))      return *l;
    if (auto l = parse_env(std::getenv("LC_MESSAGES"))) return *l;
    if (auto l = parse_env(std::getenv("LANG")))        return *l;

#ifdef _WIN32
    using GetUILangFn = LANGID (WINAPI*)();
    if (HMODULE k32 = ::GetModuleHandleW(L"kernel32.dll")) {
        auto fn = reinterpret_cast<GetUILangFn>(
            // Промежуточный каст через void(*)() — документированный
            // способ подавить -Wcast-function-type без pragma-хаков.
            reinterpret_cast<void (*)()>(
                ::GetProcAddress(k32, "GetUserDefaultUILanguage")));
        if (fn) {
            LANGID id = fn();
            if (PRIMARYLANGID(id) == LANG_RUSSIAN) return Lang::Ru;
            return Lang::En;
        }
    }
#endif
    return Lang::En;
}

std::optional<Lang> parse_lang(std::string_view s) noexcept {
    std::string_view t = strip_locale_suffix(s);
if (ascii_iequals(t, "en")) return Lang::En;
if (ascii_iequals(t, "ru")) return Lang::Ru;
    return std::nullopt;
}

std::string_view lang_code(Lang l) noexcept {
    return (l == Lang::Ru) ? std::string_view{"ru"} : std::string_view{"en"};
}

void set_lang(Lang l) noexcept { g_lang = l; }
Lang current_lang() noexcept   { return g_lang; }

std::string_view tr(Msg m) noexcept {
    const auto idx  = static_cast<std::size_t>(m);
    const auto lang = static_cast<std::size_t>(g_lang);
    if (idx >= kMsgCount) return {};
    return (*kCatalog[lang])[idx];
}

namespace {

// Извлекает форматные спецификаторы плейсхолдеров (часть после ':')
// из format-строки. Экранированные "{{" и "}}" пропускаются.
// Возвращает вектор спецификаторов в порядке появления; пустая
// строка означает "{}" без спецификатора.

// Множество CLI-токенов ("--from", "--repair", ...) в строке. Сообщение,
// содержащее ровно один такой токен, обязано содержать его и в другом
// языке: это ловит сдвиг каталога на строку, который проверка числа и
// типов плейсхолдеров не видит.
[[nodiscard]] std::vector<std::string_view>
extract_cli_tokens(std::string_view s)
{
    std::vector<std::string_view> out;
    for (std::size_t i = 0; i + 2 < s.size(); ++i) {
        if (s[i] != '-' || s[i + 1] != '-') continue;
        std::size_t j = i + 2;
        while (j < s.size()
               && ((s[j] >= 'a' && s[j] <= 'z')
                   || (s[j] >= '0' && s[j] <= '9') || s[j] == '-'))
            ++j;
        if (j == i + 2) continue;
        const auto tok = s.substr(i, j - i);
        if (std::find(out.begin(), out.end(), tok) == out.end())
            out.push_back(tok);
        i = j - 1;
    }
    return out;
}

// Validation-only scanner: returns full format specs and may allocate.
// count_format_placeholders() (i18n.hpp) is the noexcept, allocation-
// free hot-path arity check; the two intentionally differ in contract.
[[nodiscard]] std::vector<std::string>
extract_format_specs(std::string_view s)
{
    std::vector<std::string> specs;
    for (std::size_t i = 0; i + 1 < s.size(); ) {
        if (s[i] == '{' && s[i + 1] == '{') { i += 2; continue; }
        if (s[i] == '}' && s[i + 1] == '}') { i += 2; continue; }
        if (s[i] == '{') {
            const auto close = s.find('}', i + 1);
            if (close == std::string_view::npos)
                break;
            const auto inner = s.substr(i + 1, close - i - 1);
            const auto colon = inner.find(':');
            if (colon == std::string_view::npos)
                specs.emplace_back();
            else
                specs.emplace_back(inner.substr(colon + 1));
            i = close + 1;
            continue;
        }
        ++i;
    }
    return specs;
}

}  // namespace

namespace {
// Ищет несбалансированную фигурную скобку. std::vformat бросает
// format_error на такой строке уже во время вывода, когда сообщение об
// ошибке печатать некому.
[[nodiscard]] bool
braces_balanced(std::string_view s) noexcept
{
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '{' || s[i] == '}') {
            if (i + 1 < s.size() && s[i + 1] == s[i]) { ++i; continue; }
            if (s[i] == '}') return false;
            const auto close = s.find('}', i + 1);
            if (close == std::string_view::npos) return false;
            i = close;
        }
    }
    return true;
}
}  // namespace

void validate_catalogs()
{
    // Order-critical no-placeholder pairs: a catalog shift that swaps
    // these passes the arity and CLI-token checks but inverts meaning.
    // Pin them explicitly until the catalogs are keyed by Msg.
    const auto expect = [](Msg m, std::string_view en, std::string_view ru) {
        const auto i = static_cast<std::size_t>(m);
        if (kEn[i] != en || kRu[i] != ru)
            throw std::runtime_error(
                "i18n semantic sentinel mismatch at message index "
                + std::to_string(i));
    };
    expect(Msg::InfoCrcValid,   "valid",   "корректен");
    expect(Msg::InfoCrcInvalid, "invalid", "некорректен");
    expect(Msg::InfoDrcYes,     "present", "есть");
    expect(Msg::InfoDrcNo,      "absent",  "нет");
    expect(Msg::SelfTestOk,     "self-test: ok",     "self-test: ok");
    expect(Msg::SelfTestFailed, "self-test: FAILED", "self-test: ПРОВАЛ");
    for (std::size_t i = 0; i < kMsgCount; ++i) {
        if (kEn[i].empty() || kRu[i].empty()) {
            throw std::runtime_error(
                "i18n empty message at index " + std::to_string(i));
        }
        if (!braces_balanced(kEn[i]) || !braces_balanced(kRu[i])) {
            throw std::runtime_error(
                "i18n unbalanced format braces at message index "
                + std::to_string(i));
        }

const auto en = extract_format_specs(kEn[i]);
        const auto ru = extract_format_specs(kRu[i]);
        if (en.size() != ru.size()) {
            throw std::runtime_error(
                "i18n placeholder count mismatch at message index "
                + std::to_string(i)
                + ": en=" + std::to_string(en.size())
                + ", ru=" + std::to_string(ru.size()));
        }
        for (std::size_t j = 0; j < en.size(); ++j) {
            if (en[j] != ru[j]) {
                throw std::runtime_error(
                    "i18n format spec mismatch at message index "
                    + std::to_string(i)
                    + ", placeholder " + std::to_string(j)
                    + ": en='{" + en[j] + "}', ru='{"
                    + ru[j] + "}'");
            }
        }

        const auto en_tok = extract_cli_tokens(kEn[i]);
        if (en_tok.size() == 1) {
            const auto ru_tok = extract_cli_tokens(kRu[i]);
            if (std::find(ru_tok.begin(), ru_tok.end(), en_tok[0])
                == ru_tok.end()) {
                throw std::runtime_error(
                    "i18n CLI token mismatch at message index "
                    + std::to_string(i) + ": en='"
                    + std::string(en_tok[0]) + "' absent in ru");
            }
        }

    }
}

}  // namespace ac3syncer::i18n