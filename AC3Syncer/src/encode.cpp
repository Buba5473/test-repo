// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// encode.cpp — WAV/PCM → AC-3 encoder (--encode mode).
//
// Uses the bundled pcm/*.c reader and libaften encoder core for
// the PCM→AC-3 pipeline. The silence generator (silence.cpp)
// keeps using CBR with defaults; this mode exposes the rest of
// the encoder API through the CLI.
// ---------------------------------------------------------------------------

#include "encode.hpp"
#include "ac3.hpp"
#include "i18n.hpp"
#include "path_util.hpp"
#include "silence.hpp"
#include "pcm_format.hpp"
#include "utf8.hpp"

#include <algorithm>
#include <cstdio>
#include <cstddef>
#include <limits>
#include <filesystem>
#include <span>
#include <cstring>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#  include <fcntl.h>
#  include <io.h>
#endif

extern "C" {
#include "aften.h"
#include "pcm/pcm.h"
}

#include "aften_undef.h"

namespace fs = std::filesystem;

namespace ac3syncer {

namespace {

// Таблица имён живёт в pcm_format.hpp; здесь только сверка кодов
// с enum libaften — расхождение ловится на этапе компиляции.
static_assert(kRawFormats[0].format  == PCM_SAMPLE_FMT_U8);
static_assert(kRawFormats[1].format  == PCM_SAMPLE_FMT_S16);
static_assert(kRawFormats[3].format  == PCM_SAMPLE_FMT_S20);
static_assert(kRawFormats[5].format  == PCM_SAMPLE_FMT_S24);
static_assert(kRawFormats[7].format  == PCM_SAMPLE_FMT_S32);
static_assert(kRawFormats[9].format  == PCM_SAMPLE_FMT_FLT);
static_assert(kRawFormats[11].format == PCM_SAMPLE_FMT_DBL);
static_assert(PCM_BYTE_ORDER_LE == 0 && PCM_BYTE_ORDER_BE == 1);

// FILE* ownership: ScopedFile from path_util.hpp (single RAII closer).

struct PcmClose {
    PcmFile* p = nullptr;
    PcmClose() = default;
    explicit PcmClose(PcmFile* p_) : p(p_) {}
    ~PcmClose() { if (p) pcmfile_close(p); }
    PcmClose(const PcmClose&)            = delete;
    PcmClose& operator=(const PcmClose&) = delete;
};

struct AftenClose {
    AftenContext* s = nullptr;
    AftenClose() = default;
    explicit AftenClose(AftenContext* s_) : s(s_) {}
    ~AftenClose() { if (s) aften_encode_close(s); }
    AftenClose(const AftenClose&)            = delete;
    AftenClose& operator=(const AftenClose&) = delete;
};


#ifdef _WIN32
[[nodiscard]] std::FILE*
open_file_utf8(const fs::path& p, const char* mode) noexcept
{
    try {
        const std::wstring wp = p.wstring();
        const std::wstring wm(mode,
            mode + std::char_traits<char>::length(mode));
        return _wfopen(wp.c_str(), wm.c_str());
    } catch (...) {
        return nullptr;
    }
}
#else
[[nodiscard]] std::FILE*
open_file_utf8(const fs::path& p, const char* mode) noexcept
{
    return std::fopen(p.c_str(), mode);
}
#endif

// Единая метка входа для диагностик: opts.input пуст при чтении stdin.
[[nodiscard]] std::string
input_label(const EncodeOptions& o)
{
    return o.input_stdin ? std::string("<stdin>") : path_to_utf8(o.input);
}

static_assert(drc_profile_value("film-light")     == DYNRNG_PROFILE_FILM_LIGHT);
static_assert(drc_profile_value("film-standard")  == DYNRNG_PROFILE_FILM_STANDARD);
static_assert(drc_profile_value("music-light")    == DYNRNG_PROFILE_MUSIC_LIGHT);
static_assert(drc_profile_value("music-standard") == DYNRNG_PROFILE_MUSIC_STANDARD);
static_assert(drc_profile_value("speech")         == DYNRNG_PROFILE_SPEECH);
static_assert(drc_profile_value("none")           == DYNRNG_PROFILE_NONE);
// CLI limits must not drift away from the encoder's own limits.
static_assert(kMaxVbrQuality == A52_MAX_VBR_QUALITY);
#ifdef MAX_NUM_THREADS
static_assert(kMaxEncoderThreads == MAX_NUM_THREADS);
#endif
    // Layer boundaries must not drift: AC3Syncer's A/52 constants and
    // libaften's must stay identical (single source of truth per layer).
    static_assert(AC3_MAX_FRAME_BYTES     == A52_MAX_CODED_FRAME_SIZE);
    static_assert(AC3_SAMPLES_PER_FRAME   == A52_SAMPLES_PER_FRAME);
    static_assert(kMaxBwCode              == A52_MAX_BWCODE);
static_assert(AC3_MAX_CHANNELS        == AFTEN_MAX_CHANNELS);

// --limit-ms: limit_until_sample = now + limit_ms * sample_rate / 1000.
// Сужение до int происходит только после remain < want (want <= 1536),
// поэтому оно ограничено размером кадра. Фиксируем ПРЕДПОСЫЛКУ, а не
// симптом: при расширении диапазона частот или размера кадра сборка
// упадёт здесь, а не тихо переполнится в рантайме.
static_assert(static_cast<std::uint64_t>(kMaxSegmentMs) * 48000ull
              < UINT64_MAX / 2,
              "limit_ms * sample_rate must stay far below UINT64_MAX");
static_assert(A52_SAMPLES_PER_FRAME <= INT32_MAX,
              "the sample-count reduction to int must be lossless");

}  // namespace
std::expected<EncodeStats, std::string>
encode_wav_to_ac3(const EncodeOptions& opts)
{
    using i18n::Msg;
    using i18n::tr;
    using i18n::trf;

    // --- Validate output path (shared helper, см. path_util.hpp) ---
    if (auto err = check_output_path(opts.input, opts.output, opts.force,
                                     opts.input_stdin))
        return std::unexpected(*err);

    // --- Open input (file or stdin) ---
    ScopedFile in_closer;
    std::FILE* in_file = nullptr;
    if (opts.input_stdin) {
#ifdef _WIN32
        // stdin is text-mode by default on Windows; a binary
        // WAV/PCM stream would be corrupted by CRLF translation
        // and Ctrl-Z handling.
        if (_setmode(_fileno(stdin), _O_BINARY) == -1)
            return std::unexpected(std::string(tr(Msg::ErrEncodeRead)));
#endif
        in_file = stdin;
    } else {
        std::FILE* const opened = open_file_utf8(opts.input, "rb");
if (!opened)
return std::unexpected(trf(Msg::ErrCannotOpenInput,
path_to_utf8(opts.input)));
in_closer = ScopedFile(opened);
in_file = opened;
    }

    // --- Probe input format (WAV auto-detected, raw fallback) ---
    PcmFile pf{};
    PcmClose pcm_closer{&pf};
    const auto* rf = find_raw_format(
opts.raw_format.empty() ? kDefaultRawFormat
                        : std::string_view(opts.raw_format));
pf.raw_format   = rf ? rf->format : PCM_SAMPLE_FMT_S16;
pf.raw_channels = static_cast<int>(opts.raw_channels);
pf.raw_rate     = static_cast<int>(opts.raw_rate);
pf.raw_byte_order    = (rf && rf->big_endian) ? PCM_BYTE_ORDER_BE : PCM_BYTE_ORDER_LE;
    // Разрядность рабочего буфера следует за FLOAT libaften: при
    // AC3SYNCER_DOUBLE=ON конвертация в float теряла бы точность ещё
    // до входа в энкодер. Заодно задействует F64-путь ремапа каналов.
    const bool wide = (aften_get_float_type() == FLOAT_TYPE_DOUBLE);
    const int  pcm_read_fmt = wide ? PCM_SAMPLE_FMT_DBL : PCM_SAMPLE_FMT_FLT;
    const auto a52_fmt      = wide ? A52_SAMPLE_FMT_DBL : A52_SAMPLE_FMT_FLT;
    const auto remap_fmt    = wide ? PcmSampleFormat::F64 : PcmSampleFormat::F32;
    const std::size_t sample_bytes = wide ? sizeof(double) : sizeof(float);
    static_assert(std::numeric_limits<float>::is_iec559
               && std::numeric_limits<double>::is_iec559,
                  "zero-fill relies on +0.0 being all-zero bits");

    if (pcmfile_init(&pf, in_file, pcm_read_fmt,
                         PCM_FORMAT_UNKNOWN) != 0)
            return std::unexpected(trf(Msg::ErrEncodeCannotReadInput,
                                       input_label(opts)));

const int channels    = pf.channels;
    const int sample_rate = pf.sample_rate;

    if (opts.verbose)
        pcmfile_print(&pf, stderr);

    // AC-3 supports only 32/44.1/48 kHz (ATSC A/52,
    // Table 5.6). Reject other rates here so the user
    // sees a clear diagnostic instead of an opaque
    // libaften init failure.
    if (!is_supported_ac3_rate(
            static_cast<std::uint32_t>(sample_rate)))
        return std::unexpected(
            trf(Msg::ErrEncodeRate, sample_rate));

    if (channels < 1 || channels > static_cast<int>(AC3_MAX_CHANNELS))
        return std::unexpected(trf(Msg::ErrEncodeChannels, channels));
    if (opts.channels != 0 && opts.channels != static_cast<std::uint32_t>(channels))
return std::unexpected(trf(Msg::ErrEncodeChannelsMismatch,
                           channels, opts.channels));

    // --- AC-3 channel layout ---
    int acmod = -1, lfe = -1;
    if (aften_wav_channels_to_acmod(channels, pf.ch_mask, &acmod, &lfe) != 0)
        return std::unexpected(trf(Msg::ErrEncodeChannels, channels));

    // --- Semantic checks that libaften would otherwise report opaquely ---
if (opts.lfe_filter && lfe == 0)
return std::unexpected(std::string(tr(Msg::ErrEncodeLfeFilterNoLfe)));
if (opts.dsurmod != 0 && acmod != A52_ACMOD_STEREO)
return std::unexpected(std::string(tr(Msg::ErrEncodeDsurmodNotStereo)));

// --- Segment selection: sample-exact via the PCM seek/position API ---
if (opts.skip_ms != 0) {
    if (pcmfile_seek_time_ms(&pf, static_cast<std::int64_t>(opts.skip_ms),
                             PCM_SEEK_SET) != 0)
        return std::unexpected(std::string(tr(Msg::ErrEncodeSeek)));
    if (opts.verbose)
        i18n::warn(Msg::VerbEncodeSkip, pcmfile_position_time_ms(&pf));
}
// The read loop is bounded in SAMPLES: pcmfile_position_time_ms()
// truncates to whole milliseconds and would drift at every boundary.
std::uint64_t limit_until_sample = 0;
if (opts.limit_ms != 0) {
    const auto now = pcmfile_position(&pf);
    if (now == static_cast<std::uint64_t>(-1))
        return std::unexpected(std::string(tr(Msg::ErrEncodeSeek)));
    limit_until_sample = now
        + static_cast<std::uint64_t>(opts.limit_ms)
          * static_cast<std::uint64_t>(sample_rate) / 1000u;
}

// --- DRC profile ---
    const int drc = drc_profile_value(opts.drc_profile);
    if (drc < 0)
        return std::unexpected(trf(Msg::ErrEncodeDrcProfile,
                                   opts.drc_profile));

    // --- Open output ---

    // name + creation in one atomic step.
    auto tmp = create_secure_temp(opts.output);
    if (tmp.path.empty() || !tmp.file.get())
        return std::unexpected(tmp.error
            ? trf(Msg::ErrCannotCreateOutput, path_to_utf8(opts.output),
                  error_message_to_utf8(tmp.error))
            : trf(Msg::ErrTempNameExhausted, path_to_utf8(opts.output)));
    TempFileGuard out_guard;
    out_guard.arm(tmp.path);
    ScopedFile out_closer(tmp.file.release());

    // --- Encoder setup ---
    AftenContext aften{};
    aften_set_defaults(&aften);
    aften.samplerate       = sample_rate;
    aften.channels         = channels;
    aften.acmod            = acmod;
    aften.lfe              = lfe;
    aften.sample_format    = a52_fmt;
    aften.verbose          = opts.verbose ? 1 : 0;
    aften.system.n_threads = static_cast<int>(opts.threads);

    aften.params.dynrng_profile = static_cast<DynRngProfile>(drc);

    if (opts.vbr) {
        aften.params.encoding_mode = AFTEN_ENC_MODE_VBR;
        aften.params.quality       = static_cast<int>(opts.quality);
    } else {
        aften.params.encoding_mode = AFTEN_ENC_MODE_CBR;
        aften.params.bitrate       = static_cast<int>(opts.bitrate_kbps);
    }

    aften.params.bwcode          = opts.bwcode;
        aften.params.min_bwcode      = static_cast<int>(opts.min_bwcode);
        aften.params.max_bwcode      = static_cast<int>(opts.max_bwcode);
        aften.params.bitalloc_fast   = opts.bitalloc_fast ? 1 : 0;
        aften.params.expstr_best     = opts.expstr_best   ? 1 : 0;
        aften.params.expstr_fast     = opts.expstr_fast   ? 1 : 0;
        aften.params.use_rematrixing = opts.rematrixing   ? 1 : 0;
        aften.meta.dialnorm          = static_cast<int>(opts.dialnorm);
        aften.meta.dsurmod           = static_cast<int>(opts.dsurmod);
aften.meta.cmixlev      = static_cast<int>(opts.cmixlev);
aften.meta.surmixlev    = static_cast<int>(opts.surmixlev);
aften.meta.dmixmod      = static_cast<int>(opts.dmixmod);
aften.meta.ltrtcmixlev  = static_cast<int>(opts.ltrt_cmixlev);
aften.meta.ltrtsmixlev  = static_cast<int>(opts.ltrt_smixlev);
aften.meta.lorocmixlev  = static_cast<int>(opts.loro_cmixlev);
aften.meta.lorosmixlev  = static_cast<int>(opts.loro_smixlev);
aften.meta.dsurexmod    = static_cast<int>(opts.dsurexmod);
aften.meta.dheadphonmod = static_cast<int>(opts.dheadphonmod);
aften.meta.adconvtyp    = static_cast<int>(opts.adconvtyp);
aften.meta.xbsi1e       = opts.xbsi1 ? 1 : 0;
aften.meta.xbsi2e       = opts.xbsi2 ? 1 : 0;
aften.meta.dialnorm2    = static_cast<int>(opts.dialnorm2);
aften.meta.copyrightb   = static_cast<int>(opts.copyrightb);
aften.meta.origbs       = static_cast<int>(opts.origbs);
aften.meta.bsid         = static_cast<int>(opts.bsid);
aften.bsmod             = static_cast<int>(opts.bsmod);
aften.params.use_hum_filter = opts.hum_hz ? 1 : 0;
aften.params.hum_filter_hz  = static_cast<int>(opts.hum_hz);
aften.params.hum_filter_width =
    static_cast<int>(opts.hum_width);
        aften.params.use_dc_filter       = opts.dc_filter       ? 1 : 0;
        aften.params.use_bw_filter       = opts.bw_filter       ? 1 : 0;
aften.params.bw_filter_fir_taps  = static_cast<int>(opts.bw_filter_fir_taps);
        aften.params.bw_filter_order     = static_cast<int>(opts.bw_filter_order);
aften.params.bw_filter_df      = static_cast<int>(opts.bw_filter_df);
    aften.params.use_lfe_filter      = opts.lfe_filter      ? 1 : 0;
        aften.params.use_block_switching = opts.block_switching ? 1 : 0;

if (opts.no_simd) {
        std::memset(&aften.system.wanted_simd_instructions, 0,
                    sizeof(aften.system.wanted_simd_instructions));
    }

    if (aften_encode_init(&aften) != 0) {
            // Контекст выделяется до валидации параметров; освобождаем.
            aften_encode_close(&aften);
            return std::unexpected(std::string(tr(Msg::ErrEncodeInit)));
        }

AftenClose aften_closer{&aften};

    // --- Encode loop ---
    constexpr int kSamplesPerFrame = A52_SAMPLES_PER_FRAME;
    std::vector<unsigned char> buffer(
        static_cast<std::size_t>(kSamplesPerFrame)
        * static_cast<std::size_t>(channels) * sample_bytes);
    std::vector<unsigned char> frame(A52_MAX_CODED_FRAME_SIZE);

    EncodeStats stats;
    stats.sample_rate = static_cast<std::uint32_t>(sample_rate);
    stats.channels    = static_cast<std::uint32_t>(channels);
    std::uint64_t total_bytes = 0;
    // Порядок каналов постоянен для всего потока.
    const auto pcm_order =
        (pf.file_format == PCM_FORMAT_RAW && opts.raw_order == "mpeg")
            ? PcmChannelOrder::Mpeg
            : PcmChannelOrder::Wav;

    while (true) {
int want = kSamplesPerFrame;
if (limit_until_sample != 0) {
    const auto now = pcmfile_position(&pf);
        if (now == static_cast<std::uint64_t>(-1))
            return std::unexpected(std::string(tr(Msg::ErrEncodeSeek)));
        if (now >= limit_until_sample)
            break;
    const auto remain = limit_until_sample - now;
    if (remain < static_cast<std::uint64_t>(want))
        want = static_cast<int>(remain);
}
const int got = pcmfile_read_samples(&pf, buffer.data(), want);
        if (got < 0)
            return std::unexpected(std::string(tr(Msg::ErrEncodeRead)));
        if (got == 0)
            break;

        if (got < kSamplesPerFrame) {
            const auto ch_sz = static_cast<std::size_t>(channels);
std::memset(buffer.data()
+ static_cast<std::size_t>(got) * ch_sz * sample_bytes,
0,
static_cast<std::size_t>(kSamplesPerFrame - got)
* ch_sz * sample_bytes);
        }

        // Перестановка каналов WAV/MPEG -> A/52 (silence.cpp).
        if (!remap_pcm_channels_raw(buffer.data(),
                                static_cast<std::uint32_t>(kSamplesPerFrame),
                                static_cast<std::uint32_t>(channels),
                                static_cast<std::uint8_t>(acmod),
                                pcm_order, remap_fmt))
        {
            return std::unexpected(std::string(tr(Msg::ErrEncodeRemap)));
        }

        const int n = aften_encode_frame(&aften, frame.data(), buffer.data());
                // n == 0 — не ошибка: многопоточный конвейер libaften прогревается
                // по одному фрейму на поток. Фатальна только отрицательная длина.
                if (n < 0)
                    return std::unexpected(std::string(tr(Msg::ErrEncodeFrame)));
                if (n > 0) {
                    if (std::fwrite(frame.data(), 1, static_cast<std::size_t>(n),
out_closer.get()) != static_cast<std::size_t>(n))
                        return std::unexpected(trf(Msg::ErrWriteError, stats.frames));
                    total_bytes += static_cast<std::uint64_t>(n);
                    ++stats.frames;
                }

if (opts.verbose && stats.frames != 0 && (stats.frames % 100u) == 0) {
    i18n::warn(Msg::VerbEncodeProgress, stats.frames);
    // AftenStatus is refreshed per frame by libaften; surface
    // quality/bwcode so those fields are not write-only.
    i18n::warn(Msg::VerbEncodeFrameInfo, stats.frames,
               aften.status.quality, aften.status.bwcode);
}

        if (got < want)
break;  // physical EOF: last partial frame already zero-padded
if (limit_until_sample != 0) {
            const auto p2 = pcmfile_position(&pf);
            if (p2 == static_cast<std::uint64_t>(-1))
                return std::unexpected(std::string(tr(Msg::ErrEncodeSeek)));
            if (p2 >= limit_until_sample)
                break;
        }
    }

    // --- Слив пайплайна ---------------------------------------------
        // libaften буферизует по фрейму на поток; хвост выдаётся только при
// samples == nullptr. Слив обязателен, иначе теряются последние N фреймов.
        for (;;) {
            const int n = aften_encode_frame(&aften, frame.data(), nullptr);
            if (n < 0)
                return std::unexpected(std::string(tr(Msg::ErrEncodeFrame)));
            if (n == 0)
                break;
            if (std::fwrite(frame.data(), 1, static_cast<std::size_t>(n),
out_closer.get()) != static_cast<std::size_t>(n))
                return std::unexpected(trf(Msg::ErrWriteError, stats.frames));
            total_bytes += static_cast<std::uint64_t>(n);
            ++stats.frames;
        }

        std::fflush(out_closer.get());
if (std::ferror(out_closer.get()))
return std::unexpected(std::string(tr(Msg::ErrWriteFlush)));
// release() hands the handle over: fclose cannot double-close via ~ScopedFile.
if (std::fclose(out_closer.release()) != 0)
return std::unexpected(std::string(tr(Msg::ErrWriteFlush)));

if (stats.frames == 0)
        return std::unexpected(trf(Msg::ErrEncodeCannotReadInput,
                                   input_label(opts)));

if (const auto err = atomic_replace_file(tmp.path, opts.output,
                        opts.force)) {
        return std::unexpected(trf(Msg::ErrRenameOutput,
                                   path_to_utf8(opts.output), *err));
    }
    out_guard.commit();

    stats.duration = static_cast<double>(stats.frames) * kSamplesPerFrame
                   / static_cast<double>(sample_rate);
    if (!opts.vbr) {
stats.bitrate_kbps =
static_cast<std::uint32_t>(aften.status.bit_rate);
} else if (stats.duration > 0.0) {
        // VBR: aften.status.bit_rate is the last frame's bitrate,
        // not the average. Compute the average from total bytes
        // and duration.
        stats.bitrate_kbps = static_cast<std::uint32_t>(
            static_cast<double>(total_bytes) * 8.0
            / stats.duration / 1000.0);
    }

    return stats;
}

}  // namespace ac3syncer