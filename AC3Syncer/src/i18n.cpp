// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// i18n.cpp — каталог переводов и определение языка системы.
//
// Каталог — constexpr-массив [Lang][Msg].  Оба языка обязаны содержать
// ровно kMsgCount строк; это гарантируется компилятором (см. Cat).
//
// Все format-строки должны иметь одинаковое количество и тип
// placeholder'ов в обоих языках.  Это проверяется тестами.
// ---------------------------------------------------------------------------

#include "i18n.hpp"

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
using Cat = std::array<std::string_view, kMsgCount>;

// ---------------------------------------------------------------------------
// English catalog
// ---------------------------------------------------------------------------
constexpr Cat kEn = {{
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
  -v, --verbose        Verbose output (conversion progress)
  -f, --force          Overwrite existing output file
      --repair         Verify syncword and CRC1/CRC2 of every frame;
                       replace corrupted frames with a "silent" AC3
                       template of the same size; if no template is
                       available — drop the frame and resync.
      --lang <code>    Output language: en (English) or ru (Russian).
                       Default: auto-detect from the system locale.
  -h, --help           Show this help and exit
      --version        Show version and exit
      --selftest       Run libaften self-test and exit
      --selftest       Run built-in libaften self-test and exit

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
  --lfe-filter         Enable LFE low-pass filter
  --block-switching    Enable transient-adaptive block switching
  --threads <N>        Encoder threads (0 = auto, 1..32)
  --no-simd            Disable runtime SIMD dispatch
  --raw-format <fmt>   Raw PCM input: s16le (default), s16be,
                       s24le, s24be, s32le, s32be, f32le, f32be
  --raw-channels <N>   Raw PCM channel count (default: 2)
  --raw-rate <Hz>      Raw PCM sample rate (default: 48000)
  --raw-order <o>      Raw PCM channel order: wav (default), mpeg

  With --encode, --from/--to (both or neither) re-pack the
  freshly-encoded AC-3 to the target framerate (encode +
  convert combo). Use '-' as <input.wav> to read WAV/PCM
  from stdin.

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
    "--from/--to cannot be combined with --info",
    "--repair cannot be combined with --info",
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
    "warning: no valid AC3 header in '{}', frame size {} detected by syncword scan",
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
    "Frames:       ~{} (estimated; 44.1 kHz alternates frame sizes)",
    "framerate:    {:.6f} -> {:.6f}",
    "cannot read input file '{}'",
    // --- encode mode ---
    "--encode expects <input.wav> and <output.ac3>, got {} positional argument(s)",
    "--encode cannot be combined with --repair or --frame-size",
    "invalid --bitrate: {}",
    "invalid --quality: {} (expected 0..1023)",
    "invalid --drc-profile: {}",
    "invalid --threads: {} (expected 0..32)",
    "invalid --raw-rate: {} (expected 8000..192000)",
    "invalid --channels: {} (expected 1..6)",
    "invalid --raw-order: {} (expected \'wav\' or \'mpeg\')",
    "--encode cannot be combined with --info",
    "encode-only flags (--bitrate, --vbr, --quality, --drc-profile, "
    "--channels, --dc-filter, --bw-filter, --lfe-filter, "
    "--block-switching, --threads, --no-simd, --raw-*) require --encode",
    "--vbr cannot be combined with --bitrate",
    "--quality requires --vbr",
    "invalid --raw-format: {} (expected s16le, s16be, s24le, s24be, s32le, s32be, f32le, f32be)",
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
}};

// ---------------------------------------------------------------------------
// Russian catalog
// ---------------------------------------------------------------------------
constexpr Cat kRu = {{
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
  -v, --verbose        Подробный вывод (прогресс конвертации)
  -f, --force          Перезаписать существующий выходной файл
      --repair         Проверять syncword и CRC1/CRC2 каждого фрейма;
                       повреждённые заменять на «тихий» AC3-шаблон
                       того же размера; если шаблона нет — фрейм
                       отбрасывается с ресинхронизацией.
      --lang <code>    Язык вывода: en (английский) или ru (русский).
                       По умолчанию — автоопределение из локали системы.
  -h, --help           Показать эту справку и выйти
      --version        Показать версию и выйти
      --selftest       Прогнать self-test libaften и выйти
      --selftest       Прогнать встроенный self-test libaften и выйти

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
  --lfe-filter         Включить LFE low-pass фильтр
  --block-switching    Включить адаптивное переключение блоков
  --threads <N>        Потоки кодировщика (0 = авто, 1..32)
  --no-simd            Отключить runtime SIMD dispatch
  --raw-format <fmt>   Формат сырого PCM: s16le (по умолчанию), s16be,
                       s24le, s24be, s32le, s32be, f32le, f32be
  --raw-channels <N>   Число каналов в сыром PCM (по умолчанию 2)
  --raw-rate <Hz>      Частота дискретизации сырого PCM (по умолчанию 48000)
  --raw-order <o>      Порядок каналов сырого PCM: wav (по умолчанию), mpeg

  В режиме --encode --from/--to (оба или ни одного)
  перепаковывают свежезакодированный AC-3 под целевую
  частоту кадров (encode + convert). '-' вместо
  <input.wav> — читать WAV/PCM из stdin.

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
    "--from/--to нельзя использовать вместе с --info",
    "--repair нельзя использовать вместе с --info",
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
    "предупреждение: в '{}' нет валидного AC3-заголовка, размер фрейма {} определён сканированием синхрослов",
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
    "Фреймов:      ~{} (оценка; 44.1 кГц чередует размеры)",
    "частота кадров: {:.6f} -> {:.6f}",
    "не удаётся прочитать входной файл '{}'",
    // --- encode mode ---
    "--encode ожидает <input.wav> и <output.ac3>, получено {} позиционных аргументов",
    "--encode нельзя использовать вместе с --repair или --frame-size",
    "некорректный --bitrate: {}",
    "некорректный --quality: {} (ожидается 0..1023)",
    "некорректный --drc-profile: {}",
    "некорректный --threads: {} (ожидается 0..32)",
    "некорректный --raw-rate: {} (ожидается 8000..192000)",
    "некорректный --channels: {} (ожидается 1..6)",
    "некорректный --raw-order: {} (ожидается \'wav\' или \'mpeg\')",
    "--encode нельзя использовать вместе с --info",
    "флаги кодирования (--bitrate, --vbr, --quality, --drc-profile, "
    "--channels, --dc-filter, --bw-filter, --lfe-filter, "
    "--block-switching, --threads, --no-simd, --raw-*) требуют --encode",
    "--vbr несовместим с --bitrate",
    "--quality требует --vbr",
    "некорректный --raw-format: {} (ожидается s16le, s16be, s24le, s24be, s32le, s32be, f32le, f32be)",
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
}};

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
    auto iequals = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(a[i])) !=
                std::tolower(static_cast<unsigned char>(b[i])))
                return false;
        }
        return true;
    };
    if (iequals(t, "en")) return Lang::En;
    if (iequals(t, "ru")) return Lang::Ru;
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

void validate_catalogs()
{
    for (std::size_t i = 0; i < kMsgCount; ++i) {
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
    }
}

}  // namespace ac3syncer::i18n
