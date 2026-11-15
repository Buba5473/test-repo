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
#include "utf8.hpp"

#include <charconv>
#include <string_view>
#include <vector>

namespace ac3syncer::cli {

namespace {

// ---------------------------------------------------------------------------
// Мелкие утилиты
// ---------------------------------------------------------------------------

// Парсит беззнаковое целое строго целиком. "12abc" → nullopt.
[[nodiscard]] std::optional<std::uint32_t>
parse_u32(std::string_view s) noexcept
{
    if (s.empty())
        return std::nullopt;

    std::uint32_t value = 0;
    const auto* first = s.data();
    const auto* last  = s.data() + s.size();
    const auto [ptr, ec] = std::from_chars(first, last, value);

    if (ec != std::errc{} || ptr != last)
        return std::nullopt;
    return value;
}

// Проверяет, что флаг похож на опцию: начинается с '-', но не является
// одиночным "-" (который может быть именем файла или означать stdin).
[[nodiscard]] constexpr bool
is_flag(std::string_view s) noexcept
{
    return !s.empty() && s.front() == '-' && s != "-";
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

// Encode-only flag detection: true when any --encode-specific
// option has a non-default value. Used to reject those flags in
// convert/info modes (where they are meaningless).

// ---------------------------------------------------------------------------
// Контекст разбора
// ---------------------------------------------------------------------------

// Tracks which flags were explicitly supplied on the command
// line. Options stores effective values (often defaults), so
// this is the only way to distinguish "--quality 240" from
// "no --quality at all".
struct SeenFlags {
    bool encode = false, info = false, repair = false;
    bool frame_size = false;
    bool vbr = false, quality = false, bitrate = false;
    bool drc_profile = false, channels = false, threads = false;
    bool dc_filter = false, bw_filter = false, lfe_filter = false;
    bool block_switching = false, no_simd = false;
    bool raw_format = false, raw_channels = false, raw_rate = false;
    bool raw_order = false;
};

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

            if (auto err = handle_flag(arg); err) {
                // Справка/версия имеют приоритет над ошибками.
                if (opts_.show_help || opts_.show_version)
                    continue;
                return std::unexpected(std::move(*err));
            }
        }

        return finalize();
    }

private:
    // --- Обработка одного флага -----------------------------------------

    // Возвращает nullopt при успехе или сообщение об ошибке.
    // Все строки идут через i18n::tr/trf — сообщение об ошибке
    // выводится на выбранном языке.
    [[nodiscard]] bool has_encode_only_flags_seen() const noexcept {
        return seen_.bitrate || seen_.vbr || seen_.quality
            || seen_.drc_profile || seen_.channels || seen_.threads
            || seen_.dc_filter || seen_.bw_filter || seen_.lfe_filter
            || seen_.block_switching || seen_.no_simd
            || seen_.raw_format || seen_.raw_channels || seen_.raw_rate
        || seen_.raw_order;
    }

    [[nodiscard]] std::optional<std::string>
    handle_flag(std::string_view arg) {
        using i18n::Msg;
        using i18n::trf;

        const auto [name, inline_val] = split_flag(arg);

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
            if (inline_val)
                return reject_value_flag(name);
            opts_.show_selftest = true;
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
            opts_.info_only = true; seen_.info = true;
            return std::nullopt;
        }
        if (name == "--repair") {
            if (inline_val)
                return reject_value_flag(name);
            opts_.repair = true; seen_.repair = true;
            return std::nullopt;
        }
        if (name == "--encode") {
            if (inline_val) return reject_value_flag(name);
            opts_.encode = true; seen_.encode = true;
            return std::nullopt;
        }
        if (name == "--vbr") {
            if (inline_val) return reject_value_flag(name);
            opts_.encode_vbr = true; seen_.vbr = true;
            return std::nullopt;
        }
        if (name == "--dc-filter") {
            if (inline_val) return reject_value_flag(name);
            opts_.encode_dc_filter = true; seen_.dc_filter = true;
            return std::nullopt;
        }
        if (name == "--bw-filter") {
            if (inline_val) return reject_value_flag(name);
            opts_.encode_bw_filter = true; seen_.bw_filter = true;
            return std::nullopt;
        }
        if (name == "--lfe-filter") {
            if (inline_val) return reject_value_flag(name);
            opts_.encode_lfe_filter = true; seen_.lfe_filter = true;
            return std::nullopt;
        }
        if (name == "--block-switching") {
            if (inline_val) return reject_value_flag(name);
            opts_.encode_block_switching = true; seen_.block_switching = true;
            return std::nullopt;
        }
        if (name == "--no-simd") {
            if (inline_val) return reject_value_flag(name);
            opts_.encode_no_simd = true; seen_.no_simd = true;
            return std::nullopt;
        }

        // --- --lang: значение уже применено в parse(), здесь только
        // валидация, чтобы поймать опечатки как обычную ошибку CLI.
        if (name == "--lang") {
            auto v = fetch_value(name, inline_val);
            if (!v)
                return v.error();
            if (!i18n::parse_lang(*v))
                return trf(Msg::CliInvalidLang, *v);
            return std::nullopt;
        }

        // --- Флаги со значением -----------------------------------------
        if (name == "--from" || name == "--to" || name == "--frame-size")
            return handle_value_flag(name, inline_val);
        if (name == "--bitrate" || name == "--quality" ||
            name == "--drc-profile" || name == "--channels" ||
            name == "--threads" || name == "--raw-format" ||
            name == "--raw-channels" || name == "--raw-rate" ||
            name == "--raw-order")
            return handle_value_flag(name, inline_val);

        return trf(Msg::CliUnknownOption, std::string(arg));
    }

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

        if (name == "--bitrate") {
            auto n = parse_u32(value);
            if (!n) return trf(Msg::CliInvalidBitrate, value);
            // 0 = auto; otherwise a standard AC-3 CBR bitrate.
            if (*n != 0 && !is_standard_ac3_bitrate(*n))
                return trf(Msg::CliInvalidBitrate, value);
            opts_.encode_bitrate = *n; seen_.bitrate = true;
            return std::nullopt;
        }
        if (name == "--quality") {
            auto n = parse_u32(value);
            if (!n || *n > 1023) return trf(Msg::CliInvalidQuality, value);
            opts_.encode_quality = *n; seen_.quality = true;
            return std::nullopt;
        }
        if (name == "--drc-profile") {
            if (value != "none" && value != "film-light"
                    && value != "film-standard"
                    && value != "music-light"
                    && value != "music-standard"
                    && value != "speech")
                return trf(Msg::ErrEncodeDrcProfile, std::string(value));
            opts_.encode_drc_profile = std::string(value); seen_.drc_profile = true;
            return std::nullopt;
        }
        if (name == "--channels") {
            auto n = parse_u32(value);
            if (!n || *n < 1 || *n > 6) return trf(Msg::CliInvalidChannels, value);
            opts_.encode_channels = *n; seen_.channels = true;
            return std::nullopt;
        }
        if (name == "--threads") {
            auto n = parse_u32(value);
            if (!n || *n > 32) return trf(Msg::CliInvalidThreads, value);
            opts_.encode_threads = *n; seen_.threads = true;
            return std::nullopt;
        }
        if (name == "--raw-format") {
            if (value != "s16le" && value != "s16be"
                    && value != "s24le" && value != "s24be"
                    && value != "s32le" && value != "s32be"
                    && value != "f32le" && value != "f32be")
                return trf(Msg::CliInvalidRawFormat, std::string(value));
            opts_.encode_raw_format = std::string(value); seen_.raw_format = true;
            return std::nullopt;
        }
        if (name == "--raw-channels") {
            auto n = parse_u32(value);
            if (!n || *n < 1 || *n > 6) return trf(Msg::CliInvalidChannels, value);
            opts_.encode_raw_channels = *n; seen_.raw_channels = true;
            return std::nullopt;
        }
        if (name == "--raw-rate") {
            auto n = parse_u32(value);
            if (!n || *n < 8000 || *n > 192000) return trf(Msg::CliInvalidRawRate, value);
            opts_.encode_raw_rate = *n; seen_.raw_rate = true;
            return std::nullopt;
        }
        if (name == "--raw-order") {
            if (value != "wav" && value != "mpeg")
                return trf(Msg::CliInvalidRawOrder, std::string(value));
            opts_.encode_raw_order = std::string(value); seen_.raw_order = true;
            return std::nullopt;
        }
        // name == "--frame-size"
        auto n = parse_u32(value);
        if (!n || !is_valid_frame_size(*n))
            return trf(Msg::CliInvalidFrameSize, value);
        opts_.frame_size_override = *n; seen_.frame_size = true;
        return std::nullopt;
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

        if (opts_.from_fps || opts_.to_fps)
            return std::unexpected(std::string(tr(Msg::CliFromToInfoConflict)));
        if (opts_.repair)
            return std::unexpected(std::string(tr(Msg::CliRepairInfoConflict)));
        if (opts_.encode)
            return std::unexpected(std::string(tr(Msg::CliEncodeInfoConflict)));
        if (has_encode_only_flags_seen())
            return std::unexpected(std::string(tr(Msg::CliEncodeFlagsConflict)));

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
            return std::unexpected(std::string(tr(Msg::CliEncodeConflicts)));
        if (seen_.vbr && seen_.bitrate)
            return std::unexpected(std::string(tr(Msg::CliEncodeVbrBitrate)));
        if (seen_.quality && !seen_.vbr)
            return std::unexpected(std::string(tr(Msg::CliEncodeQualityWithoutVbr)));
        if (positional_.size() != 2)
            return std::unexpected(
                trf(Msg::CliEncodeNeedsTwoFiles, positional_.size()));

        if (positional_[0] == "-") {
            opts_.encode_input_stdin = true;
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
            return std::unexpected(std::string(tr(Msg::CliEncodeFlagsConflict)));

        if (positional_.size() != 2)
            return std::unexpected(
                trf(Msg::CliConvertNeedsTwoFiles, positional_.size()));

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
            if (i + 1 < args.size()) {
                if (auto l = i18n::parse_lang(args[i + 1]))
                    i18n::set_lang(*l);
                ++i;
            }
        } else if (a.size() > 7 && a.substr(0, 7) == "--lang=") {
            if (auto l = i18n::parse_lang(a.substr(7)))
                i18n::set_lang(*l);
        }
    }

    // 3. --help и --version имеют безусловный приоритет.
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view a = args[i];
        if (a == "--")
            break;
        if (a == "--version") {
            Options o;
            o.show_version = true;
            return o;
        }
        if (a == "--selftest") {
            Options o;
            o.show_selftest = true;
            return o;
        }
        if (a == "-h" || a == "--help") {
            Options o;
            o.show_help = true;
            return o;
        }
    }

    Parser p(args);
    return p.run();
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
