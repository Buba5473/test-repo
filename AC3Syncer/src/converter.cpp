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
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <limits>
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
// Результат полного CRC-скана. Единственный носитель этих полей:
// ProbedFile встраивает его вместо дублирующего набора crc_* флагов.
struct CrcScanResult {
    std::uint64_t checked     = 0;
    std::uint64_t failed      = 0;
    std::uint64_t unverified  = 0;
    std::uint64_t resyncs     = 0;
    std::uint64_t frames_seen = 0;
    bool          truncated   = false;
    std::uint64_t trailing_bytes = 0;
    // Байты, оставшиеся непросканированными при усечении скана.
    std::uint64_t unscanned_bytes = 0;
    // Наблюдаемая переменность потока за время полного скана.
    bool          size_varies    = false;
    bool          bitrate_varies = false;
};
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
    // где размер фрейма принимает одно из двух соседних
    // значениями (ATSC A/52, Table 5.18).
    bool header_valid = false;

// Пользователь задал --frame-size: покадровый разбор отключён.
bool size_overridden = false;

// Второй заголовок объявил другой размер -> переменный битрейт.
bool variable_frame_size = false;
    // Реальная переменность битрейта: на 44.1 кГц размер чередуется
    // при постоянном битрейте, поэтому признаки отслеживаются раздельно.
    bool variable_bitrate = false;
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
std::uint8_t bsid  = 0;
std::uint8_t bsmod = 0;
// Метаданные первого фрейма: fallback для шаблона тишины, когда
// повреждённый фрейм короче AC3_MIN_METADATA_BYTES.
Ac3Metadata meta;
    // Full-file CRC scan results. Only populated when
    // probe_impl() was called with full_scan == true and
    // the file had a valid AC-3 header. For 44.1 kHz the
    // per-frame path is used (frame sizes vary).
    bool          crc_was_full_scan  = false;
CrcScanResult crc;

};

// Сколько байт читаем для разведки файла. Должно хватить и на
// заголовок (6..7 байт), и на измерение расстояния между двумя
// синхрословами: максимальный AC3-фрейм в таблице A/52 —
// 1920 16-битных слов = 3840 байт (32 кГц, frmsizecod = 37).
inline constexpr std::size_t kProbeBufferBytes =
AC3_MAX_FRAME_BYTES * 2;
// Caller-owned stdio buffer for the hot frame loops. ifstream already
// buffers, but the default 4-8 KiB underflow buffer costs a virtual
// streambuf round trip every few frames; 256 KiB amortises it further.
inline constexpr std::size_t kIoBufferBytes = 256u * 1024u;

// Предел поиска ведущего мусора при разведке файла. Без него --info на
// большом не-AC3 файле читал бы весь файл целиком. Ресинхронизация в
// --repair этим пределом НЕ ограничена (там нужен весь поток).
inline constexpr std::uint64_t kMaxLeadingScanBytes =
    64ull * 1024ull * 1024ull;

// ---------------------------------------------------------------------------
// Вспомогательные функции
// ---------------------------------------------------------------------------


// Открывает файл для чтения в бинарном режиме с проверкой ошибок.
// Mixed I/O model is deliberate: input uses std::ifstream (buffered,
// seekable, RAII); output uses std::FILE* because create_secure_temp()
// hands out a descriptor and fwrite is the fastest buffered writer.
[[nodiscard]] std::expected<std::ifstream, std::string>
open_input(const fs::path& path, char* io_buf = nullptr,
           std::size_t io_buf_size = 0) {
    std::ifstream in;
    // pubsetbuf must precede open(); the buffer must outlive the stream.
    if (io_buf && io_buf_size)
        in.rdbuf()->pubsetbuf(io_buf,
                              static_cast<std::streamsize>(io_buf_size));
    in.open(path, std::ios::binary);
    if (!in)
        return std::unexpected(
            i18n::trf(i18n::Msg::ErrCannotOpenInput, path_to_utf8(path)));
return in;
}
// 64-bit-safe seek: on ILP32 std::streamoff may be 32-bit; refuse offsets
// that would silently truncate instead of seeking to a wrong position.
[[nodiscard]] bool
seek64(std::ifstream& in, std::uint64_t off) {
if (off > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max()))
return false;
in.clear();
in.seekg(static_cast<std::streamoff>(off), std::ios::beg);
return static_cast<bool>(in);
}
// Resync confirmation: a second valid header at +frame_size (same fscod)
// rejects false 0x0B77 in garbage. EOF/truncated next frame still confirms
// framing (last frame). VBR-safe: only fscod must match, not bitrate.
enum class SyncConfirm { Yes, No, Eof };
[[nodiscard]] SyncConfirm
confirm_next_header(std::ifstream& in, std::uint64_t abs, const Ac3Header& h) {
    if (seek64(in, abs + h.frame_size)) {
        std::array<std::uint8_t, AC3_MIN_HEADER_BYTES> b{};
        in.read(reinterpret_cast<char*>(b.data()),
                static_cast<std::streamsize>(b.size()));
        // I/O error is not EOF: do not confirm on a broken read.
        if (in.bad())
            return SyncConfirm::No;
        if (static_cast<std::size_t>(in.gcount()) == b.size()) {
            const auto h2 = parse_ac3_header(b);
            if (h2 && h2->fscod == h.fscod)
                return SyncConfirm::Yes;
        }
    }
    if (!seek64(in, abs))
        return SyncConfirm::Eof;
    std::array<std::uint8_t, AC3_MAX_FRAME_BYTES> f{};
    in.read(reinterpret_cast<char*>(f.data()),
            static_cast<std::streamsize>(h.frame_size));
    if (in.bad())
        return SyncConfirm::No;
    const auto got = static_cast<std::size_t>(in.gcount());
    if (got < h.frame_size)
        return SyncConfirm::Eof;
    const auto crc = verify_frame_crc(
        std::span<const std::uint8_t>(f.data(), got));
    return (crc.has_value() && *crc) ? SyncConfirm::Yes : SyncConfirm::No;
}

// ---------------------------------------------------------------------------
// Разведка файла
// ---------------------------------------------------------------------------
// Сканирует поток вперёд до следующего *валидного* AC-3-заголовка.
// Читает блоками по 8 КБ и переносит хвост в 6 байт между блоками, поэтому
// заголовок, пересекающий границу блока, не теряется. Одного syncword
// недостаточно: каждый кандидат проверяется через parse_ac3_header().
// После успеха поток позиционирован на первый байт syncword.
[[nodiscard]] bool
scan_for_next_sync(std::ifstream& in,
                   std::uint64_t max_scan_bytes = 0) {
    constexpr std::size_t kChunk = 8192;
    std::array<std::uint8_t, kChunk + AC3_MIN_HEADER_BYTES> buf{};
    std::size_t carry = 0;
    std::uint64_t scanned = 0;
    // first_parse_valid: fallback when no candidate earns a strong
    // confirmation (next header or CRC).
    std::optional<std::uint64_t> first_parse_valid;
    auto fallback_exit = [&]() -> bool {
        if (first_parse_valid && seek64(in, *first_parse_valid))
            return true;
        in.clear();
        return false;
    };
    while (true) {
        const auto pos = in.tellg();
        if (pos == std::streampos(-1))
            return fallback_exit();
        const auto base = static_cast<std::uint64_t>(pos) - carry;
        in.read(reinterpret_cast<char*>(buf.data() + carry),
                static_cast<std::streamsize>(kChunk));
        const auto got = static_cast<std::size_t>(in.gcount());
        if (got == 0)
            return fallback_exit();
        const std::size_t avail = carry + got;
        const std::span<const std::uint8_t> window(buf.data(), avail);
        for (std::size_t from = 0;;) {
            const auto hit = find_ac3_sync(window, from);
            if (!hit)
                break;
            if (*hit + AC3_MIN_HEADER_BYTES > avail)
                break;
            if (const auto h = parse_ac3_header(window.subspan(*hit))) {
                if (!first_parse_valid)
                    first_parse_valid = base + *hit;
                if (confirm_next_header(in, base + *hit, *h) != SyncConfirm::No)
                    return seek64(in, base + *hit);
            }
            from = *hit + 2;
        }
        scanned += static_cast<std::uint64_t>(got);
        if (max_scan_bytes != 0 && scanned >= max_scan_bytes)
            return fallback_exit();
        carry = std::min<std::size_t>(AC3_MIN_HEADER_BYTES - 1, avail);
        std::memmove(buf.data(), buf.data() + (avail - carry), carry);
        if (!seek64(in, base + avail))
            return fallback_exit();
    }
}


// Читает окно разведки, парсит AC3-заголовок и возвращает буфер,
// число прочитанных байт и смещение первого валидного заголовка.
struct ProbeBufferResult {
AlignedArray<std::uint8_t> buf;
std::size_t got = 0;
std::size_t header_off = 0;
// Абсолютное смещение начала buf в файле. Ненулевое, когда окно
// разведки перечитано после длинного ведущего мусора.
std::size_t start = 0;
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
            trf(Msg::ErrMemoryAllocation, std::string("probe buffer")));

    auto in_e = open_input(input);
    if (!in_e)
        return std::unexpected(in_e.error());
    auto& in = *in_e;

    in.read(reinterpret_cast<char*>(header.data()),
            static_cast<std::streamsize>(probe_bytes));
    if (in.bad())
        return std::unexpected(trf(Msg::ErrInputRead, path_to_utf8(input)));

    const std::size_t got = static_cast<std::size_t>(in.gcount());
    if (got < AC3_MIN_HEADER_BYTES)
        return std::unexpected(std::string(i18n::tr(Msg::ErrInputTooSmallHeader)));

    const std::span<const std::uint8_t> buf(header.data(), got);
    std::optional<Ac3Header> parsed = parse_ac3_header(buf);
    std::size_t header_off = 0;

    if (!parsed) {
        if (const auto loc = find_ac3_header(buf); loc && loc->offset > 0) {
            header_off = loc->offset;
            parsed     = loc->header;
            warn(Msg::WarnLeadingBytes, header_off);
        }
    }

    if (parsed)
        return ProbeBufferResult{ std::move(header), got, header_off, 0,
                                  std::move(parsed) };

    // Ведущий мусор может превышать окно разведки: продолжаем поиск ТЕМ ЖЕ
// потоком (без повторного open на сетевых ФС). Отступаем на 6 байт, чтобы
// заголовок, пересекающий границу окна, не потерялся.
auto& tail_in = in;
const auto resume =
got - std::min<std::size_t>(AC3_MIN_HEADER_BYTES - 1, got);
tail_in.clear();
tail_in.seekg(static_cast<std::streamoff>(resume), std::ios::beg);
if (!tail_in || !scan_for_next_sync(tail_in, kMaxLeadingScanBytes))
        return ProbeBufferResult{ std::move(header), got, 0, 0, std::nullopt };

    const auto pos = tail_in.tellg();
    if (pos == std::streampos(-1))
        return ProbeBufferResult{ std::move(header), got, 0, 0, std::nullopt };
    const auto abs_off = static_cast<std::uint64_t>(pos);
    if (abs_off >= file_size)
        return ProbeBufferResult{ std::move(header), got, 0, 0, std::nullopt };

    const auto want = static_cast<std::size_t>(
        std::min<std::uintmax_t>(file_size - abs_off, kProbeBufferBytes));
    AlignedArray<std::uint8_t> tail(want);
    if (!tail.ok() || tail.empty())
        return ProbeBufferResult{ std::move(header), got, 0, 0, std::nullopt };

    tail_in.clear();
    tail_in.seekg(static_cast<std::streamoff>(abs_off), std::ios::beg);
    tail_in.read(reinterpret_cast<char*>(tail.data()),
                 static_cast<std::streamsize>(want));
    const auto got2 = static_cast<std::size_t>(tail_in.gcount());
    auto h2 = parse_ac3_header(std::span<const std::uint8_t>(tail.data(), got2));
    if (!h2)
        return ProbeBufferResult{ std::move(header), got, 0, 0, std::nullopt };

    warn(Msg::WarnLeadingBytes, abs_off);
    return ProbeBufferResult{ std::move(tail), got2, 0,
                              static_cast<std::size_t>(abs_off), std::move(h2) };
}

// Управляет вычислением CRC первого фрейма в probe_impl().
//   Yes — для probe() (--info): CRC показывается пользователю.
//   No  — для convert(): результат не используется, а верификация
//         требует полного прохода по фрейму (до 3840 байт).
enum class WantCrc { Yes, No };



    // Классификация «хвоста» после последнего полного кадра при BadHeader.
// Единая точка для do_convert() и scan_all_frame_crcs().
    struct BadHeaderTail {
    bool          is_tail = false;
    std::uint64_t bytes   = 0;
    };
    // Короткий хвост считается паддингом только если он однороден (все байты
// равны: 0x00 или 0xFF). Неоднородный хвост без syncword — повреждённый
// кадр с разрушенным синхрословом: он обязан идти через repair/resync,
// а не молча проглатываться как паддинг.
[[nodiscard]] bool
short_tail_is_uniform_fill(std::ifstream& in, std::streampos pos,
std::uint64_t file_size, std::uint32_t got) noexcept
{
if (pos == std::streampos(-1) || got == 0)
return false;
const auto p = static_cast<std::uint64_t>(pos);
if (p < got || p > file_size)
return false;
const auto start = p - got;
const auto len = file_size - start;
if (len == 0 || len >= AC3_MIN_FRAME_BYTES)
return false;
std::array<std::uint8_t, AC3_MIN_FRAME_BYTES + AC3_MIN_HEADER_BYTES> buf{};
in.clear();
in.seekg(static_cast<std::streamoff>(start), std::ios::beg);
if (!in)
return false;
in.read(reinterpret_cast<char*>(buf.data()),
static_cast<std::streamsize>(len));
const auto n = static_cast<std::size_t>(in.gcount());
in.clear();
in.seekg(pos, std::ios::beg);
if (n != len)
return false;
// SIMD-friendly uniformity check (memcmp vectorises; byte loop did not).
return std::memcmp(buf.data(), buf.data() + 1, n - 1) == 0;
}
// a short remainder is padding only
// when it does not start with a syncword. A damaged last frame still
// begins with 0x0B77 and must go through repair/resync, not be swallowed.
[[nodiscard]] BadHeaderTail
classify_bad_header_tail(std::ifstream& in, bool per_frame,
std::uint64_t file_size,
std::uint32_t got, bool sync_present) noexcept
{
const auto pos = in.tellg();
if (pos == std::streampos(-1))
return {};
const auto p = static_cast<std::uint64_t>(pos);
    // Фиксированная сетка (--frame-size): полный read не может выйти за
    // границу окадрированного диапазона, поэтому «хвост» здесь невозможен —
    // неполный кадр приходит как FrameStatus::Short.
    if (!per_frame)
        return {};
    // Хвост, начинающийся с валидного syncword, — повреждённый кадр, а не
    // паддинг. Флаг приходит из read_next_frame(): buf на ветке BadHeader
    // не заполняется.
    if (sync_present || !short_tail_is_uniform_fill(in, pos, file_size, got))
return {};
    if (p > file_size || file_size - p >= AC3_MIN_FRAME_BYTES)
        return {};
    return {true, got + (file_size - p)};
}


// ---------------------------------------------------------------------------
// Единый покадровый ридер
// ---------------------------------------------------------------------------
// Используется и do_convert(), и scan_all_frame_crcs(): логика «прочитать
// заголовок → узнать размер → дочитать тело» существует ровно в одном месте.
// per_frame обязателен не только для 44.1 кГц (два возможных размера), но и
// для VBR-потоков на любой частоте: frmsizecod там меняется покадрово.
enum class FrameStatus { Ok, Eof, Short, BadHeader, IoError, NoMemory };

struct FrameRead {
    FrameStatus   status = FrameStatus::Eof;
    std::uint32_t size   = 0;   // размер фрейма (Ok) либо число прочитанных байт
    // syncword seen in a rejected header
    bool sync_present = false;
// Parsed header for Ok frames: callers reuse it instead of re-parsing.
std::optional<Ac3Header> header;
};

[[nodiscard]] FrameRead
read_next_frame(std::ifstream& in,
                AlignedArray<std::uint8_t>& buf,
                bool per_frame,
                std::uint32_t fixed_size)
{
    // Сбой носителя отличается от конца файла: badbit означает, что данных
    // больше не будет, но и конца файла не было.
    if (in.bad())
        return { FrameStatus::IoError, 0, false, std::nullopt };

    if (!per_frame) {
        if (buf.size() < fixed_size && !buf.resize(fixed_size))
            return { FrameStatus::NoMemory, fixed_size, false, std::nullopt };
        in.read(reinterpret_cast<char*>(buf.data()),
                static_cast<std::streamsize>(fixed_size));
        if (in.bad())
            return { FrameStatus::IoError, 0, false, std::nullopt };
        const auto got = static_cast<std::size_t>(in.gcount());
        if (got == 0)
            return { FrameStatus::Eof, 0, false, std::nullopt };
        if (got < fixed_size)
            return { FrameStatus::Short, static_cast<std::uint32_t>(got),
false, std::nullopt };
        const std::span<const std::uint8_t> f(buf.data(), fixed_size);
        const auto h = parse_ac3_header(f);
if (!has_ac3_sync(f) || !h)
return { FrameStatus::BadHeader, fixed_size, has_ac3_sync(f),
std::nullopt };
return { FrameStatus::Ok, fixed_size, false, h };
    }

    // Один буферный вызов на кадр: читаем минимум A/52 (128 Б) сразу в
// рабочий буфер, парсим заголовок на месте и дочитываем только хвост
// больших кадров. Вдвое меньше вызовов streambuf на горячем пути.
if (buf.size() < AC3_MIN_FRAME_BYTES && !buf.resize(AC3_MIN_FRAME_BYTES))
return { FrameStatus::NoMemory, 0, false, std::nullopt };
in.read(reinterpret_cast<char*>(buf.data()),
static_cast<std::streamsize>(AC3_MIN_FRAME_BYTES));
if (in.bad())
return { FrameStatus::IoError, 0, false, std::nullopt };
const auto got = static_cast<std::size_t>(in.gcount());
if (got == 0)
return { FrameStatus::Eof, 0, false, std::nullopt };
if (got < AC3_MIN_HEADER_BYTES)
return { FrameStatus::Short, static_cast<std::uint32_t>(got),
false, std::nullopt };
const std::span<const std::uint8_t> head(buf.data(), got);
const auto parsed = parse_ac3_header(head);
if (!parsed || !is_valid_frame_size(parsed->frame_size))
return { FrameStatus::BadHeader, static_cast<std::uint32_t>(got),
has_ac3_sync(head), std::nullopt };
const std::uint32_t cur = parsed->frame_size;
if (got >= cur)
return { FrameStatus::Ok, cur, false, parsed };
if (buf.size() < cur && !buf.resize(cur))
return { FrameStatus::NoMemory, cur, false, std::nullopt };
in.read(reinterpret_cast<char*>(buf.data() + got),
static_cast<std::streamsize>(cur - got));
if (in.bad())
return { FrameStatus::IoError, 0, false, std::nullopt };
const auto got_body = static_cast<std::size_t>(in.gcount());
if (got_body < cur - got)
// Возвращается число реально прочитанных байт.
return { FrameStatus::Short, static_cast<std::uint32_t>(got + got_body),
false, std::nullopt };
return { FrameStatus::Ok, cur, false, parsed };
}

// ---------------------------------------------------------------------------
// Общая ресинхронизация после BadHeader
// ---------------------------------------------------------------------------
// Единственная реализация seek-back + поиска следующего заголовка для
// do_convert() и scan_all_frame_crcs(): сначала валидный заголовок ищется
// внутри отбракованного блока (fixed-grid), иначе поток сканируется вперёд.
struct ResyncResult {
bool has_next = false;
std::streampos before{};
};
[[nodiscard]] ResyncResult
resync_to_next_header(std::ifstream& in,
const AlignedArray<std::uint8_t>& buf,
const FrameRead& fr,
bool per_frame)
{
ResyncResult r;
in.clear();
std::optional<std::size_t> inbuf;
if (!per_frame && fr.size > AC3_MIN_HEADER_BYTES)
inbuf = find_ac3_header_offset(
std::span<const std::uint8_t>(buf.data() + 1, fr.size - 1), 0);
if (inbuf)
in.seekg(-static_cast<std::streamoff>(fr.size)
+ static_cast<std::streamoff>(*inbuf) + 1, std::ios::cur);
else
in.seekg(-static_cast<std::streamoff>(fr.size) + 1, std::ios::cur);
r.before = in.tellg();
r.has_next = inbuf ? static_cast<bool>(in) : scan_for_next_sync(in);
return r;
}
[[nodiscard]] std::expected<CrcScanResult, std::string>
scan_all_frame_crcs(const fs::path& input, const ProbedFile& pf,
bool verbose);

[[nodiscard]] std::expected<ProbedFile, std::string>
probe_impl(const fs::path& input,
           std::optional<std::uint32_t> override_size,
           WantCrc want_crc = WantCrc::Yes,
           bool full_scan = false,
           bool verbose = false)
{
    using i18n::Msg;
    using i18n::trf;

    if (override_size && !is_valid_frame_size(*override_size))
        return std::unexpected(trf(Msg::ErrInvalidFrameSize, *override_size));

    std::error_code ec;
    if (!fs::exists(input, ec) || ec)
        return std::unexpected(trf(Msg::ErrInputDoesNotExist, path_to_utf8(input)));
    if (!fs::is_regular_file(input, ec) || ec)
        return std::unexpected(trf(Msg::ErrInputNotRegular, path_to_utf8(input)));
    const auto size = fs::file_size(input, ec);
    if (ec)
        return std::unexpected(trf(Msg::ErrCannotStat, path_to_utf8(input),
                                   error_message_to_utf8(ec)));
    if (size < AC3_MIN_FRAME_BYTES)
        return std::unexpected(trf(Msg::ErrInputTooSmall, path_to_utf8(input)));

    auto pr_e = read_probe_buffer(input, size);
    if (!pr_e)
        return std::unexpected(pr_e.error());
    auto pr = std::move(*pr_e);
    auto header = std::move(pr.buf);
    const std::size_t got        = pr.got;
    const std::size_t header_off = pr.header_off;

    ProbedFile pf;
    pf.file_size       = size;
    pf.size_overridden = override_size.has_value();
    const std::span<const std::uint8_t> buf(header.data(), got);
    std::optional<Ac3Header> parsed = std::move(pr.header);
    if (parsed)
        pf.start_offset = pr.start + header_off;

    std::optional<bool> first_frame_crc_valid;
    // Расстояние между синхрословами нужно только без --frame-size:
    // при заданном override результат измерения не используется.
    const std::optional<std::uint32_t> measured =
    (override_size || !parsed)
    ? std::nullopt
    : detect_frame_size_by_sync(buf.subspan(header_off));

    if (parsed) {
        pf.header_valid = true;
        pf.frame_size  = override_size.value_or(parsed->frame_size);
        pf.sample_rate = parsed->sample_rate;
        pf.bitrate     = parsed->bitrate_kbps;
        pf.channels    = channels_from_acmod_lfe(parsed->acmod, parsed->lfeon);
        pf.fscod       = parsed->fscod;
        pf.acmod       = parsed->acmod;
pf.lfeon       = parsed->lfeon;
pf.bsid        = parsed->bsid;
pf.bsmod       = parsed->bsmod;
if (const auto m = parse_ac3_metadata(buf.subspan(header_off)); m)
            pf.meta = *m;
        else if (header_off + pf.frame_size > got) {
            auto mf = open_input(input);
            if (mf) {
                AlignedArray<std::uint8_t> fb(pf.frame_size);
                if (fb.ok()) {
                    mf->seekg(static_cast<std::streamoff>(pf.start_offset));
                    mf->read(reinterpret_cast<char*>(fb.data()),
                             static_cast<std::streamsize>(pf.frame_size));
                    if (static_cast<std::size_t>(mf->gcount()) == pf.frame_size)
                        if (const auto m2 = parse_ac3_metadata(
                                std::span<const std::uint8_t>(fb.data(), fb.size())); m2)
                            pf.meta = *m2;
                }
            }
        }

        if (override_size && *override_size != parsed->frame_size)
            warn(Msg::WarnFrameSizeOverride, *override_size, parsed->frame_size);
        if (override_size && parsed->fscod == 1)
            warn(Msg::WarnFrameSizeOverride44, *override_size);
        // Расхождение с расстоянием между синхрословами оценивается ниже,
// ПОСЛЕ скана окна: у VBR-потока второй фрейм легально другого размера.

        // Сканируем все заголовки в окне разведки: VBR может начаться
        // не со второго фрейма. Для 44.1 кГц переменность верна всегда.
        if (!override_size) {
            std::size_t off = header_off + parsed->frame_size;
            while (off + AC3_MIN_HEADER_BYTES <= got) {
                const auto h2 = parse_ac3_header(buf.subspan(off));
                if (!h2) break;
                if (h2->frame_size   != parsed->frame_size)   pf.variable_frame_size = true;
            if (h2->bitrate_kbps != parsed->bitrate_kbps) pf.variable_bitrate = true;
            if (pf.variable_frame_size && pf.variable_bitrate) break;
                off += h2->frame_size;
            }
            if (pf.variable_frame_size && parsed->fscod != 1)
warn(Msg::WarnVariableFrameSize);
else if (measured && *measured != parsed->frame_size
&& parsed->fscod != 1)
warn(Msg::WarnFrameSizeMismatch, parsed->frame_size, *measured);
        }
    }
    else if (override_size) {
        pf.frame_size = *override_size;
        warn(Msg::WarnNoHeaderOverride, path_to_utf8(input), *override_size);
    }
    else {
        return std::unexpected(trf(Msg::ErrNoValidSync, path_to_utf8(input)));
    }

    if (!is_valid_frame_size(pf.frame_size))
        return std::unexpected(trf(Msg::ErrInvalidFrameSize, pf.frame_size));

    if (override_size && pf.header_valid
        && !is_frame_size_for_rate(pf.sample_rate, *override_size))
        warn(Msg::WarnFrameSizeNotForRate, *override_size, pf.sample_rate);

    if (want_crc == WantCrc::Yes
        && (!full_scan || !pf.header_valid)
        && header_off + pf.frame_size <= got)
        first_frame_crc_valid =
            verify_frame_crc(buf.subspan(header_off, pf.frame_size));

    if (full_scan) {
        // --frame-size gives a trustworthy grid even when no header
        // parses: scan with resync instead of checking one frame only.
        if (pf.header_valid || pf.size_overridden) {
            auto scan_e = scan_all_frame_crcs(input, pf, verbose);
            if (!scan_e)
                return std::unexpected(scan_e.error());
            pf.crc = *scan_e;
pf.crc_was_full_scan     = true;
            pf.variable_frame_size = pf.variable_frame_size || scan_e->size_varies;
            pf.variable_bitrate    = pf.variable_bitrate    || scan_e->bitrate_varies;
            if (scan_e->truncated)
                warn(Msg::WarnCrcScanTruncated,
scan_e->frames_seen + scan_e->resyncs,
scan_e->unscanned_bytes);
            if (scan_e->trailing_bytes)
                warn(Msg::WarnTrailingBytes, scan_e->trailing_bytes);
        } else {
            warn(Msg::WarnCannotFullScan);
        }
    }

    pf.crc_valid = first_frame_crc_valid;
    return pf;
}

// ---------------------------------------------------------------------------
// Full-file CRC scan (--info --repair)
// ---------------------------------------------------------------------------
// Устойчив к битым заголовкам: ресинхронизация тем же
// scan_for_next_sync(), что и do_convert(). Фреймы с
// неподтверждённой длиной попадают в unverified, а не в failed.
[[nodiscard]] std::expected<CrcScanResult, std::string>
scan_all_frame_crcs(const fs::path& input, const ProbedFile& pf,
                    bool verbose)
{
    using i18n::Msg;
    using i18n::trf;

    AlignedArray<char> io_buf(kIoBufferBytes);
    auto in_e = open_input(input, io_buf.data(), io_buf.size());
    if (!in_e)
        return std::unexpected(in_e.error());
    auto& in = *in_e;
    if (pf.start_offset != 0) {
if (!seek64(in, pf.start_offset))
return std::unexpected(trf(Msg::ErrCannotSeekSync, pf.start_offset));
    }

    const bool per_frame = pf.header_valid && !pf.size_overridden;

    // Pre-sized to the A/52 maximum: VBR frames never resize in the hot
    // loop, and 3.8 KiB is negligible.
    AlignedArray<std::uint8_t> buf(AC3_MAX_FRAME_BYTES);
    if (!buf.ok())
        return std::unexpected(
            trf(Msg::ErrMemoryAllocation, std::string("crc scan buffer")));

    CrcScanResult r;
    std::uint32_t first_size = 0, first_br = 0;
    while (true) {
        const auto fr = read_next_frame(in, buf, per_frame, pf.frame_size);

        if (fr.status == FrameStatus::Eof)
            break;
        if (fr.status == FrameStatus::NoMemory)
            return std::unexpected(
                trf(Msg::ErrMemoryAllocation, std::string("crc scan buffer")));
        if (fr.status == FrameStatus::IoError)
            return std::unexpected(trf(Msg::ErrIoErrorFrame, r.frames_seen));
        if (fr.status == FrameStatus::Short) {
            // Неполный фрейм в самом конце файла — паддинг, а не обрыв скана.
            const auto pos = in.tellg();
            const bool at_eof = in.eof() && pos != std::streampos(-1)
                && static_cast<std::uint64_t>(pos) >= pf.file_size;
            if (at_eof) {
    // A truncated final frame whose intact header declares a larger
    // size is a damaged frame (convert --repair silences it), not
    // padding: count it so scan and convert agree on frame counts.
    const auto th = (per_frame && fr.size >= AC3_MIN_HEADER_BYTES)
        ? parse_ac3_header(std::span<const std::uint8_t>(buf.data(), fr.size))
        : std::nullopt;
    if (th && th->frame_size > fr.size) {
        ++r.frames_seen;
        ++r.unverified;
    } else {
        r.trailing_bytes += fr.size;
    }
} else {
                r.truncated = true;
                if (pos != std::streampos(-1)
                    && static_cast<std::uint64_t>(pos) < pf.file_size)
                    r.unscanned_bytes =
                        pf.file_size - static_cast<std::uint64_t>(pos);
            }
            break;
        }
        if (fr.status == FrameStatus::BadHeader) {
            const auto tail = classify_bad_header_tail(in, per_frame, pf.file_size, fr.size, fr.sync_present);
            if (tail.is_tail) {
                r.trailing_bytes += tail.bytes;
                break;
            }
            const auto rs = resync_to_next_header(in, buf, fr, per_frame);
if (!rs.has_next) {
            r.truncated = true;
            const auto tp = in.tellg();
            if (tp != std::streampos(-1)
                && static_cast<std::uint64_t>(tp) < pf.file_size)
                r.unscanned_bytes =
                    pf.file_size - static_cast<std::uint64_t>(tp);
            break;
        }
            ++r.resyncs;
            continue;
        }

        ++r.frames_seen;
        // Окно разведки видит только начало потока; полный скан
        // уточняет переменность по всем кадрам.
        if (const auto& h = fr.header; h) {
if (first_size == 0) {
first_size = h->frame_size;
first_br   = h->bitrate_kbps;
} else {
if (h->frame_size   != first_size) r.size_varies    = true;
if (h->bitrate_kbps != first_br)   r.bitrate_varies = true;
}
}
        const std::span<const std::uint8_t> frame(buf.data(), fr.size);
        if (const auto v = verify_frame_crc(frame); v.has_value()) {
            ++r.checked;
            if (!*v)
                ++r.failed;
        } else {
            ++r.unverified;
        }
        if (verbose && (r.frames_seen % 4096u) == 0)
            warn(Msg::VerbCrcScanProgress, r.frames_seen, r.failed);
    }
    return r;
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
// Ядро конвертации
// ---------------------------------------------------------------------------

[[nodiscard]] std::expected<ConvertStats, std::string>
do_convert(const ConvertOptions& opts, const ProbedFile& pf)
{
    using i18n::Msg;
    using i18n::trf;

    // Покадровый разбор заголовка нужен всегда, когда заголовок валиден и
    // пользователь не задал жёсткий размер: на 44.1 кГц размер принимает одно из двух значений,
    // а в VBR-потоке frmsizecod меняется покадрово на любой частоте.
    const bool per_frame = pf.header_valid && !pf.size_overridden;

    const std::uint64_t effective_size = pf.file_size - pf.start_offset;
    const std::uint64_t total_frames   = effective_size / pf.frame_size;
    if (total_frames == 0)
        return std::unexpected(std::string(i18n::tr(Msg::ErrNoCompleteFrames)));


    if (!per_frame) {
        if (const auto tail = effective_size % pf.frame_size; tail != 0)
            warn(Msg::WarnNotMultiple, effective_size, pf.frame_size, tail);
    }

    AlignedArray<char> io_buf(kIoBufferBytes);
    auto in_e = open_input(opts.input, io_buf.data(), io_buf.size());
    if (!in_e)
        return std::unexpected(in_e.error());
    auto& in = *in_e;

    if (pf.start_offset != 0) {
if (!seek64(in, pf.start_offset))
return std::unexpected(trf(Msg::ErrCannotSeekSync, pf.start_offset));
    }

    // name + creation in one atomic step.
    // the guard must outlive the handle.
    // Locals are destroyed in reverse declaration order, so ~ScopedFile
    // closes the FILE* before ~TempFileGuard removes the file. Win32
    // cannot delete an open file.
    TempFileGuard out_guard;
    auto tmp = create_secure_temp(opts.output);
    if (tmp.path.empty() || !tmp.file.get())
        return std::unexpected(tmp.error
            ? trf(Msg::ErrCannotCreateOutput, path_to_utf8(opts.output),
                  error_message_to_utf8(tmp.error))
            : trf(Msg::ErrTempNameExhausted, path_to_utf8(opts.output)));
    out_guard.arm(tmp.path);
    std::FILE* out = tmp.file.get();

    const std::int64_t g_num = std::gcd(opts.from_fps.num, opts.to_fps.num);
    const std::int64_t g_den = std::gcd(opts.from_fps.den, opts.to_fps.den);
    const std::int64_t a_num = opts.from_fps.num / g_num;
    const std::int64_t b_num = opts.to_fps.num   / g_num;
    const std::int64_t a_den = opts.from_fps.den / g_den;
    const std::int64_t b_den = opts.to_fps.den   / g_den;

    if (Rational::mul_would_overflow(a_num, b_den)
        || Rational::mul_would_overflow(a_den, b_num))
        return std::unexpected(std::string(i18n::tr(Msg::ErrFramerateRatioOverflow)));

    const std::int64_t exp_num = a_num * b_den;
    const std::int64_t exp_den = a_den * b_num;
    if (exp_num <= 0 || exp_den <= 0)
        return std::unexpected(std::string(i18n::tr(Msg::ErrInvalidFramerateRatio)));
    // Invariant: after every while-loop acc < exp_den, hence
    // acc <= exp_den - 1 and acc + exp_num <= exp_den - 1 + exp_num.
    // The guard below holds exactly when that sum is <= INT64_MAX,
    // so it is tight — not an approximation.
    if (exp_num > INT64_MAX - exp_den + 1)
        return std::unexpected(std::string(i18n::tr(Msg::ErrFramerateRatioTooLarge)));

    AlignedArray<std::uint8_t> frame(per_frame ? AC3_MAX_FRAME_BYTES
                                             : pf.frame_size);
    if (!frame.ok())
        return std::unexpected(
            trf(Msg::ErrMemoryAllocation, std::string("frame buffer")));

    std::int64_t  acc         = exp_den / 2;   // round-to-nearest
    std::uint64_t out_frames  = 0;
    std::uint64_t resync_lost = 0;
std::uint64_t resync_byte_carry = 0;
    std::uint64_t input_index = 0;
    std::uint64_t resync_events = 0;
    std::uint64_t skipped     = 0;
    std::uint64_t silenced    = 0;
    bool          warned_no_template = false;
    bool          warned_bsid        = false;
    bool          warned_cfg_change  = false;

    const std::uint64_t report_every =
        opts.verbose ? std::max<std::uint64_t>(total_frames / 20, 1) : UINT64_MAX;

    // Единый аккумулятор Bresenham: write=true эмитит кадры, write=false
// только потребляет бюджет (пропущенный фрейм остаётся привязанным
// к входной временной шкале).
auto advance = [&](bool write, const std::uint8_t* data,
std::uint32_t size) -> std::optional<std::string> {
acc += exp_num;
while (acc >= exp_den) {
if (write) {
if (std::fwrite(data, 1, size, out) != size)
return trf(Msg::ErrWriteError, out_frames);
++out_frames;
}
acc -= exp_den;
}
return std::nullopt;
};

    // Конфигурация шаблона тишины. Обновляется по каждому
// целому кадру (в VBR-потоке frmsizecod и метаданные
// меняются покадрово) и служит явным fallback для кадра
// с разрушенным заголовком.
    struct SilenceCfg {
        std::uint32_t sr = 0, br = 0, ch = 0, size = 0;
        std::optional<std::uint8_t> acmod;
        std::optional<bool>         lfe;
        Ac3Metadata   meta{};
        std::uint8_t  bsmod = 0;
    };
    SilenceCfg cfg;
    cfg.sr = pf.sample_rate; cfg.br = pf.bitrate; cfg.ch = pf.channels;
    cfg.size = pf.frame_size;
    cfg.meta = pf.meta;      cfg.bsmod = pf.bsmod;
    if (pf.header_valid) { cfg.acmod = pf.acmod; cfg.lfe = pf.lfeon; }

    // trust_meta == false: заголовок цел, но CRC не подтверждён —
    // метаданные могут быть испорчены и не наследуются шаблоном.
    auto observe_frame = [&](const std::optional<Ac3Header>& h,
std::span<const std::uint8_t> f,
bool trust_meta) {
if (h) {
            cfg.sr   = h->sample_rate;
            cfg.br   = h->bitrate_kbps;
            cfg.ch   = channels_from_acmod_lfe(h->acmod, h->lfeon);
            cfg.size = h->frame_size;
            cfg.acmod = h->acmod;
            cfg.lfe   = h->lfeon;
            cfg.bsmod = h->bsmod;
        }
        if (trust_meta) {
            if (const auto m = parse_ac3_metadata(f); m)
                cfg.meta = *m;
        }
    };

    auto silence_for = [&](std::uint32_t size) -> std::span<const std::uint8_t>
    {
        if (!warned_bsid && cfg.meta.bsid != 6 && cfg.meta.bsid != 8) {
            warn(Msg::WarnSilenceBsid, static_cast<unsigned>(cfg.meta.bsid));
            warned_bsid = true;
        }
        const auto s = get_silence_frame(cfg.sr, cfg.br, cfg.ch, size,
                                         cfg.acmod, cfg.lfe, cfg.meta, cfg.bsmod);
        if (s.empty() || s.size() != size) {
            if (!warned_no_template) {
                warn(Msg::WarnNoSilenceTemplate, cfg.sr, cfg.br, cfg.ch);
                warned_no_template = true;
            }
            return {};
        }
        return s;
    };

// Returns the number of whole frames the resync discarded, so the
    // caller can consume their accumulator budget (input timeline).
    auto account_resync = [&](std::streampos before,
                              std::uint32_t cur_size) -> std::uint64_t {
        const auto after = in.tellg();
        if (before == std::streampos(-1) || after == std::streampos(-1)
            || after <= before || cur_size == 0)
            return 0;
        const auto discarded =
            static_cast<std::uint64_t>(after - before) + 1u;
        if (discarded <= cur_size) return 0;
// Остаток байт переносится между ресинхронизациями: деление на каждом
// событии систематически теряло дробный кадр (дрейф 32-64 мс на длинных
// повреждённых участках).
resync_byte_carry += discarded - cur_size;
const std::uint64_t lost = resync_byte_carry / cur_size;
resync_byte_carry %= cur_size;
resync_lost += lost;
return lost;
    };

    while (true) {
        const auto fr = read_next_frame(in, frame, per_frame, pf.frame_size);

        if (fr.status == FrameStatus::Eof)
            break;
        if (fr.status == FrameStatus::NoMemory)
            return std::unexpected(
                trf(Msg::ErrMemoryAllocation, std::string("frame resize")));
        if (fr.status == FrameStatus::IoError)
            return std::unexpected(trf(Msg::ErrIoErrorFrame, input_index));
if (fr.status == FrameStatus::Short) {
if (in.bad())
return std::unexpected(trf(Msg::ErrIoErrorFrame, input_index));
// --repair: truncated final frame with intact header is a damaged frame,
// not padding — replace with silence exactly like the BadHeader path.
if (opts.repair && per_frame && fr.size >= AC3_MIN_HEADER_BYTES) {
if (const auto h = parse_ac3_header(std::span<const std::uint8_t>(frame.data(), fr.size));
h && h->frame_size > fr.size) {
observe_frame(h, std::span<const std::uint8_t>(frame.data(), fr.size), false);
const auto sil = silence_for(h->frame_size);
if (!sil.empty()) {
if (frame.size() < h->frame_size && !frame.resize(h->frame_size))
return std::unexpected(trf(Msg::ErrMemoryAllocation, std::string("frame resize")));
std::copy(sil.begin(), sil.end(), frame.begin());
++silenced;
if (opts.verbose)
warn(Msg::VerbTruncatedFrame, input_index + 1, fr.size, h->frame_size);
if (auto e = advance(true, frame.data(), h->frame_size))
return std::unexpected(*e);
++input_index;
break;
}
}
}
// fixed-size already warned via WarnNotMultiple.
if (per_frame && fr.size != 0 && in.eof())
warn(Msg::WarnTrailingBytes, fr.size);
break;
}

        if (fr.status == FrameStatus::BadHeader) {
            const auto tail = classify_bad_header_tail(in, per_frame, pf.file_size, fr.size, fr.sync_present);
            if (tail.is_tail) {
                if (per_frame && tail.bytes != 0)
                    warn(Msg::WarnTrailingBytes, tail.bytes);
                break;
            }

            // Без --repair рассинхронизация — фатальная ошибка: молча
            // копировать неверно окадрированный поток недопустимо.
            if (!opts.repair)
                return std::unexpected(trf(
                    per_frame ? Msg::ErrBadHeaderFrame : Msg::ErrLostSyncNoRepair,
                    input_index + 1));

            if (opts.verbose)
                warn(per_frame ? Msg::VerbInvalidHeader : Msg::VerbLostSync,
                     input_index + 1);

            const std::uint32_t repair_size = per_frame ? cfg.size : fr.size;
            const auto silence = silence_for(repair_size);
            const auto rs = resync_to_next_header(in, frame, fr, per_frame);
const auto before = rs.before;
const bool has_next = rs.has_next;
        const std::uint64_t lost = account_resync(before, repair_size);
        ++input_index;
        ++resync_events;

            if (!silence.empty()) {
                if (frame.size() < repair_size && !frame.resize(repair_size))
                    return std::unexpected(
                        trf(Msg::ErrMemoryAllocation, std::string("frame resize")));
                std::copy(silence.begin(), silence.end(), frame.begin());
                ++silenced;
                if (auto e = advance(true, frame.data(), repair_size))
                    return std::unexpected(*e);
            } else {
            ++skipped;
            advance(false, nullptr, 0);
        }
        // Frames discarded by the resync belong to the INPUT timeline.
        for (std::uint64_t li = 0; li < lost; ++li) {
    // Lost slots belong to the INPUT timeline: with a template they
    // are reconstructed as silence so --repair preserves duration
    // across multi-frame damage; without one they only consume budget.
    if (!silence.empty()) {
        std::copy(silence.begin(), silence.end(), frame.begin());
        ++silenced;
        if (auto e = advance(true, frame.data(), repair_size))
            return std::unexpected(*e);
    } else {
        advance(false, nullptr, 0);
    }
    ++input_index;
}
        if (!has_next)
            break;
        continue;
        }

        const std::uint32_t cur_size = fr.size;
        // read_next_frame() guarantees an engaged header on FrameStatus::Ok.
        assert(fr.header.has_value());
        ++input_index;
        // Duration uses first-frame params: warn once on change.
        if (per_frame && !warned_cfg_change) {
if (const auto& ch = fr.header; ch) {
                const auto nch = channels_from_acmod_lfe(
                    ch->acmod, ch->lfeon);
                if (ch->sample_rate != pf.sample_rate
                    || nch != pf.channels) {
                    warn(Msg::WarnStreamConfigChange,
                         input_index, ch->sample_rate, nch);
                    warned_cfg_change = true;
                }
            }
        }

        // sync и заголовок уже проверены read_next_frame(); в --repair
        // остаётся проверить только CRC.
        if (opts.repair) {
            const std::span<const std::uint8_t> frame_span(frame.data(), cur_size);
            const auto crc_ok = verify_frame_crc(frame_span);
const bool corrupt = crc_ok.has_value() && !*crc_ok;
// Trust metadata only on a CONFIRMED-good CRC; nullopt (unverifiable,
// e.g. --frame-size grid mismatch) must not inherit possibly-corrupt meta.
observe_frame(fr.header, frame_span, crc_ok.value_or(false));
            if (corrupt) {
                if (opts.verbose)
                    warn(Msg::VerbCrcMismatch, input_index);
                const auto silence = silence_for(cur_size);
                if (silence.empty()) {
                    ++skipped;
                    advance(false, nullptr, 0);
                    continue;
                }
                std::copy(silence.begin(), silence.end(), frame.begin());
                ++silenced;
            }
        }

        if (auto e = advance(true, frame.data(), cur_size))
            return std::unexpected(*e);

        if (opts.verbose && input_index % report_every == 0) {
if (pf.variable_frame_size)
warn(Msg::VerbProgressEst, input_index, total_frames, out_frames);
else
warn(Msg::VerbProgress, input_index, total_frames, out_frames);
}
    }

    // both calls always run (no short
    // circuit) and the handle is closed before rename - required on Win32.
    std::FILE* out_f = tmp.file.release();
    const bool flush_ok = (std::fflush(out_f) == 0);
    const bool close_ok = (std::fclose(out_f) == 0);
    if (!flush_ok || !close_ok)
        return std::unexpected(std::string(i18n::tr(Msg::ErrWriteFlush)));

    if (const auto err = atomic_replace_file(tmp.path, opts.output, opts.force))
        return std::unexpected(
            trf(Msg::ErrRenameOutput, path_to_utf8(opts.output), *err));
    out_guard.commit();

    ConvertStats s;
    s.input_frames        = input_index - resync_events;
    s.silenced_frames     = silenced;
    s.output_frames       = out_frames;
    s.skipped_frames      = skipped;
    s.resync_lost_frames  = resync_lost;
    s.frame_size          = pf.frame_size;
    s.sample_rate         = pf.sample_rate;
    s.bitrate_kbps        = pf.bitrate;
    s.channels            = pf.channels;
    s.variable_frame_size = pf.variable_frame_size;
    // a resync is not a decoded frame.
    s.duration_in         = duration_seconds(input_index - resync_events,
                                             pf.sample_rate);
    s.duration_out        = duration_seconds(out_frames,  pf.sample_rate);
    s.from_fps_value      = opts.from_fps.to_double();
    s.to_fps_value        = opts.to_fps.to_double();
    return s;
}


} // namespace

// ---------------------------------------------------------------------------
// Публичный API: probe
// ---------------------------------------------------------------------------

std::expected<ConvertStats, std::string>
probe(const fs::path& input,
      std::optional<std::uint32_t> frame_size_override,
      bool full_scan,
      bool verbose) {
    auto pf_e = probe_impl(input, frame_size_override, WantCrc::Yes,
                           full_scan, verbose);
    if (!pf_e)
        return std::unexpected(pf_e.error());
    const auto& pf = *pf_e;

    ConvertStats s;
    s.input_frames  = (pf.file_size - pf.start_offset) / pf.frame_size;
    s.output_frames = 0;
    s.frame_size    = pf.frame_size;
    s.sample_rate   = pf.sample_rate;
    s.bitrate_kbps  = pf.bitrate;
    s.channels      = pf.channels;
s.bsid          = pf.bsid;
s.bsmod         = pf.bsmod;
s.dialnorm      = pf.meta.dialnorm;
s.drc_present   = pf.meta.compre || pf.meta.compre2
                    || pf.meta.dynrnge || pf.meta.dynrng2e;
    s.acmod         = pf.acmod;
s.lfeon         = pf.lfeon;
s.crc_trailing_bytes = pf.crc.trailing_bytes;
s.duration_in   = duration_seconds(s.input_frames, pf.sample_rate);
    s.duration_out  = 0.0;
    s.crc_valid     = pf.crc_valid;
    s.crc_frames_checked    = pf.crc.checked;
    s.crc_frames_failed     = pf.crc.failed;
    s.crc_was_full_scan     = pf.crc_was_full_scan;
    s.crc_frames_unverified = pf.crc.unverified;
    s.crc_scan_resyncs      = pf.crc.resyncs;
    s.crc_scan_truncated    = pf.crc.truncated;
    s.crc_frames_seen       = pf.crc.frames_seen;
    s.variable_frame_size   = pf.variable_frame_size || pf.fscod == 1;
s.variable_bitrate      = pf.variable_bitrate;

    const bool exact_count = pf.crc_was_full_scan && !pf.crc.truncated
        && pf.crc.frames_seen > 0;
    if (exact_count) {
        s.input_frames = pf.crc.frames_seen;
        s.duration_in  = duration_seconds(s.input_frames, pf.sample_rate);
    }

    // Оценка нужна, когда размер фрейма не постоянен: 44.1 кГц, VBR
    // или нераспознанный заголовок.
    s.input_frames_estimated =
        (!pf.header_valid || s.variable_frame_size) && !exact_count;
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

    if (auto err = check_output_path(opts.input, opts.output, opts.force); err)
        return std::unexpected(*err);

    return do_convert(opts, pf);
}

} // namespace ac3syncer