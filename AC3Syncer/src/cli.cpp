// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// cli.cpp — реализация разбора аргументов командной строки.
//
// Поддерживаются две формы записи значений:
//   --from 25
//   --from=25
// Короткие флаги (-h, -v, -f, -i) и их длинные версии (--help, --verbose,
// --force, --info) взаимозаменяемы. Одиночный "-" трактуется как
// позиционный аргумент (например, имя файла), а не как флаг.
//
// Реализация намеренно не использует getopt/getopt_long, потому что:
//   * нужна переносимость между POSIX и MSVC без #ifdef;
//   * нужны обе формы "--flag value" и "--flag=value" без плясок;
//   * нужен единый контракт ошибок через std::expected, а getopt
//     сигнализирует об ошибках через глобальные переменные.
// ---------------------------------------------------------------------------

#include "cli.hpp"
#include "i18n.hpp"
#include "ac3.hpp"
#include "encode.hpp"      // kMaxEncoderThreads, kDrcProfiles
#include "pcm_format.hpp"  // kRawFormats
#include "utf8.hpp"

#include <charconv>
#include <string_view>
#include <vector>

namespace ac3syncer::cli {

namespace {

// ---------------------------------------------------------------------------
// Мелкие утилиты
// ---------------------------------------------------------------------------

// Парсит целое строго целиком ("12abc" → nullopt). Единое тело для
// беззнаковых и знаковых флагов: раньше тело дублировалось дважды.
template <class T>
[[nodiscard]] std::optional<T>
parse_int(std::string_view s) noexcept
{
if (s.empty())
return std::nullopt;
T value = 0;
const auto* first = s.data();
const auto* last  = s.data() + s.size();
const auto [ptr, ec] = std::from_chars(first, last, value);
if (ec != std::errc{} || ptr != last)
return std::nullopt;
return value;
}
[[nodiscard]] std::optional<std::uint32_t>
parse_u32(std::string_view s) noexcept
{ return parse_int<std::uint32_t>(s); }
// Знаковый вариант для --bwcode, где -1/-2 легальны.
[[nodiscard]] std::optional<std::int32_t>
parse_i32(std::string_view s) noexcept
{ return parse_int<std::int32_t>(s); }

// Проверяет, что флаг похож на опцию: начинается с '-', но не является
// одиночным "-" (который может быть именем файла или означать stdin).
[[nodiscard]] constexpr bool
is_flag(std::string_view s) noexcept
{
    return !s.empty() && s.front() == '-' && s != "-";
}

// Значение-число с ведущим '-' ("-2", "-1.5") — не флаг: --bwcode -2
// обязан работать. Всё прочее, начинающееся с '-', флагом считается.
[[nodiscard]] constexpr bool
looks_like_negative_number(std::string_view s) noexcept
{
    if (s.size() < 2 || s[0] != '-') return false;
    if (s[1] >= '0' && s[1] <= '9') return true;
    return s[1] == '.' && s.size() > 2 && s[2] >= '0' && s[2] <= '9';
}

// ---------------------------------------------------------------------------
// Разбор одного флага в форме "--name=value"
// ---------------------------------------------------------------------------

struct FlagAndValue {
    std::string_view name;              // без ведущих "--" / "-"
    std::optional<std::string_view> inline_value;
};

[[nodiscard]] FlagAndValue
split_flag(std::string_view arg) noexcept
{
    const auto eq = arg.find('=');
    if (eq == std::string_view::npos)
        return { arg, std::nullopt };
    return { arg.substr(0, eq), arg.substr(eq + 1) };
}

// ---------------------------------------------------------------------------
// Контекст разбора
// ---------------------------------------------------------------------------

// Tracks which flags were explicitly supplied on the command line.
// Options stores effective values (often defaults), so this is the only
// way to distinguish "--quality 240" from "no --quality at all".
// enc_any закрывает проверку конфликтов режимов целиком; остальные поля
// нужны только для семантических проверок внутри finalize_encode().
struct SeenFlags {
    bool enc_any = false;
    bool frame_size = false;
    bool vbr = false, quality = false, bitrate = false;
    bool bw_filter = false, bw_df = false;
    bool min_bwcode = false, max_bwcode = false;
    bool expstr_best = false, expstr_fast = false;
    bool hum = false, hum_width = false;
};
// Описание числового флага метаданных A/52. Единственный источник
// истины для dispatch, валидации диапазона и реестра encode-флагов.
struct MetaOpt {
    std::string_view              name;
    std::uint32_t EncodeOptions::*field;
    std::uint32_t                 lo, hi;
    int                           xbsi;  // 0 нет, 1 -> xbsi1, 2 -> xbsi2
};

constexpr MetaOpt kMeta[] = {
{ "--bsmod",        &EncodeOptions::bsmod,         0, 7, 0 },
{ "--cmixlev",      &EncodeOptions::cmixlev,       0, 3, 0 },
{ "--surmixlev",    &EncodeOptions::surmixlev,     0, 3, 0 },
{ "--dmixmod",      &EncodeOptions::dmixmod,       0, 3, 1 },
{ "--ltrt-cmixlev", &EncodeOptions::ltrt_cmixlev,  0, 7, 1 },
{ "--ltrt-smixlev", &EncodeOptions::ltrt_smixlev,  0, 7, 1 },
{ "--loro-cmixlev", &EncodeOptions::loro_cmixlev,  0, 7, 1 },
{ "--loro-smixlev", &EncodeOptions::loro_smixlev,  0, 7, 1 },
{ "--dsurexmod",    &EncodeOptions::dsurexmod,     0, 3, 2 },
{ "--dheadphonmod", &EncodeOptions::dheadphonmod,  0, 3, 2 },
{ "--adconvtyp",    &EncodeOptions::adconvtyp,     0, 1, 2 },
{ "--dialnorm2",   &EncodeOptions::dialnorm2,  0, 31, 0 },
{ "--copyright",   &EncodeOptions::copyrightb, 0, 1,  0 },
{ "--origbs",      &EncodeOptions::origbs,     0, 1,  0 },
};


// ---------------------------------------------------------------------------
// Единый реестр флагов режима --encode.
//
// kBoolOpts      — флаги без значения (поле EncodeOptions + учёт в SeenFlags);
// kValueOpts — флаги со значением для handle_value_flag();
// kMeta          — числовые метаданные A/52.
//
// Из этих трёх таблиц выводятся dispatch, проверка конфликтов режимов,
// текст ошибки CliEncodeFlagsConflict и автотест полноты в --selftest.
// Добавление флага требует правки ровно одного места.
// ---------------------------------------------------------------------------
struct BoolOpt {
    std::string_view   name;
    bool EncodeOptions::*field;
    bool               value;
    bool SeenFlags::*  seen;   // nullptr — флаг не отслеживается
};

constexpr BoolOpt kBoolOpts[] = {
    { "--vbr",             &EncodeOptions::vbr,             true,  &SeenFlags::vbr },
    { "--dc-filter",       &EncodeOptions::dc_filter,       true,  nullptr },
    { "--bw-filter",       &EncodeOptions::bw_filter,       true,  &SeenFlags::bw_filter },
    { "--lfe-filter",      &EncodeOptions::lfe_filter,      true,  nullptr },
    { "--block-switching", &EncodeOptions::block_switching, true,  nullptr },
    { "--bitalloc-fast",   &EncodeOptions::bitalloc_fast,   true,  nullptr },
    { "--expstr-fast",     &EncodeOptions::expstr_fast,     true,  &SeenFlags::expstr_fast },
    { "--expstr-best",     &EncodeOptions::expstr_best,     true,  &SeenFlags::expstr_best },
    { "--no-rematrixing",  &EncodeOptions::rematrixing,     false, nullptr },
    { "--no-simd",         &EncodeOptions::no_simd,         true,  nullptr },
};

// Результат поиска имени в реестре флагов со значением.
struct DispatchResult {
bool found = false;
std::optional<std::string> err;
};
// Определяется после Parser (реестр kValueOpts несёт указатели на
// обработчики-члены); объявление нужно для тел членов класса.
[[nodiscard]] bool is_encode_only_flag(std::string_view name) noexcept;

// Текст ошибки о конфликте режимов строится из реестра, а не из копии
// списка в каталоге сообщений: список не может разойтись с парсером.
[[nodiscard]] inline std::string
encode_flags_display()
{
    std::string s;
    for (const auto n : encode_flag_names()) {
        if (!s.empty()) s += ", ";
        s += n;
    }
    return s;
}

class Parser {
public:
    explicit Parser(std::span<const std::string> args)
        : args_(args) {}

    [[nodiscard]] std::expected<Options, std::string> run() {
        for (index_ = 1; index_ < args_.size(); ++index_) {
            const std::string_view arg = args_[index_];

            // "--" завершает разбор опций: всё дальнейшее — позиционные
            // аргументы, даже если начинается с '-'.
            if (arg == "--") {
                for (++index_; index_ < args_.size(); ++index_)
                    positional_.emplace_back(args_[index_]);
                break;
            }

            if (!is_flag(arg)) {
                positional_.emplace_back(arg);
                continue;
            }

            // Справка, версия и self-test обработаны в parse() до разбора,
// поэтому здесь любая ошибка флага окончательна.
if (auto err = handle_flag(arg); err)
    return std::unexpected(std::move(*err));
        }

        return finalize();
    }

private:
    // --- Обработка одного флага -----------------------------------------

    // Возвращает nullopt при успехе или сообщение об ошибке.
    // Все строки идут через i18n::tr/trf — сообщение об ошибке
    // выводится на выбранном языке.
    [[nodiscard]] bool has_encode_only_flags_seen() const noexcept {
            return seen_.enc_any;
        }

    [[nodiscard]] std::optional<std::string>
    handle_flag(std::string_view arg) {
        using i18n::Msg;
        using i18n::trf;

        const auto [name, inline_val] = split_flag(arg);

        if (is_encode_only_flag(name))
            seen_.enc_any = true;

        // --- Флаги без значения -----------------------------------------
        if (name == "-h" || name == "--help") {
            if (inline_val)
                return reject_value_flag(name);
            opts_.show_help = true;
            return std::nullopt;
        }
        if (name == "--version") {
            if (inline_val)
                return reject_value_flag(name);
            opts_.show_version = true;
            return std::nullopt;
        }
        if (name == "--selftest") {
opts_.show_selftest = true;
if (inline_val) {
opts_.selftest_filter = std::string(*inline_val);
} else if (index_ + 1 < args_.size()
&& !is_flag(args_[index_ + 1])) {
return trf(Msg::CliSelftestFilterForm);
}
return std::nullopt;
}
        if (name == "-v" || name == "--verbose") {
            if (inline_val)
                return reject_value_flag(name);
            opts_.verbose = true;
            return std::nullopt;
        }
        if (name == "-f" || name == "--force") {
            if (inline_val)
                return reject_value_flag(name);
            opts_.force = true;
            return std::nullopt;
        }
        if (name == "-i" || name == "--info") {
            if (inline_val)
                return reject_value_flag(name);
            opts_.info_only = true;
            return std::nullopt;
        }
        if (name == "--repair") {
            if (inline_val)
                return reject_value_flag(name);
            opts_.repair = true;
            return std::nullopt;
        }
        if (name == "--encode") {
            if (inline_val) return reject_value_flag(name);
            opts_.encode = true;
            return std::nullopt;
        }
        // --- Флаги без значения: единая таблица kBoolOpts ---------
        for (const auto& b : kBoolOpts) {
            if (name != b.name) continue;
            if (inline_val) return reject_value_flag(name);
            (opts_.enc).*b.field = b.value;
            if (b.seen) seen_.*b.seen = true;
            return std::nullopt;
        }

// --- --lang: значение уже применено в parse(), здесь только
        // валидация, чтобы поймать опечатки как обычную ошибку CLI.
        if (name == "--lang") {
            // Проверку «следующий аргумент — флаг» выполняет fetch_value.
            auto v = fetch_value(name, inline_val);
            if (!v)
                return v.error();
            if (!i18n::parse_lang(*v))
                return trf(Msg::CliInvalidLang, *v);
            return std::nullopt;
        }

        // --- Флаги со значением: единый реестр ---------------------------
if (name == "--from" || name == "--to" || name == "--frame-size"
|| is_encode_only_flag(name))
return handle_value_flag(name, inline_val);
return trf(Msg::CliUnknownOption, std::string(arg));
    }

    // Обработчики — открытая поверхность Parser: таблица kValueOpts ниже
// берёт &Parser::h_*, а взятие указателя на private-член вне класса
// ill-formed. Сам Parser живёт в анонимном namespace и наружу не уходит.
public:
// --- Обработчики флагов со значением (реестр kValueOpts) ---------
// Тела перенесены из прежней if-цепочки без изменения семантики.
[[nodiscard]] std::optional<std::string>
h_fir(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
auto n = parse_u32(value);
if (!n || (*n != 0 && (*n < 3 || *n > 4096)))
return trf(Msg::CliInvalidFirTaps, value);
opts_.enc.bw_filter_fir_taps = *n;
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_filter_order(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
auto n = parse_u32(value);
if (!n || (*n != 1 && *n != 2))
return trf(Msg::CliInvalidFilterOrder, value);
opts_.enc.bw_filter_order = *n;
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_filter_df(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
const auto n = parse_u32(value);
if (!n || (*n != 1 && *n != 2))
return trf(Msg::CliInvalidFilterDf, value);
opts_.enc.bw_filter_df = *n; seen_.bw_df = true;
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_bitrate(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
auto n = parse_u32(value);
if (!n) return trf(Msg::CliInvalidBitrate, value);
if (*n != 0 && !is_standard_ac3_bitrate(*n))
return trf(Msg::CliInvalidBitrate, value);
opts_.enc.bitrate_kbps = *n;
seen_.bitrate = (*n != 0);
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_quality(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
auto n = parse_u32(value);
if (!n || *n > kMaxVbrQuality) return trf(Msg::CliInvalidQuality, value);
opts_.enc.quality = *n; seen_.quality = true;
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_drc_profile(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
if (drc_profile_value(value) < 0)
return trf(Msg::CliInvalidDrcProfile, std::string(value));
opts_.enc.drc_profile = std::string(value);
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_channels(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
auto n = parse_u32(value);
if (!n || *n < 1 || *n > AC3_MAX_CHANNELS)
return trf(Msg::CliInvalidChannels, value);
opts_.enc.channels = *n;
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_threads(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
auto n = parse_u32(value);
if (!n || *n > kMaxEncoderThreads) return trf(Msg::CliInvalidThreads, value);
opts_.enc.threads = *n;
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_raw_format(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
if (!find_raw_format(value))
return trf(Msg::CliInvalidRawFormat, std::string(value));
opts_.enc.raw_format = std::string(value);
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_raw_channels(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
auto n = parse_u32(value);
if (!n || *n < 1 || *n > AC3_MAX_CHANNELS)
return trf(Msg::CliInvalidChannels, value);
opts_.enc.raw_channels = *n;
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_raw_rate(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
auto n = parse_u32(value);
if (!n || !is_supported_ac3_rate(*n))
return trf(Msg::CliInvalidRawRate, value);
opts_.enc.raw_rate = *n;
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_raw_order(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
if (value != "wav" && value != "mpeg")
return trf(Msg::CliInvalidRawOrder, std::string(value));
opts_.enc.raw_order = std::string(value);
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_bwcode(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
auto n = parse_i32(value);
if (!n || *n < -2 || *n > static_cast<std::int32_t>(kMaxBwCode))
return trf(Msg::CliInvalidBwcode, value);
opts_.enc.bwcode = *n;   /* range checked above; no seen_ flag needed */
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_bw_range(std::string_view name, std::string_view value) {
using i18n::Msg; using i18n::trf;
auto n = parse_u32(value);
if (!n || *n > kMaxBwCode) return trf(Msg::CliInvalidBwRange, value);
if (name == "--min-bwcode") {
opts_.enc.min_bwcode = *n; seen_.min_bwcode = true;
} else {
opts_.enc.max_bwcode = *n; seen_.max_bwcode = true;
}
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_dialnorm(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
auto n = parse_u32(value);
if (!n || *n < 1 || *n > 31) return trf(Msg::CliInvalidDialnorm, value);
opts_.enc.dialnorm = *n;
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_dsurmod(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
auto n = parse_u32(value);
if (!n || *n > 3) return trf(Msg::CliInvalidDsurmod, value);
opts_.enc.dsurmod = *n;
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_bsid(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
const auto n = parse_u32(value);
if (!n || (*n != 6 && *n != 8))
return trf(Msg::CliInvalidBsid, value);
opts_.enc.bsid = *n;
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_segment(std::string_view name, std::string_view value) {
using i18n::Msg; using i18n::trf;
const auto n = parse_u32(value);
if (!n || *n > kMaxSegmentMs)
return trf(Msg::CliInvalidMs, std::string(name), value);
if (name == "--skip-ms") { opts_.enc.skip_ms = *n; }
else                     { opts_.enc.limit_ms = *n; }
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_hum_filter(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
const auto n = parse_u32(value);
if (!n || (*n != 0 && (*n < 20 || *n > 500)))
return trf(Msg::CliInvalidHumFilter, value);
opts_.enc.hum_hz = *n;
seen_.hum = (*n != 0);
return std::nullopt;
}
[[nodiscard]] std::optional<std::string>
h_hum_width(std::string_view, std::string_view value) {
using i18n::Msg; using i18n::trf;
const auto n = parse_u32(value);
if (!n || (*n != 0 && (*n < 2 || *n > 1000)))
return trf(Msg::CliInvalidHumWidth, value);
opts_.enc.hum_width = *n;
seen_.hum_width = true;
return std::nullopt;
}
private:
[[nodiscard]] DispatchResult
dispatch_value_flag(std::string_view name, std::string_view value);
[[nodiscard]] std::optional<std::string>
handle_value_flag(std::string_view name,
std::optional<std::string_view> inline_val)
{
using i18n::Msg;
using i18n::trf;
auto value_opt = fetch_value(name, inline_val);
if (!value_opt)
return value_opt.error();
const std::string_view value = *value_opt;
if (name == "--from") {
auto r = Rational::parse_alias(value);
if (!r)
return trf(Msg::CliInvalidFrom, value);
opts_.from_fps = *r;
return std::nullopt;
}
if (name == "--to") {
auto r = Rational::parse_alias(value);
if (!r)
return trf(Msg::CliInvalidTo, value);
opts_.to_fps = *r;
return std::nullopt;
}
// Единый реестр флагов со значением: имена не дублируются в цепочке.
if (const auto d = dispatch_value_flag(name, value); d.found)
return d.err;
for (const auto& m : kMeta) {
if (name != m.name)
continue;
const auto n = parse_u32(value);
if (!n || *n < m.lo || *n > m.hi)
return trf(Msg::CliInvalidMetaValue,
std::string(name), value, m.lo, m.hi);
(opts_.enc).*m.field = *n;
if (m.xbsi == 1) opts_.enc.xbsi1 = true;
if (m.xbsi == 2) opts_.enc.xbsi2 = true;
return std::nullopt;
}
if (name == "--frame-size") {
auto n = parse_u32(value);
if (!n || !is_valid_frame_size(*n))
return trf(Msg::CliInvalidFrameSize, value);
opts_.frame_size_override = *n; seen_.frame_size = true;
return std::nullopt;
}
return trf(Msg::CliUnknownOption, std::string(name));
}

    // Возвращает значение флага: либо inline ("--flag=value"), либо
    // следующий аргумент ("--flag value"). Продвигает index_ при
    // необходимости.
    [[nodiscard]] std::expected<std::string_view, std::string>
    fetch_value(std::string_view name,
                std::optional<std::string_view> inline_val)
    {
        if (inline_val)
            return *inline_val;

        if (index_ + 1 >= args_.size())
            return std::unexpected(
                i18n::trf(i18n::Msg::CliMissingValue,
                          std::string(name)));

                // "--bitrate --vbr" — это отсутствующее значение, а не
        // битрейт по имени "--vbr". Числа с минусом разрешены.
        const std::string_view next(args_[index_ + 1]);
        if (is_flag(next) && !looks_like_negative_number(next))
            return std::unexpected(
                i18n::trf(i18n::Msg::CliMissingValue, std::string(name)));
        return std::string_view(args_[++index_]);
    }

    [[nodiscard]] static std::string
    reject_value_flag(std::string_view name) {
        return i18n::trf(i18n::Msg::CliValueNotAllowed,
                         std::string(name));
    }

    // --- Финальная проверка --------------------------------------------

    [[nodiscard]] std::expected<Options, std::string>
    finalize() {
        // Справка и версия имеют приоритет над любыми ошибками:
        // "AC3Syncer --help --unknown-flag" должно показать справку.
        if (opts_.show_help || opts_.show_version)
            return opts_;

        if (opts_.info_only)
            return finalize_info();
        if (opts_.encode)
            return finalize_encode();

        return finalize_convert();
    }

    [[nodiscard]] std::expected<Options, std::string>
    finalize_info() {
        using i18n::Msg;
        using i18n::tr;
        using i18n::trf;

        if (opts_.from_fps || opts_.to_fps) {
            return std::unexpected(std::string(tr(Msg::CliFromToInfoConflict)));
        }
            if (opts_.force)
                return std::unexpected(std::string(tr(Msg::CliForceInfoConflict)));
        // --info + --repair запускает полный CRC-скан без записи файла.
        if (opts_.encode)
            return std::unexpected(std::string(tr(Msg::CliEncodeInfoConflict)));
        if (has_encode_only_flags_seen())
            return std::unexpected(trf(Msg::CliEncodeFlagsConflict, encode_flags_display()));

        if (positional_.size() != 1)
            return std::unexpected(
                trf(Msg::CliInfoNeedsOneFile, positional_.size()));

        opts_.input = utf8_path(positional_[0]);
        return opts_;
    }

    [[nodiscard]] std::expected<Options, std::string>
    finalize_encode() {
        using i18n::Msg;
        using i18n::tr;
        using i18n::trf;

        if (opts_.repair)
            return std::unexpected(std::string(tr(Msg::CliEncodeConflicts)));
        // --from / --to must come as a pair. When both are set,
        // the freshly-encoded AC-3 stream is re-packed to change
        // duration (encode + convert combo).
        if (opts_.from_fps.has_value() != opts_.to_fps.has_value())
            return std::unexpected(std::string(tr(
                opts_.from_fps ? Msg::CliToRequired
                               : Msg::CliFromRequired)));
        if (seen_.frame_size)
return std::unexpected(std::string(tr(Msg::CliFrameSizeNotForEncode)));
        if (seen_.vbr && seen_.bitrate)
                    return std::unexpected(std::string(tr(Msg::CliEncodeVbrBitrate)));
                if ((seen_.min_bwcode || seen_.max_bwcode) && opts_.enc.bwcode != -2)
                    return std::unexpected(std::string(tr(Msg::CliBwRangeNeedsVbw)));
                if (opts_.enc.min_bwcode > opts_.enc.max_bwcode)
                    return std::unexpected(trf(Msg::CliInvalidBwRange,
                                               std::to_string(opts_.enc.min_bwcode)));
                if (opts_.enc.bwcode == -2 && seen_.vbr)
return std::unexpected(std::string(tr(Msg::CliEncodeVbwVbr)));
if (opts_.enc.bwcode == -2 && seen_.bw_filter)
return std::unexpected(std::string(tr(Msg::CliEncodeBwFilterVbw)));
if (opts_.enc.bwcode == -2 && opts_.enc.bw_filter_fir_taps != 0)
return std::unexpected(std::string(tr(Msg::CliEncodeBwFilterVbw)));
if (seen_.quality && !seen_.vbr)
                    return std::unexpected(std::string(tr(Msg::CliEncodeQualityWithoutVbr)));
        if (seen_.bw_df && opts_.enc.bw_filter_fir_taps != 0) {
            return std::unexpected(std::string(tr(Msg::CliFilterDfWithFir)));
        }
            if (seen_.expstr_fast && seen_.expstr_best)
        return std::unexpected(std::string(
            tr(Msg::CliEncodeExpstrConflict)));
    if (seen_.hum_width && !seen_.hum)
        return std::unexpected(std::string(
            tr(Msg::CliHumWidthNeedsHum)));

if (positional_.size() != 2)
            return std::unexpected(
                trf(Msg::CliEncodeNeedsTwoFiles, positional_.size()));
        if (positional_[1] == "-")
            return std::unexpected(std::string(
                tr(Msg::ErrOutputStdout)));

        if (positional_[0] == "-") {
            opts_.enc.input_stdin = true;
            opts_.input.clear();
        } else {
            opts_.input = utf8_path(positional_[0]);
        }
        opts_.output = utf8_path(positional_[1]);
        return opts_;
    }

    [[nodiscard]] std::expected<Options, std::string>
    finalize_convert() {
        using i18n::Msg;
        using i18n::tr;
        using i18n::trf;

        if (has_encode_only_flags_seen())
            return std::unexpected(trf(Msg::CliEncodeFlagsConflict, encode_flags_display()));

        if (positional_.size() != 2)
            return std::unexpected(
                trf(Msg::CliConvertNeedsTwoFiles, positional_.size()));
        if (positional_[1] == "-")
            return std::unexpected(std::string(
                tr(Msg::ErrOutputStdout)));

        if (!opts_.from_fps)
            return std::unexpected(std::string(tr(Msg::CliFromRequired)));
        if (!opts_.to_fps)
            return std::unexpected(std::string(tr(Msg::CliToRequired)));

        opts_.input  = utf8_path(positional_[0]);
        opts_.output = utf8_path(positional_[1]);
        return opts_;
    }

    // --- Состояние ------------------------------------------------------

    std::span<const std::string> args_;
    std::size_t index_ = 0;

    SeenFlags seen_;
    Options opts_;
    std::vector<std::string_view> positional_;
};
// ---------------------------------------------------------------------------
// Единый реестр флагов --encode со значением: имя + обработчик.
// Из него выводятся dispatch, is_encode_only_flag() и encode_flag_names();
// добавление флага требует правки ровно одного места.
// ---------------------------------------------------------------------------
using ValueHandler = std::optional<std::string> (Parser::*)(
std::string_view, std::string_view);
struct ValueOpt {
std::string_view name;
ValueHandler     handler;
};
constexpr ValueOpt kValueOpts[] = {
{ "--bitrate",         &Parser::h_bitrate },
{ "--quality",         &Parser::h_quality },
{ "--drc-profile",     &Parser::h_drc_profile },
{ "--channels",        &Parser::h_channels },
{ "--threads",         &Parser::h_threads },
{ "--bw-filter-fir",   &Parser::h_fir },
{ "--bw-filter-order", &Parser::h_filter_order },
{ "--bw-filter-df",    &Parser::h_filter_df },
{ "--raw-format",      &Parser::h_raw_format },
{ "--raw-channels",    &Parser::h_raw_channels },
{ "--raw-rate",        &Parser::h_raw_rate },
{ "--raw-order",       &Parser::h_raw_order },
{ "--bwcode",          &Parser::h_bwcode },
{ "--min-bwcode",      &Parser::h_bw_range },
{ "--max-bwcode",      &Parser::h_bw_range },
{ "--dialnorm",        &Parser::h_dialnorm },
{ "--dsurmod",         &Parser::h_dsurmod },
{ "--skip-ms",         &Parser::h_segment },
{ "--limit-ms",        &Parser::h_segment },
{ "--hum-filter",      &Parser::h_hum_filter },
{ "--hum-width",       &Parser::h_hum_width },
{ "--bsid",            &Parser::h_bsid },
};
[[nodiscard]] bool
is_encode_only_flag(std::string_view name) noexcept
{
for (const auto& b : kBoolOpts)  if (b.name == name) return true;
for (const auto& v : kValueOpts) if (v.name == name) return true;
for (const auto& m : kMeta)      if (m.name == name) return true;
return false;
}
[[nodiscard]] DispatchResult
Parser::dispatch_value_flag(std::string_view name, std::string_view value)
{
for (const auto& v : kValueOpts)
if (v.name == name)
return { true, (this->*v.handler)(name, value) };
return {};
}

} // namespace

// ---------------------------------------------------------------------------
// Публичный API
// ---------------------------------------------------------------------------

std::expected<Options, std::string>
parse(std::span<const std::string> args) {
    // 1. Автоопределение языка по локали системы.
    i18n::set_lang(i18n::detect_system_lang());

    // 2. Pre-scan: --lang имеет приоритет над автоопределением и
    //    должен быть применён ДО любых сообщений (в т.ч. справки).
    //    Ищем только "--lang <v>" и "--lang=<v>".
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view a = args[i];
        if (a == "--")
            break;
        if (a == "--lang") {
// Не поглощаем следующий аргумент, если он сам похож на флаг:
// "--lang --help" не должен прятать --help от pre-scan.
if (i + 1 < args.size() && !is_flag(args[i + 1])) {
if (auto l = i18n::parse_lang(args[i + 1]))
i18n::set_lang(*l);
++i;
}
} else if (a.starts_with("--lang=")) {
            if (auto l = i18n::parse_lang(a.substr(7)))
                i18n::set_lang(*l);
        }
    }

    // NOTE: an invalid --lang is intentionally NOT reported when
// --help/--version/--selftest wins the fixed priority below. Without
// them, Parser::run() rejects the value (CliInvalidLang).
// --verbose должен пережить ранний выход ниже:
    // "--selftest -v" обязан печатать строку на проверку.
    bool early_verbose = false;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view a = args[i];
        if (a == "--")
            break;
        if (a == "-v" || a == "--verbose")
            early_verbose = true;
    }
// 3. Fixed priority: help > version > selftest, independent of argv order.
bool want_help = false, want_version = false, want_selftest = false;
std::string selftest_filter;
for (std::size_t i = 1; i < args.size(); ++i) {
const std::string_view a = args[i];
if (a == "--")
break;
if (a == "-h" || a == "--help") want_help = true;
else if (a == "--version") want_version = true;
else if (a.starts_with("--selftest=")) {
want_selftest = true;
selftest_filter = std::string(a.substr(11));
} else if (a == "--selftest") {
if (i + 1 < args.size() && !is_flag(args[i + 1]))
return std::unexpected(i18n::trf(i18n::Msg::CliSelftestFilterForm));
want_selftest = true;
}
}
if (want_help) { Options o; o.show_help = true; o.verbose = early_verbose; return o; }
if (want_version) { Options o; o.show_version = true; o.verbose = early_verbose; return o; }
if (want_selftest) {
Options o; o.show_selftest = true; o.verbose = early_verbose;
o.selftest_filter = selftest_filter; return o;
}

    Parser p(args);
    return p.run();
}

std::vector<std::string_view>
encode_flag_names()
{
    std::vector<std::string_view> out;
    for (const auto& b : kBoolOpts)  out.push_back(b.name);
for (const auto& v : kValueOpts) out.push_back(v.name);
for (const auto& m : kMeta)      out.push_back(m.name);
    return out;
}

std::string
version_text() {
    // AC3SYNCER_VERSION определяется в CMakeLists.txt; если сборка шла
    // в обход CMake, подставляем "unknown".
#ifndef AC3SYNCER_VERSION
#define AC3SYNCER_VERSION "unknown"
#endif
    return std::string("AC3Syncer ") + AC3SYNCER_VERSION
         + " (C++23, lang="
         + std::string(i18n::lang_code(i18n::current_lang()))
         + ")\n";
}

std::string
help_text() {
    return std::string(i18n::tr(i18n::Msg::HelpBody));
}

} // namespace ac3syncer::cli