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
#include "i18n.hpp"
#include "path_util.hpp"
#include "silence.hpp"
#include "utf8.hpp"

#include <algorithm>
#include <cstdio>
#include <cstddef>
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

// pcm/pcm.h transitively includes common.h, which defines function-like
// macros (MAX, MIN, CLIP, ABS) that shadow C++ standard-library names.
// Undefine them to keep this translation unit clean.
#ifdef MAX
#  undef MAX
#  undef MIN
#  undef CLIP
#  undef ABS
#endif

namespace fs = std::filesystem;

namespace ac3syncer {

namespace {

namespace {

[[nodiscard]] int
parse_raw_format(std::string_view s) noexcept
{
    if (s.empty() || s == "s16le" || s == "s16be") return PCM_SAMPLE_FMT_S16;
    if (s == "s24le" || s == "s24be")                 return PCM_SAMPLE_FMT_S24;
    if (s == "s32le" || s == "s32be")                 return PCM_SAMPLE_FMT_S32;
    if (s == "f32le" || s == "f32be")                 return PCM_SAMPLE_FMT_FLT;
    return PCM_SAMPLE_FMT_UNKNOWN;
}

[[nodiscard]] bool
ends_with_be(std::string_view s) noexcept
{
    return s.size() >= 2 && s.substr(s.size() - 2) == "be";
}

struct FClose {
    std::FILE* f = nullptr;
    FClose() = default;
    ~FClose() { if (f) std::fclose(f); }
    FClose(const FClose&)            = delete;
    FClose& operator=(const FClose&) = delete;
};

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

[[nodiscard]] int
drc_profile_from_name(std::string_view name) noexcept
{
    if (name == "none")           return DYNRNG_PROFILE_NONE;
    if (name == "film-light")     return DYNRNG_PROFILE_FILM_LIGHT;
    if (name == "film-standard")  return DYNRNG_PROFILE_FILM_STANDARD;
    if (name == "music-light")    return DYNRNG_PROFILE_MUSIC_LIGHT;
    if (name == "music-standard") return DYNRNG_PROFILE_MUSIC_STANDARD;
    if (name == "speech")         return DYNRNG_PROFILE_SPEECH;
    return -1;
}

}  // namespace

}  // closes outer anonymous namespace
std::expected<EncodeStats, std::string>
encode_wav_to_ac3(const EncodeOptions& opts)
{
    using i18n::Msg;
    using i18n::tr;
    using i18n::trf;

    // --- Validate output path ---
    std::error_code ec;
    if (fs::is_directory(opts.output, ec))
        return std::unexpected(trf(Msg::ErrOutputIsDirectory,
                                   path_to_utf8(opts.output)));
    if (ec)
        return std::unexpected(trf(Msg::ErrCannotStat,
                                   path_to_utf8(opts.output),
                                   error_message_to_utf8(ec)));
    ec.clear();
    if (fs::exists(opts.output, ec) && !opts.force)
        return std::unexpected(trf(Msg::ErrOutputExists,
                                   path_to_utf8(opts.output)));
    if (ec)
        return std::unexpected(trf(Msg::ErrCannotStat,
                                   path_to_utf8(opts.output),
                                   error_message_to_utf8(ec)));

    if (!opts.input_stdin
            && paths_refer_to_same_file(opts.input, opts.output, ec))
        return std::unexpected(trf(Msg::ErrSameFile,
                                   path_to_utf8(opts.output)));
    if (ec)
        return std::unexpected(trf(Msg::ErrCannotComparePaths,
                                   error_message_to_utf8(ec)));

    // --- Open input (file or stdin) ---
    FClose in_closer;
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
        in_closer.f = open_file_utf8(opts.input, "rb");
        if (!in_closer.f)
            return std::unexpected(trf(Msg::ErrCannotOpenInput,
                                       path_to_utf8(opts.input)));
        in_file = in_closer.f;
    }

    // --- Probe input format (WAV auto-detected, raw fallback) ---
    PcmFile pf{};
    PcmClose pcm_closer{&pf};
    pf.raw_format   = parse_raw_format(opts.raw_format);
    pf.raw_channels = static_cast<int>(opts.raw_channels);
    pf.raw_rate     = static_cast<int>(opts.raw_rate);
    pf.raw_order    = ends_with_be(opts.raw_format)
        ? PCM_BYTE_ORDER_BE : PCM_BYTE_ORDER_LE;
    if (pcmfile_init(&pf, in_file, PCM_SAMPLE_FMT_FLT,
                     PCM_FORMAT_UNKNOWN) != 0)
        return std::unexpected(trf(Msg::ErrEncodeCannotReadInput,
                                   path_to_utf8(opts.input)));

    const int channels    = pf.channels;
    const int sample_rate = pf.sample_rate;

    if (opts.verbose)
        pcmfile_print(&pf, stderr);

    if (channels < 1 || channels > 6)
        return std::unexpected(trf(Msg::ErrEncodeChannels, channels));
    if (opts.channels != 0 && opts.channels != static_cast<std::uint32_t>(channels))
        return std::unexpected(trf(Msg::ErrEncodeChannels, channels));

    // --- AC-3 channel layout ---
    int acmod = -1, lfe = -1;
    if (aften_wav_channels_to_acmod(channels, pf.ch_mask, &acmod, &lfe) != 0)
        return std::unexpected(trf(Msg::ErrEncodeChannels, channels));

    // --- DRC profile ---
    const int drc = drc_profile_from_name(opts.drc_profile);
    if (drc < 0)
        return std::unexpected(trf(Msg::ErrEncodeDrcProfile,
                                   opts.drc_profile));

    // --- Open output ---

    fs::path tmp_path = opts.output;
    tmp_path += ".tmp";
    TempFileGuard out_guard(tmp_path);

    FClose out_closer;
    out_closer.f = open_file_utf8(tmp_path, "wb");
    if (!out_closer.f)
        return std::unexpected(trf(Msg::ErrCannotCreateOutput,
                                   path_to_utf8(opts.output)));

    // --- Encoder setup ---
    AftenContext aften{};
    aften_set_defaults(&aften);
    aften.samplerate       = sample_rate;
    aften.channels         = channels;
    aften.acmod            = acmod;
    aften.lfe              = lfe;
    aften.sample_format    = A52_SAMPLE_FMT_FLT;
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

    aften.params.use_dc_filter       = opts.dc_filter       ? 1 : 0;
    aften.params.use_bw_filter       = opts.bw_filter       ? 1 : 0;
    aften.params.use_lfe_filter      = opts.lfe_filter      ? 1 : 0;
    aften.params.use_block_switching = opts.block_switching ? 1 : 0;

    if (opts.no_simd) {
        std::memset(&aften.system.wanted_simd_instructions, 0,
                    sizeof(aften.system.wanted_simd_instructions));
    }

    if (aften_encode_init(&aften) != 0)
        return std::unexpected(std::string(tr(Msg::ErrEncodeInit)));

    AftenClose aften_closer{&aften};

    // --- Encode loop ---
    constexpr int kSamplesPerFrame = A52_SAMPLES_PER_FRAME;
    std::vector<float> buffer(
        static_cast<std::size_t>(kSamplesPerFrame) * static_cast<std::size_t>(channels));
    std::vector<unsigned char> frame(A52_MAX_CODED_FRAME_SIZE);

    EncodeStats stats;
    stats.sample_rate = static_cast<std::uint32_t>(sample_rate);
    stats.channels    = static_cast<std::uint32_t>(channels);
    std::uint64_t total_bytes = 0;

    while (true) {
        const int got = pcmfile_read_samples(&pf, buffer.data(), kSamplesPerFrame);
        if (got < 0)
            return std::unexpected(std::string(tr(Msg::ErrEncodeRead)));
        if (got == 0)
            break;

        if (got < kSamplesPerFrame) {
            std::fill(buffer.begin() + static_cast<std::ptrdiff_t>(got) * channels,
                      buffer.end(), 0.0f);
        }

        // WAV -> A/52 channel reordering. Delegates to silence.cpp's
        // remap_pcm_channels(), which wraps aften_remap_wav_to_a52().
        const auto pcm_order =
            (pf.file_format == PCM_FORMAT_RAW &&
             opts.raw_order == "mpeg")
                ? PcmChannelOrder::Mpeg
                : PcmChannelOrder::Wav;
        if (!remap_pcm_channels(
                std::span<float>(buffer.data(),
                                 static_cast<std::size_t>(kSamplesPerFrame)
                                     * static_cast<std::size_t>(channels)),
                static_cast<std::uint32_t>(channels),
                static_cast<std::uint8_t>(acmod),
                pcm_order))
        {
            return std::unexpected(std::string(tr(Msg::ErrEncodeRemap)));
        }

        const int n = aften_encode_frame(&aften, frame.data(), buffer.data());
        if (n <= 0)
            return std::unexpected(std::string(tr(Msg::ErrEncodeFrame)));

        if (std::fwrite(frame.data(), 1, static_cast<std::size_t>(n),
                        out_closer.f) != static_cast<std::size_t>(n))
            return std::unexpected(trf(Msg::ErrWriteError, stats.frames));

        total_bytes += static_cast<std::uint64_t>(n);
        ++stats.frames;

        if (opts.verbose && (stats.frames % 100u) == 0)
            i18n::warn(Msg::VerbEncodeProgress, stats.frames);

        if (got < kSamplesPerFrame)
            break;  // last partial frame (already padded with zeros)
    }

    std::fflush(out_closer.f);
    if (std::ferror(out_closer.f))
        return std::unexpected(std::string(tr(Msg::ErrWriteFlush)));

    std::fclose(out_closer.f);
    out_closer.f = nullptr;  // prevent double-close in ~FClose

    if (stats.frames == 0)
        return std::unexpected(trf(Msg::ErrEncodeCannotReadInput,
            opts.input_stdin ? std::string("<stdin>")
                             : path_to_utf8(opts.input)));

    if (const auto err = atomic_replace_file(tmp_path, opts.output,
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
