// Flake++ — i18n.cpp
// Bilingual CLI help. SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/i18n.hpp"
#include "flakepp/core.hpp"
#include "flakepp/presets.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#  include <windows.h>
#endif

namespace flakepp::i18n {

namespace {

// Summary is the first line; detail is everything. help_argument()
// prints the whole block; help_overview() prints only the first line.
struct ArgDoc {
    const char* name;
    const char* short_name;
    const char* category;   // "global"|"encode"|"recompress"|"library"|"split"
    const char* hint;
    const char* en;
    const char* ru;
};

struct CmdDoc {
    const char* name;
    const char* en;
    const char* ru;
};

// ===== CliSpec: single source of truth =====
// Every CLI flag MUST be registered here. This table
// drives both --help output and runtime validation via
// i18n::flag_is_known().  Adding a flag elsewhere without
// registering it here is caught by tests/test_audit_fixes
// (future) and by the debug-build assertion in main.cpp.
// Category values must match a CmdDoc::name for
// `flakepp help <cmd>` to filter correctly; 'global' is
// cross-cutting and shown for every command.
constexpr ArgDoc kArgs[] = {
    {"--help", "-h", "global", "[topic]",
     "Show help; --help=<topic> for one argument or command.\nWithout a topic prints the overview. With a topic prints detailed documentation for that argument or command, for example:\n  flakepp --help=--abr    or    flakepp --help=encode",
     "Показать справку; --help=<тема> для одного аргумента или команды.\nБез темы выводит обзор. С темой выводит подробную справку по указанному аргументу или команде, например:\n  flakepp --help=--abr    или    flakepp --help=encode"},
    {"--lang", "", "global", "<auto|en|ru>",
     "Select interface language.\nAuto selects from the OS UI language (LANG/LC_* on Unix, GetUserDefaultUILanguage on Windows). Overrides detection.",
     "Выбрать язык интерфейса.\nAuto выбирает по языку интерфейса ОС (LANG/LC_* на Unix, GetUserDefaultUILanguage на Windows). Переопределяет автоопределение."},
    {"--help-list", "", "global", "",
     "List every documented command and argument.\nEquivalent to `flakepp help` with no topic, but always prints the index.",
     "Список всех документированных команд и аргументов.\nЭквивалент `flakepp help` без темы; всегда печатает индекс."},
    {"--version", "", "global", "",
     "Print version and exit.\nPrints the project version plus build metadata (compiler, git hash, build timestamp) when available.",
     "Напечатать версию и выйти.\nПечатает версию проекта и метаданные сборки (компилятор, git-хеш, дату сборки), если доступны."},
    {"--json", "", "global", "",
     "Machine-readable output.\nSwitches info/verify/split/library subcommands to a JSON document on stdout.",
     "Машиночитаемый вывод.\nПереключает подкоманды info/verify/split/library на JSON-документ в stdout."},
    {"--config", "", "global", "FILE",
     "Load options from a config file.\nKey=value file with [sections] and # comments. Loaded before argv is parsed; explicit flags override the file.",
     "Загрузить параметры из файла конфигурации.\nФайл key=value с [секциями] и # комментариями. Читается до разбора argv; явные флаги перекрывают файл."},
    {"--exclude", "", "global", "PATTERN",
     "Skip paths matching a glob (repeatable).\nSupports *, ?, **. The pattern matches both the full path and the trailing filename.",
     "Пропустить пути по glob-шаблону (можно повторять).\nПоддерживаются *, ?, **. Шаблон применяется к полному пути и имени файла."},
    {"--no-lock", "", "global", "",
     "Skip the directory lock.\nDisables the DirectoryLock that prevents two flakepp processes from writing into the same output directory.",
     "Не брать блокировку каталога.\nОтключает DirectoryLock, который не даёт двум процессам flakepp писать в один каталог."},
    {"--no-quota-check", "", "global", "",
     "Skip the disk-space pre-check.\nDisables the early-abort safeguard used by split and recursive batch modes.",
     "Пропустить проверку места на диске.\nОтключает раннюю проверку в split и рекурсивных batch-режимах."},
    {"--journal", "", "global", "",
     "Enable the undo journal.\nEvery created/modified/deleted file is recorded; a failed batch is rolled back on exit unless committed.",
     "Включить журнал отмены.\nКаждый созданный/изменённый/удалённый файл записывается; неудачный batch откатывается при выходе."},
    {"--quiet", "-q", "global", "",
     "Suppress progress output.\nErrors still go to stderr; only informational messages are silenced.",
     "Подавить вывод прогресса.\nОшибки по-прежнему идут в stderr; подавляются только информационные сообщения."},
    {"--jobs", "-j", "global", "N",
     "Number of worker threads (0 = auto).\nSets flakepp::set_global_threads(N); values above logical cores are clamped by the ThreadPool.",
     "Число рабочих потоков (0 = авто).\nВызывает flakepp::set_global_threads(N); значения больше числа логических ядер ограничиваются ThreadPool."},
    {"--force", "-f", "global", "",
     "Overwrite existing output files.\nWithout this flag, writing onto an existing file aborts before any bytes are written.",
     "Перезаписывать существующие файлы.\nБез этого флага запись поверх существующего файла завершается ошибкой до записи."},
    {"--verify", "-v", "global", "",
     "Verify after writing.\nencode/split decode the result and compare its audio MD5 to STREAMINFO; recompress verifies both input and output.",
     "Проверить после записи.\nencode/split декодируют результат и сверяют аудио-MD5 со STREAMINFO; recompress проверяет и вход, и выход."},
    {"--dry-run", "", "global", "",
     "Print planned actions without writing.\nSubcommands print the plan and exit 0 before creating or modifying any file.",
     "Печатать план без записи.\nПодкоманды печатают план и выходят с кодом 0 до создания или изменения файлов."},
    {"--effort", "-e", "encode", "<0..12>",
     "Compression effort 0..12.\n0..3 orders <=4, 4..6 <=8, 7..9 <=12, 10..12 up to 16 on 16-bit input. Output stays bit-exact at every level.",
     "Усилие сжатия 0..12.\n0..3 порядок <=4, 4..6 <=8, 7..9 <=12, 10..12 до 16 для 16-битного входа. Выход побитово точен."},
    {"--block-size", "-b", "encode", "<N|auto>",
     "Block size in samples, or 'auto'.\nN must be 16..65535 per RFC 9639. 'auto' derives ~30 ms from the sample rate, clamped to 256..8192.",
     "Размер блока в сэмплах или 'auto'.\nN: 16..65535 по RFC 9639. 'auto' даёт ~30 мс от частоты дискретизации, 256..8192."},
    {"--output", "-o",
     "encode|recompress|split|decode|meta|ogg|apply-correction",
     "FILE|DIR",
     "Output file, or output directory for split.\nEither -o PATH or the second positional argument; both at once is an error.",
     "Выходной файл или каталог для split.\nЛибо -o PATH, либо второй позиционный аргумент; оба сразу — ошибка."},
    {"--variable-block", "", "encode", "",
     "Enable variable block size.\nRuns the DP partitioner; neighbouring blocks may be merged if that saves bytes. Incompatible with --ogg.",
     "Включить переменный размер блока.\nЗапускает DP-партиционер; соседние блоки могут объединяться. Несовместимо с --ogg."},
    {"--vbs-strategy", "", "encode", "<dp|greedy|peakset|gasc|gset|chunk>",
     "Variable-block strategy.\ndp = optimal grid DP (default), greedy = fixed-size chunks, peakset/gasc/gset/chunk = flaccid-inspired alternatives.",
     "Стратегия переменного блока.\ndp = оптимальный DP (по умолчанию), greedy = фиксированные куски, peakset/gasc/gset/chunk = альтернативы в духе flaccid."},
    {"--vbs-merge", "", "encode", "<N>",
     "Post-merge pass; stop when a pass saves < N bytes. 0 disables.",
     "Пост-слияние; остановиться, когда проход экономит < N байт. 0 отключает."},
    {"--vbs-tweak", "", "encode", "<N>",
     "Boundary-tweak pass; shift while saving >= N bytes.",
     "Проход tweak; сдвигать границы, пока экономия >= N байт."},
    {"--lookahead", "", "encode", "<N>",
     "SRLA-inspired lookahead in gasc/gset. Peeks N blocks ahead when choosing a block size.",
     "Заглядывание вперёд SRLA в gasc/gset. Смотрит на N блоков вперёд при выборе размера."},
    {"--peakset-window", "", "encode", "<M>",
     "Max analysis window, in millions of samples. Caps peakset DP memory.",
     "Максимальное окно анализа в миллионах сэмплов. Ограничивает память peakset DP."},
    {"--queue-size", "", "encode", "<N>",
     "Bounded output-frame queue; 0 = unlimited. Lower = less peak memory, higher = fewer stalls.",
     "Ограниченная очередь выходных кадров; 0 = без ограничения. Меньше — меньше пиковой памяти; больше — меньше пауз."},
    {"--ogg", "", "encode", "",
     "Write Ogg-FLAC instead of native FLAC. RFC 5334 mapping; each frame is one packet (may span pages).",
     "Писать Ogg-FLAC вместо native FLAC. Отображение по RFC 5334; каждый кадр — один пакет (может занимать несколько страниц)."},
    {"--tag", "", "encode|meta", "K=V",
     "Add a Vorbis Comment (repeatable). Values are NFC-normalised; duplicate keys replace earlier entries.",
     "Добавить Vorbis Comment (можно повторять). Значения NFC-нормализуются; дубли заменяют предыдущие."},
    {"--picture", "", "encode", "FILE",
     "Attach cover art (repeatable). MIME type inferred from the extension.",
     "Прикрепить обложку (можно повторять). MIME-тип определяется по расширению."},
    {"--cuesheet", "", "encode", "FILE",
     "Attach a CUESHEET block. The file is embedded verbatim.",
     "Прикрепить блок CUESHEET. Файл встраивается как есть."},
    {"--stereo", "", "encode", "<auto|independent|left-side|right-side|mid-side>",
     "Stereo mode. auto evaluates all four with full LPC (or the cheap covariance prefilter with --loose-stereo).",
     "Стереорежим. auto оценивает все четыре полным LPC (или дешёвым ковариационным префильтром с --loose-stereo)."},
    {"--loose-stereo", "", "encode", "",
     "Fast stereo-mode decision via entropy proxies instead of full LPC.",
     "Быстрый выбор стереорежима через энтропийные прокси вместо полного LPC."},
    {"--windows", "", "encode", "",
     "Try Tukey50 and Hann windows in LPC. ~3x slower search; typically +-0.1% compression.",
     "Пробовать окна Tukey50 и Hann в LPC. Поиск ~3x медленнее; обычно +-0.1% сжатия."},
    {"--lpc-window", "", "encode", "<none|tukey50|hann|sin|all>",
     "Try a specific apodization window in the LPC autocorrelation.\nAdds one candidate to None; use --windows to try the classical two.\nall = same as --windows. sin is a sine-tapered window (adapted from\nALA, aikiriao/ALA, GPLv3+).",
     "Применить конкретное окно в LPC-автокорреляции. Добавляет\nодин кандидат к None; --windows пробует два классических. all =\n--windows. sin — синусоидальное окно (адаптировано из ALA, GPLv3+)."},

    {"--profile", "", "encode", "<name>",
     "Compression profile. Names: ultrafast, superfast, fast, quick, normal, high, veryhigh, best, insane, paranoid (alias max). Sets compression_level plus the full LPC/partition/VBS configuration. See --list-presets. An explicit -e after --profile overrides only the level.",
     "Профиль сжатия. Имена: ultrafast, superfast, fast, quick, normal, high, veryhigh, best, insane, paranoid (алиас max). Задаёт compression_level и полную конфигурацию LPC/партиционирования/VBS. См. --list-presets. Явный -e после --profile перекрывает только уровень."},
    {"--recursive", "-r", "encode|recompress", "DIR",
     "Recurse into *.wav under the input directory. Requires -o DIR; file-level parallelism from -j N.",
     "Рекурсивно обрабатывать *.wav во входном каталоге. Требует -o DIR; параллелизм файлов из -j N."},
    {"--abr", "", "encode", "",
     "Adaptive effort: hit a time budget. Adjusts LPC order/candidates after calibration. Bit-exact. Without --abr-target, defaults to 2 s per million samples.",
     "Адаптивное усилие: уложиться в бюджет. Подстраивает порядок/кандидатов LPC после калибровки. Побитово точен. Без --abr-target = 2 с на миллион сэмплов."},
    {"--abr-target", "", "encode", "<S>",
     "Target seconds per million input samples. Implies --abr.",
     "Цель: секунд на миллион входных сэмплов. Подразумевает --abr."},
    {"--joint-partitions", "", "encode", "",
     "Shared partition order across stereo channels. Can only increase file size; enable only when decoder simplicity matters.",
     "Общий порядок партиционирования для стереоканалов. Может только увеличить файл; включайте, если важна простота декодера."},
    {"--lossy", "", "encode", "[N]",
     "Enable lossy preprocessing (quality 0..10). Use --lossy-profile for named presets. Default: bit-exact lossless.",
     "Включить lossy-препроцессинг (качество 0..10). Используйте --lossy-profile для именованных пресетов. По умолчанию: побитово точно."},
    {"--lossy-profile", "", "encode", "<name>",
     "Named lossy preset: voice, speech, music-low, music, music-high, transparent, near-lossless. Implies --lossy. See --list-presets.",
     "Именованный lossy-пресет: voice, speech, music-low, music, music-high, transparent, near-lossless. Подразумевает --lossy."},
    {"--list-presets", "", "global", "",
     "List every lossless and lossy preset with a one-line description.\nAdd --verbose for full config dumps.",
     "Список всех lossless- и lossy-пресетов с кратким описанием.\nС --verbose — полный дамп конфигов."},
    {"--lossy-mode", "", "encode", "<auto|fixed|white>",
     "auto = adaptive k per block, fixed = constant --lossy-bits, white = fixed + no noise shaping.",
     "auto = адаптивный k на блок, fixed = постоянный --lossy-bits, white = fixed + без noise shaping."},
    {"--lossy-bits", "", "encode", "<N>",
     "Bits to zero in fixed mode. Effective bps becomes bits_per_sample - N.",
     "Сколько бит обнулять в fixed-режиме. Эффективная битность = bits_per_sample - N."},
    {"--no-noise-shaping", "", "encode", "",
     "Disable adaptive noise shaping (default = enabled in lossy).",
     "Отключить адаптивный noise shaping (по умолчанию включён в lossy)."},
    {"--parcor", "", "encode", "",
     "PARCOR coefficient quantization (IEEE 1857.2-inspired arcsin transform). Harmless for the lossless path.",
     "PARCOR-квантование коэффициентов (arcsin-преобразование в духе IEEE 1857.2). Безвредно для lossless."},
    {"--psychoacoustic", "", "encode", "",
     "dcaenc-inspired SMR safety cap for lossy. Reduces k only, never increases.",
     "SMR-ограничитель в духе dcaenc для lossy. Только уменьшает k."},
    {"--mdct-psycho", "", "encode", "",
     "libhca-inspired MDCT-based PSD for the psychoacoustic "
     "cap. Replaces the LPC-based PSD with real MDCT bins "
     "(256-bin resolution instead of 24 Bark bands).",
     "MDCT-based PSD в духе libhca для psychoacoustic-"
     "ограничителя. Заменяет LPC-PSD реальными MDCT-бинами."},
    {"--mdct-vad", "", "encode", "",
     "libhca-inspired MDCT-based VAD features (opt-in; only "
     "takes effect with --vad-gate=true).",
     "MDCT-фичи VAD в духе libhca (opt-in; только при "
     "--vad-gate=true)."},
    {"--multiscale-psycho", "", "encode", "",
     "EnCodec-inspired multi-scale psychoacoustic cap. Only "
     "takes effect with --psychoacoustic=true.",
     "Многоуровневый psychoacoustic-ограничитель в духе "
     "EnCodec. Только при --psychoacoustic=true."},
    {"--banded-lsb", "", "encode", "",
     "LayaCodec-inspired 3-band LSB allocation (opt-in). "
     "Reduces k on high-frequency-rich content.",
     "3-полосное распределение LSB в духе LayaCodec."},
    {"--multiscale", "", "encode", "",
     "L3AC-inspired multi-scale temporal analysis. Splits "
     "blocks at detected change points when that reduces "
     "total bits. Off by default.",
     "Многоуровневый временной анализ в духе L3AC. Разбивает "
     "блоки в точках смены статистики. По умолчанию выкл."},
    {"--hybrid-target-bytes", "", "encode", "<N>",
    "Per-block lossless fallback target for the hybrid sidecar (bytes). 0 = disabled.",
    "Порог байт на блок для lossless-отката hybrid-коррекции. 0 = выкл."},
    {"--with-correction", "", "encode", "PATH",
     "Hybrid: write a lossless correction sidecar. Implies --lossy.",
     "Hybrid: записать lossless-коррекцию рядом. Подразумевает --lossy."},
    {"--a-weighting", "", "encode", "",
     "A-weighting adjustment for lossy: +-1 to k based on spectral brightness.",
     "A-взвешивание для lossy: +-1 к k по спектральной яркости."},
    {"--a-weight-strength", "", "encode", "<0..1>",
     "Strength of the A-weighting adjustment. 0 = off, 1 = full.",
     "Сила A-взвешивания. 0 = выкл, 1 = полная."},
    {"--spectral-weighting", "", "encode", "",
     "LHDC V5-inspired spectral weighting for lossy (centroid-based).",
     "Спектральное взвешивание в духе LHDC V5 для lossy (по центроиду)."},
    {"--spectral-strength", "", "encode", "<0..1>",
     "Strength of the spectral weighting adjustment.",
     "Сила спектральной поправки."},
    {"--rice-estimator", "", "encode", "<skewed|histogram|fast|adaptive|recursive>",
     "Rice parameter estimator. skewed (default) = histogram + third-moment; fast = mean-based; adaptive = stateful running mean; recursive = SRLA-style.",
     "Оценщик параметра Райса. skewed (по умолчанию) = гистограмма + третий момент; fast = по среднему; adaptive = бегущее среднее; recursive = стиль SRLA."},
    {"--lossy-exhaustive-k", "", "encode", "",
     "Exact-noise k validation for lossy (SSDPCM-inspired). Steps k down at most two levels.",
     "Точная проверка k по шуму для lossy (в духе SSDPCM). Снижает k не более чем на два уровня."},
    {"--vad-gate", "", "encode", "",
     "X-Codec-inspired VAD gate for lossy. Classifies each block as silence, speech, or music, and adjusts the LSB-zeroing depth accordingly: silence +3, speech -1, music unchanged. Off by default.",
     "VAD-гейт в духе X-Codec для lossy. Классифицирует каждый блок как тишину, речь или музыку и подстраивает глубину обнуления LSB: тишина +3, речь -1, музыка без изменений. По умолчанию выключено."},
    {"--lossy-target-ratio", "", "encode", "<0..1>",
     "Target output/input ratio. Overrides --lossy-quality via a heuristic.",
     "Целевое отношение выход/вход. Перекрывает --lossy-quality через эвристику."},
    {"--stochastic-lpc", "", "encode", "",
     "QAT-inspired stochastic coefficient quantization (+-0.25 LSB jitter before rounding).",
     "Стохастическое квантование коэффициентов в духе QAT (джиттер +-0.25 LSB)."},
    {"--stream", "", "encode", "",
     "Use the streaming encoder. O(block_size) peak memory; fixed block size only; no SEEKTABLE.",
     "Потоковый энкодер. Пиковая память O(block_size); только фиксированный блок; без SEEKTABLE."},
    {"--in-place", "", "recompress", "",
     "Replace the input atomically. Temp file + fsync + rename; refuses to rewrite symlinks.",
     "Атомарно заменить вход. Temp + fsync + rename; отказывается перезаписывать симлинки."},
    {"--no-reuse", "", "recompress", "",
     "Do not reuse existing frames. By default, keeps whichever frame is smaller.",
     "Не переиспользовать существующие кадры. По умолчанию оставляет меньший кадр."},
    {"--drop-metadata", "", "recompress", "",
     "Do not preserve tags and pictures. Only STREAMINFO survives.",
     "Не сохранять теги и обложки. Остаётся только STREAMINFO."},
    {"--tag-compression", "", "recompress", "",
     "Add COMPRESSION=<effort> tag after success (atomic replace).",
     "Добавить тег COMPRESSION=<effort> после успеха (атомарная замена)."},
    {"--aucdtect", "", "library", "",
     "Run auCDtect on each file via process::run (no shell). Requires auCDtect on PATH.",
     "Запустить auCDtect через process::run (без оболочки). Требует auCDtect в PATH."},
    {"--aucdtect-spectrogram", "", "library", "",
     "Run auCDtect with --spectrogram.",
     "Запустить auCDtect с --spectrogram."},
    {"--prune", "", "library", "",
     "Drop non-essential metadata blocks. Keeps only STREAMINFO and SEEKTABLE.",
     "Удалить необязательные блоки. Оставляет только STREAMINFO и SEEKTABLE."},
    {"--cue", "", "split", "FILE",
     "CUE sheet describing track layout. MM:SS:FF at 75 fps.",
     "CUE-лист с раскладкой треков. MM:SS:FF при 75 fps."},
    {"--template", "", "split", "PATTERN",
     "Filename template. Placeholders: {n}, {n:02d}, {i}, {title}, {artist}, {album}, {genre}, {date}. Default: {n:02d} - {title}.flac",
     "Шаблон имени файла. Подстановки: {n}, {n:02d}, {i}, {title}, {artist}, {album}, {genre}, {date}. По умолчанию: {n:02d} - {title}.flac"},
    {"--overwrite", "", "split", "<skip|overwrite|fail>",
     "skip = leave existing file, overwrite = replace, fail = abort the split.",
     "skip = оставить, overwrite = заменить, fail = прервать split."},
    {"--delete-source", "", "split", "",
     "Remove the input image after splitting (only if every track was written).",
     "Удалить входной образ после разбиения (только если все треки записаны)."},
    {"--prepend-pregap", "", "split", "",
     "Include INDEX 00 pregap in the track. Adjacent tracks never overlap.",
     "Включить INDEX 00 pregap в трек. Соседние треки не пересекаются."},
    {"--discard-pregap", "", "split", "",
     "Discard the pregap (default). The track starts at INDEX 01.",
     "Отбросить pregap (по умолчанию). Трек начинается с INDEX 01."},
    {"--verbose", "", "global", "",
     "Verbose output for --list-presets.\nWith --list-presets, prints the full effective EncoderConfig for each preset. Without --list-presets, has no effect.",
     "Подробный вывод для --list-presets.\nС --list-presets печатает полный effective EncoderConfig для каждого пресета. Без --list-presets не действует."},
    {"--dump-config", "", "encode", "",
     "Print the effective EncoderConfig and exit.\nRuns the same config-building code as a real encode (respecting --profile, -e, and all other flags), then prints the resulting fields as key=value lines to stdout and exits 0. Input and output paths are not required.",
     "Напечатать effective EncoderConfig и выйти.\nПроходит тот же путь построения конфига, что и реальное кодирование (с учётом --profile, -e и остальных флагов), печатает поля как key=value в stdout и выходит с кодом 0. Пути входа и выхода не требуются."},
{"--self-test", "", "global", "",
 "Run built-in regression tests and exit.",
 "Запустить встроенные регрессионные тесты и выйти."},
{"--simd", "", "global|simd", "<scalar|sse41|avx2|avx512|neon>",
     "Force a SIMD dispatch level.\nOverrides runtime detection; useful for testing and for working around\na suspected ISA-specific bug. The chosen level is still validated against\nthe CPU; unsupported levels fall back to scalar.",
     "Принудительно задать SIMD-уровень.\nПерекрывает runtime-детекцию; полезно для тестов. Уровень проверяется по CPU."},
    {"--details", "", "global|verify", "",
     "Verbose verify output.\nPrints the failing frame index, stored vs. computed MD5 and (on request)\nthe first mismatched sample.",
     "Подробный вывод verify.\nПечатает номер кадра, MD5 и первый несовпавший сэмпл."},
    {"--action", "", "global|meta|ogg|cue",
     "<show|set|remove|copy|padding|wrap|unwrap|validate>",
     "Subcommand action.\nmeta: show|set|remove|copy|padding; ogg: wrap|unwrap; cue: show|validate.",
     "Действие подкоманды.\nmeta: show|set|remove|copy|padding; ogg: wrap|unwrap; cue: show|validate."},
    {"--no-padding", "", "encode", "",
     "Do not write a PADDING block. Saves ~8 KiB on small files.",
     "Не писать PADDING. Экономит 8 КБ на маленьких файлах."},
    {"--padding-size", "", "encode", "<N>",
     "Size of the PADDING block, in bytes. Default 8192.",
     "Размер PADDING-блока в байтах. По умолчанию 8192."},
    {"--no-seektable", "", "encode", "",
     "Do not write a SEEKTABLE block. Useful for streams.",
     "Не писать SEEKTABLE. Полезно для потоков, где seek невозможен."},
    {"--seektable-points", "", "encode", "<N>",
     "Number of SEEKTABLE points. Default 32; 0 disables.",
     "Число точек SEEKTABLE. По умолчанию 32; 0 отключает."},
    {"--max-residual-bits", "", "encode", "<N>",
"Cap on estimated residual bits per sample. Candidates whose estimated bits exceed N*block_size are rejected, forcing verbatim or constant subframes. 0 = no limit.",
     "Ограничение бит остатка на сэмпл. 0 = без ограничения."},
    {"--lpc-order", "", "encode", "<N>",
     "Force a specific LPC order (overrides the effort ladder).",
     "Задать порядок LPC (перекрывает лестницу effort)."},
    {"--lpc-candidates", "", "encode", "<N>",
     "Number of LPC candidates kept after ranking.",
     "Число кандидатов LPC после ранжирования."},
    {"--lpc-precision", "", "encode", "<N>",
     "QLP precision bits (5..15). Higher = more precise coefficients.",
     "Точность QLP (5..15). Выше = точнее коэффициенты."},
    {"--dds", "", "encode", "",
     "DDS search over (order, precision). Replaces ranking.",
     "DDS-поиск по (order, precision). Заменяет ранжирование."},
    {"--dds-iterations", "", "encode", "<N>",
     "DDS iteration budget. Implies --dds.",
     "Бюджет итераций DDS. Подразумевает --dds."},
    {"--ridge", "", "encode", "<R>",
     "Ridge regularization for Levinson-Durbin. Stabilizes LPC.",
     "Ридж-регуляризация Levinson-Durbin. Стабилизирует LPC."},
    {"--progress", "", "global", "",
     "Print a progress bar with ETA on stderr. Auto-enabled when\nstderr is a terminal.",
     "\xd0\x9f\xd0\xb5\xd1\x87\xd0\xb0\xd1\x82\xd0\xb0\xd1\x82\xd1\x8c \xd0\xbf\xd1\x80\xd0\xb5\xd0\xb3\xd1\x80\xd0\xb5\xd1\x81\xd1\x81 \xd1\x81 ETA \xd0\xb2 stderr. \xd0\x90\xd0\xb2\xd1\x82\xd0\xbe\xd0\xb2\xd0\xba\xd0\xbb\xd1\x8e\xd1\x87\xd0\xb0\xd0\xb5\xd1\x82\xd1\x81\xd1\x8f \xd0\xbf\xd1\x80\xd0\xb8 TTY."},
    {"--no-progress", "", "global", "",
     "Never print progress. Overrides auto-detection.",
     "\xd0\x9d\xd0\xb8\xd0\xba\xd0\xbe\xd0\xb3\xd0\xb4\xd0\xb0 \xd0\xbd\xd0\xb5 \xd0\xbf\xd0\xb5\xd1\x87\xd0\xb0\xd1\x82\xd0\xb0\xd1\x82\xd1\x8c \xd0\xbf\xd1\x80\xd0\xbe\xd0\xb3\xd1\x80\xd0\xb5\xd1\x81\xd1\x81."},
    {"--info-incremental", "", "info", "",
     "info: stream-parse metadata blocks incrementally.",
     "info: \xd0\xbf\xd0\xbe\xd1\x82\xd0\xbe\xd0\xba\xd0\xbe\xd0\xb2\xd1\x8b\xd0\xb9 \xd1\x80\xd0\xb0\xd0\xb7\xd0\xb1\xd0\xbe\xd1\x80 \xd0\xb1\xd0\xbb\xd0\xbe\xd0\xba\xd0\xbe\xd0\xb2."},
    {"--info-stereo-analysis", "", "info", "",
     "info: channel correlation + suggested stereo mode.",
     "info: \xd0\xba\xd0\xbe\xd1\x80\xd1\x80\xd0\xb5\xd0\xbb\xd1\x8f\xd1\x86\xd0\xb8\xd1\x8f \xd0\xba\xd0\xb0\xd0\xbd\xd0\xb0\xd0\xbb\xd0\xbe\xd0\xb2 + \xd1\x81\xd1\x82\xd0\xb5\xd1\x80\xd0\xb5\xd0\xbe\xd1\x80\xd0\xb5\xd0\xb6\xd0\xb8\xd0\xbc."},
    {"--min-lpc-order", "", "encode", "<N>",
     "Lower bound on LPC order (default 1).",
     "\xd0\x9d\xd0\xb8\xd0\xb6\xd0\xbd\xd1\x8f\xd1\x8f \xd0\xb3\xd1\x80\xd0\xb0\xd0\xbd\xd0\xb8\xd1\x86\xd0\xb0 \xd0\xbf\xd0\xbe\xd1\x80\xd1\x8f\xd0\xb4\xd0\xba\xd0\xb0 LPC (1 \xd0\xbf\xd0\xbe \xd1\x83\xd0\xbc\xd0\xbe\xd0\xbb\xd1\x87\xd0\xb0\xd0\xbd\xd0\xb8\xd1\x8e)."},
    {"--dds-seed", "", "encode", "<N>",
     "DDS RNG seed. Implies --dds.",
     "\xd0\xa1\xd0\xb5\xd0\xbc\xd1\x8f DDS RNG. \xd0\x9f\xd0\xbe\xd0\xb4\xd1\x80\xd0\xb0\xd0\xb7\xd1\x83\xd0\xbc\xd0\xb5\xd0\xb2\xd0\xb0\xd0\xb5\xd1\x82 --dds."},
    {"--stochastic-seed", "", "encode", "<N>",
     "Stochastic coefficient-quant RNG seed. Implies --stochastic-lpc.",
     "\xd0\xa1\xd0\xb5\xd0\xbc\xd1\x8f RNG \xd1\x81\xd1\x82\xd0\xbe\xd1\x85\xd0\xb0\xd1\x81\xd1\x82\xd0\xb8\xd1\x87\xd0\xb5\xd1\x81\xd0\xba\xd0\xbe\xd0\xb3\xd0\xbe \xd0\xba\xd0\xb2\xd0\xb0\xd0\xbd\xd1\x82\xd0\xbe\xd0\xb2\xd0\xb0\xd0\xbd\xd0\xb8\xd1\x8f."},
    {"--stochastic-noise", "", "encode", "<F>",
     "Stochastic jitter width in LSBs. Implies --stochastic-lpc.",
     "\xd0\xa8\xd0\xb8\xd1\x80\xd0\xb8\xd0\xbd\xd0\xb0 \xd0\xb4\xd0\xb6\xd0\xb8\xd1\x82\xd1\x82\xd0\xb5\xd1\x80\xd0\xb0 \xd0\xb2 LSB."},
    {"--adaptive-order", "", "encode", "",
     "Force VLAK-style adaptive LPC order selection.",
     "\xd0\x92\xd0\xba\xd0\xbb\xd1\x8e\xd1\x87\xd0\xb8\xd1\x82\xd1\x8c \xd0\xb0\xd0\xb4\xd0\xb0\xd0\xbf\xd1\x82\xd0\xb8\xd0\xb2\xd0\xbd\xd1\x8b\xd0\xb9 \xd0\xb2\xd1\x8b\xd0\xb1\xd0\xbe\xd1\x80 \xd0\xbf\xd0\xbe\xd1\x80\xd1\x8f\xd0\xb4\xd0\xba\xd0\xb0."},
    {"--no-adaptive-order", "", "encode", "",
     "Disable adaptive LPC order selection.",
     "\xd0\x9e\xd1\x82\xd0\xba\xd0\xbb\xd1\x8e\xd1\x87\xd0\xb8\xd1\x82\xd1\x8c \xd0\xb0\xd0\xb4\xd0\xb0\xd0\xbf\xd1\x82\xd0\xb8\xd0\xb2\xd0\xbd\xd1\x8b\xd0\xb9 \xd0\xb2\xd1\x8b\xd0\xb1\xd0\xbe\xd1\x80."},
    {"--use-gradient-lsb", "", "encode", "",
     "libldac-inspired gradient LSB (implies --lossy).",
     "\xd0\x93\xd1\x80\xd0\xb0\xd0\xb4\xd0\xb8\xd0\xb5\xd0\xbd\xd1\x82\xd0\xbd\xd1\x8b\xd0\xb9 LSB \xd0\xb2 \xd0\xb4\xd1\x83\xd1\x85\xd0\xb5 libldac."},
    {"--no-parcor-noise-floor", "", "encode", "",
     "Disable the IEEE 1857.2-inspired PARCOR noise-floor cap.",
     "\xd0\x9e\xd1\x82\xd0\xba\xd0\xbb\xd1\x8e\xd1\x87\xd0\xb8\xd1\x82\xd1\x8c PARCOR \xd0\xbe\xd0\xb3\xd1\x80\xd0\xb0\xd0\xbd\xd0\xb8\xd1\x87\xd0\xb8\xd1\x82\xd0\xb5\xd0\xbb\xd1\x8c \xd1\x88\xd1\x83\xd0\xbc\xd0\xb0."},
    {"--partition-queue-size", "", "encode", "<N>",
     "Bounded DP partition queue size (blocks).",
     "\xd0\xa0\xd0\xb0\xd0\xb7\xd0\xbc\xd0\xb5\xd1\x80 \xd0\xbe\xd1\x87\xd0\xb5\xd1\x80\xd0\xb5\xd0\xb4\xd0\xb8 DP-\xd0\xbf\xd0\xb0\xd1\x80\xd1\x82\xd0\xb8\xd1\x86\xd0\xb8\xd0\xb9."},
// ===== New in CLI reorganization (clean UTF-8) =====
    {"--decode-range", "", "decode", "<START:END>",
     "Decode only samples [START, END). Native FLAC only.",
     "Декодировать только сэмплы [START, END)."},
    {"--md5-check", "", "decode", "",
     "Verify STREAMINFO MD5 during decode.",
     "Проверять MD5 при decode."},
    {"--no-md5-check", "", "decode", "",
     "Skip MD5 check during decode.",
     "Пропустить MD5-проверку."},
    {"--preserve-wave", "", "decode", "",
     "Restore original WAV chunks (default ON).",
     "Восстанавливать чанки WAV."},
    {"--no-preserve-wave", "", "decode", "",
     "Do not restore WAV chunks.",
     "Не восстанавливать чанки WAV."},
    {"--format", "", "decode", "<wav|aiff|caf>",
     "Output container for decode.",
     "Выходной контейнер для decode."},
    {"--info-properties", "", "info", "",
     "Print extended properties.",
     "Печатать расширенные свойства."},
    {"--ape-verify", "", "info", "",
     "APE: structural check without decoding.",
     "APE: структурная проверка без decode."},
    {"--ape-md5", "", "info", "",
     "APE: full decode + PCM MD5.",
     "APE: полный decode + PCM MD5."},
    {"--ape-tags", "", "info", "",
     "APE: dump APEv2 tags.",
     "APE: вывести APEv2 теги."},
    {"--tap-quant", "", "encode", "",
     "Bonk-inspired sqrt(i+1) LPC quantization.",
     "Квантование LPC в стиле Bonk."},
    {"--lossy-fast", "", "encode", "",
     "Bonk-inspired fast energy heuristic.",
     "Быстрая lossy-энергетика в стиле Bonk."},
    {"--replaygain", "", "library|encode", "<album|track>",
     "Compute ReplayGain 2.0 tags.",
     "Считать ReplayGain 2.0 теги."},
    {"--cue-style", "", "split", "<auto|appended|prepended|left-out>",
     "CUE style classification.",
     "Классификация CUE-стиля."},
    {"--htoa", "", "split", "<keep|discard|auto>",
     "HTOA policy.",
     "Политика HTOA."},
    {"--htoa-threshold", "", "split", "<MS>",
     "HTOA threshold in milliseconds.",
     "Порог HTOA в миллисекундах."},
};

constexpr size_t kArgCount = sizeof(kArgs) / sizeof(kArgs[0]);

// Compile-time guarantee: every ArgDoc entry has both `en` and
// `ru` strings. A missing `ru` was previously caught only at
// runtime (nullptr crash or silent fallback); this check
// prevents the entire class of bugs.
consteval bool all_arg_docs_complete() {
    for (std::size_t i = 0; i < kArgCount; ++i) {
        if (kArgs[i].en == nullptr) return false;
        if (kArgs[i].ru == nullptr) return false;
    }
    return true;
}
static_assert(all_arg_docs_complete(),
    "i18n::kArgs: every entry must have non-null `en` and "
    "`ru` strings. If you just added a flag, provide both "
    "translations.");

constexpr CmdDoc kCommands[] = {
    {"encode",     "Encode a WAV file to FLAC.",
     "Кодировать WAV в FLAC."},
    {"recompress", "Re-encode an existing FLAC with new settings.",
     "Перекодировать существующий FLAC с новыми настройками."},
    {"split",      "Split a FLAC image into one file per CUE track.",
     "Разбить образ FLAC на файл на каждый трек CUE."},
    {"library",    "Batch verify / recompress / tag a FLAC library.",
     "Пакетно проверить / перекодировать / тегировать библиотеку FLAC."},
    {"info",       "Print FLAC stream information.",
     "Напечатать информацию о потоке FLAC."},
    {"verify",     "Verify FLAC container integrity.",
     "Проверить целостность контейнера FLAC."},
    {"cpu",        "Print detected CPU features.",
     "Напечатать обнаруженные возможности CPU."},
    {"version",    "Print version.",
     "Напечатать версию."},
    {"help",       "Print this message. `flakepp help <topic>` for one topic.",
     "Напечатать это сообщение. `flakepp help <тема>` — по одной теме."},
    {"decode",
     "Decode a FLAC file to WAV (native or Ogg).",
     "Декодировать FLAC в WAV (native или Ogg)."},
    {"meta",
     "Inspect and edit metadata blocks (show|set|remove|copy|padding).",
     "Просмотр и редактирование метаданных (show|set|remove|copy|padding)."},
    {"ogg",
     "Wrap a native FLAC into Ogg, or unwrap a single-link Ogg FLAC.",
     "Упаковка FLAC в Ogg и распаковка."},
    {"cue",
     "Parse and validate a CUE sheet (show|validate).",
     "Разбор и проверка CUE (show|validate)."},
    {"apply-correction",
     "Apply a hybrid correction sidecar to a lossy FLAC, writing WAV.",
     "Применить hybrid-коррекцию к lossy FLAC, записать WAV."},
    {"simd",
     "List SIMD levels available on this CPU.",
     "Список SIMD-уровней, доступных на CPU."},
{"self-test", "Run built-in regression tests.",
 "Запустить встроенные регрессионные тесты."},
};

constexpr size_t kCommandCount = sizeof(kCommands) / sizeof(kCommands[0]);

Lang g_forced = Lang::Auto;
Lang g_resolved = Lang::En;

// Category field may be a single name ("encode") or a
// '|'-separated list ("global|meta|ogg|cue"). The list form
// lets one flag appear in several command-specific help
// sections without duplicating the ArgDoc entry.
//
// Why not duplicate entries? find_arg() returns the FIRST
// entry whose name matches. Two entries named "--action"
// would make the second one unreachable via --help=--action.
// The multi-category form avoids the shadowing bug entirely.
bool is_cat(const char* c, const char* want) noexcept {
    if (!c || !want) return false;
    const std::size_t wlen = std::strlen(want);
    const char* p = c;
    while (*p) {
        const char* bar = std::strchr(p, '|');
        const std::size_t len = bar
            ? static_cast<std::size_t>(bar - p)
            : std::strlen(p);
        if (len == wlen && std::strncmp(p, want, wlen) == 0)
            return true;
        if (!bar) break;
        p = bar + 1;
    }
    return false;
}

const ArgDoc* find_arg(std::string_view n) noexcept {
    for (size_t i = 0; i < kArgCount; ++i) {
        if (n == kArgs[i].name) return &kArgs[i];
        if (kArgs[i].short_name[0] && n == kArgs[i].short_name) return &kArgs[i];
    }
    return nullptr;
}

const CmdDoc* find_cmd(std::string_view n) noexcept {
    for (size_t i = 0; i < kCommandCount; ++i) {
        if (n == kCommands[i].name) return &kCommands[i];
    }
    return nullptr;
}

std::string first_line(const char* s) {
    std::string out;
    for (const char* p = s; *p && *p != '\n'; ++p) out += *p;
    return out;
}

std::string arg_detail(Lang l, const ArgDoc& a) {
    std::string out(a.name);
    if (a.short_name[0]) { out += " ("; out += a.short_name; out += ")"; }
    if (a.hint[0])       { out += ' '; out += a.hint; }
    out += "\n\n";
    // Defensive: a missing `ru` (nullptr) must not crash
    // --help; fall back to the English text.
    const char* text = (l == Lang::Ru)
        ? (a.ru ? a.ru : a.en)
        : (a.en ? a.en : a.ru);
    if (text) out += text;
    out += '\n';
    return out;
}

std::string cmd_detail(Lang l, const CmdDoc& c) {
    std::string out(c.name);
    out += "\n\n";
    out += (l == Lang::Ru ? c.ru : c.en);
    out += "\n\n";
    out += (l == Lang::Ru ? "Аргументы:\n" : "Arguments:\n");
    bool any = false;
    for (size_t i = 0; i < kArgCount; ++i) {
        if (!is_cat(kArgs[i].category, c.name)) continue;
        any = true;
        out += "  ";
        if (kArgs[i].short_name[0]) {
            out += kArgs[i].short_name;
            out += ", ";
        }
        out += kArgs[i].name;
        if (kArgs[i].hint[0]) { out += ' '; out += kArgs[i].hint; }
        out += "\n      ";
        out += first_line(l == Lang::Ru ? kArgs[i].ru : kArgs[i].en);
        out += '\n';
    }
    if (!any) out += (l == Lang::Ru ? "  (нет специфичных аргументов)\n"
                                     : "  (no specific arguments)\n");
    return out;
}

std::string help_preset(std::string_view name, Lang l) {
    const bool ru = (l == Lang::Ru);
    if (auto s = flakepp::presets::describe_lossless_full(name, ru);
        !s.empty()) {
        return s;
    }
    return flakepp::presets::describe_lossy_full(name, ru);
}

} // namespace

Lang detect_system_lang() noexcept {
#if defined(_WIN32)
    for (const char* n : {"LANG", "LC_ALL", "LC_MESSAGES"}) {
        if (const char* v = std::getenv(n); v && *v) {
            if (v[0] == 'r' && v[1] == 'u') return Lang::Ru;
            if (v[0] == 'e' && v[1] == 'n') return Lang::En;
        }
    }
    LANGID id = GetUserDefaultUILanguage();
    return (PRIMARYLANGID(id) == LANG_RUSSIAN) ? Lang::Ru : Lang::En;
#else
    for (const char* n : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        const char* v = std::getenv(n);
        if (!v || !*v) continue;
        if (v[0] == 'r' && v[1] == 'u') return Lang::Ru;
        return Lang::En;
    }
    return Lang::En;
#endif
}

Lang parse_lang(std::string_view s) noexcept {
    char buf[8] = {0};
    std::size_t n = 0;
    for (char c : s) {
        if (c == '_' || c == '.' || c == '-' || c == '@') break;
        if (n + 1 >= sizeof(buf)) break;
        buf[n++] = static_cast<char>(
            (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c);
    }
    if (std::strcmp(buf, "en") == 0)   return Lang::En;
    if (std::strcmp(buf, "ru") == 0)   return Lang::Ru;
    if (std::strcmp(buf, "auto") == 0) return Lang::Auto;
    return Lang::Auto;
}

const char* lang_code(Lang l) noexcept {
    switch (l) {
        case Lang::Ru: return "ru";
        case Lang::En: return "en";
        case Lang::Auto: return "auto";
    }
    return "en";
}

const char* lang_name(Lang l) noexcept {
    switch (l) {
        case Lang::Ru: return "\xd0\xa0\xd1\x83\xd1\x81\xd1\x81\xd0\xba\xd0\xb8\xd0\xb9";
        case Lang::En: return "English";
        case Lang::Auto: return "Auto";
    }
    return "English";
}

void set_lang(Lang l) noexcept {
    g_forced = l;
    g_resolved = (l == Lang::Auto) ? detect_system_lang() : l;
}

Lang active_lang() noexcept {
    if (g_forced == Lang::Auto && g_resolved == Lang::En) {
        g_resolved = detect_system_lang();
    }
    return g_resolved;
}

std::string help_overview() {
    const Lang l = active_lang();
    const bool ru = (l == Lang::Ru);

    std::string out;
    out += "Flake++ ";
    out += flakepp::version_string;
    out += ru ? " \xe2\x80\x94 FLAC-\xd1\x8d\xd0\xbd\xd0\xba\xd0\xbe\xd0\xb4\xd0\xb5\xd1\x80 / \xd1\x80\xd0\xb5\xd0\xba\xd0\xbe\xd0\xbc\xd0\xbf\xd1\x80\xd0\xb5\xd1\x81\xd1\x81\xd0\xbe\xd1\x80\n"
              : " - FLAC encoder / recompressor\n";
    out += '\n';
    out += ru ? "\xd0\x98\xd1\x81\xd0\xbf\xd0\xbe\xd0\xbb\xd1\x8c\xd0\xb7\xd0\xbe\xd0\xb2\xd0\xb0\xd0\xbd\xd0\xb8\xd0\xb5:\n  flakepp <\xd0\xba\xd0\xbe\xd0\xbc\xd0\xb0\xd0\xbd\xd0\xb4\xd0\xb0> [\xd0\xbf\xd0\xb0\xd1\x80\xd0\xb0\xd0\xbc\xd0\xb5\xd1\x82\xd1\x80\xd1\x8b] <\xd0\xb2\xd1\x85\xd0\xbe\xd0\xb4> [\xd0\xb2\xd1\x8b\xd1\x85\xd0\xbe\xd0\xb4]\n\n"
              : "Usage:\n  flakepp <command> [options] <input> [output]\n\n";

    out += ru ? "\xd0\x9a\xd0\xbe\xd0\xbc\xd0\xb0\xd0\xbd\xd0\xb4\xd1\x8b:\n" : "Commands:\n";
    for (size_t i = 0; i < kCommandCount; ++i) {
        char line[256];
        std::snprintf(line, sizeof(line), "  %-10s %s\n",
                      kCommands[i].name,
                      first_line(ru ? kCommands[i].ru : kCommands[i].en).c_str());
        out += line;
    }

    auto dump_cat = [&](const char* cat, const char* en_hdr, const char* ru_hdr) {
        bool any = false;
        for (size_t i = 0; i < kArgCount; ++i) {
            if (!is_cat(kArgs[i].category, cat)) continue;
            if (!any) { out += '\n'; out += (ru ? ru_hdr : en_hdr); out += ":\n"; any = true; }
            out += "  ";
            if (kArgs[i].short_name[0]) {
                out += kArgs[i].short_name;
                out += ", ";
            }
            out += kArgs[i].name;
            if (kArgs[i].hint[0]) { out += ' '; out += kArgs[i].hint; }
            out += "\n      ";
            out += first_line(ru ? kArgs[i].ru : kArgs[i].en);
            out += '\n';
        }
    };
    dump_cat("global", "Global options", "\xd0\x9e\xd0\xb1\xd1\x89\xd0\xb8\xd0\xb5 \xd0\xbf\xd0\xb0\xd1\x80\xd0\xb0\xd0\xbc\xd0\xb5\xd1\x82\xd1\x80\xd1\x8b");
    dump_cat("encode", "Encode options", "\xd0\x9f\xd0\xb0\xd1\x80\xd0\xb0\xd0\xbc\xd0\xb5\xd1\x82\xd1\x80\xd1\x8b encode");
    dump_cat("recompress", "Recompress options", "\xd0\x9f\xd0\xb0\xd1\x80\xd0\xb0\xd0\xbc\xd0\xb5\xd1\x82\xd1\x80\xd1\x8b recompress");
    dump_cat("library", "Library options", "\xd0\x9f\xd0\xb0\xd1\x80\xd0\xb0\xd0\xbc\xd0\xb5\xd1\x82\xd1\x80\xd1\x8b library");
    dump_cat("split", "Split options", "\xd0\x9f\xd0\xb0\xd1\x80\xd0\xb0\xd0\xbc\xd0\xb5\xd1\x82\xd1\x80\xd1\x8b split");

    out += '\n';
    out += ru ? "\xd0\xaf\xd0\xb7\xd1\x8b\xd0\xba: --lang=<auto|en|ru>  (\xd1\x81\xd0\xb5\xd0\xb9\xd1\x87\xd0\xb0\xd1\x81: "
              : "Language: --lang=<auto|en|ru>  (current: ";
    out += lang_code(l);
    out += ")\n";
    out += ru ? "\xd0\x9f\xd0\xbe\xd0\xb4\xd1\x80\xd0\xbe\xd0\xb1\xd0\xbd\xd0\xb0\xd1\x8f \xd1\x81\xd0\xbf\xd1\x80\xd0\xb0\xd0\xb2\xd0\xba\xd0\xb0: --help=<\xd1\x82\xd0\xb5\xd0\xbc\xd0\xb0>  \xd0\xb8\xd0\xbb\xd0\xb8  flakepp help <\xd1\x82\xd0\xb5\xd0\xbc\xd0\xb0>\n"
              : "Detailed help: --help=<topic>  or  flakepp help <topic>\n";
    out += ru ? "\xd0\x9f\xd0\xbe \xd0\xbf\xd1\x80\xd0\xb5\xd1\x81\xd0\xb5\xd1\x82\xd1\x83: --help=preset:<\xd0\xb8\xd0\xbc\xd1\x8f>  (\xd0\xbd\xd0\xb0\xd0\xbf\xd1\x80\xd0\xb8\xd0\xbc\xd0\xb5\xd1\x80, --help=preset:best)\n"
              : "By preset: --help=preset:<name>  (e.g. --help=preset:best)\n";
    out += ru ? "\xd0\xa1\xd0\xbf\xd0\xb8\xd1\x81\xd0\xbe\xd0\xba \xd1\x82\xd0\xb5\xd0\xbc: --help-list\n"
              : "List topics: --help-list\n";
    return out;
}

std::string help_command(std::string_view cmd) {
    const CmdDoc* c = find_cmd(cmd);
    return c ? cmd_detail(active_lang(), *c) : std::string{};
}

std::string help_argument(std::string_view arg) {
    const ArgDoc* a = find_arg(arg);
    return a ? arg_detail(active_lang(), *a) : std::string{};
}

std::string help_topic(std::string_view topic) {
    if (auto s = help_command(topic); !s.empty()) return s;
    if (auto s = help_argument(topic); !s.empty()) return s;
    constexpr std::string_view kPresetPrefix = "preset:";
    if (topic.size() > kPresetPrefix.size() &&
        topic.substr(0, kPresetPrefix.size()) == kPresetPrefix) {
        return help_preset(topic.substr(kPresetPrefix.size()),
                           active_lang());
    }
    return {};
}

std::vector<std::string> all_topics() {
    std::vector<std::string> out;
    out.reserve(kCommandCount + kArgCount);
    for (size_t i = 0; i < kCommandCount; ++i) out.emplace_back(kCommands[i].name);
    for (size_t i = 0; i < kArgCount; ++i) out.emplace_back(kArgs[i].name);
    std::sort(out.begin(), out.end());
    return out;
}

std::string help_index() {
    const Lang l = active_lang();
    const bool ru = (l == Lang::Ru);
    std::string out;
    out += ru ? "\xd0\x94\xd0\xbe\xd1\x81\xd1\x82\xd1\x83\xd0\xbf\xd0\xbd\xd1\x8b\xd0\xb5 \xd1\x82\xd0\xb5\xd0\xbc\xd1\x8b \xd1\x81\xd0\xbf\xd1\x80\xd0\xb0\xd0\xb2\xd0\xba\xd0\xb8:\n\n" : "Available help topics:\n\n";
    out += ru ? "\xd0\x9a\xd0\xbe\xd0\xbc\xd0\xb0\xd0\xbd\xd0\xb4\xd1\x8b:\n" : "Commands:\n";
    for (size_t i = 0; i < kCommandCount; ++i) {
        out += "  ";
        out += kCommands[i].name;
        out += '\n';
    }
    out += '\n';
    out += ru ? "\xd0\x90\xd1\x80\xd0\xb3\xd1\x83\xd0\xbc\xd0\xb5\xd0\xbd\xd1\x82\xd1\x8b:\n" : "Arguments:\n";
    for (size_t i = 0; i < kArgCount; ++i) {
        out += "  ";
        out += kArgs[i].name;
        if (kArgs[i].short_name[0]) { out += ", "; out += kArgs[i].short_name; }
        out += '\n';
    }
    out += '\n';
    out += ru ? "Пресеты (--help=preset:<имя>):\n"
              : "Presets (--help=preset:<name>):\n";
    for (const auto& n : flakepp::presets::lossless_names()) {
        out += "  preset:"; out += n; out += '\n';
    }
    for (const auto& n : flakepp::presets::lossy_names()) {
        out += "  preset:"; out += n; out += '\n';
    }
    return out;
}

bool flag_is_known(std::string_view flag) noexcept {
    return find_arg(flag) != nullptr;
}

} // namespace flakepp::i18n