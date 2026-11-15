// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// converter.cpp — реализация анализа и конвертации AC3.
//
// Потоковая обработка: файл читается по одному фрейму, память O(frame_size).
// Никаких попыток загрузить весь файл в память — это позволяет работать
// с многогигабайтными записями на слабых машинах.
//
// Алгоритм изменения длительности:
//
//   Коэффициент растяжения E = from_fps / to_fps.
//   На каждые D входных фреймов нужно выдать N выходных,
//   где N/D = E в несократимой форме.
//
//   Используется накопитель acc (int64_t):
//     acc += N;                   // N = exp_num
//     while (acc >= D) {          // D = exp_den
//         write(frame);
//         acc -= D;
//     }
//
//   Это классический Bresenham-подобный счётчик: дубли или пропуски
//   распределяются равномерно, а не «пачкой» в начале или конце файла.
//   Целочисленная арифметика исключает накопление ошибки округления.
// ---------------------------------------------------------------------------

#include "converter.hpp"
#include "i18n.hpp"
#include "ac3.hpp"
#include "crc.hpp"
#include "silence.hpp"
#include "mem.hpp"
#include "path_util.hpp"
#include "utf8.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <cstdio>
#include <fstream>
#include <numeric>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace ac3syncer {

namespace {

// i18n::warn() — короткая форма std::println(stderr, ...).
using i18n::warn;

// ---------------------------------------------------------------------------
// Внутренние структуры
// ---------------------------------------------------------------------------

// Результат разведки файла: минимум, необходимый и для probe(), и для
// convert(). Отдельная структура (а не ConvertStats) — потому что
// ConvertStats содержит поля, которые заполняются только на выходе
// конвертации (output_frames, duration_out).
struct ProbedFile {
    std::uint32_t frame_size  = 0;
    std::uint32_t sample_rate = 0;
    std::uint32_t bitrate     = 0;
    std::uint32_t channels    = 0;
    std::uint64_t file_size   = 0;
    // Смещение первого валидного синхрослова от начала файла.
    // Ненулевое только если перед первым AC3-фреймом есть
    // ведущий мусор; в этом случае do_convert() делает seekg().
    std::uint64_t start_offset = 0;
    // CRC-статус первого фрейма. Заполняется probe_impl() только
    // при want_crc == WantCrc::Yes (то есть из probe() / --info).
    // В convert()-пути остаётся nullopt, чтобы не платить за
    // верификацию, результат которой там не читается.
    // См. также ConvertStats::crc_valid.
    std::optional<bool> crc_valid;
    // True, если AC-3 заголовок первого фрейма был успешно
    // разобран.  Когда true, do_convert() читает заголовок
    // каждого фрейма отдельно — это обязательно для 44.1 кГц,
    // где размер фрейма чередуется между двумя соседними
    // значениями (ATSC A/52, Table 5.18).
    bool header_valid = false;
    // fscod из AC-3 заголовка (0..2). Нужен для:
    //   * предупреждения о --frame-size на 44.1 кГц;
    //   * флага input_frames_estimated в probe().
    std::uint8_t fscod = 0;
    // acmod и lfeon из AC-3 заголовка. Нужны для корректной
    // генерации silence-шаблона в --repair: без них
    // get_silence_frame() выводит раскладку из числа каналов,
    // что для dual mono (2ch) и не-дефолтных 3/4-канальных
    // конфигураций даёт неверный acmod.
    std::uint8_t acmod = 0;
    bool         lfeon = false;
};

// Сколько байт читаем для разведки файла. Должно хватить и на
// заголовок (6..7 байт), и на измерение расстояния между двумя
// синхрословами: максимальный AC3-фрейм в таблице A/52 —
// 1920 16-битных слов = 3840 байт (32 кГц, frmsizecod = 37).
inline constexpr std::size_t kProbeBufferBytes =
    AC3_MAX_FRAME_BYTES * 2;

// ---------------------------------------------------------------------------
// Вспомогательные функции
// ---------------------------------------------------------------------------


// Открывает файл для чтения в бинарном режиме с проверкой ошибок.
[[nodiscard]] std::expected<std::ifstream, std::string>
open_input(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return std::unexpected(
            i18n::trf(i18n::Msg::ErrCannotOpenInput, path_to_utf8(path)));
    return in;
}

// Открывает файл для записи в бинарном режиме с усечением.
[[nodiscard]] std::expected<std::ofstream, std::string>
open_output(const fs::path& path) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return std::unexpected(
            i18n::trf(i18n::Msg::ErrCannotCreateOutput, path_to_utf8(path)));
    return out;
}

// ---------------------------------------------------------------------------
// Разведка файла
// ---------------------------------------------------------------------------
// Сканирует поток вперёд до следующего *валидного* AC3-заголовка.
// Одного синхрослова 0x0B77 недостаточно: в аудиоданных может
// встретиться ложное срабатывание, которое сдвинет поток и
// испортит все последующие фреймы. Поэтому на каждом шаге,
// где первые два байта кольцевого окна равны 0x0B 0x77, окно
// проверяется через parse_ac3_header(). После успеха поток
// позиционирован на первый байт синхрослова.
[[nodiscard]] bool
scan_for_next_sync(std::ifstream& in) {
    AlignedArray<std::uint8_t> win(AC3_MIN_HEADER_BYTES);
    if (!win.ok() || win.empty())
        return false;
    std::size_t filled = 0;
    char c;
    while (in.get(c)) {
        if (filled < win.size()) {
            win[filled++] = static_cast<std::uint8_t>(c);
        } else {
            std::memmove(win.data(), win.data() + 1, win.size() - 1);
            win[win.size() - 1] = static_cast<std::uint8_t>(c);
        }
        const std::span<const std::uint8_t> span(win.data(), win.size());
        if (filled == win.size()
                && has_ac3_sync(span)
                && parse_ac3_header(span)) {
            in.clear();
            in.seekg(-static_cast<std::streamoff>(win.size()),
                     std::ios::cur);
            return static_cast<bool>(in);
        }
    }
    in.clear();
    return false;
}


// Читает первые kHeaderProbeBytes байт, парсит AC3-заголовок и
// возвращает параметры потока.
//
// Если заголовок не распознан, но override_size задан — использует
// override и предупреждает в stderr. Если и override нет — ошибка.
// Читает первые kProbeBufferBytes байт с диска в AlignedArray.
// Возвращает буфер и число реально прочитанных байт (got_out).
// Возврат по значению использует move-ctor AlignedArray.
// Результат разведки заголовка: буфер + фактическое число прочитанных
// байт + смещение первого валидного AC-3 заголовка. Смещение
// вычисляется здесь, чтобы probe_impl() не повторял поиск и не
// дублировал предупреждение о ведущем мусоре.
struct ProbeBufferResult {
    AlignedArray<std::uint8_t> buf;
    std::size_t got = 0;
    std::size_t header_off = 0;
    // Уже распарсенный AC-3 заголовок по смещению header_off (или
    // std::nullopt, если заголовка нет вовсе). Позволяет
    // probe_impl() не парсить тот же буфер повторно.
    std::optional<Ac3Header> header;
};

[[nodiscard]] std::expected<ProbeBufferResult, std::string>
read_probe_buffer(const fs::path& input,
                  std::uintmax_t file_size)
{
    using i18n::Msg;
    using i18n::trf;

    const auto probe_bytes = static_cast<std::size_t>(
        std::min<std::uintmax_t>(file_size, kProbeBufferBytes));
    AlignedArray<std::uint8_t> header(probe_bytes);
    if (!header.ok() || header.empty())
        return std::unexpected(
            trf(Msg::ErrMemoryAllocation,
                std::string("probe buffer")));

    auto in_e = open_input(input);
    if (!in_e)
        return std::unexpected(in_e.error());
    auto& in = *in_e;

    in.read(reinterpret_cast<char*>(header.data()),
            static_cast<std::streamsize>(probe_bytes));
    if (in.bad())
        return std::unexpected(
            trf(Msg::ErrInputRead, path_to_utf8(input)));

    const std::size_t got = static_cast<std::size_t>(in.gcount());
    if (got < AC3_MIN_HEADER_BYTES)
        return std::unexpected(
            std::string(i18n::tr(Msg::ErrInputTooSmallHeader)));

    // Парсим заголовок ровно один раз: результат переиспользуется
    // в probe_impl(), чтобы не гонять parse_ac3_header() по тому
    // же буферу повторно. warn(WarnLeadingBytes) выдаётся здесь
    // же — ровно один раз на весь probe-путь.
    std::size_t header_off = 0;
    const std::span<const std::uint8_t> buf(header.data(), got);
    std::optional<Ac3Header> parsed = parse_ac3_header(buf);
    if (!parsed) {
        if (const auto off = find_ac3_header_offset(buf);
                off && *off > 0) {
            header_off = *off;
            parsed = parse_ac3_header(buf.subspan(header_off));
            if (parsed)
                warn(Msg::WarnLeadingBytes, header_off);
        }
    }

    return ProbeBufferResult{ std::move(header), got, header_off,
                              std::move(parsed) };
}

// Управляет вычислением CRC первого фрейма в probe_impl().
//   Yes — для probe() (--info): CRC показывается пользователю.
//   No  — для convert(): результат не используется, а верификация
//         требует полного прохода по фрейму (до 3840 байт).
enum class WantCrc { Yes, No };

[[nodiscard]] std::expected<ProbedFile, std::string>
probe_impl(const fs::path& input,
           std::optional<std::uint32_t> override_size,
           WantCrc want_crc = WantCrc::Yes)
{
    using i18n::Msg;
    using i18n::trf;

    // --- Ранняя валидация override -----------------------------------
    // CLI уже проверяет диапазон, но probe() — публичный API,
    // поэтому валидируем повторно (defense in depth).
    if (override_size && !is_valid_frame_size(*override_size))
        return std::unexpected(
            trf(Msg::ErrInvalidFrameSize, *override_size));

    // --- Проверка существования и типа файла ---------------------------
    std::error_code ec;
    if (!fs::exists(input, ec) || ec)
        return std::unexpected(
            trf(Msg::ErrInputDoesNotExist, path_to_utf8(input)));
    if (!fs::is_regular_file(input, ec) || ec)
        return std::unexpected(
            trf(Msg::ErrInputNotRegular, path_to_utf8(input)));

    const auto size = fs::file_size(input, ec);
    if (ec)
        return std::unexpected(
            trf(Msg::ErrCannotStat, path_to_utf8(input),
                error_message_to_utf8(ec)));
    if (size < AC3_MIN_FRAME_BYTES)
        return std::unexpected(
            trf(Msg::ErrInputTooSmall, path_to_utf8(input)));

    // --- Чтение заголовка ---------------------------------------------
    auto pr_e = read_probe_buffer(input, size);
    if (!pr_e)
        return std::unexpected(pr_e.error());
    auto pr = std::move(*pr_e);
    auto header = std::move(pr.buf);
    const std::size_t got = pr.got;
    const std::size_t header_off = pr.header_off;

    // --- Разбор заголовка ---------------------------------------------
    // Заголовок уже распарсен в read_probe_buffer() — переиспользуем,
    // чтобы не парсить тот же буфер повторно в common-path (offset=0).
    ProbedFile pf;
    pf.file_size = size;

    const std::span<const std::uint8_t> buf(header.data(), got);

    std::optional<Ac3Header> parsed = std::move(pr.header);
    if (parsed && header_off > 0)
        pf.start_offset = header_off;

    std::optional<bool> first_frame_crc_valid;
    if (want_crc == WantCrc::Yes
            && parsed
            && header_off + parsed->frame_size <= got) {
        first_frame_crc_valid = verify_frame_crc(
            buf.subspan(header_off, parsed->frame_size));
    }

    const auto measured =
        detect_frame_size_by_sync(buf.subspan(header_off));
    if (parsed) {
        pf.header_valid = true;
        pf.frame_size  = override_size.value_or(parsed->frame_size);
        pf.sample_rate = parsed->sample_rate;
        pf.bitrate     = parsed->bitrate_kbps;
        pf.channels    = channels_from_acmod_lfe(parsed->acmod,
                                                 parsed->lfeon);
        pf.fscod       = parsed->fscod;
        pf.acmod       = parsed->acmod;
        pf.lfeon       = parsed->lfeon;

        if (override_size && *override_size != parsed->frame_size) {
            warn(Msg::WarnFrameSizeOverride, *override_size, parsed->frame_size);
        }
        // На 44.1 кГц размер фрейма чередуется между двумя
        // соседними значениями; фиксированный override почти
        // гарантированно приведёт к рассинхронизации.
        if (override_size && parsed->fscod == 1) {
            warn(Msg::WarnFrameSizeOverride44, *override_size);
        }
        // На 44.1 кГц размер чередуется — distance между синхрословами
        // не совпадает ни с одним одиночным размером, предупреждение
        // было бы ложным.
        if (!override_size && measured
                && *measured != parsed->frame_size
                && parsed->fscod != 1) {
            warn(Msg::WarnFrameSizeMismatch, parsed->frame_size, *measured);
        }
    }
    else if (override_size) {
        pf.frame_size = *override_size;
        warn(Msg::WarnNoHeaderOverride, path_to_utf8(input), *override_size);
    }
    else if (measured) {
        pf.frame_size = *measured;
        warn(Msg::WarnNoHeaderSyncScan, path_to_utf8(input), *measured);
    }
    else {
        return std::unexpected(
            trf(Msg::ErrNoValidSync, path_to_utf8(input)));
    }

    if (!is_valid_frame_size(pf.frame_size))
        return std::unexpected(
            trf(Msg::ErrInvalidFrameSize, pf.frame_size));

    pf.crc_valid = first_frame_crc_valid;
    return pf;
}

// ---------------------------------------------------------------------------
// Вычисление длительности
// ---------------------------------------------------------------------------

[[nodiscard]] double
duration_seconds(std::uint64_t frames,
                 std::uint32_t sample_rate) noexcept
{
    if (sample_rate == 0)
        return 0.0;
    return static_cast<double>(frames)
         * static_cast<double>(AC3_SAMPLES_PER_FRAME)
         / static_cast<double>(sample_rate);
}

// ---------------------------------------------------------------------------
// Валидация пути вывода
// ---------------------------------------------------------------------------

[[nodiscard]] std::optional<std::string>
validate_output_path(const ConvertOptions& opts) {
    using i18n::Msg;
    using i18n::trf;

    std::error_code ec;

    if (fs::is_directory(opts.output, ec))
        return trf(Msg::ErrOutputIsDirectory, path_to_utf8(opts.output));
    if (ec)
        return trf(Msg::ErrCannotStat, path_to_utf8(opts.output),
                   error_message_to_utf8(ec));
    ec.clear();

    if (fs::exists(opts.output, ec) && !opts.force)
        return trf(Msg::ErrOutputExists, path_to_utf8(opts.output));
    if (ec)
        return trf(Msg::ErrCannotStat, path_to_utf8(opts.output),
                   error_message_to_utf8(ec));
    ec.clear();

    if (paths_refer_to_same_file(opts.input, opts.output, ec))
        return trf(Msg::ErrSameFile, path_to_utf8(opts.output));
    if (ec)
        return trf(Msg::ErrCannotComparePaths, error_message_to_utf8(ec));

    return std::nullopt;
}

// ---------------------------------------------------------------------------
// Ядро конвертации
// ---------------------------------------------------------------------------

[[nodiscard]] std::expected<ConvertStats, std::string>
do_convert(const ConvertOptions& opts, const ProbedFile& pf)
{
    using i18n::Msg;
    using i18n::trf;

    // На 44.1 кГц размер AC-3 фрейма чередуется между двумя соседними
    // значениями (ATSC A/52, Table 5.18), поэтому единый фиксированный
    // размер не работает: поток разъезжается уже на втором фрейме.
    // Если заголовок первого фрейма был успешно разобран и пользователь
    // не задал --frame-size, читаем заголовок каждого фрейма отдельно
    // и берём его точный размер.  Иначе (битый заголовок или явный
    // --frame-size) откатываемся к фиксированному размеру pf.frame_size.
    // Per-frame header reading is required only for 44.1 kHz,
    // where the AC-3 frame size alternates between two adjacent
    // values (ATSC A/52, Table 5.18). For 48/32 kHz the size is
    // fixed; reading each header would only waste CPU and risk
    // spurious parse failures on trailing garbage at end of file.
    const bool per_frame = pf.header_valid
                        && pf.fscod == 1
                        && !opts.frame_size_override.has_value();

    const std::uint64_t effective_size =
        pf.file_size - pf.start_offset;
    const std::uint64_t total_frames =
        effective_size / pf.frame_size;
    if (total_frames == 0)
        return std::unexpected(
            std::string(i18n::tr(Msg::ErrNoCompleteFrames)));

    // В per_frame режиме (44.1 кГц) размеры фреймов чередуются,
    // поэтому проверка на кратность фиксированному pf.frame_size
    // дала бы ложное срабатывание.  Проверяем только при
    // фиксированном размере.
    if (!per_frame) {
        if (const auto tail = effective_size % pf.frame_size; tail != 0) {
            warn(Msg::WarnNotMultiple, effective_size, pf.frame_size, tail);
        }
    }

    auto in_e = open_input(opts.input);
    if (!in_e)
        return std::unexpected(in_e.error());
    auto& in = *in_e;

    if (pf.start_offset != 0) {
        in.seekg(static_cast<std::streamoff>(pf.start_offset),
                 std::ios::beg);
        if (!in)
            return std::unexpected(
                trf(Msg::ErrCannotSeekSync, pf.start_offset));
    }

    // Атомарная запись: пишем во временный файл рядом с целевым
    // и переименовываем только после успешного завершения. При
    // ошибке временный файл удаляется, а opts.output остаётся
    // нетронутым (важно для больших файлов).
    fs::path tmp_path = opts.output;
    tmp_path += ".tmp";
    TempFileGuard out_guard(tmp_path);

    auto out_e = open_output(tmp_path);
    if (!out_e)
        return std::unexpected(out_e.error());
    auto& out = *out_e;

    // --- Коэффициент растяжения ---------------------------------------
    const std::int64_t g_num = std::gcd(opts.from_fps.num, opts.to_fps.num);
    const std::int64_t g_den = std::gcd(opts.from_fps.den, opts.to_fps.den);
    const std::int64_t a_num = opts.from_fps.num / g_num;
    const std::int64_t b_num = opts.to_fps.num   / g_num;
    const std::int64_t a_den = opts.from_fps.den / g_den;
    const std::int64_t b_den = opts.to_fps.den   / g_den;

    if (Rational::mul_would_overflow(a_num, b_den)
            || Rational::mul_would_overflow(a_den, b_num))
        return std::unexpected(
            std::string(i18n::tr(Msg::ErrFramerateRatioOverflow)));

    const std::int64_t exp_num = a_num * b_den;
    const std::int64_t exp_den = a_den * b_num;

    if (exp_num <= 0 || exp_den <= 0)
        return std::unexpected(
            std::string(i18n::tr(Msg::ErrInvalidFramerateRatio)));

    if (exp_num > INT64_MAX - exp_den + 1)
        return std::unexpected(
            std::string(i18n::tr(Msg::ErrFramerateRatioTooLarge)));

    // --- Основной цикл -------------------------------------------------
    AlignedArray<std::uint8_t> frame(pf.frame_size);
    if (!frame.ok())
        return std::unexpected(
            trf(Msg::ErrMemoryAllocation,
                std::string("frame buffer")));

    std::int64_t  acc        = exp_den / 2;
    std::uint64_t out_frames = 0;

    const std::uint64_t report_every =
        opts.verbose
            ? std::max<std::uint64_t>(total_frames / 20, 1)
            : UINT64_MAX;

    std::uint64_t input_index = 0;
    std::uint64_t skipped     = 0;
    std::uint64_t silenced    = 0;
    bool          warned_no_template = false;

    while (true) {
        std::uint32_t cur_size = pf.frame_size;

        if (per_frame) {
            std::array<std::uint8_t, AC3_MIN_HEADER_BYTES> hdr{};
            in.read(reinterpret_cast<char*>(hdr.data()),
                    static_cast<std::streamsize>(hdr.size()));
            const auto got_hdr = static_cast<std::size_t>(in.gcount());

            if (got_hdr == 0)
                break;
            if (got_hdr < hdr.size()) {
                if (in.bad())
                    return std::unexpected(
                        trf(Msg::ErrIoErrorFrame, input_index));
                break;
            }

            const auto parsed = parse_ac3_header(hdr);
            if (!parsed) {
                // Invalid header where a frame boundary was
                // expected. If fewer than AC3_MIN_FRAME_BYTES
                // remain, treat it as trailing garbage (ID3
                // tags, padding) and stop, matching the
                // fixed-size path.
                const auto pos = in.tellg();
                bool trailing_garbage = false;
                if (pos == std::streampos(-1)) {
                    trailing_garbage = true;
                } else {
                    const auto pos_u =
                        static_cast<std::uint64_t>(pos);
                    trailing_garbage =
                        pos_u > pf.file_size
                        || pf.file_size - pos_u
                               < AC3_MIN_FRAME_BYTES;
                }
                if (trailing_garbage)
                    break;
                if (!opts.repair)
                    return std::unexpected(
                        trf(Msg::ErrIoErrorFrame,
                            input_index + 1));

                // Repair: we don't know this frame's size, so use
                // the first-frame size pf.frame_size as a hint.
                // Exact for 48/32 kHz, off by at most 2 bytes for
                // 44.1 kHz (alternating sizes) — only affects the
                // single corrupted frame.
                const std::uint32_t repair_size = pf.frame_size;
                const auto silence = get_silence_frame(
                    pf.sample_rate, pf.bitrate, pf.channels, repair_size,
                    pf.header_valid
                        ? std::optional<std::uint8_t>(pf.acmod)
                        : std::nullopt,
                    pf.header_valid
                        ? std::optional<bool>(pf.lfeon)
                        : std::nullopt);

                in.clear();
                in.seekg(
                    -static_cast<std::streamoff>(hdr.size()) + 1,
                    std::ios::cur);
                const bool has_next = scan_for_next_sync(in);

                ++input_index;

                if (!silence.empty() && silence.size() == repair_size) {
                    if (frame.size() < repair_size
                            && !frame.resize(repair_size)) {
                        return std::unexpected(
                            trf(Msg::ErrMemoryAllocation,
                                std::string("frame resize")));
                    }
                    std::copy(silence.begin(), silence.end(),
                              frame.begin());
                    ++silenced;

                    acc += exp_num;
                    while (acc >= exp_den) {
                        out.write(
                            reinterpret_cast<const char*>(frame.data()),
                            static_cast<std::streamsize>(repair_size));
                        if (!out)
                            return std::unexpected(
                                trf(Msg::ErrWriteError, out_frames));
                        ++out_frames;
                        acc -= exp_den;
                    }
                } else {
                    if (!warned_no_template) {
                        warn(Msg::WarnNoSilenceTemplate,
                             pf.sample_rate, pf.bitrate, pf.channels);
                        warned_no_template = true;
                    }
                    ++skipped;
                }

                if (!has_next)
                    break;
                continue;
            }

            cur_size = parsed->frame_size;
            if (cur_size < AC3_MIN_HEADER_BYTES
                    || cur_size > AC3_MAX_FRAME_BYTES)
                return std::unexpected(
                    trf(Msg::ErrInvalidFrameSize, cur_size));

            if (frame.size() < cur_size) {
                if (!frame.resize(cur_size))
                    return std::unexpected(
                        trf(Msg::ErrMemoryAllocation,
                            std::string("frame resize")));
            }
            std::memcpy(frame.data(), hdr.data(), hdr.size());
            in.read(reinterpret_cast<char*>(frame.data() + hdr.size()),
                    static_cast<std::streamsize>(
                        cur_size - hdr.size()));
            if (static_cast<std::size_t>(in.gcount())
                    < cur_size - hdr.size()) {
                if (in.bad())
                    return std::unexpected(
                        trf(Msg::ErrIoErrorFrame, input_index));
                break;
            }
        } else {
            in.read(reinterpret_cast<char*>(frame.data()),
                    static_cast<std::streamsize>(cur_size));
            const auto got = static_cast<std::size_t>(in.gcount());

            if (got == 0)
                break;
            if (got < cur_size) {
                if (in.bad())
                    return std::unexpected(
                        trf(Msg::ErrIoErrorFrame, input_index));
                break;
            }
        }

        ++input_index;

        if (opts.repair) {
            bool corrupted = false;
            bool lost_sync = false;

            const std::span<const std::uint8_t> frame_span(
                frame.data(), cur_size);

            if (!has_ac3_sync(frame_span)) {
                corrupted = true;
                lost_sync = true;
                if (opts.verbose)
                    warn(Msg::VerbLostSync, input_index);
            } else {
                // Дополнительно проверяем разбор заголовка:
                // одного 0x0B77 недостаточно, если тело заголовка
                // повреждено (fscod=3, frmsizecod>37, bsid>8).
                const auto hdr = parse_ac3_header(frame_span);
                if (!hdr) {
                    corrupted = true;
                    if (opts.verbose)
                        warn(Msg::VerbInvalidHeader, input_index);
                } else {
                    const auto crc_ok = verify_frame_crc(frame_span);
                    if (crc_ok && !*crc_ok) {
                        corrupted = true;
                        if (opts.verbose)
                            warn(Msg::VerbCrcMismatch, input_index);
                    }
                }
            }

            if (corrupted) {
                if (lost_sync) {
                    in.clear();
                    in.seekg(-static_cast<std::streamoff>(cur_size) + 1,
                             std::ios::cur);
                    // Even when no next sync is found, fall through and
                    // replace this frame with silence. The next read
                    // returns 0 and the loop exits, preserving duration
                    // for the last corrupted frame — same behaviour as
                    // the per-frame (44.1 kHz) path.
                    (void)scan_for_next_sync(in);
                }

                const auto silence = get_silence_frame(
                    pf.sample_rate, pf.bitrate, pf.channels, cur_size,
                    pf.header_valid
                        ? std::optional<std::uint8_t>(pf.acmod)
                        : std::nullopt,
                    pf.header_valid
                        ? std::optional<bool>(pf.lfeon)
                        : std::nullopt);
                if (!silence.empty() && silence.size() == cur_size) {
                    std::copy(silence.begin(), silence.end(),
                              frame.begin());
                    ++silenced;
                } else {
                    if (!warned_no_template) {
                        warn(Msg::WarnNoSilenceTemplate, pf.sample_rate, pf.bitrate, pf.channels);
                        warned_no_template = true;
                    }
                    ++skipped;
                    continue;
                }
            }
        }

        acc += exp_num;
        while (acc >= exp_den) {
            out.write(reinterpret_cast<const char*>(frame.data()),
                      static_cast<std::streamsize>(cur_size));
            if (!out)
                return std::unexpected(
                    trf(Msg::ErrWriteError, out_frames));
            ++out_frames;
            acc -= exp_den;
        }

        if (opts.verbose && report_every != 0
                && input_index % report_every == 0) {
            warn(Msg::VerbProgress, input_index, total_frames, out_frames);
        }
    }

    out.flush();
    if (!out)
        return std::unexpected(
            std::string(i18n::tr(Msg::ErrWriteFlush)));
    out.close();
    if (out.fail())
        return std::unexpected(
            std::string(i18n::tr(Msg::ErrWriteFlush)));

    // Atomic rename with --force backup, shared with encode.cpp.
    if (const auto err = atomic_replace_file(tmp_path, opts.output,
                                             opts.force)) {
        return std::unexpected(
            trf(Msg::ErrRenameOutput, path_to_utf8(opts.output), *err));
    }
    out_guard.commit();

    ConvertStats s;
    s.input_frames    = input_index;
    s.silenced_frames = silenced;
    s.output_frames   = out_frames;
    s.skipped_frames  = skipped;
    s.frame_size      = pf.frame_size;
    s.sample_rate     = pf.sample_rate;
    s.bitrate_kbps    = pf.bitrate;
    s.channels        = pf.channels;
    s.duration_in     = duration_seconds(input_index, pf.sample_rate);
    s.duration_out    = duration_seconds(out_frames,   pf.sample_rate);
    s.from_fps_value  = opts.from_fps.to_double();
    s.to_fps_value    = opts.to_fps.to_double();
    return s;
}


} // namespace

// ---------------------------------------------------------------------------
// Публичный API: probe
// ---------------------------------------------------------------------------

std::expected<ConvertStats, std::string>
probe(const fs::path& input,
      std::optional<std::uint32_t> frame_size_override) {
    auto pf_e = probe_impl(input, frame_size_override);
    if (!pf_e)
        return std::unexpected(pf_e.error());
    const auto& pf = *pf_e;

    ConvertStats s;
    s.input_frames  =
        (pf.file_size - pf.start_offset) / pf.frame_size;
    s.output_frames = 0;
    s.frame_size    = pf.frame_size;
    s.sample_rate   = pf.sample_rate;
    s.bitrate_kbps  = pf.bitrate;
    s.channels      = pf.channels;
    s.duration_in   = duration_seconds(s.input_frames, pf.sample_rate);
    s.duration_out  = 0.0;
    s.crc_valid     = pf.crc_valid;
    // На 44.1 кГц размер фрейма чередуется между двумя соседними
    // значениями, поэтому деление file_size / frame_size даёт
    // приблизительную оценку (погрешность < 0.1%). Для точного
    // подсчёта требуется сканирование файла (per_frame режим).
    s.input_frames_estimated =
        !pf.header_valid || pf.fscod == 1;
    return s;
}

// ---------------------------------------------------------------------------
// Публичный API: convert
// ---------------------------------------------------------------------------

std::expected<ConvertStats, std::string>
convert(const ConvertOptions& opts) {
    using i18n::Msg;
    using i18n::tr;
    using i18n::trf;

    if (!opts.from_fps.is_valid())
        return std::unexpected(std::string(tr(Msg::ErrInvalidFromFps)));
    if (!opts.to_fps.is_valid())
        return std::unexpected(std::string(tr(Msg::ErrInvalidToFps)));

    if (opts.from_fps == opts.to_fps) {
        warn(Msg::WarnFromEqualsTo);
    }

    if (opts.verbose) {
        warn(Msg::VerbFps, opts.from_fps.to_string(), opts.to_fps.to_string());
        warn(Msg::VerbLang, std::string(i18n::lang_code(i18n::current_lang())));
    }

    auto pf_e = probe_impl(opts.input, opts.frame_size_override,
                           WantCrc::No);
    if (!pf_e)
        return std::unexpected(pf_e.error());
    const auto& pf = *pf_e;

    if (auto err = validate_output_path(opts); err)
        return std::unexpected(*err);

    return do_convert(opts, pf);
}

} // namespace ac3syncer
