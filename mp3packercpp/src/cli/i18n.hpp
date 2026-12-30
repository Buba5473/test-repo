// ============================================================================
//  mp3packercpp — CLI localization (i18n)
//  ---------------------------------------------------------------------------
//  Bilingual (English / Russian) strings for the command-line interface.
//
//  Language selection
//  ------------------
//    1. Default:    detected from the operating system's UI locale.
//    2. Override:   `--lang {auto|en|ru}` or `-L <code>` on the command line.
//
//  Design
//  ------
//    * The chosen language is stored in a process-wide atomic, set once
//      at startup after argument parsing. All later reads are lock-free.
//    * Strings live in two `constexpr` tables indexed by the `Str` enum,
//      so a lookup is a single array access.
//    * Formatted messages use `std::vformat` with runtime format strings.
//      Compile-time format checking across translations is not possible,
//      which is the accepted trade-off for CLI-level ergonomics.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CLI_I18N_HPP
#define MP3PACKER_CLI_I18N_HPP

#include <atomic>
#include <cstdio>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "core/types.hpp"

namespace mp3packer::cli::i18n {

using u8    = mp3packer::u8;
using u16   = mp3packer::u16;
using usize = mp3packer::usize;

// ============================================================================
//  Language
// ============================================================================

enum class Lang : u8 {
    Auto = 0,    ///< Detect from the OS UI locale.
    English,     ///< Force English.
    Russian,     ///< Force Russian.
};

/// Short ISO-639-1 code suitable for `--lang` round-trips ("en", "ru", "auto").
[[nodiscard]] const char* lang_code(Lang lang) noexcept;

/// Human-readable name (e.g. "English", "\u0420\u0443\u0441\u0441\u043a\u0438\u0439").
[[nodiscard]] std::string_view lang_display_name(Lang lang) noexcept;

/// Parse a language specifier. Accepts (case-insensitive):
///     "auto", "default"                    -> Lang::Auto
///     "en", "en-US", "en_US", "english"    -> Lang::English
///     "ru", "ru-RU", "ru_RU", "russian",
///     "\u0440\u0443\u0441\u0441\u043a\u0438\u0439"           -> Lang::Russian
/// Returns `std::nullopt` for unrecognized input.
[[nodiscard]] std::optional<Lang> parse_lang_code(std::string_view code) noexcept;

/// Detect the language of the OS UI.
///
///   * Windows: `GetUserDefaultUILanguage()`.
///   * POSIX:   consults LC_ALL, LC_MESSAGES, LANG, LANGUAGE in that order.
///   * Fallback: `Lang::English`.
[[nodiscard]] Lang detect_os_language() noexcept;

/// Install the current language. Passing `Lang::Auto` triggers detection.
/// Thread-safe; typically called once at startup.
void set_language(Lang lang) noexcept;

/// Get the currently-installed language.
[[nodiscard]] Lang current_language() noexcept;

// ============================================================================
//  String keys
// ============================================================================

enum class Str : u16 {
    // ---- Help ---------------------------------------------------------
    HelpText,                   ///< whole `--help` body

    // ---- Prefixes -----------------------------------------------------
    ErrPrefix,                  ///< "error:" / "\u043e\u0448\u0438\u0431\u043a\u0430:"

    // ---- Argument-parser errors --------------------------------------
    ErrUnknownOption,           ///< fmt: "unknown option: '{}'"
    ErrMissingValue,            ///< fmt: "option '{}' requires a value"
    ErrConflictingModes,        ///< fmt: "mode '{}' conflicts with an earlier mode"
    ErrMissingInput,            ///< "missing input (use --help for usage)"
    ErrInvalidCbrBitrate,       ///< fmt: "invalid CBR bitrate: '{}'"
    ErrInvalidMinBitrate,       ///< fmt: "invalid minimum bitrate: '{}'"
    ErrInvalidJobs,             ///< fmt: "invalid --jobs value: '{}'"
    ErrExclusivePush,           ///< "options -r and -R are mutually exclusive"
    ErrUnexpectedArg,           ///< fmt: "unexpected extra argument: '{}'"
    ErrLangUnknown,             ///< fmt: "unknown language code: '{}'"

    // ---- Runtime errors ----------------------------------------------
    /// Reserved: kept for string-table index stability. The check it
    /// served is now covered by parse_bitrate_arg().
    /// API extension (external use only): reserved key, kept for string-table index stability.
    ErrMinBitrateTooHigh,       ///< version-aware: 320 kbps MPEG-1 / 160 kbps LSF
    ErrInputNotFound,           ///< fmt: "input not found: {}"
    ErrCannotStat,              ///< fmt: "cannot stat input: {}"
    ErrOutOfMemory,             ///< "out of memory"
    ErrUnexpectedException,     ///< fmt: "unexpected exception: {}"
    ErrUnknownException,        ///< "unknown exception"
    ErrAnalyzeSingleOnly,       ///< "--analyze requires a single file input ..."
    ErrBatchOutputNotDir,       ///< fmt: "--output must be a directory in batch mode: {}"
    ErrTryHelp,                 ///< "Try 'mp3packer --help' for usage."
    ErrSingleFileMode,          ///< "this mode requires a single file input"

    // ---- --seek-toc ------------------------------------------------
    ErrSeekTocNoXing,           ///< "input has no XING / Info header..."
    ErrSeekTocNoToc,            ///< "XING header has no TOC field"
    ErrSeekTocInterpolate,      ///< fmt: "TOC interpolation failed: {}"
    MsgSeekTocFraction,         ///< fmt: "Fraction:     {:.4f}"
    MsgSeekTocTotalBytes,       ///< fmt: "Total bytes:  {}"
    MsgSeekTocByteOffset,       ///< fmt: "Byte offset:  {}"
    MsgSeekTocFractionIn,       ///< fmt: "Fraction in:  {:.2f}%"

    // ---- --verify-xing ---------------------------------------------
    ErrVerifyXingNotFound,      ///< "no XING / Info magic found..."
    ErrVerifyXingInvalid,       ///< fmt: "XING @ offset {}: {}"
    MsgVerifyXingOk,            ///< fmt: "XING @ offset {}: OK"
    MsgVerifyXingMagicXing,     ///< "  magic: Xing"
    MsgVerifyXingMagicInfo,     ///< "  magic: Info"

    // ---- Full CLI output localization --------------------------------
    //  Блок из ~76 ключей, покрывающих весь вывод main.cpp:
    //  print_analysis, run_analyze, run_estimate, run_smallest_cbr,
    //  run_optimize_single, run_optimize_directory, run_estimate_directory.
    ErrParseFailed,
    ErrAnalysisFailed,
    ErrEstimateFailed,
    ErrBitrateAnalysisFailed,
    ErrSmallestCbrFailed,
    ErrOptimizationFailed,
    ErrGeneric,
    MsgOptimizing,
    MsgWrote,
    MsgRoundTripOk,
    MsgCancelledByUser,
    MsgEnumerating,
    MsgEstimating,
    MsgEstimatedSavings,
    MsgEstimateInput,
    MsgEstimateOutput,
    MsgSmallestCbr,
    MsgInputFrames,
    MsgSampleRateCompact,
    MsgMpegVersionCompact,
    MsgStreamMpegVersion,
    MsgStreamSampleRate,
    MsgStreamChannelMode,
    MsgStreamId3v2,
    MsgStreamId3v1,
    MsgStreamXing,
    MsgStreamVbri,
    MsgChannelMono,
    MsgChannelStereo,
    MsgSectionInput,
    MsgSectionOutput,
    MsgSectionSavings,
    MsgSectionHuffman,
    MsgSectionBitrateCtrl,
    MsgSectionReservoir,
    MsgSectionTiming,
    MsgSectionStreamInfo,
    MsgSectionBatchSummary,
    MsgSectionFailures,
    MsgSectionEstimate,
    MsgAnalysisTitle,
    MsgAnalysisSize,
    MsgAnalysisFrames,
    MsgAnalysisMode,
    MsgAnalysisAvgBitrate,
    MsgAnalysisMinMaxBitrate,
    MsgAnalysisBytesSaved,
    MsgAnalysisCompression,
    MsgAnalysisTheoreticalMin,
    MsgAnalysisTablesSwitched,
    MsgAnalysisBitsSaved,
    MsgAnalysisFramesRaised,
    MsgAnalysisPaddingAdjusted,
    MsgAnalysisFramesBorrowed,
    MsgAnalysisPeakOccupancy,
    MsgAnalysisParseTime,
    MsgAnalysisRecompressTime,
    MsgAnalysisReservoirTime,
    MsgAnalysisPackTime,
    MsgAnalysisTotalTime,
    MsgBatchFilesProcessed,
    MsgBatchSucceeded,
    MsgBatchFailed,
    MsgBatchSkipped,
    MsgBatchTotalInput,
    MsgBatchTotalOutput,
    MsgBatchBytesSaved,
    MsgBatchCompression,
    MsgBatchWallTime,
    MsgBatchThroughput,
    MsgBatchMore,
    MsgBatchFailureLine,
    MsgEstFilesOk,
    MsgEstFilesFailed,
    MsgEstTotalInput,
    MsgEstEstimatedSavings,
    MsgEstPercentSaved,

    // Argument-validation message for --seek-toc.
    // Kept in the enum tail (not next to ErrSeekToc*) so that
    // existing string-table indices remain stable.
    ErrSeekTocFraction,

    // ---- --fill-reservoir-max-raise validation ----------------
    ErrInvalidFillMaxRaise,       ///< fmt: "invalid --fill-reservoir-max-raise: '{}'"

    // ---- Fill-reservoir stats (print_analysis) ----------------
    MsgAnalysisFramesFillRaised,  ///< fmt: "  Frames fill-raised  : {}"
    MsgAnalysisFillBytesAdded,    ///< fmt: "  Bytes added (fill)  : {}"

    // ---- Additional argument validation / warnings ----
    ErrInvalidChunkFrames,   ///< fmt: "invalid --chunk-frames value: '{}'"
    ErrInvalidVbrHeader,     ///< fmt: "invalid --vbr-header value: '{}'"
    WarnFillReservoirNoop,   ///< --fill-reservoir without -R
    WarnNotMpeg,             ///< fmt: "warning: {} does not look like ..."
    WarnVerifyNoEffect,      ///< --verify in an analysis-only mode
    WarnOutputEqualsInput,   ///< output aliases input
    MsgValidateTitle,
    MsgValidateFrames,
    MsgValidateValidFrames,
    MsgValidateCorrupted,
    MsgValidateSkippedBytes,
    MsgValidateXing,
    MsgValidateVbri,
    MsgValidateId3v2,
    MsgValidateId3v1,
    MsgValidateApe,
    MsgValidateDuration,
    MsgValidateBitrate,
    MsgValidateSampleRate,
    MsgValidateChannelMode,
    MsgValidateMpegVersion,
    MsgValidateStatus,
    MsgValidateStatusOk,
    MsgValidateStatusErrors,
    MsgValidatePresent,
    MsgValidateAbsent,
    MsgValidateFrameError,
    MsgValidateTrailing,
    ErrInvalidMaxFrames,
    MsgStreamApe,
    MsgStreamApeItems,
    MsgStreamLyrics,
    MsgStreamLayer,
    MsgStreamEmphasis,
    MsgStreamId3v2Body,
    MsgBatchTotalInputPreflight,
    MsgDryRunNoOutput,
    MsgAnalysisFramesSkipped,
    MsgAnalysisGranulesRepaired,
    MsgAnalysisTheoreticalMinPartial,
    MsgAnalysisGranulesUnrepairable,
    MsgAnalysisFramesTruncated,
        ErrMaxFramesDeleteInput,    ///< --max-frames cannot combine with --delete-input
        WarnRepairLossy,            ///< --repair/--tolerate may drop damaged frames
        MsgAnalysisFramesLowered,   ///< fmt: "  Frames lowered    : {}"
        MsgStreamLameTag,           ///< fmt: "  LAME tag : {} ({}, gapless {} samples)"
    MsgSelfTestTitle,
    MsgSelfTestEnv,
    MsgSelfTestSectionInvariant,
    MsgSelfTestSectionCorpus,
    MsgSelfTestSectionPcm,
    MsgSelfTestSectionFuzz,
    MsgSelfTestCheck,
    MsgSelfTestOk,
    MsgSelfTestFail,
    MsgSelfTestSkip,
    MsgSelfTestReason,
    MsgSelfTestCorpusStats,
    MsgSelfTestPcmStats,
    MsgSelfTestFuzzStats,
    MsgSelfTestResult,
    MsgSelfTestCaseFail,
    MsgSelfTestCorpusDir,
    ErrSelfTestNoFiles,
    ErrInvalidSeed,
    ErrInvalidDepth,
    ErrInvalidFuzzLite,
    ErrInvalidAbrBitrate,       ///< fmt: "invalid ABR bitrate: '{}'"
    ErrInvalidMaxCandidates,        ///< fmt: invalid --max-candidates
    ErrInvalidPaddingGranularity,   ///< fmt: invalid --padding-granularity
    WarnChunkedFallback,            ///< --chunk-frames disengaged
    WarnShrinkRolledBack,           ///< shrink kept the input layout
    WarnFillIncomplete,             ///< fill-reservoir ran out of budget
    ErrInvalidEncoderName,        ///< fmt: invalid --encoder-name
    ErrInvalidCbrMargin,          ///< fmt: invalid --cbr-margin
    MsgSectionDiagnostics,        ///< -vv configuration block
    MsgDiagPlacement,             ///< fmt: placement policy
    MsgDiagPadding,               ///< fmt: padding granularity
    MsgDiagVbrHeader,             ///< fmt: VBR header flavour
    MsgDiagIsa,                   ///< fmt: active SIMD ISA
    WarnSkipExistingNoEffect,     ///< --skip-existing ignored under --force
    MsgDiagPacker,                ///< fmt: packer counters (-vv)
    _Count,
    };

// ============================================================================
//  Lookup
// ============================================================================

/// Translate a key into the current language.
[[nodiscard]] std::string_view tr(Str key) noexcept;

/// Translate a key and format it with the given arguments.
template <typename... Args>
[[nodiscard]] std::string trf(Str key, Args&&... args) {
    // Degrade instead of crashing if the tables drift: the parity test
    // checks placeholder COUNT, not argument TYPE.
    try {
        return std::vformat(tr(key), std::make_format_args(args...));
    } catch (const std::format_error&) {
            // Parity is checked by placeholder COUNT, not by argument TYPE.
            // Report the drift once per process instead of degrading silently.
            static std::atomic<bool> warned{false};
            if (!warned.exchange(true)) {
                std::fprintf(stderr, "i18n: format_error for key %u\n",
                             static_cast<unsigned>(key));
            }
            return std::string{tr(key)};
        }
}

} // namespace mp3packer::cli::i18n

#endif // MP3PACKER_CLI_I18N_HPP