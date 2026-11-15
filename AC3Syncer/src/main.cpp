// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// AC3Syncer — быстрое изменение длительности AC3-файла без перекодирования.
//
// Программа перепаковывает AC3-фреймы фиксированного размера, дублируя
// или выбрасывая отдельные фреймы так, чтобы согласовать звук, сведённый
// для одной частоты кадров, с видео другой частоты.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "ac3.hpp"
#include "cli.hpp"
#include "i18n.hpp"
#include "converter.hpp"
#include "encode.hpp"
#include "silence.hpp"
#include "utf8.hpp"
#include "path_util.hpp"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {

// i18n::warn() — короткая форма std::println(stderr, ...).
using ac3syncer::i18n::warn;

// ---------------------------------------------------------------------------
// Вспомогательный вывод
// ---------------------------------------------------------------------------

void print_info(const ac3syncer::ConvertStats& s, const fs::path& path) {
    using ac3syncer::i18n::Msg;
    using ac3syncer::i18n::tr;
    using ac3syncer::i18n::trf;

    std::println("{}", trf(Msg::InfoFile,
                             ac3syncer::path_to_utf8(path)));
    std::println("{}", trf(Msg::InfoFrameSize, s.frame_size));
    if (s.input_frames_estimated)
        std::println("{}", trf(Msg::InfoFramesEstimated, s.input_frames));
    else
        std::println("{}", trf(Msg::InfoFrames, s.input_frames));

    if (s.sample_rate != 0)
        std::println("{}", trf(Msg::InfoSampleRate, s.sample_rate));
    if (s.bitrate_kbps != 0)
        std::println("{}", trf(Msg::InfoBitrate, s.bitrate_kbps));
    if (s.channels != 0)
        std::println("{}", trf(Msg::InfoChannels, s.channels));
    if (s.duration_in > 0.0)
        std::println("{}", trf(Msg::InfoDuration, s.duration_in));
    if (s.crc_valid.has_value()) {
        std::println("{}", trf(Msg::InfoCrc,
            *s.crc_valid ? std::string(tr(Msg::InfoCrcValid))
                         : std::string(tr(Msg::InfoCrcInvalid))));
    }
}

void print_result(const ac3syncer::ConvertStats& s) {
    using ac3syncer::i18n::Msg;
    using ac3syncer::i18n::trf;

    std::println("{}", trf(Msg::ResultInputFrames,  s.input_frames));
    std::println("{}", trf(Msg::ResultOutputFrames, s.output_frames));
    if (s.skipped_frames != 0)
        std::println("{}", trf(Msg::ResultSkipped,  s.skipped_frames));
    if (s.silenced_frames != 0)
        std::println("{}", trf(Msg::ResultSilenced, s.silenced_frames));

    if (s.duration_in > 0.0 && s.duration_out > 0.0) {
        std::println("{}", trf(Msg::ResultDurationIn,  s.duration_in));
        std::println("{}", trf(Msg::ResultDurationOut, s.duration_out));
        std::println("{}", trf(Msg::ResultRatio,
                               s.duration_out / s.duration_in));
        if (s.from_fps_value > 0.0 && s.to_fps_value > 0.0) {
            std::println("{}", trf(Msg::ResultFps,
                                   s.from_fps_value, s.to_fps_value));
        }
    }
}

// ---------------------------------------------------------------------------
// Обработка режимов
// ---------------------------------------------------------------------------

int run_help() {
    std::print("{}", ac3syncer::cli::help_text());
    return 0;
}

int run_version() {
    std::print("{}", ac3syncer::cli::version_text());
    const auto aften_ver = ac3syncer::libaften_version();
    if (!aften_ver.empty())
        std::println("libaften: {}", aften_ver);
    std::println("libaften float: {}", ac3syncer::libaften_float_type_name());
    return 0;
}

int run_selftest() {
    std::print("{}", ac3syncer::cli::version_text());
    const auto aften_ver = ac3syncer::libaften_version();
    if (!aften_ver.empty())
        std::println("libaften: {}", aften_ver);
    std::println("libaften float: {}", ac3syncer::libaften_float_type_name());
    if (ac3syncer::libaften_selftest()) {
        std::println("self-test: ok");
        return 0;
    }
    std::println(stderr, "self-test: FAILED");
    return 1;
}

int run_info(const ac3syncer::cli::Options& opts) {
    auto info = ac3syncer::probe(opts.input, opts.frame_size_override);
    if (!info) {
        warn(ac3syncer::i18n::Msg::MainErrorPrefix, info.error());
        return 1;
    }
    print_info(*info, opts.input);
    return 0;
}

int run_encode(const ac3syncer::cli::Options& opts) {
    using ac3syncer::i18n::Msg;
    using ac3syncer::i18n::trf;

    const bool combo = opts.from_fps.has_value() && opts.to_fps.has_value();

    // Combo mode: encode into a temp file, then re-pack it. Temp file
    // lives next to the output so that convert()'s final rename stays
    // on the same filesystem.
    fs::path encode_target = opts.output;
    std::optional<ac3syncer::TempFileGuard> tmp_guard;
    if (combo) {
        encode_target += ".encode.tmp";
        tmp_guard.emplace(encode_target);

        // Fail fast before spending time on the encode phase.
        std::error_code ec;
        if (fs::is_directory(opts.output, ec)) {
            warn(Msg::MainErrorPrefix,
                 trf(Msg::ErrOutputIsDirectory,
                     ac3syncer::path_to_utf8(opts.output)));
            return 1;
        }
        if (fs::exists(opts.output, ec) && !opts.force) {
            warn(Msg::MainErrorPrefix,
                 trf(Msg::ErrOutputExists,
                     ac3syncer::path_to_utf8(opts.output)));
            return 1;
        }
        if (!opts.encode_input_stdin
                && ac3syncer::paths_refer_to_same_file(
                       opts.input, opts.output, ec)) {
            warn(Msg::MainErrorPrefix,
                 trf(Msg::ErrSameFile,
                     ac3syncer::path_to_utf8(opts.output)));
            return 1;
        }
    }

    ac3syncer::EncodeOptions eo;
    eo.input               = opts.input;
    eo.input_stdin         = opts.encode_input_stdin;
    eo.output              = encode_target;
    eo.bitrate_kbps        = opts.encode_bitrate;
    eo.vbr                 = opts.encode_vbr;
    eo.quality             = opts.encode_quality;
    eo.drc_profile         = opts.encode_drc_profile;
    eo.dc_filter           = opts.encode_dc_filter;
    eo.bw_filter           = opts.encode_bw_filter;
    eo.lfe_filter          = opts.encode_lfe_filter;
    eo.block_switching     = opts.encode_block_switching;
    eo.channels            = opts.encode_channels;
    eo.threads             = opts.encode_threads;
    eo.raw_format          = opts.encode_raw_format;
    eo.raw_channels        = opts.encode_raw_channels;
    eo.raw_rate            = opts.encode_raw_rate;
    eo.raw_order           = opts.encode_raw_order;
    eo.no_simd             = opts.encode_no_simd;
    eo.verbose             = opts.verbose;
    eo.force               = opts.force;

    auto result = ac3syncer::encode_wav_to_ac3(eo);
    if (!result) {
        warn(Msg::MainErrorPrefix, result.error());
        return 1;
    }
    const auto& s = *result;

    std::println("{}", trf(Msg::ResultEncodeFrames, s.frames));
    if (s.bitrate_kbps != 0)
        std::println("{}", trf(Msg::ResultEncodeBitrate, s.bitrate_kbps));

    if (!combo) {
        std::println("{}", trf(Msg::ResultEncodeDuration, s.duration));
        return 0;
    }

    // Re-pack freshly-encoded AC-3 to the target framerate.
    ac3syncer::ConvertOptions co;
    co.input               = encode_target;
    co.output              = opts.output;
    co.from_fps            = *opts.from_fps;
    co.to_fps              = *opts.to_fps;
    co.frame_size_override = opts.frame_size_override;
    co.verbose             = opts.verbose;
    co.force               = opts.force;
    co.repair              = false;

    auto conv_res = ac3syncer::convert(co);
    if (!conv_res) {
        warn(Msg::MainErrorPrefix, conv_res.error());
        return 1;
    }
    const auto& cs = *conv_res;

    std::println("{}", trf(Msg::ResultOutputFrames, cs.output_frames));
    if (cs.duration_out > 0.0)
        std::println("{}", trf(Msg::ResultDurationOut, cs.duration_out));
    if (cs.from_fps_value > 0.0 && cs.to_fps_value > 0.0)
        std::println("{}", trf(Msg::ResultFps,
                               cs.from_fps_value, cs.to_fps_value));
    return 0;
}

int run_convert(const ac3syncer::cli::Options& opts) {
    using ac3syncer::i18n::Msg;
    using ac3syncer::i18n::tr;
    using ac3syncer::i18n::trf;

    if (!opts.from_fps || !opts.to_fps) {
        warn(Msg::MainErrorPrefix, std::string(tr(Msg::MainInternalMissingFromTo)));
        return 2;
    }

    ac3syncer::ConvertOptions co;
    co.input               = opts.input;
    co.output              = opts.output;
    co.from_fps            = *opts.from_fps;
    co.to_fps              = *opts.to_fps;
    co.frame_size_override = opts.frame_size_override;
    co.verbose             = opts.verbose;
    co.force               = opts.force;
    co.repair              = opts.repair;

    auto result = ac3syncer::convert(co);
    if (!result) {
        warn(Msg::MainErrorPrefix, result.error());
        return 1;
    }

    print_result(*result);
    return 0;
}

} // namespace

// ---------------------------------------------------------------------------
// Точка входа
// ---------------------------------------------------------------------------

static int run_main_impl(std::span<const std::string> args) {
    using ac3syncer::i18n::Msg;
    using ac3syncer::i18n::trf;

    try {
        ac3syncer::i18n::validate_catalogs();
        auto parsed = ac3syncer::cli::parse(args);
        if (!parsed) {
            warn(Msg::MainErrorPrefix, parsed.error());
            warn(Msg::MainTryHelp);
            return 2;
        }

        const auto& opts = *parsed;

        if (opts.show_help)    return run_help();
        if (opts.show_version) return run_version();
        if (opts.show_selftest) return run_selftest();
        if (opts.info_only)    return run_info(opts);
        if (opts.encode)       return run_encode(opts);

        return run_convert(opts);
    } catch (const std::exception& e) {
        warn(Msg::MainFatal, std::string(e.what()));
        return 1;
    } catch (...) {
        warn(Msg::MainFatal, std::string("unknown exception"));
        return 1;
    }
}

// --- Точка входа ----------------------------------------------------
//
// На Windows аргументы приходят в UTF-16. main(int, char**) получил
// бы их в ANSI-кодировке системы и сломался бы на кириллице, CJK и
// эмодзи. wmain + wide_to_utf8 даёт стабильный UTF-8 на всём пути
// (cli::parse, utf8_path, fs::path).
//
// На POSIX argv — уже байты UTF-8; оборачиваем в vector<string>,
// чтобы обе платформы разделяли общий run_main_impl().
#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    ::SetConsoleOutputCP(CP_UTF8);
    std::vector<std::string> args;
    args.reserve(static_cast<std::size_t>(argc));
    for (int i = 0; i < argc; ++i)
        args.push_back(ac3syncer::wide_to_utf8(argv[i]));
    return run_main_impl(args);
}
#else
int main(int argc, char** argv) {
    std::vector<std::string> args(argv, argv + argc);
    return run_main_impl(args);
}
#endif
