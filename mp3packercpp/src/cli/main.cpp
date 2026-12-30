// ============================================================================
//  mp3packercpp — Command-line interface
//  ---------------------------------------------------------------------------
//  This translation unit implements the `mp3packer` executable.
//
//  Usage, modes, options and exit codes are documented in ONE place:
//  the HelpText entry of cli/i18n.cpp (EN + RU), rendered by --help.
//  This banner deliberately does not duplicate that text — the previous
//  third copy drifted from the real option table (kOptionRules).
//
//  Exit-code constants: enum ExitCode below; --help prints their meaning.
//
//  License: MIT
// ============================================================================

#include "cli/dir_processor.hpp"
#include "cli/i18n.hpp"
#include "cli/args.hpp"
#include "cli/self_test.hpp"
#include "core/bitrate_ctrl.hpp"
#include "core/file_io.hpp"
#include "core/frame_packer.hpp"
#include "core/optimizer.hpp"
#include "core/parse.hpp"
#include "core/types.hpp"
#include "simd/dispatch.hpp"
#include "platform/unicode_path.hpp"

#include <atomic>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <charconv>
#include <cerrno>
#include <exception>
#include <limits>
#include <new>
#include <filesystem>
#include <format>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>


// isatty() for TTY detection: <unistd.h> on POSIX, <io.h> on Windows.
#ifdef _WIN32
#  include <io.h>
#else
#  include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

using namespace mp3packer;
using namespace mp3packer::core;
using namespace mp3packer::cli;
using namespace mp3packer::cli::args;
// Явно вводим CLI-форматтеры: они объявлены в
// `mp3packer::cli::detail` (dir_processor.hpp). Без этих
// using-деклараций неквалифицированные вызовы ниже не компилировались.
using mp3packer::cli::detail::format_bytes_human;
using mp3packer::cli::detail::format_bytes_delta;
using mp3packer::cli::detail::format_duration;
using mp3packer::cli::detail::display_path;
using mp3packer::core::detail::measure_frame;

// ============================================================================
//  Global cancellation flag
// ============================================================================
//
//  Set by the SIGINT / SIGTERM handlers. Polled by the optimizer at every
//  frame boundary via `OptimizerConfig::cancel_flag`.
//

std::atomic<bool> g_cancel_requested{false};

//  Формально std::atomic<bool>::store не является
//  async-signal-safe операцией по букве стандарта C++. Однако
//  на всех поддерживаемых платформах она компилируется в
//  одиночную запись в память без вызова библиотечных функций.
//  Следующий static_assert фиксирует это требование на этапе
//  компиляции: если реализация атомика перестанет быть
//  lock-free, сборка упадёт с явной диагностикой вместо
//  потенциального дедлока в обработчике сигнала.
static_assert(std::atomic<bool>::is_always_lock_free,
    "signal_handler requires lock-free std::atomic<bool>; "
    "async-signal-safety is otherwise not guaranteed");

extern "C" void signal_handler(int /*signum*/) noexcept
{
    // Only mark for cancellation; do not allocate or lock in a signal handler.
    g_cancel_requested.store(true, std::memory_order_relaxed);
}

void install_signal_handlers() noexcept
{
    std::signal(SIGINT,  signal_handler);
    std::signal(SIGTERM, signal_handler);
#ifdef SIGPIPE
    std::signal(SIGPIPE, SIG_IGN);
#endif
}

// ============================================================================
//  Exit codes
// ============================================================================

enum ExitCode : int {
    kExitOk             = 0,
    kExitUsage          = 1,
    kExitInputError     = 2,
    kExitParseError     = 3,
    kExitOptimizeError  = 4,
    kExitOutputError    = 5,
    kExitCancelled      = 6,
    kExitInternal       = 7,
    kExitPartialFailure = 8,
};

// ============================================================================
//  Help / version text
// ============================================================================

void print_help()
{
    std::print("{}", i18n::tr(i18n::Str::HelpText));
}

/// Print a localized error line to stderr, with the
/// current-language prefix (e.g. "error:" / "ошибка:").
void print_error(std::string_view msg)
{
    std::print(stderr, "{} {}\n",
               i18n::tr(i18n::Str::ErrPrefix), msg);
}

template <typename... Args>
void print_error_fmt(i18n::Str key, Args&&... args)
{
    print_error(i18n::trf(key, std::forward<Args>(args)...));
}

void print_version(int verbosity)
{
    std::print("{} {}\n", kProjectName, kProjectVersion);
    std::print("License: {}\n", kProjectLicense);
    std::print("Homepage: {}\n", kProjectHomepage);

    if (verbosity >= 1) {
        std::print("\n");
        std::print("Platform: {}\n",
#if defined(_WIN32)
            "Windows"
#elif defined(__APPLE__)
            "macOS"
#elif defined(__linux__)
            "Linux"
#else
            "Unix-like"
#endif
        );

        const auto isa = simd::detect_isa();
        std::print("SIMD ISA: {}\n", simd::isa_name(isa));
        std::print("CPU features: {}\n", simd::describe_current_isa());
        std::print("  SSE4.1 : {}\n", simd::has_sse41()  ? "yes" : "no");
        std::print("  AVX2   : {}\n", simd::has_avx2()   ? "yes" : "no");
        std::print("  AVX-512: {}\n", simd::has_avx512() ? "yes" : "no");
                std::print("Language: {} ({})\n",
           i18n::lang_code(i18n::current_language()),
           i18n::lang_display_name(i18n::current_language()));
    }
}

// ============================================================================
//  File I/O helpers (single-file mode)
// ============================================================================
//
//  read_file_bytes / write_file_bytes live in core/file_io.hpp — this
//  TU calls them directly. Only write_file() remains as a thin CLI
//  shim: it short-circuits NUL / /dev/null so that scripts can run
//  the full pipeline without touching the filesystem. The core I/O
//  module has no notion of "discard output", so that stays here.

/// Single source of truth for the discard-output spellings. Used by
/// write_file() and by the --delete-input guard.
[[nodiscard]] inline bool
is_null_output_path(const fs::path& p) noexcept
{
    try {
    namespace upath = mp3packer::platform::upath;
    const std::string s = upath::to_utf8_string(p);
return upath::ascii_iequals(s, "nul")
    || upath::ascii_iequals(s, "nul:")
        || s == "/dev/null";
    } catch (...) {  // mp3packer-patch:cli-null-output-probe-guard
        return false;
    }
}

[[nodiscard]] inline mp3packer::core::file_io::WriteResult
write_file(const fs::path& path, ByteView data, bool overwrite,
           bool sync_data = true)
{
    if (is_null_output_path(path)) {
        return mp3packer::core::file_io::WriteResult{true, {}};
    }
    return mp3packer::core::file_io::write_file_bytes(path, data, overwrite, sync_data);
}

// ============================================================================
//  Path helpers
// ============================================================================

[[nodiscard]] fs::path
default_output_path(const fs::path& input)
{
    // Shared with DirProcessor::compute_output_path().
return mp3packer::platform::upath::replace_extension(
input, kDefaultOutputSuffix);
}

/// ONE output-path resolution for the single-file driver: pick the
/// requested (or default) path, then validate/sanitize it. Shared by
/// the early --skip-existing probe and the actual write, so the two
/// can never disagree about which file they mean.
[[nodiscard]] fs::path
resolve_single_output_path(const CliOptions& cli)
{
    fs::path out = cli.output_path.has_value()
        ? *cli.output_path
        : default_output_path(cli.input_path);
    if (auto vrc = mp3packer::platform::upath::validate_for_creation(out);
        !vrc.has_value())
    {
        if (auto san = mp3packer::platform::upath::sanitize_path(out);
            san.has_value()) out = *san;
    }
    return out;
}

// ============================================================================
//  Progress reporting (single-file mode)
// ============================================================================

/// Shared TTY probe (ProgressPrinter and the batch driver).
[[nodiscard]] inline bool isatty_safe(int fd) noexcept
{
#ifdef _WIN32
    return _isatty(fd) != 0;
#else
    return isatty(fd) != 0;
#endif
}

class ProgressPrinter {
public:
    explicit ProgressPrinter(int verbosity) noexcept
        : verbosity_(verbosity)
        , is_tty_(isatty_safe(1))
    {}

    bool operator()(const ProgressInfo& info)
    {
        if (verbosity_ < 0) return true;   // quiet

        if (g_cancel_requested.load(std::memory_order_relaxed)) {
            return false;
        }

        if (!is_tty_) {
            if (info.frame_count == 0) return true;
            const u32 pct = static_cast<u32>(
                (info.frame_index * 100ull) / info.frame_count);
            const u32 bucket = pct / 10;
            if (bucket == last_bucket_) return true;
            last_bucket_ = bucket;
        }

        print_progress(info);
        return true;
    }

    void finish()
    {
        if (verbosity_ < 0) return;
        if (is_tty_ && printed_any_) {
            std::print("\r{: <78}\r", "");
            std::fflush(stdout);
        }
    }

private:

    void print_progress(const ProgressInfo& info)
    {
        printed_any_ = true;

        const auto elapsed_s =
            static_cast<double>(info.elapsed.count()) / 1000.0;
        const auto eta_s = info.eta.has_value()
            ? static_cast<double>(info.eta->count()) / 1000.0
            : 0.0;

        if (is_tty_) {
            // Two stages report progress; map each onto its half of a
            // single 0..100% bar and name the stage.
            const u32 pct = info.frame_count > 0
                ? static_cast<u32>((info.frame_index * 100u)
                                   / info.frame_count)
                : 0u;
            u32 overall = pct;
            if (info.stage == "recompressing") overall = pct / 2u;
            else if (info.stage == "packing")  overall = 50u + pct / 2u;
            std::print("\r[{: >3}%] {:<12} {}/{} frames  "
                       "ratio {:.3f}  {:.1f}s elapsed{}",
                       overall,
                       info.stage,
                       info.frame_index,
                       info.frame_count,
                       info.compression_ratio,
                       elapsed_s,
                       info.eta.has_value()
                           ? std::format("  ETA {:.1f}s", eta_s)
                           : std::string{});
            std::fflush(stdout);
        } else {
            std::print("[{}] {}/{} frames, ratio {:.3f}, {:.1f}s",
                       info.stage, info.frame_index, info.frame_count,
                       info.compression_ratio, elapsed_s);
            if (verbosity_ >= 2) {
                std::print(", in {} B, out {} B",
                           info.input_bytes_consumed,
                           info.output_bytes_produced);
            }
            std::print("\n");
        }
    }

    int  verbosity_{0};
    bool is_tty_{false};
    bool printed_any_{false};
    u32  last_bucket_{0xFFFFFFFFu};
};

// ============================================================================
//  Config assembly
// ============================================================================

[[nodiscard]] OptimizerConfig
build_optimizer_config(const CliOptions& cli)
{
    OptimizerConfig cfg;

    // ---- Mode -------------------------------------------------------------
    switch (cli.mode) {
        case CliMode::Optimize:
            cfg.output_mode = OutputMode::Preserve;
            break;
        case CliMode::Cbr:
            cfg.output_mode = OutputMode::ForceCbr;
            cfg.vbr_to_cbr.target_mode = cli.cbr_match_max
                ? VbrToCbrConfig::TargetMode::MatchMaximum
                : VbrToCbrConfig::TargetMode::Explicit;
            cfg.vbr_to_cbr.explicit_target_kbps = cli.cbr_target_kbps;
            cfg.vbr_to_cbr.variable_padding = true;
            cfg.regenerate_xing_header = false;
            break;
        case CliMode::Abr:
        cfg.output_mode = OutputMode::ForceCbr;
        cfg.vbr_to_cbr.target_mode =
        VbrToCbrConfig::TargetMode::Abr;
        cfg.vbr_to_cbr.explicit_target_kbps = cli.cbr_target_kbps;
        cfg.vbr_to_cbr.variable_padding = true;
        // ABR output carries a XING header (like VBR).
        cfg.regenerate_xing_header = cli.write_xing;
        // the LAME tag must declare ABR + the real average.
        cfg.xing.vbr_method = LameVbrMethod::Abr;
            break;
        case CliMode::Vbr:
            cfg.output_mode = OutputMode::ForceVbr;
            cfg.regenerate_xing_header = cli.write_xing;
            break;
        case CliMode::Recompress:
            cfg.output_mode = OutputMode::RecompressOnly;
            break;
        case CliMode::Analyze:
        case CliMode::Estimate:
            cfg.output_mode = OutputMode::Preserve;
            break;
        case CliMode::LayoutOnly:
            cfg.output_mode = OutputMode::Preserve;
            break;
        case CliMode::SmallestCbr:
            cfg.output_mode = OutputMode::Preserve;
            break;
        case CliMode::Validate:
        case CliMode::SeekToc:
        case CliMode::VerifyXing:
        case CliMode::SelfTest:
            // Analysis-only modes that do not write output; listed
            // explicitly to keep -Wswitch happy under -Werror.
            cfg.output_mode = OutputMode::Preserve;
            break;
    }

    // ---- Bitrate control (-b, -r, -R) -------------------------------------
    if (cli.min_bitrate_kbps.has_value()) {
        cfg.bitrate_ctrl.enforce_min_bitrate = true;
        cfg.bitrate_ctrl.min_bitrate_kbps    = *cli.min_bitrate_kbps;
        // ParsedStream::frames excludes XING/VBRI metadata frames,
        // so frames[0] is a real audio frame and must receive the
        // floor like every other frame.
        cfg.bitrate_ctrl.apply_floor_to_first_frame = true;
    }
    if (cli.push_forward) {
        cfg.bitrate_ctrl.placement = PlacementPolicy::PushForward;
    } else if (cli.push_backward) {
        cfg.bitrate_ctrl.placement = PlacementPolicy::PushBackward;
    }

    // --fill-reservoir is meaningful only together with --push-forward
    // (or -R). Under Balanced / PushBackward the flag is a no-op and
    // apply_fill_reservoir() will not run.
    cfg.enable_fill_reservoir      = cli.fill_reservoir
    && cli.mode != CliMode::Recompress;  // no fill on the Huffman-only path
    cfg.fill_reservoir_max_raise   = cli.fill_reservoir_max_raise;
    // The converters run their OWN reservoir solve. Without propagating the
    // policy, -r / -R were silently ignored for --cbr / --abr / --vbr.
    cfg.vbr_to_cbr.placement = cfg.bitrate_ctrl.placement;
    cfg.cbr_to_vbr.placement = cfg.bitrate_ctrl.placement;
    cfg.vbr_to_cbr.safety_margin = cli.cbr_safety_margin;

    // ---- Huffman recompression ------------------------------------------
    // --estimate models the real Huffman pass. --layout-only still runs
    // the pass (to recompute part2_3_length) but keeps the original
    // tables — no table search. Analyze is read-only.
    cfg.enable_huffman_recompression = (cli.mode != CliMode::Analyze);
    cfg.enable_frame_shrinking = cli.shrink_frames
    && (cli.mode == CliMode::Optimize || cli.mode == CliMode::Estimate);
    cfg.huffman.use_simd             = true;
    cfg.huffman.min_savings          = 8;
    // --max-candidates selects the pruned candidate path
    // (candidate_tables_for + RecompressionConfig::max_candidates).
    cfg.huffman.brute_force    = (cli.huffman_max_candidates == 0);
    cfg.huffman.max_candidates = cli.huffman_max_candidates;
    if (cli.mode == CliMode::LayoutOnly) {
        cfg.huffman.brute_force         = false;
        cfg.huffman.keep_original_table = true;
    }

    // ---- Parser -----------------------------------------------------------
    // Парсер всегда пропускает ID3v2, чтобы найти sync аудио.
    // Флаг preserve_id3v2 управляет только копированием тега
    // в выходной файл, а не поиском sync.
    cfg.parse.skip_id3v2 = true;
    cfg.parse.parse_xing          = true;
    cfg.parse.parse_vbri          = true;
    cfg.parse.decode_huffman      = true;
    // -vv decodes scalefactor values so --verify compares them instead of
    // trivially matching two empty arrays.
    // --verify must compare real scalefactor values, not two empty
// arrays: enable decoding for verification regardless of -vv.
cfg.parse.decode_scalefactors = (cli.verbosity >= 2) || cli.verify_round_trip;
    cfg.parse.tolerate_bad_frames =
        cli.tolerate_bad_frames
        || cli.repair
        // Read-only modes (no output file) tolerate broken
        // frames by default. Encoder bugs (e.g. FFmpeg Lavf's
        // inaccurate part2_3_length) would otherwise abort
        // --analyze / --estimate on files that mainstream
        // decoders (minimp3, FFmpeg, mpg123) parse fine.
        || cli.mode == CliMode::Analyze
        || cli.mode == CliMode::Estimate
        || cli.mode == CliMode::SmallestCbr
        || cli.mode == CliMode::SeekToc
        || cli.mode == CliMode::VerifyXing;

    // Parser debug diagnostics: CLI flag or env var.
    // Env var kept for backwards compatibility and
    // unattended batch runs; checked ONCE here, not per frame.
    cfg.parse.debug_parse = cli.debug_parse
        || std::getenv("MP3PACKER_DEBUG_PARSE") != nullptr;
        // --repair re-derives under-reported part2_3_length fields
        // instead of dropping the frame (lossless: only the declared
        // length changes, the decoded coefficients are untouched).
        cfg.parse.repair_part2_3 = cli.repair;

    // ---- Packer -----------------------------------------------------------
    // `--no-crc` strips the 2-byte CRC field entirely (saves 2 bytes/frame).
    // The alternative — preserving the original CRC — is only meaningful
    // through the library API (`packer.recompute_crc = false,
    // packer.strip_crc = false`), not through the CLI.
    // --recompress rewrites side info, so the CRC MUST be recomputed;
    // otherwise --no-crc would leave a stale CRC in place.
    cfg.packer.recompute_crc = cli.recompute_crc
        || cli.mode == CliMode::Recompress;
    cfg.packer.strip_crc     = !cli.recompute_crc
    && cli.mode != CliMode::Recompress;  // CRC bytes become main-data capacity

    // ---- Tag preservation -------------------------------------------------
    cfg.preserve_id3v2 = cli.preserve_id3;
    cfg.preserve_id3v1 = cli.preserve_id3;

    // ---- XING -------------------------------------------------------------
    cfg.xing.write_for_vbr = cli.write_xing;
    cfg.xing.write_for_cbr = false;


    // ---- VBRI preservation ----------------------------------------
    cfg.xing.preserve_vbri_body = cli.preserve_vbri_body;
    // encoder_name is a string_view into `cli`, which outlives every cfg
    // built from it (CliOptions lives for the whole run).
    if (!cli.encoder_name.empty()) cfg.xing.encoder_name = cli.encoder_name;
    cfg.xing.synthesize_lame_identity = cli.lame_identity;

    // ---- feature toggles --------------------------------
    cfg.packer.streamable                  = cli.streamable;
    cfg.packer.force_no_padding            = cli.no_padding;
    cfg.parse.verify_crc                   = cli.verify_crc;
    cfg.bitrate_ctrl.force_uniform_padding = cli.uniform_padding;
    cfg.bitrate_ctrl.padding_granularity =
        static_cast<PaddingGranularity>(cli.padding_granularity);
    cfg.reservoir.minimize_reservoir     = cli.minimize_reservoir;
    cfg.cbr_to_vbr.keep_original_bitrate = cli.vbr_keep_bitrate;
    // ---- Cancellation -----------------------------------------------------
    cfg.cancel_flag = &g_cancel_requested;
    cfg.parse.cancel_flag = &g_cancel_requested;
    cfg.max_frames = cli.max_frames;

    // ---- Verification -----------------------------------------------------
    cfg.verify_round_trip = cli.verify_round_trip;
    // --verify also re-derives the reservoir invariants. The packer's
    // own verify_round_trip stays a library knob: it rejects stale
    // source CRCs, which is wrong when recompute_crc is off.
    cfg.verify_reservoir_invariants = cli.verify_round_trip;
    // --verify must reach EVERY verification layer. Without these the
    // per-granule Huffman round-trip (verify_granule_recompression), the
    // converters' reservoir plans and the directive-application check were
    // all unreachable from the CLI, despite being documented as active.
    cfg.huffman.verify_round_trip       = cli.verify_round_trip;
    cfg.vbr_to_cbr.verify_round_trip    = cli.verify_round_trip;
    cfg.cbr_to_vbr.verify_round_trip    = cli.verify_round_trip;
    cfg.bitrate_ctrl.verify_application = cli.verify_round_trip;

    // ---- Progress interval ------------------------------------------------
    cfg.progress_interval = (cli.verbosity >= 2) ? 1 : 64;

    // ---- Thread count (--jobs) --------------------------------------------
    //  Wire the CLI --jobs flag into per-file Huffman recompression
    //  thread count. 0 = auto (hardware_concurrency, capped at 8 in
    //  the optimizer). Batch mode overrides this to 1 afterwards
    //  (batch parallelises at the file level, not per-file).
    cfg.threads = cli.jobs;

    // ---- Chunked packing (--chunk-frames) -------------------------------
    //  Bounds the packing stage's peak memory at
    //  O(chunk_frames * frame_size) instead of O(n * frame_size).
    cfg.chunk_frames = cli.chunk_frames;

    // ---- VBR header type (--vbr-header) ------------------
    if (cli.vbr_header == "vbri") {
        cfg.vbr_header_type = VbrHeaderType::Vbri;
    } else if (cli.vbr_header == "none") {
        cfg.vbr_header_type = VbrHeaderType::None;
    } else {
        cfg.vbr_header_type = VbrHeaderType::Xing;
    }

    return cfg;
}

// ============================================================================
//  Batch config assembly (shared by --optimize and --estimate)
// ============================================================================
//  Both directory drivers previously open-coded the same traversal flags,
//  optimizer config and cancellation wiring. Inner (frame-level) threading
//  starts disabled: the batch already parallelises across files, and
//  DirProcessor::run_parallel_workers raises it per-file when the batch
//  holds fewer files than cores.
[[nodiscard]] DirProcessorConfig
base_dir_config(const CliOptions& cli)
{
    DirProcessorConfig dcfg;
    dcfg.recursive         = cli.recursive;
    dcfg.follow_symlinks   = cli.follow_symlinks;
    dcfg.include_hidden    = cli.include_hidden;
    dcfg.optimizer         = build_optimizer_config(cli);
    dcfg.optimizer.threads = 1;
    dcfg.cancel_flag       = &g_cancel_requested;
    return dcfg;
}

// ============================================================================
//  Report printing
// ============================================================================

void print_analysis(const OptimizeStats& stats, const CliOptions& cli)
{
    if (cli.verbosity < 0) return;

    std::print("\n");
    std::print("{}\n", i18n::tr(i18n::Str::MsgSectionInput));
    std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisSize, stats.input_bytes));
    std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisFrames, stats.input_frames));
    if (stats.frames_skipped > 0) {
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgAnalysisFramesSkipped, stats.frames_skipped));
    }
    if (stats.granules_repaired > 0) {
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgAnalysisGranulesRepaired,
            stats.granules_repaired));
    }
    if (stats.granules_unrepairable > 0) {
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgAnalysisGranulesUnrepairable,
            stats.granules_unrepairable));
    }
    if (stats.frames_truncated > 0) {
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgAnalysisFramesTruncated,
            stats.frames_truncated));
    }
    std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisMode,
                                   to_string(stats.input_mode)));
    std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisAvgBitrate,
                                   stats.input_bitrate_avg_kbps));
    std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisMinMaxBitrate,
                                   stats.input_bitrate_min_kbps,
                                   stats.input_bitrate_max_kbps));

    std::print("\n");
    std::print("{}\n", i18n::tr(i18n::Str::MsgSectionOutput));
    std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisSize, stats.output_bytes));
    std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisFrames, stats.output_frames));
    if (stats.output_mode != BitrateMode::Unknown) {
        std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisMode,
                                       to_string(stats.output_mode)));
    }
    if (stats.output_bitrate_avg_kbps > 0) {
        std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisAvgBitrate,
                                       stats.output_bitrate_avg_kbps));
    }

    std::print("\n");
    std::print("{}\n", i18n::tr(i18n::Str::MsgSectionSavings));
    std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisBytesSaved,
                                   stats.bytes_saved, stats.percent_saved));
    std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisCompression,
                                   stats.compression_ratio));
    if (stats.chunked_fallback) {
        std::print(stderr, "{}\n", i18n::tr(i18n::Str::WarnChunkedFallback));
    }
    if (stats.shrink_rolled_back) {
        std::print(stderr, "{}\n", i18n::tr(i18n::Str::WarnShrinkRolledBack));
    }
    if (stats.fill_reservoir_incomplete) {
        std::print(stderr, "{}\n", i18n::tr(i18n::Str::WarnFillIncomplete));
    }
    if (stats.theoretical_min_bytes > 0
        && stats.theoretical_min_bytes < stats.output_bytes)
    {
        // When frames were skipped, the lower bound covers only the
        // parsed subset — comparing it against the whole input size
        // invents headroom that does not exist. Label it explicitly.
        const auto min_key = (stats.frames_skipped > 0)
            ? i18n::Str::MsgAnalysisTheoreticalMinPartial
            : i18n::Str::MsgAnalysisTheoreticalMin;
        std::print("{}\n", i18n::trf(
            min_key, stats.theoretical_min_bytes));
    }

    if (stats.huffman_bits_saved > 0) {
        std::print("\n");
        std::print("{}\n", i18n::tr(i18n::Str::MsgSectionHuffman));
        std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisTablesSwitched,
                                       stats.huffman_tables_switched));
        std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisBitsSaved,
                                       stats.huffman_bits_saved,
                                       stats.huffman_bits_saved / 8));
    }

    if (stats.frames_bitrate_raised > 0
        || stats.frames_bitrate_lowered > 0
        || stats.frames_padding_adjusted > 0
        || stats.frames_fill_reservoir_enlarged > 0) {
        std::print("\n");
        std::print("{}\n", i18n::tr(i18n::Str::MsgSectionBitrateCtrl));
        if (stats.frames_bitrate_raised > 0) {
            std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisFramesRaised,
                                           stats.frames_bitrate_raised));
        }
        if (stats.frames_bitrate_lowered > 0) {
                std::print("{}\n", i18n::trf(
                    i18n::Str::MsgAnalysisFramesLowered,
                    stats.frames_bitrate_lowered));
            }
        if (stats.frames_padding_adjusted > 0) {
            std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisPaddingAdjusted,
                                           stats.frames_padding_adjusted));
        }
        if (stats.frames_fill_reservoir_enlarged > 0) {
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgAnalysisFramesFillRaised,
                stats.frames_fill_reservoir_enlarged));
        }
        if (stats.fill_reservoir_bytes_added > 0) {
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgAnalysisFillBytesAdded,
                stats.fill_reservoir_bytes_added));
        }
    }

    if (stats.reservoir_frames_borrowed > 0) {
        std::print("\n");
        std::print("{}\n", i18n::tr(i18n::Str::MsgSectionReservoir));
        std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisFramesBorrowed,
                                       stats.reservoir_frames_borrowed));
        std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisPeakOccupancy,
                                       stats.reservoir_peak_bits.value));
    }

    if (cli.verbosity >= 1) {
        std::print("\n");
        std::print("{}\n", i18n::tr(i18n::Str::MsgSectionTiming));
        std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisParseTime,
                                       stats.parse_time.count()));
        std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisRecompressTime,
                                       stats.recompress_time.count()));
        std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisReservoirTime,
                                       stats.reservoir_time.count()));
        std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisPackTime,
                                       stats.pack_time.count()));
        std::print("{}\n", i18n::trf(i18n::Str::MsgAnalysisTotalTime,
        stats.total_time.count()));
    }
    // -vv configuration block: exercises to_string(PlacementPolicy),
    // to_string(PaddingGranularity), to_string(VbrHeaderType) and
    // simd::to_string(Isa), which had no in-tree caller before.
    if (cli.verbosity >= 2) {
        const OptimizerConfig dc = build_optimizer_config(cli);
        std::print("\n{}\n", i18n::tr(i18n::Str::MsgSectionDiagnostics));
        std::print("{}\n", i18n::trf(i18n::Str::MsgDiagPlacement,
                   to_string(dc.bitrate_ctrl.placement)));
        std::print("{}\n", i18n::trf(i18n::Str::MsgDiagPadding,
                   to_string(dc.bitrate_ctrl.padding_granularity)));
        std::print("{}\n", i18n::trf(i18n::Str::MsgDiagVbrHeader,
                   to_string(dc.vbr_header_type)));
        std::print("{}\n", i18n::trf(i18n::Str::MsgDiagIsa,
            simd::to_string(simd::detect_isa())));
        std::print("{}\n", i18n::trf(i18n::Str::MsgDiagPacker,
            stats.crc_recomputed, stats.crc_fallback_computed,
            stats.mdb_rewritten, stats.padding_bits_removed));
    }

    std::print("\n");
}

// ============================================================================
//  Error printing
// ============================================================================

[[nodiscard]] constexpr int
exit_code_for_parse_error(ParseError e) noexcept
{
    switch (e) {
        case ParseError::EmptyInput:
        case ParseError::NoSyncFound:
            return kExitInputError;
        default:
            return kExitParseError;
    }
}

[[nodiscard]] constexpr int
exit_code_for_optimize_error(OptimizeError e) noexcept
{
    switch (e) {
        case OptimizeError::Cancelled:
            return kExitCancelled;
        case OptimizeError::ParseFailed:
            return kExitParseError;
        case OptimizeError::OutputTooLarge:
        case OptimizeError::FramePackFailed:
            return kExitOutputError;
        default:
            return kExitOptimizeError;
    }
}

// ============================================================================
//  Single-file pipeline drivers
// ============================================================================

[[nodiscard]] int
run_analyze(const CliOptions& cli, ByteView input)
{
    const OptimizerConfig cfg = build_optimizer_config(cli);

    // ---- Parse once ------------------------------------------------
    Mp3Parser parser{cfg.parse};
    auto parsed_rc = parser.parse(input);
    if (!parsed_rc.has_value()) {
        print_error_fmt(i18n::Str::ErrParseFailed,
                        to_string(parsed_rc.error()));
        return exit_code_for_parse_error(parsed_rc.error());
    }

    Mp3Optimizer opt{cfg};
    auto stats_rc = opt.analyze_parsed(*parsed_rc, input.size());
    if (!stats_rc.has_value()) {
        print_error_fmt(i18n::Str::ErrAnalysisFailed,
                        to_string(stats_rc.error()));
        return exit_code_for_optimize_error(stats_rc.error());
    }

    OptimizeStats stats = *stats_rc;

    // ---- Presentation tweak for --analyze ---------------------------
    stats.output_bytes = stats.input_bytes;
    stats.output_frames = stats.input_frames;
    stats.output_mode = stats.input_mode;
    stats.bytes_saved = 0;
    stats.percent_saved = 0.0;
    stats.compression_ratio = 1.0;

    if (cli.verbosity >= 0) {
        std::print("{}\n\n", i18n::trf(
            i18n::Str::MsgAnalysisTitle, kProjectName, kProjectVersion));
    }
    print_analysis(stats, cli);
// Surface reservoir infeasibility here, not only after a failed
// --optimize: the input layout already cannot be served.
if (cli.verbosity >= 0) {
    const auto& fi = opt.last_reservoir_failure();
    if (fi.valid) {
        std::print(stderr,
            "warning: bit reservoir infeasible at frame {} "
            "@ 0x{:X} (need {} bits, slot {} bits, pool {} bits, "
            "borrow {} bits, limit {} bits)\n",
            fi.frame_index, fi.source_offset,
            fi.need_bits, fi.slot_bits, fi.pool_bits,
            fi.borrow_bits, fi.hard_limit_bits);
    }
}

    if (cli.verbosity >= 1) {
        std::print("{}\n", i18n::tr(i18n::Str::MsgSectionStreamInfo));
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgStreamMpegVersion,
            to_string(parsed_rc->stats.version)));
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgStreamSampleRate,
            parsed_rc->stats.sample_rate_hz));
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgStreamChannelMode,
            i18n::tr(parsed_rc->stats.channel_mode == ChannelMode::Mono
                     ? i18n::Str::MsgChannelMono
                     : i18n::Str::MsgChannelStereo)));
        if (parsed_rc->id3v2.has_value()) {
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgStreamId3v2,
                parsed_rc->id3v2->major_version,
                parsed_rc->id3v2->minor_version,
                parsed_rc->id3v2->total_size()));
        }
        if (parsed_rc->has_id3v1) {
            std::print("{}\n", i18n::tr(i18n::Str::MsgStreamId3v1));
        }
        if (parsed_rc->ape.has_value()) {
            std::print("{}\n", i18n::trf(i18n::Str::MsgStreamApe,
                to_string(static_cast<ApeVersion>(
                    parsed_rc->ape->version)),
                parsed_rc->ape->total_size()));
            if (parsed_rc->ape->is_v2()) {
                std::print("{}\n", i18n::trf(i18n::Str::MsgStreamApeItems,
                    parsed_rc->ape->item_count));
            }
        }
        if (parsed_rc->lyrics.has_value()) {
            std::print("{}\n", i18n::trf(i18n::Str::MsgStreamLyrics,
                parsed_rc->lyrics->version_string(),
                parsed_rc->lyrics->total_size));
        }
        if (cli.verbosity >= 2 && !parsed_rc->empty()) {
            std::print("{}\n", i18n::trf(i18n::Str::MsgStreamLayer,
                to_string(parsed_rc->frames[0].header.layer)));
            std::print("{}\n", i18n::trf(i18n::Str::MsgStreamEmphasis,
                to_string(parsed_rc->frames[0].header.emphasis)));
            if (parsed_rc->id3v2.has_value()) {
                std::print("{}\n", i18n::trf(i18n::Str::MsgStreamId3v2Body,
                    parsed_rc->id3v2->body_offset));
            }
        }
        if (parsed_rc->xing.has_value()) {
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgStreamXing,
                parsed_rc->xing->is_info ? "Info" : "Xing",
                parsed_rc->xing->frame_count,
                parsed_rc->xing->byte_count));
            if (parsed_rc->lame_tag.has_value()) {
                        const auto& lt = *parsed_rc->lame_tag;
                        std::print("{}\n", i18n::trf(
                            i18n::Str::MsgStreamLameTag,
                            lt.encoder_view(),
                            lt.is_lame() ? "LAME" : "other",
                            lt.total_delay_samples()));
                    }
            if (cli.verbosity >= 2) {
                std::print("  XING offset       : {}\n",
                           parsed_rc->xing->source_offset);
            }
        }
        if (parsed_rc->vbri.has_value()) {
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgStreamVbri,
                parsed_rc->vbri->frame_count,
                parsed_rc->vbri->byte_count));
            if (cli.verbosity >= 2) {
                std::print("  VBRI offset       : {}\n",
                           parsed_rc->vbri->body_offset);
            }
        }
        std::print("\n");
    }

    return kExitOk;
}

[[nodiscard]] int
run_estimate(const CliOptions& cli, ByteView input)
{
    auto cfg = build_optimizer_config(cli);

    // Pre-flight parse to surface the real ParseError.
    // estimate_savings() collapses every parse failure into
    // OptimizeError::ParseFailed, which makes --dry-run errors
    // ("parse failed") useless for diagnostics. Mirrors the
    // approach already used by run_analyze() above.
    Mp3Parser diag_parser{cfg.parse};
    auto diag_rc = diag_parser.parse(input);
    if (!diag_rc.has_value()) {
        print_error_fmt(i18n::Str::ErrParseFailed,
                        to_string(diag_rc.error()));
        return exit_code_for_parse_error(diag_rc.error());
    }

    Mp3Optimizer opt{cfg};
    auto stats_rc = opt.analyze_parsed(*diag_rc, input.size());
    if (!stats_rc.has_value()) {
        print_error_fmt(i18n::Str::ErrEstimateFailed,
                        to_string(stats_rc.error()));
        return exit_code_for_optimize_error(stats_rc.error());
    }

    if (cli.verbosity >= 0) {
        std::print("{}\n", i18n::trf(i18n::Str::MsgEstimatedSavings,
                                       stats_rc->bytes_saved,
                                       stats_rc->percent_saved));
        std::print("{}\n", i18n::trf(i18n::Str::MsgEstimateInput,
                                       stats_rc->input_bytes));
        std::print("{}\n", i18n::trf(i18n::Str::MsgEstimateOutput,
                                       stats_rc->output_bytes));
    }
    return kExitOk;
}

//  Портировано из go-mp3packer (`--ib`). Печатает минимальный CBR
//  битрейт, в который помещается файл. Работает так:
//    1. Парсим и рекомпрессим Huffman (нужно для точных payload).
//    2. Прогоняем через analyze_bitrate + select_cbr_target.
//    3. Ничего не пишем — только выводим результат.
//
[[nodiscard]] int
run_smallest_cbr(const CliOptions& cli, ByteView input)
{
    auto cfg = build_optimizer_config(cli);
    Mp3Parser parser{cfg.parse};
    auto parsed_rc = parser.parse(input);
    if (!parsed_rc.has_value()) {
        print_error_fmt(i18n::Str::ErrParseFailed,
                        to_string(parsed_rc.error()));
        return exit_code_for_parse_error(parsed_rc.error());
    }

    // Прогоняем Huffman-рекомпрессию, чтобы получить точные
    // payload-размеры каждого фрейма.
    Mp3Optimizer opt{cfg};
    auto stats_rc = opt.analyze_parsed(*parsed_rc, input.size());
    if (!stats_rc.has_value()) {
        print_error_fmt(i18n::Str::ErrAnalysisFailed,
                        to_string(stats_rc.error()));
        return exit_code_for_optimize_error(stats_rc.error());
    }

    // Собираем per-frame measurements из распарсенного потока.
    std::vector<FrameMeasurement> measurements;
    try {
        measurements.reserve(parsed_rc->frames.size());
    } catch (...) {
        print_error(i18n::tr(i18n::Str::ErrOutOfMemory));
        return kExitInternal;
    }
    for (const auto& df : parsed_rc->frames) {
        // Use the shared measure_frame() helper (defined in
        // core/optimizer.hpp::detail) so this code stays in sync
        // with the optimizer's view of the frame.
        auto m = measure_frame(df);
        m.is_first = measurements.empty();
        measurements.push_back(m);
    }

    auto analysis_rc = analyze_bitrate(
        std::span<const FrameMeasurement>{measurements});
    if (!analysis_rc.has_value()) {
        print_error_fmt(i18n::Str::ErrBitrateAnalysisFailed,
                        to_string(analysis_rc.error()));
        return kExitOptimizeError;
    }

    // --smallest-cbr asks for the TRUE minimum, so use the
    // dominant-agnostic variant. AutoMinimum now starts at
    // the encoder's dominant rate, which is too high for this
    // query.
    auto target_rc = select_cbr_target(
        *analysis_rc,
        VbrToCbrConfig::TargetMode::AutoMinimumStrict);
    if (!target_rc.has_value()) {
        print_error_fmt(i18n::Str::ErrSmallestCbrFailed,
                        to_string(target_rc.error()));
        return kExitOptimizeError;
    }

    if (cli.verbosity >= 0) {
        std::print("{}\n", i18n::trf(i18n::Str::MsgSmallestCbr,
                                       *target_rc));
        std::print("{}\n", i18n::trf(i18n::Str::MsgInputFrames,
                                       measurements.size()));
        std::print("{}\n", i18n::trf(i18n::Str::MsgSampleRateCompact,
                                       analysis_rc->sample_rate_hz));
        std::print("{}\n", i18n::trf(i18n::Str::MsgMpegVersionCompact,
                                       to_string(analysis_rc->version)));
    }
    return kExitOk;
}

// ============================================================================
//  --seek-toc: интерполяция XING TOC
// ============================================================================
//  Wraps lame_header.hpp::interpolate_toc_offset(). Парсит файл,
//  извлекает XING-заголовок и возвращает байтовый offset, соответствующий
//  заданной доле длительности [0.0..1.0]. Полезно для скриптов,
//  которым нужно примерно позиционироваться без полного декодирования.
//
[[nodiscard]] int
run_seek_toc(const CliOptions& cli, ByteView input)
{
    // Honour --tolerate-bad-frames / --debug-parse here too.
    Mp3Parser parser{build_optimizer_config(cli).parse};
    auto parsed_rc = parser.parse(input);
    if (!parsed_rc.has_value()) {
        print_error_fmt(i18n::Str::ErrParseFailed,
                        to_string(parsed_rc.error()));
        return exit_code_for_parse_error(parsed_rc.error());
    }

    if (!parsed_rc->xing.has_value()) {
        print_error(i18n::tr(i18n::Str::ErrSeekTocNoXing));
        return kExitInputError;
    }
    if (!parsed_rc->xing->has_toc) {
        print_error(i18n::tr(i18n::Str::ErrSeekTocNoToc));
        return kExitInputError;
    }

    const std::span<const u8, kSeekTocSize> toc{parsed_rc->xing->toc};
    // XING TOC нормируется на аудио-поток (без ID3v2).
    const u64 id3v2_bytes = parsed_rc->id3v2.has_value()
        ? parsed_rc->id3v2->total_size()
        : u64{0};
    const u64 trailing_bytes =
        (parsed_rc->trailing_tags_offset > 0
         && parsed_rc->trailing_tags_offset < input.size())
            ? (input.size() - parsed_rc->trailing_tags_offset)
            : u64{0};
    const u64 total_bytes =
        input.size() - id3v2_bytes - trailing_bytes;

    auto off_rc = interpolate_toc_offset(
        toc, cli.seek_fraction, total_bytes);
    if (!off_rc.has_value()) {
        print_error_fmt(i18n::Str::ErrSeekTocInterpolate,
                        to_string(off_rc.error()));
        return kExitInputError;
    }

    if (cli.verbosity >= 0) {
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgSeekTocFraction, cli.seek_fraction));
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgSeekTocTotalBytes, total_bytes));
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgSeekTocByteOffset, *off_rc));
        if (total_bytes > 0) {
            const f64 pct = 100.0 * static_cast<f64>(*off_rc)
                          / static_cast<f64>(total_bytes);
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgSeekTocFractionIn, pct));
        }
    } else {
        std::print("{}\n", *off_rc);
    }
    return kExitOk;
}

// ============================================================================
//  --verify-xing: валидация XING / Info
// ============================================================================
//  Wraps lame_header.hpp::validate_xing_size(). Сканирует первые
//  4 KiB файла в поисках magic XING/Info, проверяет consistency flags
//  и опционального LAME-тега. Возвращает kExitOk, если всё согласовано,
//  или ошибку с описанием.
//
[[nodiscard]] int
run_verify_xing(const CliOptions& cli, ByteView input)
{
    constexpr usize kScanLimit = 4096;
    const usize limit = std::min<usize>(input.size(), kScanLimit);

    for (usize i = 0; i + 4 <= limit; ++i) {
        if (!is_xing_at(input, i)) continue;

        auto rc = validate_xing_size(input, i);
        if (rc.has_value()) {
            if (cli.verbosity >= 0) {
                std::print("{}\n", i18n::trf(
                    i18n::Str::MsgVerifyXingOk, i));
                const auto magic_key = (input[i] == 'X')
                    ? i18n::Str::MsgVerifyXingMagicXing
                    : i18n::Str::MsgVerifyXingMagicInfo;
                std::print("{}\n", i18n::tr(magic_key));
            }
            return kExitOk;
        }

        print_error_fmt(i18n::Str::ErrVerifyXingInvalid,
                        i, to_string(rc.error()));
        return kExitParseError;
    }
    // No XING found: report VBRI or LAME presence before giving up.
    for (usize i = 0; i + 4 <= limit; ++i) {
        if (is_vbri_at(input, i)) {
if (cli.verbosity >= 0) {
std::print("VBRI @ offset {}: (Fraunhofer, not XING)\n", i);
}
// --verify-xing asserts a XING/Info header specifically;
// VBRI is not a substitute success.
return kExitInputError;
        }
    }
    for (usize i = 0; i + 4 <= limit; ++i) {
        if (is_lame_at(input, i)) {
            if (cli.verbosity >= 0) {
                std::print("LAME tag @ offset {}: (no XING container)\n", i);
            }
            break;
        }
    }


    print_error(i18n::tr(i18n::Str::ErrVerifyXingNotFound));
    return kExitInputError;
}

// ============================================================================
//  --validate: структурная валидация в стиле mp3val
// ============================================================================
//
//  Парсит поток кадр за кадром в строгом режиме, подсчитывает
//  дефекты и выводит сводку. Возвращает 0 если структура
//  корректна, kExitParseError если найдены ошибки.
//
[[nodiscard]] int
run_validate(const CliOptions& cli, ByteView input)
{
    // One strict pass; tolerant re-parse only on failure.
    // Real skipped-byte / trailing-garbage counters come from ParseStats.
    ParseConfig pcfg;
    pcfg.skip_id3v2          = true;
    pcfg.parse_xing          = true;
    pcfg.parse_vbri          = true;
    pcfg.decode_huffman      = true;
    pcfg.decode_scalefactors = false;
    pcfg.verify_crc          = true;
    pcfg.tolerate_bad_frames = false;
    pcfg.debug_parse         = cli.debug_parse;
    pcfg.cancel_flag         = &g_cancel_requested;

    Mp3Parser parser{pcfg};
    auto strict_rc = parser.parse(input);
    const bool has_parse_error = !strict_rc.has_value();

    std::optional<ParsedStream> tolerant;
    if (has_parse_error) {
        ParseConfig tcfg = pcfg;
        tcfg.tolerate_bad_frames = true;
        Mp3Parser tparser{tcfg};
        auto trc = tparser.parse(input);
        if (!trc.has_value()) {
            print_error_fmt(i18n::Str::ErrParseFailed,
                            to_string(trc.error()));
            return exit_code_for_parse_error(trc.error());
        }
        tolerant = std::move(*trc);
    }
    const ParsedStream& meta = has_parse_error ? *tolerant : *strict_rc;

    const usize total_frames = meta.frames.size();
    // ParseStats::frames_skipped counts only damaged frames; XING/VBRI
    // metadata frames are tracked separately (ParseStats::metadata_frames).
    const usize corrupted = meta.stats.frames_skipped;
    const usize skipped_bytes    = meta.stats.bytes_skipped_bad;
    const usize trailing_garbage = meta.stats.trailing_garbage_bytes;
    // Shared CBR/ABR/VBR classifier: ParseStats::is_cbr is a coarse
    // diagnostic that reports ABR as CBR.
    BitrateMode validated_mode = BitrateMode::Unknown;
    {
        std::array<u32, 16> hist{};
        for (const auto& fr : meta.frames) {
            hist[fr.header.bitrate_idx & 0x0Fu]++;
        }
        validated_mode =
            mp3packer::core::detail::classify_mode(hist, meta.frames.size()).mode;
    }

    f64 duration_s = 0.0;
    if (!meta.frames.empty()) {
        const u32 spf = (meta.stats.version == MpegVersion::Mpeg1)
                        ? 1152u : 576u;
        const u32 sr  = meta.stats.sample_rate_hz;
        if (sr > 0) {
            duration_s = static_cast<f64>(total_frames * spf)
                       / static_cast<f64>(sr);
        }
    }
    u32 avg_kbps = 0;
    if (!meta.frames.empty() && duration_s > 0.0) {
        const u64 audio_bytes = meta.stats.bytes_consumed;
        const u64 spf = (meta.stats.version == MpegVersion::Mpeg1) ? 1152ull : 576ull;
            const u64 samples = static_cast<u64>(total_frames) * spf;
            avg_kbps = static_cast<u32>(
                (audio_bytes * 8ull * static_cast<u64>(meta.stats.sample_rate_hz)
                 + samples * 500ull)
                / (samples * 1000ull));
    }
    const u32 dur_total = static_cast<u32>(duration_s);
    const u32 dur_m = dur_total / 60;
    const u32 dur_s = dur_total % 60;
    const bool has_errors =
        has_parse_error || corrupted > 0 || trailing_garbage > 0;

    if (cli.verbosity >= 0) {
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgValidateTitle, display_path(cli.input_path)));
        std::print("{}\n", i18n::trf(i18n::Str::MsgValidateFrames, total_frames + corrupted));
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgValidateValidFrames, total_frames));
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgValidateCorrupted, corrupted));
        if (skipped_bytes > 0) {
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgValidateSkippedBytes, skipped_bytes));
        }
        auto presence = [](bool has) -> i18n::Str {
            return has ? i18n::Str::MsgValidatePresent
                       : i18n::Str::MsgValidateAbsent;
        };
        std::print("{}\n", i18n::trf(i18n::Str::MsgValidateXing,
            i18n::tr(presence(meta.xing.has_value()))));
        std::print("{}\n", i18n::trf(i18n::Str::MsgValidateVbri,
            i18n::tr(presence(meta.vbri.has_value()))));
        std::print("{}\n", i18n::trf(i18n::Str::MsgValidateId3v2,
            i18n::tr(presence(meta.id3v2.has_value()))));
        std::print("{}\n", i18n::trf(i18n::Str::MsgValidateId3v1,
            i18n::tr(presence(meta.has_id3v1))));
        std::print("{}\n", i18n::trf(i18n::Str::MsgValidateApe,
            i18n::tr(presence(meta.ape.has_value()))));
        std::print("{}\n", i18n::trf(i18n::Str::MsgValidateDuration,
            std::format("{}:{:02d}", dur_m, dur_s)));
        std::print("{}\n", i18n::trf(i18n::Str::MsgValidateBitrate,
            avg_kbps,
            to_string(validated_mode)));
        std::print("{}\n", i18n::trf(i18n::Str::MsgValidateSampleRate,
            meta.stats.sample_rate_hz));
        std::print("{}\n", i18n::trf(i18n::Str::MsgValidateChannelMode,
            to_string(meta.stats.channel_mode)));
        std::print("{}\n", i18n::trf(i18n::Str::MsgValidateMpegVersion,
            to_string(meta.stats.version)));
        if (trailing_garbage > 0) {
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgValidateTrailing, trailing_garbage));
        }
        if (meta.stats.first_error != ParseError::Ok) {
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgValidateFrameError,
                meta.stats.first_error_frame,
                to_string(meta.stats.first_error)));
        }
        if (meta.stats.granules_repaired > 0) {
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgAnalysisGranulesRepaired,
                meta.stats.granules_repaired));
        }
        if (meta.stats.granules_unrepairable > 0) {
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgAnalysisGranulesUnrepairable,
                meta.stats.granules_unrepairable));
        }
        if (meta.stats.frames_truncated > 0) {
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgAnalysisFramesTruncated,
                meta.stats.frames_truncated));
        }
        std::print("{}\n", i18n::trf(i18n::Str::MsgValidateStatus,
            i18n::tr(has_errors ? i18n::Str::MsgValidateStatusErrors
                                : i18n::Str::MsgValidateStatusOk)));
    }
    return has_errors ? kExitParseError : kExitOk;

}

[[nodiscard]] int
run_optimize_single(const CliOptions& cli, ByteView input,
                    file_io::MappedFile* mapped = nullptr)
{
    auto cfg = build_optimizer_config(cli);

    // --skip-existing: check BEFORE running the pipeline (the batch path
    // already does this). Previously the whole optimize ran and its result
    // was thrown away. Semantics unchanged: only when --force is absent.
    if (cli.skip_existing && !cli.force_overwrite) {
        const fs::path probe = resolve_single_output_path(cli);
        std::error_code skip_ec;
        if (fs::exists(probe, skip_ec) && !skip_ec) {
            if (cli.verbosity >= 0) {
                std::print("{}\n", i18n::trf(
                    i18n::Str::MsgBatchSkipped, display_path(probe)));
            }
            return kExitOk;
        }
    }

    ProgressPrinter printer{cli.verbosity};

    Mp3Optimizer opt{cfg};
    opt.set_progress_callback(
        [&printer](const ProgressInfo& info) {
            return printer(info);
        });

    if (cli.verbosity >= 0) {
        std::print("{}\n", i18n::trf(i18n::Str::MsgOptimizing,
        display_path(cli.input_path),
                                       input.size()));
    }

    auto result_rc = opt.optimize(input);
    printer.finish();

    if (result_rc.has_value() && cli.verify_round_trip
        && cli.verbosity >= 0)
    {
        std::print("{}\n", i18n::tr(i18n::Str::MsgRoundTripOk));
    }

    if (!result_rc.has_value()) {
        if (result_rc.error() == OptimizeError::Cancelled) {
            std::print(stderr, "\n{}\n",
                       i18n::tr(i18n::Str::MsgCancelledByUser));
            return kExitCancelled;
        }
        std::print(stderr, "\n");
        print_error_fmt(i18n::Str::ErrOptimizationFailed,
                        to_string(result_rc.error()));
        // Reservoir failures carry no payload in OptimizeError; pull the
        // frame-level cause out of the optimizer. Diagnostic text stays
        // English, matching the existing XING/VBRI offset diagnostics.
        if (result_rc.error() == OptimizeError::ReservoirSolveFailed) {
            const auto& fi = opt.last_reservoir_failure();
            if (fi.valid) {
                std::print(stderr,
                    "  frame {} @ 0x{:X}: need {} bits, slot {} bits, "
                    "pool {} bits, borrow {} bits, deficit {} bits "
                    "(limit {} bits)\n",
                    fi.frame_index, fi.source_offset,
                    fi.need_bits, fi.slot_bits, fi.pool_bits,
                    fi.borrow_bits, fi.deficit_bits, fi.hard_limit_bits);
                std::print(stderr, "  stage: {} ({})\n",
                    fi.from_precheck ? "feasibility pre-check" : "solver",
                    to_string(fi.solver_error));
            } else {
                std::print(stderr, "  no frame-level cause ({})\n",
                    to_string(fi.solver_error));
            }
        }
        return exit_code_for_optimize_error(result_rc.error());
    }

    auto& result = *result_rc;
    if (cli.verbosity >= 2 && result.written_xing.has_value()) {
        std::print("{}\n", i18n::trf(i18n::Str::MsgStreamXing,
            result.written_xing->is_info ? "Info" : "Xing",
            result.written_xing->frame_count,
            result.written_xing->byte_count));
    }
    // Full pipeline ran; report but never touch the filesystem.
    if (cli.dry_run) {
        if (cli.verbosity >= 0) {
            print_analysis(result.stats, cli);
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgDryRunNoOutput, result.output.size()));
        }
        return kExitOk;
    }

    // ---- Determine output path -------------------------------------------
    fs::path out_path = resolve_single_output_path(cli);

    // Lexical case-insensitive pre-check (handles Windows / macOS
    // filesystems where "foo.mp3" and "FOO.mp3" alias the same file).
    // fs::equivalent below catches hard links and symlinks; this catches
    // the cheaper case first.
    if (cli.verbosity >= 0 && !cli.force_overwrite
        && mp3packer::platform::upath::paths_equal(out_path, cli.input_path))
    {
        std::print(stderr, "{}\n",
                   i18n::tr(i18n::Str::WarnOutputEqualsInput));
    }

    // ---- Write output ----------------------------------------------------
    auto write_rc = write_file(out_path, result.output, cli.force_overwrite,
                               cli.delete_input_on_success);
    if (!write_rc.ok) {
        print_error_fmt(i18n::Str::ErrGeneric, write_rc.error);
        return kExitOutputError;
    }

    // ---- Delete input if requested ---------------------------------------
    //  Защита: output=NUL / /dev/null не означает, что мы произвели
    //  результат. Удалять input в этом случае нельзя.
    {
        const bool is_null_output = is_null_output_path(out_path);
        // Guard: if the output aliases the input (e.g. `-o same.mp3
        // --force --delete-input`), removing the "input" after
        // the write destroys the freshly written file. `fs::equivalent`
        // compares canonical paths when both exist; fall back to
        // lexical comparison otherwise.
        const bool safe_to_delete =
            mp3packer::core::file_io::is_input_safe_to_delete(
                cli.input_path, out_path);
        if (cli.delete_input_on_success && !is_null_output
            && safe_to_delete)
        {
            // Windows: an open mapping blocks DeleteFile even with
            // FILE_SHARE_DELETE, so release it before removing the input.
            if (mapped != nullptr) mapped->close();
            std::error_code del_ec;
            if (!fs::remove(cli.input_path, del_ec) && cli.verbosity >= 0) {
                std::print(stderr, "warning: cannot delete input: {}\n",
                           del_ec.message());
            }
        }
    }

    // ---- Report ----------------------------------------------------------
    if (cli.verbosity >= 0) {
        print_analysis(result.stats, cli);
        std::print("{}\n", i18n::trf(i18n::Str::MsgWrote,
        display_path(out_path),
                                       result.output.size()));
    }

    return kExitOk;
}

// ============================================================================
//  Batch (directory) pipeline driver
// ============================================================================

[[nodiscard]] int
run_optimize_directory(const CliOptions& cli)
{
    DirProcessorConfig dcfg = base_dir_config(cli);
dcfg.overwrite           = cli.force_overwrite;
dcfg.skip_existing       = cli.skip_existing;
dcfg.delete_input_on_success = cli.delete_input_on_success;
dcfg.threads             = cli.jobs;
dcfg.sort_by_size_desc   = true;
dcfg.serialize_progress  = true;
dcfg.continue_on_error   = true;
dcfg.dry_run             = cli.dry_run;
    // Start with inner (frame-level) threading disabled: the batch
    // already parallelises across files, and jobs x hw_concurrency
    // would oversubscribe the CPU. DirProcessor::run_parallel_workers
    // raises this per-file when the batch holds fewer files than
    // cores, so a handful of large files still saturates the machine.
    if (cli.output_path.has_value()) {
        // In batch mode --output must name a directory. Rejecting
        // a regular file up front yields a clearer error than the
        // generic "cannot create output directory" that would
        // otherwise fire inside DirProcessor.
        std::error_code ec;
        if (fs::exists(*cli.output_path, ec)
            && !fs::is_directory(*cli.output_path, ec))
        {
            print_error_fmt(i18n::Str::ErrBatchOutputNotDir,
            display_path(*cli.output_path));
            return kExitUsage;
        }
        dcfg.output_dir = *cli.output_path;
    }

    // Batch in-place: same warning as the single-file path.
    if (cli.output_path.has_value()
        && !mp3packer::core::file_io::is_input_safe_to_delete(
               cli.input_path, *cli.output_path)
        && cli.verbosity >= 0) {
        std::print(stderr, "{}\n",
                   i18n::tr(i18n::Str::WarnOutputEqualsInput));
    }

    DirProcessor proc{std::move(dcfg)};

    // ---- Progress callback -----------------------------------------------
    const bool is_tty = isatty_safe(1);

    proc.set_progress_callback([&](const BatchProgress& bp) -> bool {
        // Monotonic: file_index is the SCHEDULING index and jumps
        // backwards across workers; the atomic counters do not.
        const usize done = bp.completed();
        if (cli.verbosity < 0) return true;
        if (g_cancel_requested.load(std::memory_order_relaxed)) {
            return false;
        }

        if (is_tty) {
            std::print("\r[{: >3}%] {}/{} files  saved {}  {:.1f}s",
                bp.file_count > 0
                    ? (done * 100u) / bp.file_count
                    : 0,
                done,
                bp.file_count,
                format_bytes_delta(bp.bytes_saved),
                static_cast<double>(bp.elapsed.count()) / 1000.0);
            std::fflush(stdout);
        } else {
            std::print("[{}] {}/{} files: {} ({})\n",
                to_string(bp.status),
                done,
                bp.file_count,
                bp.current_file,
                format_bytes_delta(bp.bytes_saved));
                if (cli.verbosity >= 2) {
                    std::println("       {:.2f} files/s, ETA {}",
                        bp.files_per_second,
                        bp.eta.has_value()
                            ? format_duration(*bp.eta)
                            : std::string{"-"});
                }
        }
        return true;
    });

    // ---- Report enumeration ----------------------------------------------
    if (cli.verbosity >= 0) {
        std::print("{}\n", i18n::trf(i18n::Str::MsgEnumerating,
        display_path(cli.input_path)));
        }
    // One tree walk: enumerate() once, volume from the size cache
    // (exact w.r.t. the filter), then phase 2.
    auto files_rc = proc.enumerate(cli.input_path);
    if (!files_rc.has_value()) {
        print_error(to_string(files_rc.error()));
        // Cancellation during the scan is a user abort, not an input error.
        return files_rc.error() == BatchError::Cancelled
            ? kExitCancelled : kExitInputError;
    }
    if (cli.verbosity >= 0) {
        std::print("{}\n", i18n::trf(
            i18n::Str::MsgBatchTotalInputPreflight,
            format_bytes_human(proc.enumerated_total_bytes())));
    }
    auto result_rc = proc.process_enumerated(
        cli.input_path, std::move(*files_rc));

    if (is_tty && cli.verbosity >= 0) {
        std::print("\r{: <78}\r", "");
    }

    if (!result_rc.has_value()) {
        print_error(to_string(result_rc.error()));
        switch (result_rc.error()) {
            case BatchError::RootNotFound:
            case BatchError::RootNotAccessible:
            case BatchError::RootNotDirectory:
                return kExitInputError;
            case BatchError::Cancelled:
                // Reachable: enumerate() returns Cancelled when the flag is set
                // during the directory scan. In-flight cancellation surfaces
                // via BatchResult::was_cancelled instead.
                return kExitCancelled;
            default:
                return kExitInternal;
        }
    }

    const auto& batch = *result_rc;

    // ---- Summary ---------------------------------------------------------
    if (cli.verbosity >= 0) {
        std::print("\n{}\n", i18n::tr(i18n::Str::MsgSectionBatchSummary));
        std::print("{}\n", i18n::trf(i18n::Str::MsgBatchFilesProcessed,
                                       batch.files_total));
        std::print("{}\n", i18n::trf(i18n::Str::MsgBatchSucceeded,
                                       batch.files_succeeded));
        std::print("{}\n", i18n::trf(i18n::Str::MsgBatchFailed,
                                       batch.files_failed));
        std::print("{}\n", i18n::trf(i18n::Str::MsgBatchSkipped,
                                       batch.files_skipped));
        std::print("{}\n", i18n::trf(i18n::Str::MsgBatchTotalInput,
                                       format_bytes_human(
                                           batch.total_input_bytes)));
        std::print("{}\n", i18n::trf(i18n::Str::MsgBatchTotalOutput,
                                       format_bytes_human(
                                           batch.total_output_bytes)));
        std::print("{}\n", i18n::trf(i18n::Str::MsgBatchBytesSaved,
                                       format_bytes_delta(
                                           batch.total_bytes_saved),
                                       batch.total_percent_saved));
        std::print("{}\n", i18n::trf(i18n::Str::MsgBatchCompression,
                                       batch.total_compression_ratio));
        std::print("{}\n", i18n::trf(i18n::Str::MsgBatchWallTime,
                                       format_duration(
                                           std::chrono::duration_cast<
                                               std::chrono::milliseconds>(
                                                   batch.total_duration))));
                                                   // Per-file timing spread (-vv). Diagnostic text stays English,
                                                   // matching the XING/VBRI offset diagnostics above.
                                                   if (cli.verbosity >= 2 && batch.files_succeeded > 0) {
                                                       std::println("  File time min/max : {} / {}",
                                                           format_duration(std::chrono::duration_cast<
                                                               std::chrono::milliseconds>(batch.min_file_duration)),
                                                           format_duration(std::chrono::duration_cast<
                                                               std::chrono::milliseconds>(batch.max_file_duration)));
                                                   }
        if (batch.files_per_second > 0.0) {
            std::print("{}\n", i18n::trf(i18n::Str::MsgBatchThroughput,
                                           batch.files_per_second,
                                           batch.mb_per_second));
        }
            if (cli.dry_run) {
                std::print("{}\n", i18n::trf(
                    i18n::Str::MsgDryRunNoOutput, batch.total_output_bytes));
            }
        std::print("\n");
    }

    // ---- Per-file failures at -v -----------------------------------------
    if (cli.verbosity >= 1
&& (batch.has_failures() || batch.files_collision > 0)) {
        std::print("{}\n", i18n::tr(i18n::Str::MsgSectionFailures));
        usize count = 0;
        for (const auto& fr : batch.files) {
            if (!fr.failed() && fr.status != FileStatus::OutputCollision) continue;
            ++count;
            if (count > 20) {
                std::print("{}\n", i18n::trf(i18n::Str::MsgBatchMore,
                                               (batch.files_failed + batch.files_collision) - 20));
                break;
            }
            std::print("{}\n", i18n::trf(i18n::Str::MsgBatchFailureLine,
            display_path(fr.input_path),
                                           fr.error_message));
        }
        std::print("\n");
    }

    // ---- Exit code -------------------------------------------------------
    if (batch.was_cancelled) {
        return kExitCancelled;
    }
    if (batch.files_collision > 0) {
std::print(stderr, "output path collisions: {}\n",
batch.files_collision);
return kExitUsage;
}
if (batch.has_failures()) {
return kExitPartialFailure;
}
return kExitOk;
}

// ============================================================================
//  Directory estimate (dry-run)
// ============================================================================

[[nodiscard]] int
run_estimate_directory(const CliOptions& cli)
{
    // Sequential file iteration — inner threading only wastes worker
// spawns; base_dir_config() already pins optimizer.threads to 1.
DirProcessorConfig dcfg = base_dir_config(cli);
    DirProcessor proc{std::move(dcfg)};

    auto files_rc = proc.enumerate(cli.input_path);
    if (!files_rc.has_value()) {
        print_error(to_string(files_rc.error()));
        // Cancellation during the scan is a user abort, not an input error.
        return files_rc.error() == BatchError::Cancelled
            ? kExitCancelled : kExitInputError;
    }
    if (cli.verbosity >= 0) {
        // ONE tree walk: enumerate() already recorded every accepted
        // file's size. total_mp3_bytes() would re-walk the tree AND
        // ignore cfg_.filter, disagreeing with the file list below.
        const u64 vol_bytes = proc.enumerated_total_bytes();
        if (vol_bytes > 0) {
            std::print("{}\n", i18n::trf(
                i18n::Str::MsgBatchTotalInputPreflight,
                format_bytes_human(vol_bytes)));
        }
    }
    const auto& files = *files_rc;

    if (cli.verbosity >= 0) {
        std::print("{}\n", i18n::trf(i18n::Str::MsgEstimating,
                                       files.size()));
    }

    // Reuse the config already assembled for the DirProcessor instead
    // of building it a second time.
    const OptimizerConfig& opt_cfg = proc.config().optimizer;

    u64 total_input = 0;
    isize total_saved = 0;
    usize files_ok = 0;
    usize files_err = 0;

    for (const auto& f : files) {
if (g_cancel_requested.load(std::memory_order_relaxed)) {
return kExitCancelled;
}
        // Same zero-copy mapping as the single-file path; fall back to
// read_file_bytes when mapping is unavailable.
auto mapped = mp3packer::core::file_io::MappedFile::open(f);
mp3packer::core::file_io::ReadResult read_rc;
ByteView input_bytes;
if (mapped.valid()) {
input_bytes = mapped.view();
} else {
read_rc = mp3packer::core::file_io::read_file_bytes(f);
if (!read_rc.ok) { ++files_err; continue; }
input_bytes = ByteView{read_rc.data};
}
auto stats_rc = estimate_savings(input_bytes, opt_cfg);
        if (!stats_rc.has_value()) {
            ++files_err;
            if (cli.verbosity >= 1) {
                std::print(stderr, "  skip {}: {}\n",
                    display_path(f),
                    to_string(stats_rc.error()));
            }
            continue;
        }


        total_input += stats_rc->input_bytes;
        total_saved += stats_rc->bytes_saved;
        ++files_ok;
    }

    if (cli.verbosity >= 0) {
        std::print("\n");
        std::print("{}\n", i18n::tr(i18n::Str::MsgSectionEstimate));
        std::print("{}\n", i18n::trf(i18n::Str::MsgEstFilesOk, files_ok));
        std::print("{}\n", i18n::trf(i18n::Str::MsgEstFilesFailed,
                                       files_err));
        std::print("{}\n", i18n::trf(i18n::Str::MsgEstTotalInput,
                                       mp3packer::cli::detail::format_bytes_human(
                                           total_input)));
        std::print("{}\n", i18n::trf(i18n::Str::MsgEstEstimatedSavings,
                                       mp3packer::cli::detail::format_bytes_delta(
                                           total_saved)));
        if (total_input > 0) {
            const f64 pct = 100.0 * static_cast<f64>(total_saved)
                          / static_cast<f64>(total_input);
            std::print("{}\n", i18n::trf(i18n::Str::MsgEstPercentSaved, pct));
        }
        std::print("\n");
    }

    return files_err > 0 ? kExitPartialFailure : kExitOk;
}

// ============================================================================
//  --self-test: built-in regression battery
// ============================================================================
//
//  Renders selftest::Report through i18n. The engine itself is localization
//  free so it stays unit-testable without a CLI frontend.
//
[[nodiscard]] int
run_self_test(const CliOptions& cli)
{
    selftest::Config cfg;
    cfg.depth = cli.self_test_depth ? selftest::Depth::Full
                                    : selftest::Depth::Quick;
    cfg.seed = cli.self_test_seed;
    cfg.fuzz_iterations = cli.self_test_fuzz_iters;
    cfg.cancel_flag = &g_cancel_requested;
    if (!cli.input_path.empty()) {
        std::error_code ec;
        if (!fs::is_directory(cli.input_path, ec) || ec) {
            print_error_fmt(i18n::Str::ErrSelfTestNoFiles,
            display_path(cli.input_path));
            return kExitInputError;
        }
        cfg.corpus_dir = cli.input_path;
    }

    const auto rep = selftest::run(cfg);

    if (cli.verbosity >= 0) {
        std::print("{}\n", i18n::trf(i18n::Str::MsgSelfTestTitle,
                                     kProjectName, kProjectVersion));
        std::print("{}\n", i18n::trf(i18n::Str::MsgSelfTestEnv,
#if defined(_WIN32)
                                     "Windows",
#elif defined(__APPLE__)
                                     "macOS",
#elif defined(__linux__)
                                     "Linux",
#else
                                     "Unix-like",
#endif
                                     simd::isa_name(simd::detect_isa()),
                                     cli.self_test_depth ? "full" : "quick",
                                     cli.self_test_seed));
        std::print("\n{}\n", i18n::tr(i18n::Str::MsgSelfTestSectionInvariant));
        for (const auto& c : rep.invariants) {
            i18n::Str key = i18n::Str::MsgSelfTestOk;
            if (c.status == selftest::Check::Status::Failed) {
                key = i18n::Str::MsgSelfTestFail;
            } else if (c.status == selftest::Check::Status::Skipped) {
                key = i18n::Str::MsgSelfTestSkip;
            }
            const auto status = c.detail.empty()
                ? std::string{i18n::tr(key)}
                : i18n::trf(i18n::Str::MsgSelfTestReason,
                            i18n::tr(key), c.detail);
            std::print("{}\n", i18n::trf(i18n::Str::MsgSelfTestCheck,
                                         c.name, status));
        }

        std::print("\n{}\n", i18n::tr(i18n::Str::MsgSelfTestSectionCorpus));
        if (!rep.corpus_dir.empty()) {
            std::print("{}\n", i18n::trf(i18n::Str::MsgSelfTestCorpusDir,
                                         rep.corpus_dir, rep.corpus_files));
        }
        std::print("{}\n", i18n::trf(i18n::Str::MsgSelfTestCorpusStats,
                                     rep.cases_total, rep.cases_passed,
                                         rep.cases_failed));
                                     // Surface skipped corpus files (broken sources are not regressions).
                                     if (rep.cases_skipped > 0) {
                                         std::print("{}\n", i18n::trf(
                                             i18n::Str::MsgBatchSkipped, rep.cases_skipped));
                                     }

        std::print("\n{}\n", i18n::tr(i18n::Str::MsgSelfTestSectionPcm));
        if (rep.pcm_ran) {
            std::print("{}\n", i18n::trf(i18n::Str::MsgSelfTestPcmStats,
                                         rep.pcm_checked, rep.pcm_failed));
        } else {
            std::print("{}\n", i18n::trf(i18n::Str::MsgSelfTestCheck,
                                         "minimp3",
                                         i18n::trf(i18n::Str::MsgSelfTestReason,
                                                   i18n::tr(i18n::Str::MsgSelfTestSkip),
                                                   rep.pcm_skip_reason)));
        }

        if (rep.fuzz_iterations != 0) {
            std::print("\n{}\n", i18n::tr(i18n::Str::MsgSelfTestSectionFuzz));
            std::print("{}\n", i18n::trf(i18n::Str::MsgSelfTestFuzzStats,
                                         rep.fuzz_iterations,
                                         rep.fuzz_failures));
        }
        for (const auto& f : rep.failures) {
            std::print(stderr, "{}\n",
                       i18n::trf(i18n::Str::MsgSelfTestCaseFail, "FAIL", f));
        }
        std::print("\n{}\n", i18n::trf(i18n::Str::MsgSelfTestResult,
                                       i18n::tr(rep.ok()
                                           ? i18n::Str::MsgSelfTestOk
                                           : i18n::Str::MsgSelfTestFail)));
    }
    if (rep.cancelled) return kExitCancelled;
    if (!rep.corpus_dir.empty() && rep.corpus_files == 0) return kExitInputError;
    return rep.ok() ? kExitOk : kExitPartialFailure;
}

// ============================================================================
//  Mode dispatch
// ============================================================================

[[nodiscard]] int
run_single_file_mode(const CliOptions& cli)
{
    auto mapped = mp3packer::core::file_io::MappedFile::open(cli.input_path);
    mp3packer::core::file_io::ReadResult read_rc;
    ByteView input_bytes;
    if (mapped.valid()) {
        input_bytes = mapped.view();
    } else {
        read_rc = mp3packer::core::file_io::read_file_bytes(cli.input_path);
        if (!read_rc.ok) {
            print_error(read_rc.error);
            return kExitInputError;
        }
        input_bytes = ByteView{read_rc.data.data(), read_rc.data.size()};
    }

    // Проверка looks_like_mp3(): быстрая диагностика
    // на ранней стадии. Не отказывает в обработке — только
    // предупреждает при -v, чтобы пользователь понимал, почему
    // парсер может не найти sync.
    if (cli.verbosity >= 1
        && !looks_like_mp3(input_bytes))
    {
        std::print(stderr, "{}\n",
                   i18n::trf(i18n::Str::WarnNotMpeg,
                   display_path(cli.input_path)));
    }

    switch (cli.mode) {
        case CliMode::Analyze:
            return run_analyze(cli, input_bytes);
        case CliMode::Estimate:
            return run_estimate(cli, input_bytes);
        case CliMode::SmallestCbr:
            return run_smallest_cbr(cli, input_bytes);
        case CliMode::SeekToc:
            return run_seek_toc(cli, input_bytes);
        case CliMode::Validate:
            return run_validate(cli, input_bytes);
        case CliMode::VerifyXing:
            return run_verify_xing(cli, input_bytes);
        case CliMode::SelfTest:
            return kExitInternal;  // dispatched in main() before file I/O
        case CliMode::Optimize:
        case CliMode::Cbr:
        case CliMode::Vbr:
        case CliMode::Abr:
        case CliMode::Recompress:
        case CliMode::LayoutOnly:
            return run_optimize_single(cli, input_bytes, &mapped);
    }
    return kExitInternal;
}

[[nodiscard]] int
run_directory_mode(const CliOptions& cli)
{
    if (cli.mode == CliMode::Analyze) {
        print_error(i18n::tr(i18n::Str::ErrAnalyzeSingleOnly));
        return kExitUsage;
    }
    if (cli.mode == CliMode::SmallestCbr) {
        print_error(i18n::tr(i18n::Str::ErrSingleFileMode));
        return kExitUsage;
    }
    if (cli.mode == CliMode::SeekToc
        || cli.mode == CliMode::VerifyXing) {
        // These modes operate on a single stream: TOC/VBRI
        // metadata is per-file and does not aggregate.
        print_error(i18n::tr(i18n::Str::ErrSingleFileMode));
        return kExitUsage;
    }
    if (cli.mode == CliMode::Validate) {
        print_error(i18n::tr(i18n::Str::ErrSingleFileMode));
        return kExitUsage;
    }
    if (cli.mode == CliMode::Estimate) {
        return run_estimate_directory(cli);
}
    return run_optimize_directory(cli);
}

} // anonymous namespace

// ============================================================================
//  Entry point
// ============================================================================

int main(int argc, char** argv)
{
    // ---- Pre-scan for --lang / -L -----------------------------------------
    {
        i18n::Lang requested = i18n::Lang::Auto;
        for (int i = 1; i < argc; ++i) {
            const std::string_view a{argv[i]};
            if (a == "--lang" || a == "-L") {
                if (i + 1 < argc) {
                    const auto parsed =
                        i18n::parse_lang_code(argv[i + 1]);
                    if (parsed.has_value()) requested = *parsed;
                    ++i;
                }
            } else if (a.starts_with("--lang=")) {
const auto parsed = i18n::parse_lang_code(
a.substr(std::string_view{"--lang="}.size()));
if (parsed.has_value()) requested = *parsed;
} else if (a.starts_with("-L") && a.size() > 2) {
const auto parsed = i18n::parse_lang_code(a.substr(2));
if (parsed.has_value()) requested = *parsed;
}
        }
        i18n::set_language(requested);
    }

    // ---- Parse arguments --------------------------------------------------
    const ParseArgsResult args = parse_args(argc, argv);

    if (!args.ok) {
        std::print(stderr, "{} {}\n",
                   i18n::tr(i18n::Str::ErrPrefix), args.error);
        std::print(stderr, "{}\n",
                   i18n::tr(i18n::Str::ErrTryHelp));
        return kExitUsage;
    }

    const CliOptions& cli = args.options;

    if (cli.show_help) {
        print_help();
        return kExitOk;
    }
    if (cli.show_version) {
        print_version(cli.verbosity);
        return kExitOk;
    }

    // Verify flag is only meaningful for actual optimization.
    // In analysis-only modes it would have no observable effect,
    // so warn the user (silently ignoring was confusing).
    if (cli.verify_round_trip
        && (cli.mode == CliMode::Estimate
            || cli.mode == CliMode::Analyze
            || cli.mode == CliMode::SeekToc
            || cli.mode == CliMode::VerifyXing
            || cli.mode == CliMode::SmallestCbr
            || cli.mode == CliMode::Validate))
    {
        if (cli.verbosity >= 0) {
            std::print(stderr, "{}\n",
                       i18n::tr(i18n::Str::WarnVerifyNoEffect));
        }
    }

    // --fill-reservoir only fires on the -R (PushForward) path.
    if (cli.fill_reservoir && !cli.push_forward && cli.verbosity >= 0) {
        std::print(stderr, "{}\n",
                   i18n::tr(i18n::Str::WarnFillReservoirNoop));
                   }

                   if (cli.skip_existing && cli.force_overwrite && cli.verbosity >= 0) {
                       std::print(stderr, "{}\n",
                                 i18n::tr(i18n::Str::WarnSkipExistingNoEffect));
    }
    
    if (cli.max_frames != 0 && cli.delete_input_on_success) {
        print_error(i18n::tr(i18n::Str::ErrMaxFramesDeleteInput));
        return kExitUsage;
    }
    if ((cli.repair || cli.tolerate_bad_frames) && cli.verbosity >= 0
        && (cli.mode == CliMode::Optimize || cli.mode == CliMode::Vbr
            || cli.mode == CliMode::Cbr || cli.mode == CliMode::Abr)) {
        std::print(stderr, "{}\n", i18n::tr(i18n::Str::WarnRepairLossy));
    }
    // ---- Install signal handlers -----------------------------------------
    install_signal_handlers();

    // ---- Self-test short-circuit (no input file required) ------
    if (cli.mode == CliMode::SelfTest) {
        try {
            return run_self_test(cli);
        } catch (const std::bad_alloc&) {
            print_error(i18n::tr(i18n::Str::ErrOutOfMemory));
            return kExitInternal;
        }
    }

    // ---- Determine input type --------------------------------------------
    std::error_code ec;
    if (!fs::exists(cli.input_path, ec)) {
        print_error_fmt(i18n::Str::ErrInputNotFound,
        display_path(cli.input_path));
        return kExitInputError;
    }

    const bool is_directory = fs::is_directory(cli.input_path, ec);
    if (ec) {
        print_error_fmt(i18n::Str::ErrCannotStat, ec.message());
        return kExitInputError;
    }

    // ---- Dispatch ---------------------------------------------------------
    try {
        if (is_directory) {
            return run_directory_mode(cli);
        }
        return run_single_file_mode(cli);
    } catch (const std::bad_alloc&) {
        print_error(i18n::tr(i18n::Str::ErrOutOfMemory));
        return kExitInternal;
    } catch (const std::ios_base::failure& e) {
        print_error_fmt(i18n::Str::ErrGeneric, e.what());
        return kExitOutputError;
    } catch (const std::exception& e) {
        print_error_fmt(i18n::Str::ErrUnexpectedException, e.what());
        return kExitInternal;
    } catch (...) {
        print_error(i18n::tr(i18n::Str::ErrUnknownException));
        return kExitInternal;
    }

    // Unreachable.
    return kExitInternal;
}