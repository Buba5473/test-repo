// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// i18n.hpp — двуязычный интерфейс (en/ru).
//
// Все пользовательские сообщения — через i18n::tr()/trf().  Язык
// определяется один раз при запуске (detect_system_lang) и может быть
// переопределён флагом --lang.  Каталог статический, без внешних
// ресурсов и .mo-файлов — это упрощает статическую сборку.
// ---------------------------------------------------------------------------

#pragma once

#include <cstddef>
#include <cstdio>
#include <format>
#include <optional>
#include <print>
#include <string>
#include <string_view>

namespace ac3syncer::i18n {

enum class Lang : std::size_t { En = 0, Ru = 1 };

// Определяет язык системы:
//   * POSIX: LC_ALL > LC_MESSAGES > LANG (берётся часть до '_' / '.' / '@');
//   * Windows: GetUserDefaultUILanguage(), если переменные не заданы.
// Возвращает Lang::En, если ничего не распознано.
[[nodiscard]] Lang detect_system_lang() noexcept;

// Парсит код языка: "en"/"EN"/"en_US" -> En, "ru"/"RU"/"ru_RU" -> Ru.
// Возвращает nullopt, если код не распознан.
[[nodiscard]] std::optional<Lang> parse_lang(std::string_view s) noexcept;

// Возвращает каноническое имя языка ("en" или "ru").
[[nodiscard]] std::string_view lang_code(Lang l) noexcept;

// Глобальная установка/чтение текущего языка (потокобезопасно не требуется:
// set_lang вызывается только из main-потока до начала вывода).
void set_lang(Lang l) noexcept;
// current_lang() и lang_code() — публичные наблюдатели языка.
// Используются в cli::version_text() (для --version) и доступны
// внешним инструментам, которые хотят печатать собственные
// сообщения на выбранном языке.
[[nodiscard]] Lang current_lang() noexcept;

// ---------------------------------------------------------------------------
// Переводимые сообщения
// ---------------------------------------------------------------------------
enum class Msg : std::size_t {
    // --- CLI help (одним блоком) ---
    HelpBody,

    // --- CLI errors ---
    CliUnknownOption,
    CliMissingValue,
    CliInvalidFrom,
    CliInvalidTo,
    CliInvalidFrameSize,
    CliValueNotAllowed,
CliSelftestFilterForm,
CliFromToInfoConflict,
            WarnCrcScanTruncated,

CliInfoNeedsOneFile,
    CliConvertNeedsTwoFiles,
    CliFromRequired,
    CliToRequired,
    CliInvalidLang,

    // --- --info output ---
    InfoFile,
    InfoFrameSize,
    InfoFrames,
    InfoSampleRate,
    InfoBitrate,
    InfoChannels,
    InfoDuration,
    InfoCrc,
    InfoCrcValid,
    InfoCrcInvalid,

    // --- convert result ---
    ResultInputFrames,
    ResultOutputFrames,
    ResultSkipped,
    ResultSilenced,
    ResultDurationIn,
    ResultDurationOut,
    ResultRatio,

    // --- main ---
    MainErrorPrefix,
    MainTryHelp,
    MainFatal,
    MainInternalMissingFromTo,

    // --- converter warnings ---
    WarnLeadingBytes,
    WarnFrameSizeOverride,
    WarnFrameSizeMismatch,
    WarnNoHeaderOverride,
    WarnNotMultiple,
    WarnFromEqualsTo,
    WarnNoSilenceTemplate,
    VerbLostSync,
    VerbCrcMismatch,
    VerbProgress,
    VerbFps,
    VerbLang,

    // --- converter errors ---
    ErrCannotOpenInput,
    ErrCannotCreateOutput,
    ErrInputDoesNotExist,
    ErrInputNotRegular,
    ErrCannotStat,
    ErrInputTooSmall,
    ErrInputTooSmallHeader,
    ErrNoValidSync,
    ErrInvalidFrameSize,
    ErrNoCompleteFrames,
    ErrCannotSeekSync,
    ErrOutputIsDirectory,
    ErrOutputExists,
    ErrSameFile,
    ErrCannotComparePaths,
    ErrIoErrorFrame,
    ErrWriteError,
    ErrWriteFlush,
    ErrInvalidFromFps,
    ErrInvalidToFps,
    ErrFramerateRatioOverflow,
    ErrInvalidFramerateRatio,
    ErrFramerateRatioTooLarge,
    ErrMemoryAllocation,
    ErrRenameOutput,
    WarnFrameSizeOverride44,
    VerbInvalidHeader,
    InfoFramesEstimated,
    ResultFps,
    ErrInputRead,

    // --- encode mode ---
    CliEncodeNeedsTwoFiles,
    CliEncodeConflicts,
    CliInvalidBitrate,
    CliInvalidQuality,
    CliInvalidDrcProfile,
    CliInvalidThreads,
    CliInvalidRawRate,
    CliInvalidChannels,
    CliInvalidRawOrder,
    CliEncodeInfoConflict,
    CliEncodeFlagsConflict,
    CliEncodeVbrBitrate,
    CliEncodeQualityWithoutVbr,
    CliInvalidRawFormat,
    ErrEncodeCannotReadInput,
    ErrEncodeChannels,
    ErrEncodeInit,
    ErrEncodeRead,
    ErrEncodeFrame,
    ErrEncodeRemap,
    ErrEncodeDrcProfile,
    VerbEncodeProgress,
    ResultEncodeFrames,
    ResultEncodeDuration,
    ResultEncodeBitrate,

    // --- full-scan CRC (--info --repair) ---
    InfoCrcFull,
    WarnCannotFullScan,
    ErrBadHeaderFrame,
    ErrEncodeRate,
        // --- CRC-диагностика, self-test, расширенные опции ---
        InfoCrcUnverified,
        InfoCrcResync,
        ResultResyncLost,
        WarnFrameSizeNotForRate,
        SelfTestOk,
        SelfTestFailed,
        CliInvalidBwcode,
        CliInvalidBwRange,
        CliBwRangeNeedsVbw,
        CliInvalidDialnorm,
        CliInvalidDsurmod,
// --- сегментное кодирование, метаданные, целостность ---
ErrLostSyncNoRepair,
ErrEncodeChannelsMismatch,
ErrEncodeLfeFilterNoLfe,
ErrEncodeDsurmodNotStereo,
ErrEncodeSeek,
CliEncodeVbwVbr,
CliEncodeBwFilterVbw,
CliInvalidMetaValue,
CliInvalidMs,
CliInvalidHumFilter,
ErrAtomicBackup,
ErrAtomicBackupPreserved,
WarnTrailingBytes,
WarnVariableFrameSize,
InfoFramesVariable,
VerbEncodeSkip,
// --- диагностика формата и возможностей сборщика ---
InfoBitstream,
InfoTrailingBytes,
VersionSimd,

// --- режим точности экспонент, наблюдаемость статуса ---
CliEncodeExpstrConflict,
VerbEncodeFrameInfo,
WarnBackupLeft,
// --- метаданные, VBR-диагностика, линейно-фазный FIR ---
InfoBitrateVbr,
InfoDialnorm,
VerbProgressEst,
CliInvalidFirTaps,
ResultEncodeStream,
    // --- прогресс CRC-скана, DRC, порядок фильтра полосы ---
    VerbCrcScanProgress,
    InfoDrc,
    InfoDrcYes,
    InfoDrcNo,
    CliInvalidFilterOrder,
    ErrOutputStdout,
    CliInvalidHumWidth,
    CliHumWidthNeedsHum,
    WarnStreamConfigChange,
    CliForceInfoConflict,
    ErrTempNameExhausted,
    CliInvalidBsid,
    CliInvalidFilterDf,
    CliFilterDfWithFir,
    WarnSilenceBsid,
WarnTempLeft,
CliFrameSizeNotForEncode,
VerbTruncatedFrame,
InfoScanHint,
_Count

};

[[nodiscard]] std::string_view tr(Msg m) noexcept;

// Проверяет каталоги EN/RU: одинаковое число и тип placeholder'ов,
// совпадение одиночных CLI-токенов (--from, --repair, ...),
// отсутствие несбалансированных фигурных скобок (иначе std::vformat
// бросил бы format_error уже во время вывода). Бросает
// std::runtime_error при расхождении. Вызывается один раз из main() до
// любого вывода и повторно из --selftest.

void validate_catalogs();

// Форматированный вариант: tr(m) как format-string.
// count placeholders in a runtime format string.
// The catalog is selected at run time, so std::format_string cannot check it
// at compile time. Arity is cheap to verify without exceptions; argument
// TYPES are still only caught by std::vformat below.
[[nodiscard]] inline std::size_t
count_format_placeholders(std::string_view fmt) noexcept
{
    std::size_t n = 0;
    for (std::size_t i = 0; i < fmt.size(); ++i) {
        if (fmt[i] == '{') {
            if (i + 1 < fmt.size() && fmt[i + 1] == '{') { ++i; continue; }
            ++n;
            const auto close = fmt.find('}', i + 1);
            if (close == std::string_view::npos) return n;
            i = close;
        } else if (fmt[i] == '}') {
            if (i + 1 < fmt.size() && fmt[i + 1] == '}') ++i;
        }
    }
    return n;
}

template <class... Args>
[[nodiscard]] std::string trf(Msg m, const Args&... args) {
    if constexpr (sizeof...(Args) == 0) {
        return std::string(tr(m));
    } else {
        const auto fmt = tr(m);
        if (count_format_placeholders(fmt) != sizeof...(Args))
            return "[i18n arity mismatch #"
                + std::to_string(static_cast<std::size_t>(m)) + "]";
        try {
            return std::vformat(fmt, std::make_format_args(args...));
        } catch (const std::format_error& e) {
            return "[i18n format error #"
                   + std::to_string(static_cast<std::size_t>(m))
                   + ": " + e.what() + "]";
        }
    }
}

// Короткая форма для диагностики: печатает trf(m, args...) в stderr
// с завершающим переводом строки. Заменяет локальные warn() helper'ы
// в converter.cpp и main.cpp, устраняя дублирование.
template <class... Args>
void warn(Msg m, const Args&... args) {
    std::println(stderr, "{}", trf(m, args...));
}

}  // namespace ac3syncer::i18n