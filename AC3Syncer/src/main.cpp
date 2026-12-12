// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// AC3Syncer — быстрое изменение длительности AC3-файла без перекодирования.
//
// Программа перепаковывает AC3-фреймы (CBR и VBR), дублируя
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

#include "cli.hpp"
#include "i18n.hpp"
#include "converter.hpp"
#include "encode.hpp"
#include "silence.hpp"
#include "selftest.hpp"
#include "utf8.hpp"
#include "path_util.hpp"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <shellapi.h>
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
std::println("{}", trf(s.variable_frame_size ? Msg::InfoFramesVariable
                                             : Msg::InfoFramesEstimated,
                         s.input_frames));
    else
        std::println("{}", trf(Msg::InfoFrames, s.input_frames));

    if (s.sample_rate != 0)
        std::println("{}", trf(Msg::InfoSampleRate, s.sample_rate));
    if (s.bitrate_kbps != 0)
std::println("{}", trf(s.variable_bitrate ? Msg::InfoBitrateVbr
: Msg::InfoBitrate,
s.bitrate_kbps));
    if (s.channels != 0)
        std::println("{}", trf(Msg::InfoChannels, s.channels));
    if (s.sample_rate != 0) {
        std::println("{}", trf(Msg::InfoBitstream,
            static_cast<unsigned>(s.bsid),
            static_cast<unsigned>(s.bsmod),
            static_cast<unsigned>(s.acmod),
            s.lfeon ? 1 : 0));
        std::println("{}", trf(Msg::InfoDialnorm,
            static_cast<unsigned>(s.dialnorm)));
        std::println("{}", trf(Msg::InfoDrc,
            std::string(tr(s.drc_present ? Msg::InfoDrcYes
                                         : Msg::InfoDrcNo))));
    }
    if (s.duration_in > 0.0)
        std::println("{}", trf(Msg::InfoDuration, s.duration_in));
    if (s.crc_was_full_scan) {
            std::println("{}", trf(Msg::InfoCrcFull,
                                   s.crc_frames_checked - s.crc_frames_failed,
                                   s.crc_frames_checked,
                                   s.crc_frames_failed));
            if (s.crc_frames_unverified != 0)
                std::println("{}", trf(Msg::InfoCrcUnverified, s.crc_frames_unverified));
            if (s.crc_scan_resyncs != 0)
                std::println("{}", trf(Msg::InfoCrcResync, s.crc_scan_resyncs));

} else if (s.crc_valid.has_value()) {
        std::println("{}", trf(Msg::InfoCrc,
            *s.crc_valid ? std::string(tr(Msg::InfoCrcValid))
                         : std::string(tr(Msg::InfoCrcInvalid))));
    }
    if (s.crc_trailing_bytes != 0)
        std::println("{}", trf(Msg::InfoTrailingBytes, s.crc_trailing_bytes));
if (!s.crc_was_full_scan)
std::println("{}", tr(Msg::InfoScanHint));
}

void print_result(const ac3syncer::ConvertStats& s) {
    using ac3syncer::i18n::Msg;
    using ac3syncer::i18n::trf;

    std::println("{}", trf(Msg::ResultInputFrames,  s.input_frames));
    std::println("{}", trf(Msg::ResultOutputFrames, s.output_frames));
    if (s.skipped_frames != 0)
        std::println("{}", trf(Msg::ResultSkipped,  s.skipped_frames));
    if (s.resync_lost_frames != 0)
        std::println("{}", trf(Msg::ResultResyncLost, s.resync_lost_frames));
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

// Единый баннер версии для --version и --selftest.
void print_version_banner() {
    std::print("{}", ac3syncer::cli::version_text());
    const auto aften_ver = ac3syncer::libaften_version();
    if (!aften_ver.empty())
        std::println("libaften: {}", aften_ver);
    std::println("libaften float: {}", ac3syncer::libaften_float_type_name());
    std::println("{}", ac3syncer::i18n::trf(
        ac3syncer::i18n::Msg::VersionSimd, ac3syncer::libaften_simd_summary()));
}

int run_version() {
    print_version_banner();
    return 0;
}

int run_selftest(bool verbose, std::string_view filter) {
    print_version_banner();
    if (ac3syncer::run_selftest(verbose, filter)) {
        std::println("{}", ac3syncer::i18n::tr(ac3syncer::i18n::Msg::SelfTestOk));
        return 0;
    }
    std::println(stderr, "{}",
                 ac3syncer::i18n::tr(ac3syncer::i18n::Msg::SelfTestFailed));
    return 1;
}

int run_info(const ac3syncer::cli::Options& opts) {
    auto info = ac3syncer::probe(opts.input, opts.frame_size_override,
                         opts.repair, opts.verbose);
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
    ac3syncer::TempFileGuard staging;
    if (combo) {
        // Приватный каталог создаётся атомарно: внутрь нельзя подложить
        // файл заранее (в отличие от выбора свободного имени). Каталог
        // лежит рядом с output, поэтому финальный rename остаётся в
        // пределах одной файловой системы.
        const auto dir =
            ac3syncer::create_secure_temp_dir(opts.output, ".encode.stage");
        if (dir.empty()) {
            warn(Msg::ErrTempNameExhausted,
                 ac3syncer::path_to_utf8(opts.output));
            return 1;
        }
        staging.arm_dir(dir);
        encode_target = dir / "encoded.ac3";
        // Fail fast before spending time on the encode phase.
        if (auto err = ac3syncer::check_output_path(
                opts.input, opts.output, opts.force, opts.enc.input_stdin)) {
            warn(Msg::MainErrorPrefix, *err);
            return 1;
        }
    }

    ac3syncer::EncodeOptions eo = opts.enc;
    eo.input     = opts.input;
    eo.output    = encode_target;
    // --bw-filter-fir implies the bandwidth low-pass.
    eo.bw_filter = eo.bw_filter || eo.bw_filter_fir_taps != 0;
    eo.verbose   = opts.verbose;
    eo.force     = opts.force;

    auto result = ac3syncer::encode_wav_to_ac3(eo);
    if (!result) {
        warn(Msg::MainErrorPrefix, result.error());
        return 1;
    }
const auto& s = *result;

    const auto print_encode_stats = [&] {
    std::println("{}", trf(Msg::ResultEncodeFrames, s.frames));
    if (s.bitrate_kbps != 0)
std::println("{}", trf(Msg::ResultEncodeBitrate, s.bitrate_kbps));
if (s.sample_rate != 0 && s.channels != 0)
std::println("{}", trf(Msg::ResultEncodeStream,
s.sample_rate, s.channels));
    };
    if (!combo) print_encode_stats();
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
    // --frame-size несовместим с --encode (проверяется в CLI),
    // поэтому override здесь не пробрасывается.
    co.verbose             = opts.verbose;
    co.force               = opts.force;
    co.repair              = false;

    auto conv_res = ac3syncer::convert(co);
    if (!conv_res) {
        warn(Msg::MainErrorPrefix, conv_res.error());
        return 1;
    }
    const auto& cs = *conv_res;

    print_encode_stats();
    std::println("{}", trf(Msg::ResultOutputFrames, cs.output_frames));
std::println("{}", trf(Msg::ResultEncodeDuration, s.duration));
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
        if (opts.show_selftest) return run_selftest(opts.verbose, opts.selftest_filter);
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
// На Windows аргументы берутся из GetCommandLineW() в UTF-16 и
// переводятся в UTF-8 через wide_to_utf8. На POSIX argv уже UTF-8;
// обе платформы используют общий run_main_impl().
#ifdef _WIN32
// CommandLineToArgvW даёт UTF-16-аргументы без -municode. Отказ от
// -municode убирает crt2u.o с его собственным VERSIONINFO, поэтому
// наш ресурс больше не конфликтует с ним и виден в любой локали.
int main(int argc, char** argv) {
::SetConsoleOutputCP(CP_UTF8);
std::vector<std::string> args;
int wargc = 0;
if (LPWSTR* wargv = ::CommandLineToArgvW(::GetCommandLineW(), &wargc)) {
args.reserve(static_cast<std::size_t>(wargc));
for (int i = 0; i < wargc; ++i)
args.push_back(ac3syncer::wide_to_utf8(wargv[i]));
::LocalFree(wargv);
} else {
args.assign(argv, argv + argc);
}
return run_main_impl(args);
}
#else
int main(int argc, char** argv) {
    std::vector<std::string> args(argv, argv + argc);
    return run_main_impl(args);
}
#endif