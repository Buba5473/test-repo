// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// selftest.cpp — регрессионные проверки, встроенные в бинарник.
//
// Покрывает публичный API целиком: seek/position PCM-ридера
// (--skip-ms/--limit-ms), формат-agnostic ремап каналов, полосовые
// фильтры, многопоточный конвейер энкодера и таблицы A/52.
// ---------------------------------------------------------------------------
#include "selftest.hpp"
#include "ac3.hpp"
#include "bitread.hpp"
#include "crc.hpp"
#include "i18n.hpp"
#include "rational.hpp"
#include "silence.hpp"
#include "converter.hpp"
#include "cli.hpp"
#include "encode.hpp"
#include "mem.hpp"
#include "path_util.hpp"
#include <array>
#include <cstdarg>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <span>
#include <string_view>
#include <string>
#include <vector>
#include <utility>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#endif
#if defined(__GNUC__)
#  pragma GCC diagnostic push
/* libaften headers are C99: C-style casts, function-pointer casts
 * and DWORD conversions are legitimate there but trip the strict
 * C++ warning set applied to this translation unit. */
#  pragma GCC diagnostic ignored "-Wold-style-cast"
#  pragma GCC diagnostic ignored "-Wconversion"
#  pragma GCC diagnostic ignored "-Wsign-conversion"
#  pragma GCC diagnostic ignored "-Wcast-function-type"
#  pragma GCC diagnostic ignored "-Wcast-qual"
#elif defined(_MSC_VER)
#  pragma warning(push)
#  pragma warning(disable : 4244 4267 4100)
#endif
extern "C" {
#include "aften.h"
#include "pcm/pcm.h"
#include "filter.h"
#include "coupling.h"
#include "a52.h"   /* A52Context: filter-order wiring */
#include "bitalloc.h" /* a52_frame_size_bits: cross-layer size lock */
}

#include "aften_undef.h"
#if defined(__GNUC__)
#  pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif
/* A52Context embeds A52GlobalThreadSync only when a thread
 * backend is enabled. Including a52.h with a different
 * configuration than libaften was built with shifts every
 * field offset silently, so make the mismatch a hard error. */
#if !defined(HAVE_POSIX_THREADS) && !defined(HAVE_WINDOWS_THREADS)
#  error "a52.h needs libaften threading configuration"
#endif

namespace ac3syncer {
namespace {

bool g_verbose = false;

// Per-check diagnostics are buffered and emitted only when the check fails
// or --selftest runs with --verbose: quiet by default, full detail on error.
std::string g_diag;

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
void diagf(const char* fmt, ...);

void diagf(const char* fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        const std::size_t len = static_cast<std::size_t>(n) < sizeof(buf)
                              ? static_cast<std::size_t>(n)
                              : sizeof(buf) - 1;
        try {
            g_diag.append(buf, len);
        } catch (...) {
            g_diag.clear();
        }
    }
}

void flush_diag(bool ok) noexcept
{
    if (!g_diag.empty() && (g_verbose || !ok))
        std::fputs(g_diag.c_str(), stderr);
    g_diag.clear();
}

void report(const char* name, bool ok) noexcept
{
    flush_diag(ok);
    if (g_verbose || !ok)
        std::fprintf(stderr, "  [%s] %s\n", ok ? "ok" : "FAIL", name);
}

// Shared setup for stereo tests (48 kHz / 2.0 / FLT / 1 thread).
static void st_setup_ctx(AftenContext& s)
{
    aften_set_defaults(&s);
    s.samplerate           = 48000;
    s.channels             = 2;
    s.acmod                = A52_ACMOD_STEREO;
    s.lfe                  = 0;
    s.sample_format        = A52_SAMPLE_FMT_FLT;
    s.verbose              = 0;
    s.system.n_threads     = 1;
    s.params.encoding_mode = AFTEN_ENC_MODE_CBR;
    s.params.bitrate       = 192;
}

// Single pipeline harness. Defined below; declared here so that
// threaded_pipeline_produced() delegates instead of duplicating
// setup/flush. The struct MUST precede this declaration.
struct PipelineRun {
    bool ok = false;
    std::vector<std::vector<std::uint8_t>> frames;
};
PipelineRun run_pipeline(int n_threads, int n_frames, bool dc_filter);
std::filesystem::path st_temp_base(std::string_view tag);


// --- 1. Ремап каналов во всех форматах -----------------------------------
bool check_remap()
{
    bool ok = true;
    // The buffer type must match the sample type: writing through
    // float*/double*/int32_t* into an unsigned char array violates
    // strict aliasing and can miscompile at -O3 + LTO.
    const auto zero_case = [&](auto tag, PcmSampleFormat fmt) {
        using T = decltype(tag);
        bool local = true;
        for (const auto order :
             {PcmChannelOrder::Wav, PcmChannelOrder::Mpeg}) {
            AlignedArray<T> v(8u * 6u);
            if (!v.ok()) {
                diagf("    diag: alloc failed fmt=%d\n",
                      static_cast<int>(fmt));
                return false;
            }
            if (!remap_pcm_channels_raw(v.data(), 8, 6, 7,
                                        order, fmt)) {
                diagf("    diag: raw remap failed fmt=%d "
                      "order=%d\n",
                      static_cast<int>(fmt),
                      static_cast<int>(order));
                local = false;
                continue;
            }
            for (std::size_t i = 0; i < v.size(); ++i) {
                if (v[i] != T{}) {
                    diagf("    diag: nonzero %llu fmt=%d "
                          "order=%d\n",
                          static_cast<unsigned long long>(i),
                          static_cast<int>(fmt),
                          static_cast<int>(order));
                    local = false;
                    break;
                }
            }
        }
        return local;
    };
    ok = zero_case(std::uint8_t{}, PcmSampleFormat::U8)  && ok;
    ok = zero_case(std::int16_t{}, PcmSampleFormat::S16) && ok;
    ok = zero_case(std::int32_t{}, PcmSampleFormat::S20) && ok;
    ok = zero_case(std::int32_t{}, PcmSampleFormat::S24) && ok;
    ok = zero_case(std::int32_t{}, PcmSampleFormat::S32) && ok;
    ok = zero_case(float{},        PcmSampleFormat::F32) && ok;
    ok = zero_case(double{},       PcmSampleFormat::F64) && ok;

    std::array<float, 12> zeros{};
    if (!remap_pcm_channels(std::span<float>(zeros), 6, 7,
                            PcmChannelOrder::Wav)) {
        diagf("    diag: float span remap rejected\n");
        ok = false;
    }
    for (const float v : zeros)
        if (v != 0.0f) {
            diagf("    diag: float span left non-zero\n");
            ok = false;
            break;
        }

    constexpr std::uint32_t kN = 4;
    const auto perm_ok = [&](
        std::uint32_t ch, std::uint8_t acmod,
        PcmChannelOrder order,
        std::initializer_list<std::uint32_t> expect) {
        if (expect.size() != ch) {
            diagf("    diag: expect size %llu != ch %u\n",
                  static_cast<unsigned long long>(expect.size()),
                  static_cast<unsigned>(ch));
            return false;
        }
        std::vector<float> pcm(static_cast<std::size_t>(kN) * ch);
        for (std::uint32_t i = 0; i < kN; ++i)
            for (std::uint32_t c = 0; c < ch; ++c)
                pcm[i * ch + c] = static_cast<float>(c + 1);
        if (!remap_pcm_channels(std::span<float>(pcm), ch,
                                acmod, order)) {
            diagf("    diag: remap failed ch=%u acmod=%u\n",
                  static_cast<unsigned>(ch),
                  static_cast<unsigned>(acmod));
            return false;
        }
        std::size_t k = 0;
        for (std::uint32_t i = 0; i < kN; ++i)
            for (const auto src : expect) {
                const float want = static_cast<float>(src + 1);
            // k — сквозной индекс по всему буферу (не i*ch+k).
                if (pcm[k] != want) {
                    diagf("    diag: ch=%u acmod=%u order=%d "
                          "frame=%llu slot=%llu got=%.0f "
                          "want=%.0f\n",
                          static_cast<unsigned>(ch),
                          static_cast<unsigned>(acmod),
                          static_cast<int>(order),
                          static_cast<unsigned long long>(i),
                          static_cast<unsigned long long>(k % ch),
                          static_cast<double>(pcm[k]),
                          static_cast<double>(want));
                    return false;
                }
                ++k;
            }
        return k == pcm.size();
    };

    ok = perm_ok(6, 7, PcmChannelOrder::Wav,
                 {0, 2, 1, 4, 5, 3}) && ok;
    ok = perm_ok(3, 3, PcmChannelOrder::Wav,  {0, 2, 1}) && ok;
    ok = perm_ok(4, 5, PcmChannelOrder::Wav,  {0, 2, 1, 3}) && ok;
    ok = perm_ok(3, 4, PcmChannelOrder::Wav,  {0, 1, 2}) && ok;
    ok = perm_ok(4, 6, PcmChannelOrder::Wav,  {0, 1, 2, 3}) && ok;
    ok = perm_ok(2, 2, PcmChannelOrder::Wav,  {0, 1}) && ok;
    ok = perm_ok(6, 7, PcmChannelOrder::Mpeg,
                 {1, 0, 2, 3, 4, 5}) && ok;
    ok = perm_ok(3, 4, PcmChannelOrder::Mpeg, {0, 1, 2}) && ok;

    std::vector<std::int16_t> s16(static_cast<std::size_t>(kN) * 6);
    for (std::uint32_t i = 0; i < kN; ++i)
        for (std::uint32_t c = 0; c < 6; ++c)
            s16[i * 6 + c] =
                static_cast<std::int16_t>(1000 * (c + 1));
    if (!remap_pcm_channels_raw(s16.data(), kN, 6, 7,
                                PcmChannelOrder::Wav,
                                PcmSampleFormat::S16)) {
        diagf("    diag: s16 raw remap rejected\n");
        ok = false;
    } else {
        const std::uint32_t want[6] = {0, 2, 1, 4, 5, 3};
        for (std::uint32_t i = 0; i < kN; ++i)
            for (std::uint32_t c = 0; c < 6; ++c) {
                const auto w =
                    static_cast<std::int16_t>(1000 * (want[c] + 1));
                if (s16[i * 6 + c] != w) {
                    diagf("    diag: s16 ch=%u got=%d want=%d\n",
                          static_cast<unsigned>(c),
                          static_cast<int>(s16[i * 6 + c]),
                          static_cast<int>(w));
                    ok = false;
                }
            }
    }
    return ok;
}

// --- 2. Шаблон тишины + собственный CRC ----------------------------------
bool check_silence()
{
    const auto frame = get_silence_frame(48000, 192, 2, 0, 2, false);
    if (frame.size() != 768u)
        return false;
    const auto h = parse_ac3_header(frame);
    if (!h || h->sample_rate != 48000u || h->bitrate_kbps != 192u
        || h->frame_size != frame.size())
        return false;
    const auto crc = verify_frame_crc(frame);
    return crc.has_value() && *crc;
}

// --- 3. Чередование размеров на 44.1 кГц ---------------------------------
bool check_441()
{
    const auto a = get_silence_frame(44100, 192, 2, 0, 2, false);
    if (a.empty())
        return false;
    const auto ha = parse_ac3_header(a);
    if (!ha || ha->fscod != 1)
        return false;
    const std::uint32_t other = (ha->frmsizecod % 2 == 0)
                              ? ha->frame_size + 2u : ha->frame_size - 2u;
    const auto b = get_silence_frame(44100, 192, 2, other, 2, false);
    if (b.size() != other)
        return false;
    const auto crc = verify_frame_crc(b);
    return crc.has_value() && *crc;
}

// --- 4. Многопоточный конвейер: priming + слив ---------------------------
// Один прогон: подаётся feeds кадров, затем слив. Возвращает число
// полученных кадров или -1 при ошибке/несовпадении CRC. Общая реализация
// для check_threaded_encode() и check_threaded_short_input().
int threaded_pipeline_produced(int n_threads, int feeds)
{
    const auto r = run_pipeline(n_threads, feeds, false);
    return r.ok ? static_cast<int>(r.frames.size()) : -1;
}

bool check_threaded_encode()
{
    return threaded_pipeline_produced(2, 8) == 8;
}

// --- 5. PCM seek / position API ------------------------------------------
void put32(std::vector<unsigned char>& v, std::uint32_t x)
{
    v.push_back(static_cast<unsigned char>(x & 0xFFu));
    v.push_back(static_cast<unsigned char>((x >> 8) & 0xFFu));
    v.push_back(static_cast<unsigned char>((x >> 16) & 0xFFu));
    v.push_back(static_cast<unsigned char>((x >> 24) & 0xFFu));
}

void put16(std::vector<unsigned char>& v, std::uint16_t x)
{
    v.push_back(static_cast<unsigned char>(x & 0xFFu));
    v.push_back(static_cast<unsigned char>((x >> 8) & 0xFFu));
}

// Общая часть WAV: fmt-чанк + заголовок data-чанка (без полезного груза).
// Единая точка для build_test_wav() и check_wav_chunks().
void put_wav_fmt_data(std::vector<unsigned char>& wav,
                      std::uint32_t rate, std::uint32_t ch,
                      std::uint32_t data_bytes)
{
    for (const char c : std::string("fmt "))
        wav.push_back(static_cast<unsigned char>(c));
    put32(wav, 16u);
    put16(wav, 1u);
    put16(wav, static_cast<std::uint16_t>(ch));
    put32(wav, rate);
    put32(wav, rate * ch * 2u);
    put16(wav, static_cast<std::uint16_t>(ch * 2u));
    put16(wav, 16u);
    for (const char c : std::string("data"))
        wav.push_back(static_cast<unsigned char>(c));
    put32(wav, data_bytes);
}

// Определение ниже; объявлено здесь, чтобы check_pcm_api() мог
// переиспользовать билдер вместо третьей копии WAV-заголовка.
std::vector<unsigned char> build_test_wav(std::uint32_t rate,
                                          std::uint32_t ch,
                                          std::uint32_t nsmp);

// --- 24-bit PCM: byte order and the last sample ---
bool check_pcm_24bit_order()
{
    const std::int32_t vals[4] =
        { 0x123456, -0x234567, 0x000001, -0x123457 };
    bool ok = true;
    for (int be = 0; be < 2 && ok; ++be) {
        std::vector<unsigned char> raw;
        for (const auto v : vals) {
            const auto u = static_cast<std::uint32_t>(v) & 0xFFFFFFu;
            if (be) {
                raw.push_back(static_cast<unsigned char>(u >> 16));
                raw.push_back(static_cast<unsigned char>(u >> 8));
                raw.push_back(static_cast<unsigned char>(u));
            } else {
                raw.push_back(static_cast<unsigned char>(u));
                raw.push_back(static_cast<unsigned char>(u >> 8));
                raw.push_back(static_cast<unsigned char>(u >> 16));
            }
        }
        std::FILE* f = std::tmpfile();
        if (!f) return false;
        const bool wr =
            std::fwrite(raw.data(), 1, raw.size(), f) == raw.size();
        std::rewind(f);
        if (!wr) { std::fclose(f); return false; }
        PcmFile pf{};
        pf.raw_format   = PCM_SAMPLE_FMT_S24;
        pf.raw_channels = 1;
        pf.raw_rate     = 48000;
        pf.raw_byte_order    = be ? PCM_BYTE_ORDER_BE : PCM_BYTE_ORDER_LE;
        if (pcmfile_init(&pf, f, PCM_SAMPLE_FMT_FLT,
                         PCM_FORMAT_UNKNOWN) != 0) {
            std::fclose(f);
            return false;
        }
        float out[4] = {0, 0, 0, 0};
        if (pcmfile_read_samples(&pf, out, 4) != 4) ok = false;
        for (int i = 0; i < 4 && ok; ++i) {
            const float want =
                static_cast<float>(vals[i]) / 8388608.0f;
            if (out[i] != want) {
                diagf("    diag: s24%s [%d] got %.9f want %.9f\n",
                      be ? "be" : "le", i,
                      static_cast<double>(out[i]),
                      static_cast<double>(want));
                ok = false;
            }
        }
        pcmfile_close(&pf);
        std::fclose(f);
    }
    return ok;
}

bool check_pcm_api()
{
    constexpr std::uint32_t kFrames = 4096;
    constexpr std::uint32_t kRate   = 48000;
    const auto wav = build_test_wav(kRate, 2u, kFrames);
    std::FILE* f = std::tmpfile();
    if (!f) return false;
    const bool written = std::fwrite(wav.data(), 1, wav.size(), f) == wav.size();
    std::rewind(f);
    if (!written) { std::fclose(f); return false; }

    PcmFile pf{};
    bool ok = pcmfile_init(&pf, f, PCM_SAMPLE_FMT_S16, PCM_FORMAT_UNKNOWN) == 0
           && pf.file_format == PCM_FORMAT_WAVE
           && pf.channels == 2
           && pf.sample_rate == static_cast<int>(kRate);

    std::vector<std::int16_t> buf(4096);
    if (ok) ok = pcmfile_read_samples(&pf, buf.data(), 1024) == 1024
              && pcmfile_position(&pf) == 1024;
    if (ok) ok = pcmfile_seek_samples(&pf, 0, PCM_SEEK_SET) == 0
              && pcmfile_position(&pf) == 0
              && pcmfile_position_time_ms(&pf) == 0;
    if (ok) ok = pcmfile_read_samples(&pf, buf.data(), 256) == 256
              && pcmfile_position(&pf) == 256;
    if (ok) ok = pcmfile_seek_samples(&pf, 100, PCM_SEEK_CUR) == 0
              && pcmfile_position(&pf) == 356;
    if (ok) ok = pcmfile_seek_time_ms(&pf, 0, PCM_SEEK_SET) == 0
              && pcmfile_position(&pf) == 0;
    if (ok) ok = pcmfile_seek_samples(&pf, 0, PCM_SEEK_END) == 0
              && pcmfile_position(&pf) == kFrames;
    if (ok) ok = pcmfile_read_samples(&pf, buf.data(), 16) == 0;
    if (ok) ok = pcmfile_seek_set(&pf, pf.data_start) == 0
              && pcmfile_position(&pf) == 0;

    // Отрицательные offset от END/CUR поддерживаются (fseek-семантика).
if (ok) ok = pcmfile_seek_samples(&pf, -100, PCM_SEEK_END) == 0
&& pcmfile_position(&pf) == kFrames - 100u;
if (ok) ok = pcmfile_seek_samples(&pf, -50, PCM_SEEK_CUR) == 0
&& pcmfile_position(&pf) == kFrames - 150u;
if (ok) ok = pcmfile_seek_samples(&pf, -100000, PCM_SEEK_END) == 0
&& pcmfile_position(&pf) == 0;
if (ok) ok = pcmfile_seek_samples(&pf, 100000, PCM_SEEK_CUR) == 0
&& pcmfile_position(&pf) == kFrames;
pcmfile_close(&pf);
std::fclose(f);
return ok;
}

// --- 6. Таблицы A/52 и рациональная арифметика ---------------------------
bool check_tables()
{
    for (std::uint8_t f = 0; f < 3; ++f) {
        const std::uint32_t rate = (f == 0) ? 48000u : (f == 1) ? 44100u : 32000u;
        for (std::uint8_t sz = 0; sz < AC3SYNCER_AC3_FRMSIZECOD_COUNT; ++sz) {
            const auto size = frame_size_from_codes(f, sz);
            if (!size || !is_valid_frame_size(*size)
                || !is_frame_size_for_rate(rate, *size))
                return false;
        }
    }
    // Единый источник битрейтов: kAc3Bitrates -> kBitrateKbps (ac3.cpp).
        // Синтетический заголовок на каждый frmsizecod сверяет обе таблицы
        // и парность кодов: расхождение ловится здесь, а не в CLI.
        if (kAc3Bitrates.size() != AC3SYNCER_AC3_BITRATE_COUNT)
return false;
// Cross-layer lock: first-party table vs libaften's a52_bitratetab.
for (std::size_t i = 0; i < kAc3Bitrates.size(); ++i)
if (static_cast<unsigned>(a52_bitratetab[i])
!= static_cast<unsigned>(kAc3Bitrates[i])) {
diagf("    diag: bitrate table mismatch at %llu\n",
static_cast<unsigned long long>(i));
return false;
}
// Cross-layer lock for the SIZE table as well: kFrameSizeWords
// (ac3.cpp, transcribed from A/52 Table 5.18) vs libaften's frmsizetab,
// which is DERIVED from bitrate*96000/rate. Locking only the bitrate
// lists left all 114 sizes unchecked against the encoder.
bitalloc_init();   // idempotent table construction; fills frmsizetab
for (std::uint8_t f = 0; f < 3; ++f) {
for (std::uint8_t sz = 0; sz < AC3SYNCER_AC3_FRMSIZECOD_COUNT; ++sz) {
const auto bytes = frame_size_from_codes(f, sz);
const unsigned bits = a52_frame_size_bits(sz, f);
if (!bytes || *bytes * 8u != bits) {
diagf("    diag: size table mismatch fscod %u frmsizecod %u: "
"%u bytes vs %u bits\n",
static_cast<unsigned>(f), static_cast<unsigned>(sz),
bytes ? *bytes : 0u, bits);
return false;
}
}
}
for (const auto b : kAc3Bitrates)
            if (!is_standard_ac3_bitrate(b))
                return false;
        if (is_standard_ac3_bitrate(0) || is_standard_ac3_bitrate(100))
            return false;
        for (std::uint8_t f = 0; f < 3; ++f) {
            for (std::uint8_t sz = 0; sz < AC3SYNCER_AC3_FRMSIZECOD_COUNT; ++sz) {
                std::array<std::uint8_t, AC3_MIN_HEADER_BYTES> h{};
                h[0] = static_cast<std::uint8_t>(AC3_SYNCWORD >> 8);
h[1] = static_cast<std::uint8_t>(AC3_SYNCWORD & 0xFF);
                h[4] = static_cast<std::uint8_t>((f << 6) | sz);
                h[5] = static_cast<std::uint8_t>(8u << 3);   // bsid 8, bsmod 0
                h[6] = static_cast<std::uint8_t>(2u << 5);   // acmod 2, lfeon 0
                const auto p = parse_ac3_header(h);
                const auto want =
                    static_cast<std::uint32_t>(kAc3Bitrates[sz / 2u]);
                if (!p || p->bitrate_kbps != want
                    || !is_standard_ac3_bitrate(p->bitrate_kbps)) {
                    diagf("    diag: fscod %u frmsizecod %u bitrate %u != %u\n",
                          static_cast<unsigned>(f), static_cast<unsigned>(sz),
                          p ? static_cast<unsigned>(p->bitrate_kbps) : 0u,
                          static_cast<unsigned>(want));
                    return false;
                }
            }
        }

    // The A/52 mixlev layout must agree with the encoder's
    // frame_bits_inc[8] table (dual mono adds a second program).
    constexpr unsigned kInc[8] = {8, 0, 2, 2, 2, 4, 2, 4};
    for (unsigned a = 0; a < 8; ++a) {
        const unsigned want = acmod_mixlev_bits(
            static_cast<std::uint8_t>(a)) + (a == 0 ? 8u : 0u);
        if (want != kInc[a]) {
            diagf("    diag: acmod %u mixlev %u != %u\n",
                  a, want, kInc[a]);
            return false;
        }
    }
    if (frame_size_from_codes(3, 0).has_value()) return false;
    if (is_valid_frame_size(129)) return false;
    // нечётный
    if (!is_valid_frame_size(768)) return false;
    if (a52_cpl_leak(0) != 768 || a52_cpl_leak(7) != 2560)
        return false;

    const auto pal  = Rational::parse_alias("pal");
    const auto film = Rational::parse_alias("ntsc-film");
    if (!pal || !film || pal->num != 25 || film->num != 24000 || film->den != 1001)
        return false;
    if (Rational::parse("0x1p4") || Rational::parse("inf") || Rational::parse("-1"))
        return false;
    const auto half = Rational::parse(".5");
    return half && half->num == 1 && half->den == 2;
}

// --- 7. MDCT: инвариант аргументов пост-поворота + SIMD bit-exact ---
bool check_mdct()
{
    return aften_mdct_selftest() == 0;
}

// --- Фильтры: все семейства, DC-фильтр, WAV, конвертация --------------
constexpr int kFiltRate = 48000;
constexpr int kFiltN    = 4096;

float filter_gain(FilterID id, FilterType type, float fc,
                  float width, float hz, int taps = 0)
{
    FilterContext f{};
    f.type       = type;
    f.cascaded   = 0;
    f.cutoff     = static_cast<FLOAT>(fc);
    f.cutoff2    = static_cast<FLOAT>(width);
    f.samplerate = static_cast<FLOAT>(kFiltRate);
    f.taps       = taps;
    if (filter_init(&f, id) != 0)
        return -1.0f;

    const std::size_t n = static_cast<std::size_t>(kFiltN);
    std::vector<FLOAT> in(n), out(n);
    for (std::size_t i = 0; i < n; ++i) {
        const float fi = static_cast<float>(i);
        in[i] = static_cast<FLOAT>(
            std::sin(2.0f * 3.14159265f * hz * fi
                     / static_cast<float>(kFiltRate)));
    }
    filter_run(&f, out.data(), in.data(), kFiltN);
    filter_close(&f);

    double acc = 0.0;
    for (std::size_t i = n / 2; i < n; ++i) {
        const double v = static_cast<double>(out[i]);
        acc += v * v;
    }
    return static_cast<float>(
        std::sqrt(acc / static_cast<double>(n / 2)) / 0.707106781186547524);
}

bool check_filters()
{
    const float notch_at   = filter_gain(FILTER_ID_BIQUAD_II, FILTER_TYPE_BANDSTOP, 1000.0f, 100.0f, 1000.0f);
    const float notch_pass = filter_gain(FILTER_ID_BIQUAD_II, FILTER_TYPE_BANDSTOP, 1000.0f, 100.0f, 4000.0f);
    const float band_at    = filter_gain(FILTER_ID_BIQUAD_II, FILTER_TYPE_BANDPASS, 1000.0f, 100.0f, 1000.0f);
    const float band_off   = filter_gain(FILTER_ID_BIQUAD_II, FILTER_TYPE_BANDPASS, 1000.0f, 100.0f, 8000.0f);
    const float allpass    = filter_gain(FILTER_ID_BIQUAD_II, FILTER_TYPE_ALLPASS,  1000.0f, 100.0f, 1000.0f);
    const float bq1_at     = filter_gain(FILTER_ID_BIQUAD_I,  FILTER_TYPE_LOWPASS, 1000.0f, 0.0f, 1000.0f);
    const float bq2_at     = filter_gain(FILTER_ID_BIQUAD_II, FILTER_TYPE_LOWPASS, 1000.0f, 0.0f, 1000.0f);
    const float bq1_off    = filter_gain(FILTER_ID_BIQUAD_I,  FILTER_TYPE_LOWPASS, 1000.0f, 0.0f, 8000.0f);
    const float bw1_at     = filter_gain(FILTER_ID_BUTTERWORTH_I,  FILTER_TYPE_LOWPASS, 1000.0f, 0.0f, 1000.0f);
    const float bw2_at     = filter_gain(FILTER_ID_BUTTERWORTH_II, FILTER_TYPE_LOWPASS, 1000.0f, 0.0f, 1000.0f);
    const float bw1_off    = filter_gain(FILTER_ID_BUTTERWORTH_I,  FILTER_TYPE_LOWPASS, 1000.0f, 0.0f, 8000.0f);
    const float bw2_off    = filter_gain(FILTER_ID_BUTTERWORTH_II, FILTER_TYPE_LOWPASS, 1000.0f, 0.0f, 8000.0f);
    const float op_lp      = filter_gain(FILTER_ID_ONEPOLE, FILTER_TYPE_LOWPASS,  1000.0f, 0.0f, 1000.0f);
    const float op_lp_off  = filter_gain(FILTER_ID_ONEPOLE, FILTER_TYPE_LOWPASS,  1000.0f, 0.0f, 8000.0f);
    const float op_hp      = filter_gain(FILTER_ID_ONEPOLE, FILTER_TYPE_HIGHPASS, 1000.0f, 0.0f, 8000.0f);
    const float op_hp_at   = filter_gain(FILTER_ID_ONEPOLE, FILTER_TYPE_HIGHPASS, 1000.0f, 0.0f, 1000.0f);

    const auto near_fn = [](float a, float b, float tol) {
        return a >= 0.0f && b >= 0.0f && std::fabs(a - b) < tol;
    };

    // --- diagnostic output (buffered, see diagf/flush_diag) ---
    struct { const char* name; float val; bool ok; } diag[] = {
        {"notch_at   (want <0.15)",      notch_at,   notch_at >= 0.0f && notch_at < 0.15f},
        {"notch_pass (want >0.90)",      notch_pass, notch_pass > 0.90f},
        {"band_at    (want >0.85)",      band_at,    band_at > 0.85f},
        {"band_off   (want <0.15)",      band_off,   band_off < 0.15f},
        {"allpass    (want 0.90..1.10)", allpass,    allpass > 0.90f && allpass < 1.10f},
        {"bq1_at     (want 0.85..1.15)", bq1_at,     bq1_at > 0.85f && bq1_at < 1.15f},
        {"bq2_at     (want 0.85..1.15)", bq2_at,     bq2_at > 0.85f && bq2_at < 1.15f},
        {"bq1_near_bq2 (tol 0.02)",      bq1_at - bq2_at, near_fn(bq1_at, bq2_at, 0.02f)},
        {"bq1_off    (want <0.20)",      bq1_off,    bq1_off < 0.20f},
        {"bw1_at     (want 0.55..0.90)", bw1_at,     bw1_at > 0.55f && bw1_at < 0.90f},
        {"bw2_at     (want 0.55..0.90)", bw2_at,     bw2_at > 0.55f && bw2_at < 0.90f},
        {"bw1_near_bw2 (tol 0.02)",      bw1_at - bw2_at, near_fn(bw1_at, bw2_at, 0.02f)},
        {"bw1_off    (want <0.03)",      bw1_off,    bw1_off < 0.03f},
        {"bw2_off    (want <0.03)",      bw2_off,    bw2_off < 0.03f},
        {"1st-2nd off (want >0.08)",     op_lp_off - bw2_off,
         op_lp_off - bw2_off > 0.08f},
        {"op_lp      (want 0.55..0.95)", op_lp,      op_lp > 0.55f && op_lp < 0.95f},
        {"op_lp_off  (want <0.30)",      op_lp_off,  op_lp_off < 0.30f},
        {"op_hp      (want 0.85..1.15)", op_hp,      op_hp > 0.85f && op_hp < 1.15f},
        {"op_hp_at   (want 0.50..0.95)", op_hp_at,   op_hp_at > 0.50f && op_hp_at < 0.95f},
    };
    for (const auto& d : diag)
        diagf("    %-36s = %8.4f  %s\n", d.name,
              static_cast<double>(d.val), d.ok ? "ok" : "FAIL");
    // --- end diagnostic ---

    return notch_at >= 0.0f && notch_at < 0.15f
        && notch_pass > 0.90f
        && band_at    > 0.85f && band_off < 0.15f
        && allpass    > 0.90f && allpass  < 1.10f
        && near_fn(bq1_at, bq2_at, 0.02f)
        && bq1_at > 0.85f && bq1_at < 1.15f && bq1_off < 0.20f
        && near_fn(bw1_at, bw2_at, 0.02f)
        && bw1_at > 0.55f && bw1_at < 0.90f && bw1_off < 0.20f
        && op_lp > 0.55f && op_lp < 0.95f && op_lp_off < 0.30f
        && op_hp > 0.85f && op_hp < 1.15f
        && op_hp_at > 0.50f && op_hp_at < 0.95f;
}

// --bw-filter-order 1 must install a true first-order low-pass.
// It used to select FILTER_ID_BUTTERWORTH_I, which is Direct
// Form I of the SAME second-order curve. cascaded == 0 is
// observable proof that the one-pole section was chosen.
bool check_bw_filter_order()
{
    bool ok = true;
    for (int order = 1; order <= 2; ++order) {
        AftenContext s{};
        st_setup_ctx(s);
        s.params.bwcode = 0;
        s.params.use_bw_filter = 1;
        s.params.bw_filter_order = order;
        if (aften_encode_init(&s) != 0) {
            aften_encode_close(&s);
            diagf("    diag: init failed order %d\n", order);
            return false;
        }
        auto* ctx = static_cast<A52Context*>(s.private_context);
        const int want = (order == 1) ? 0 : 1;
        const int got = ctx ? ctx->bw_filter[0].cascaded : -1;
        if (got != want) {
diagf("    diag: order %d cascaded=%d (want %d) filter=%s\n",
order, got, want,
ctx ? filter_name(&ctx->bw_filter[0]) : "none");
ok = false;
}
        aften_encode_close(&s);
    }
    return ok;
}

bool check_dc_filter()
{
    constexpr std::size_t kN = 48000;
    std::vector<FLOAT> in(kN, static_cast<FLOAT>(0.5)), out(kN);
    const auto run = [&](FilterType type, float fc) {
        FilterContext f{};
        f.type = type;
        f.cascaded = 0;
        f.cutoff = static_cast<FLOAT>(fc);
        f.samplerate = static_cast<FLOAT>(48000);
        if (filter_init(&f, FILTER_ID_ONEPOLE) != 0)
            return false;
        filter_run(&f, out.data(), in.data(), static_cast<int>(kN));
        filter_close(&f);
        return true;
    };
    if (!run(FILTER_TYPE_HIGHPASS, 3.0f))
        return false;
    double residual = 0.0;
    for (std::size_t i = kN / 2; i < kN; ++i)
        residual += std::fabs(static_cast<double>(out[i]));
    residual /= static_cast<double>(kN / 2);

    if (!run(FILTER_TYPE_LOWPASS, 1000.0f))
        return false;
    double dc = 0.0;
    for (std::size_t i = kN / 2; i < kN; ++i)
        dc += static_cast<double>(out[i]);
    dc /= static_cast<double>(kN / 2);

    return residual < 0.01 && dc > 0.45 && dc < 0.55;
}

bool probe_wav_bytes(const std::vector<unsigned char>& wav, int* ch, int* rate)
{
    std::FILE* f = std::tmpfile();
    if (!f) return false;
    const bool wr = std::fwrite(wav.data(), 1, wav.size(), f) == wav.size();
    std::rewind(f);
    if (!wr) { std::fclose(f); return false; }
    PcmFile pf{};
    const int rc = pcmfile_init(&pf, f, PCM_SAMPLE_FMT_S16, PCM_FORMAT_UNKNOWN);
    if (rc == 0) { if (ch) *ch = pf.channels; if (rate) *rate = pf.sample_rate; }
    pcmfile_close(&pf);
    std::fclose(f);
    return rc == 0;
}

bool check_wav_chunks()
{
    const std::uint32_t data_bytes = 1024u * 2u * 2u;
    std::vector<unsigned char> wav;
    const auto tag = [&](const char* s) {
        for (const char* p = s; *p; ++p)
            wav.push_back(static_cast<unsigned char>(*p));
    };
    tag("RIFF"); put32(wav, 0); tag("WAVE");
    tag("LIST"); put32(wav, 3);
    wav.push_back('a'); wav.push_back('b'); wav.push_back('c'); wav.push_back(0);
    put_wav_fmt_data(wav, 48000u, 2u, data_bytes);
    wav.insert(wav.end(), data_bytes, 0u);
    int ch = 0, rate = 0;
    if (!probe_wav_bytes(wav, &ch, &rate)) return false;
    if (ch != 2 || rate != 48000) return false;

    std::vector<unsigned char> bad;
    const auto tag2 = [&](const char* s) {
        for (const char* p = s; *p; ++p)
            bad.push_back(static_cast<unsigned char>(*p));
    };
    tag2("RIFF"); put32(bad, 12); tag2("WAVE");
    tag2("JUNK"); put32(bad, 0);
    return !probe_wav_bytes(bad, nullptr, nullptr);
}

bool write_frames(const std::filesystem::path& p,
                  std::span<const std::uint8_t> f, int n)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    for (int i = 0; i < n; ++i)
        out.write(reinterpret_cast<const char*>(f.data()),
                  static_cast<std::streamsize>(f.size()));
    out.close();
    return static_cast<bool>(out);
}

bool check_convert_pipeline()
{
    namespace fs = std::filesystem;
    const auto tpl = get_silence_frame(48000, 192, 2, 0, 2, false);
    if (tpl.size() != 768u) {
        diagf("    diag: tpl.size()=%llu (want 768)\n",
              static_cast<unsigned long long>(tpl.size()));
        return false;
    }
    const auto base = st_temp_base("pipe");
    if (base.empty()) return false;
    std::error_code ec;

    fs::path p_src = base; p_src += "_src.ac3";
    fs::path p_dst = base; p_dst += "_dst.ac3";
    fs::path p_bad = base; p_bad += "_bad.ac3";
    fs::path p_fix = base; p_fix += "_fix.ac3";
    TempFileGuard g_src, g_dst, g_bad, g_fix;

    constexpr int kFrames = 960;
    if (!write_frames(p_src, tpl, kFrames)) return false;
    g_src.arm(p_src);

    ConvertOptions co;
    co.input    = p_src;
    co.output   = p_dst;
    co.from_fps = *Rational::parse_alias("pal");
    co.to_fps   = *Rational::parse_alias("ntsc-film");
    const auto r = convert(co);
    if (!r) {
        diagf("    diag: first convert failed: %s\n", r.error().c_str());
        return false;
    }
    g_dst.arm(p_dst);
    if (r->input_frames != static_cast<std::uint64_t>(kFrames)) {
        diagf("    diag: first input_frames=%llu (want %d)\n",
              static_cast<unsigned long long>(r->input_frames), kFrames);
        return false;
    }
    if (r->output_frames != 1001u) {
        diagf("    diag: first output_frames=%llu (want 1001)\n",
              static_cast<unsigned long long>(r->output_frames));
        return false;
    }
    const auto out_size = fs::file_size(p_dst, ec);
    if (ec || out_size != 1001u * tpl.size()) {
        diagf("    diag: out_size=%llu (want %llu)\n",
              static_cast<unsigned long long>(out_size),
              static_cast<unsigned long long>(1001u * tpl.size()));
        return false;
    }

    AlignedArray<std::uint8_t> raw(
        static_cast<std::size_t>(kFrames) * tpl.size());
    if (!raw.ok()) return false;
    {
        std::ifstream in(p_src, std::ios::binary);
        if (!in) return false;
        in.read(reinterpret_cast<char*>(raw.data()),
                static_cast<std::streamsize>(raw.size()));
        if (static_cast<std::size_t>(in.gcount()) != raw.size()) {
            diagf("    diag: read %llu bytes (want %llu)\n",
                  static_cast<unsigned long long>(in.gcount()),
                  static_cast<unsigned long long>(raw.size()));
            return false;
        }
    }
    const std::size_t fsz = tpl.size();
    raw[10 * fsz + 200] = static_cast<std::uint8_t>(raw[10 * fsz + 200] ^ 0xFFu);
    std::memset(raw.data() + 20 * fsz, 0, fsz);
    if (!write_frames(p_bad,
                      std::span<const std::uint8_t>(raw.data(), raw.size()), 1)) {
        diagf("    diag: write_frames(p_bad) failed\n");
        return false;
    }
    g_bad.arm(p_bad);

    ConvertOptions ro;
    ro.input    = p_bad;
    ro.output   = p_fix;
    ro.from_fps = Rational(25);
    ro.to_fps   = Rational(25);
    ro.repair   = true;
    const auto rr = convert(ro);
    if (!rr) {
        diagf("    diag: repair convert failed: %s\n", rr.error().c_str());
        return false;
    }
    g_fix.arm(p_fix);
    diagf("    diag: repair out=%llu (want %d) silenced=%llu (want 2) "
          "skipped=%llu (want 0)\n",
          static_cast<unsigned long long>(rr->output_frames), kFrames,
          static_cast<unsigned long long>(rr->silenced_frames),
          static_cast<unsigned long long>(rr->skipped_frames));

    return rr->output_frames == static_cast<std::uint64_t>(kFrames)
        && rr->silenced_frames == 2u
        && rr->skipped_frames == 0u;
}

// --- VBR: размеры фреймов меняются, каждый кадр самодостаточен --------
bool check_vbr_stream()
{
AftenContext s{};
st_setup_ctx(s);
s.params.encoding_mode = AFTEN_ENC_MODE_VBR;
s.params.quality = 240;
s.params.bitrate = 0;   // VBR: без CBR-капа (st_setup_ctx ставит 192)
    if (aften_encode_init(&s) != 0) {
        aften_encode_close(&s);
        return false;
    }
    std::vector<float> pcm(static_cast<std::size_t>(A52_SAMPLES_PER_FRAME) * 2u);
    std::array<unsigned char, A52_MAX_CODED_FRAME_SIZE> out{};
    bool ok = true, varied = false;
    int produced = 0;
    std::uint32_t first = 0;

    for (int f = 0; f < 12 && ok; ++f) {
        const double amp = (f % 3 == 0) ? 0.02 : 0.9;
        for (std::size_t i = 0; i < pcm.size(); ++i) {
            const double t = static_cast<double>(
                f * A52_SAMPLES_PER_FRAME + static_cast<int>(i) / 2) / 48000.0;
            pcm[i] = static_cast<float>(
                amp * std::sin(2.0 * 3.14159265358979 * 1000.0 * t)
              + amp * 0.3 * std::sin(2.0 * 3.14159265358979 * 7000.0 * t));
        }
        const int n = aften_encode_frame(&s, out.data(), pcm.data());
        if (n <= 0) { ok = false; break; }
        const std::span<const unsigned char> fr(out.data(),
                                                static_cast<std::size_t>(n));
        const auto h = parse_ac3_header(fr);
        if (!h || h->frame_size != fr.size()) { ok = false; break; }
        const auto crc = verify_frame_crc(fr);
        if (!crc.has_value() || !*crc) { ok = false; break; }
        if (first == 0) first = h->frame_size;
        else if (h->frame_size != first) varied = true;
        ++produced;
    }
    aften_encode_close(&s);
    return ok && produced == 12 && varied;
}

// --- Экспоненты set 0 (--expstr-best): поток остаётся корректным AC-3 ---
bool check_expstr_best()
{
    AftenContext s{};
    st_setup_ctx(s);
    s.params.expstr_best = 1;
    if (aften_encode_init(&s) != 0) {
        aften_encode_close(&s);
        return false;
    }
    std::vector<float> pcm(
        static_cast<std::size_t>(A52_SAMPLES_PER_FRAME) * 2u, 0.0f);
    std::array<unsigned char, A52_MAX_CODED_FRAME_SIZE> out{};
    bool ok = true;
    int produced = 0;
    for (int f = 0; f < 4 && ok; ++f) {
        const int n = aften_encode_frame(&s, out.data(), pcm.data());
        if (n <= 0) { ok = false; break; }
        const std::span<const unsigned char> fr(
            out.data(), static_cast<std::size_t>(n));
        const auto h = parse_ac3_header(fr);
        if (!h || h->frame_size != fr.size()) { ok = false; break; }
        const auto crc = verify_frame_crc(fr);
        if (!crc.has_value() || !*crc) { ok = false; break; }
        ++produced;
    }
    aften_encode_close(&s);
    return ok && produced == 4;
}

// --- Метаданные A/52: парсер + наследование шаблоном тишины ----------
bool check_metadata()
{
const auto f = get_silence_frame(48000, 192, 2, 0, 2, false);
if (f.empty()) return false;
const auto m = parse_ac3_metadata(f);
if (!m || m->dialnorm != 31 || m->xbsi1e || m->xbsi2e) return false;

// Значения по умолчанию должны воспроизводить прежнее поведение.
Ac3Metadata want{};
want.dialnorm = 27;
want.dsurmod  = 2;
const auto g = get_silence_frame(48000, 192, 2, 0, 2, false, want, 0);
if (g.size() != f.size()) return false;
const auto m2 = parse_ac3_metadata(g);
if (!m2 || m2->dialnorm != 27 || m2->dsurmod != 2) return false;
const auto crc = verify_frame_crc(g);
if (!crc.has_value() || !*crc) return false;

// bsid 6 (alternate bit stream syntax) наследуется через xbsi.
Ac3Metadata alt{};
alt.xbsi1e = true;
const auto h = get_silence_frame(48000, 192, 2, 0, 2, false, alt, 0);
const auto hh = parse_ac3_header(h);
const auto hm = parse_ac3_metadata(h);
if (!hh || hh->bsid != 6 || !hm || !hm->xbsi1e) return false;
const auto hcrc = verify_frame_crc(h);
if (!hcrc.has_value() || !*hcrc) return false;

// LRU не должен путать конфигурации: исходный шаблон неизменен.
const auto f2 = get_silence_frame(48000, 192, 2, 0, 2, false);
const auto m3 = parse_ac3_metadata(f2);
return m3 && m3->dialnorm == 31 && f2.size() == f.size();
}

// --- 8. Каталоги сообщений ----------------------------------------------
bool check_catalogs()
{
    try {
        i18n::validate_catalogs();
    } catch (...) {
        return false;
    }
    // Emptiness and placeholder parity are verified by validate_catalogs().
    return true;
    }
    // --- CLI parser contract (no file I/O) --------------------------------
    bool check_cli_parse()
    {
        const auto parse = [](std::initializer_list<const char*> a) {
            std::vector<std::string> args;
            args.emplace_back("AC3Syncer");
            for (const char* s : a) args.emplace_back(s);
            return cli::parse(args);
        };
        auto r = parse({"--from", "pal", "--to", "ntsc-film", "in.ac3", "out.ac3"});
        if (!r || !r->from_fps || r->from_fps->num != 25) return false;
        r = parse({"--from=25", "--to=24000/1001", "in", "out"});
        if (!r || !r->to_fps || r->to_fps->den != 1001) return false;
        if (parse({"in", "out"})) return false;
        if (parse({"--info", "--encode", "a", "b"})) return false;
        if (parse({"--info", "--from", "25", "a"})) return false;
        if (parse({"--bitrate", "448", "in", "out"})) return false;
        if (parse({"--encode", "--quality", "300", "a", "b"})) return false;
        if (parse({"--encode", "--vbr", "--bitrate", "448", "a", "b"})) return false;
        if (parse({"--encode", "--bwcode", "-2", "--vbr", "a", "b"})) return false;
        if (parse({"--from", "25", "--to", "25", "--frame-size", "129", "a", "b"})) return false;
        if (parse({"--lang", "xx", "--info", "a"})) return false;
        if (parse({"--lang", "--verbose", "--info", "a"})) return false;
        r = parse({"--encode", "--bwcode", "-1", "a", "b"});
        if (!r || r->enc.bwcode != -1) return false;
        r = parse({"--info", "a"});
        if (!r || !r->info_only) return false;
        r = parse({"--from", "25", "--to", "25", "--", "-weird", "out"});
        if (!r || r->input != std::filesystem::path("-weird")) return false;
    // Значение не должно поглощать следующий флаг.
    if (parse({"--encode", "--bitrate", "--vbr", "a", "b"})) return false;
    if (parse({"--from", "--to", "25", "a", "b"})) return false;
    r = parse({"--encode", "--bw-filter", "--bw-filter-order", "1", "a", "b"});
    if (!r || r->enc.bw_filter_order != 1) return false;
    if (parse({"--encode", "--bw-filter-order", "3", "a", "b"}))
        return false;
    r = parse({"--encode", "--hum-filter", "50",
               "--hum-width", "12", "a", "b"});
    if (!r || r->enc.hum_width != 12) return false;
    if (parse({"--encode", "--hum-width", "12", "a", "b"}))
        return false;
    if (parse({"--from", "25", "--to", "25", "a", "-"}))
        return false;
    if (parse({"--encode", "a", "-"})) return false;
// --selftest filter: только форма '='; пробел отклоняется.
if (parse({"--selftest", "threaded"})) return false;
r = parse({"--selftest=threaded"});
if (!r || !r->show_selftest || r->selftest_filter != "threaded") return false;
r = parse({"--selftest"});
if (!r || !r->show_selftest || !r->selftest_filter.empty()) return false;
r = parse({"--selftest=a", "--selftest"});
    if (!r || !r->selftest_filter.empty()) return false;
    r = parse({"--selftest", "--selftest=a"});
    if (!r || r->selftest_filter != "a") return false;
    return true;
}
    // --- WAV helper for encode-wrapper tests ------------------------------
    std::vector<unsigned char> build_test_wav(std::uint32_t rate,
                                              std::uint32_t ch,
                                              std::uint32_t nsmp)
    {
        const std::uint32_t data_bytes = nsmp * ch * 2u;
        std::vector<unsigned char> wav;
        wav.reserve(data_bytes + 44u);
        for (const char c : std::string("RIFF"))
            wav.push_back(static_cast<unsigned char>(c));
        put32(wav, 36u + data_bytes);
        for (const char c : std::string("WAVE"))
            wav.push_back(static_cast<unsigned char>(c));
        put_wav_fmt_data(wav, rate, ch, data_bytes);
        for (std::uint32_t i = 0; i < nsmp; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(rate);
            const auto v = static_cast<std::int16_t>(
                12000.0 * std::sin(2.0 * 3.14159265358979 * 1000.0 * t));
            for (std::uint32_t c = 0; c < ch; ++c)
                put16(wav, static_cast<std::uint16_t>(v));
        }
        return wav;
    }
    // Тонкая обёртка над write_frames(): одна реализация записи файла.
    bool write_bytes_file(const std::filesystem::path& p,
                          const std::vector<unsigned char>& data)
    {
        return write_frames(p,
                            std::span<const std::uint8_t>(data.data(),
                                                          data.size()),
                            1);
    }
    bool ac3_file_all_crc_valid(const std::filesystem::path& p,
std::uint64_t* count)
{
if (count) *count = 0;
std::ifstream in(p, std::ios::binary);
if (!in) { diagf("    diag: crcfile: cannot open\n"); return false; }
std::uint64_t n = 0;
std::vector<std::uint8_t> buf;
for (;;) {
std::array<std::uint8_t, AC3_MIN_HEADER_BYTES> hdr{};
in.read(reinterpret_cast<char*>(hdr.data()),
static_cast<std::streamsize>(hdr.size()));
if (in.gcount() == 0) break;
if (static_cast<std::size_t>(in.gcount()) != hdr.size()) {
diagf("    diag: crcfile: short header at frame %llu\n",
static_cast<unsigned long long>(n));
if (count) { *count = n; }
return false; }
const auto h = parse_ac3_header(hdr);
if (!h) {
diagf("    diag: crcfile: bad header at frame %llu\n",
static_cast<unsigned long long>(n));
if (count) { *count = n; }
return false; }
buf.resize(h->frame_size);
std::memcpy(buf.data(), hdr.data(), hdr.size());
in.read(reinterpret_cast<char*>(buf.data() + hdr.size()),
static_cast<std::streamsize>(h->frame_size - hdr.size()));
if (static_cast<std::size_t>(in.gcount()) != h->frame_size - hdr.size()) {
diagf("    diag: crcfile: short body at frame %llu (want %u bytes)\n",
static_cast<unsigned long long>(n),
static_cast<unsigned>(h->frame_size));
if (count) { *count = n; }
return false; }
const auto crc = verify_frame_crc(buf);
if (!crc.has_value() || !*crc) {
diagf("    diag: crcfile: CRC %s at frame %llu (size %u)\n",
crc.has_value() ? "mismatch" : "unverifiable",
static_cast<unsigned long long>(n),
static_cast<unsigned>(h->frame_size));
if (count) { *count = n; }
return false; }
++n;
}
if (count) *count = n;
return true;
}
    // --- encode_wav_to_ac3 end-to-end (skip/limit/plain) ------------------
    bool check_encode_wrapper()
    {
        namespace fs = std::filesystem;
        const auto base = st_temp_base("enc");
    if (base.empty()) return false;
    fs::path wav = base; wav += ".wav";
    fs::path ac3 = base; ac3 += ".ac3";
        TempFileGuard gw, ga;
        if (!write_bytes_file(wav, build_test_wav(48000, 2, 4608))) {
diagf("    diag: enc1 wav write failed\n"); return false; }
gw.arm(wav);
EncodeOptions eo;
eo.input = wav; eo.output = ac3;
eo.bitrate_kbps = 192; eo.threads = 1;
auto r = encode_wav_to_ac3(eo);
if (!r) { diagf("    diag: enc1 error: %s\n", r.error().c_str()); return false; }
if (r->frames != 3) { diagf("    diag: enc1 frames=%llu (want 3)\n",
static_cast<unsigned long long>(r->frames)); return false; }
ga.arm(ac3);
std::uint64_t n = 0;
if (!ac3_file_all_crc_valid(ac3, &n) || n != 3) {
diagf("    diag: enc1 crc n=%llu (want 3)\n",
static_cast<unsigned long long>(n)); return false; }
eo.skip_ms = 10; eo.limit_ms = 50; eo.force = true;
r = encode_wav_to_ac3(eo);
if (!r) { diagf("    diag: enc2 error: %s\n", r.error().c_str()); return false; }
if (r->frames != 2) { diagf("    diag: enc2 frames=%llu (want 2)\n",
static_cast<unsigned long long>(r->frames)); return false; }
n = 0;
const bool ok2 = ac3_file_all_crc_valid(ac3, &n);
std::error_code sz2ec;
const auto sz2 = fs::file_size(ac3, sz2ec);
if (!ok2 || n != 2) {
fs::path bak2 = ac3; bak2 += ".bak";
fs::path tmp2 = ac3; tmp2 += ".tmp";
std::error_code ed, eb, et, esb, est;
const bool has_dst = fs::exists(ac3, ed);
const bool has_bak = fs::exists(bak2, eb);
const bool has_tmp = fs::exists(tmp2, et);
const auto sb = has_bak ? fs::file_size(bak2, esb) : 0ull;
const auto st = has_tmp ? fs::file_size(tmp2, est) : 0ull;
diagf("    diag: enc2 verify ok=%d frames=%llu crc_n=%llu size=%llu\n",
ok2 ? 1 : 0,
static_cast<unsigned long long>(r->frames),
static_cast<unsigned long long>(n),
static_cast<unsigned long long>(sz2ec ? 0ull : sz2));
diagf("    diag: enc2 paths dst=%d bak=%d(%llu) tmp=%d(%llu)\n",
has_dst ? 1 : 0,
has_bak ? 1 : 0,
static_cast<unsigned long long>(esb ? 0ull : sb),
has_tmp ? 1 : 0,
static_cast<unsigned long long>(est ? 0ull : st));
return false;
}
            // Регрессия: вход короче числа потоков кодировщика.
    eo.skip_ms  = 0;
    eo.limit_ms = 0;
    eo.threads  = 4;
    if (!write_bytes_file(wav, build_test_wav(48000, 2, 1536))) return false;
    r = encode_wav_to_ac3(eo);
    if (!r || r->frames != 1) {
        diagf("    diag: short multithreaded encode frames=%llu (want 1)\n",
              r ? static_cast<unsigned long long>(r->frames) : 0ull);
        return false;
    }
    if (!ac3_file_all_crc_valid(ac3, &n) || n != 1) {
diagf("    diag: enc3 crc n=%llu (want 1)\n",
static_cast<unsigned long long>(n)); return false; }
return true;
    }
    // --- 44.1 kHz convert: alternating sizes, per-frame framing -----------
    bool check_convert_441()
    {
        namespace fs = std::filesystem;
        const auto a = get_silence_frame(44100, 192, 2, 0, 2, false);
        if (a.empty()) return false;
        const auto ha = parse_ac3_header(a);
        if (!ha) return false;
        const std::uint32_t other = (ha->frmsizecod % 2 == 0)
            ? ha->frame_size + 2u : ha->frame_size - 2u;
        const auto b = get_silence_frame(44100, 192, 2, other, 2, false);
        if (b.size() != other) return false;
        const auto base = st_temp_base("441");
    if (base.empty()) return false;
    fs::path src = base; src += "_s.ac3";
    fs::path dst = base; dst += "_d.ac3";
        TempFileGuard gs, gd;
        {
            std::ofstream out(src, std::ios::binary | std::ios::trunc);
            if (!out) return false;
            for (int i = 0; i < 480; ++i) {
                const auto& f = (i % 2 == 0) ? a : b;
                out.write(reinterpret_cast<const char*>(f.data()),
                          static_cast<std::streamsize>(f.size()));
            }
            out.close();
            if (!out) return false;
        }
        gs.arm(src);
        ConvertOptions co;
        co.input = src;
        co.output = dst;
        co.from_fps = *Rational::parse_alias("pal");
        co.to_fps = *Rational::parse_alias("ntsc-film");
        const auto r = convert(co);
        if (!r) return false;
        gd.arm(dst);
        if (r->input_frames != 480 || r->output_frames != 501) return false;
        std::uint64_t n = 0;
        return ac3_file_all_crc_valid(dst, &n) && n == 501;
    }
    // --- FIR filter family ---------------------------------------------
    bool check_fir()
{
    // A windowed-sinc FIR sits at -6 dB at fc (not -3 dB), and
    // spectral inversion gives hp(fc) == 1 - lp(fc). Demanding a
    // stopband level AT fc is physically impossible. Transition
    // width ~ 3.3*fs/N: N=511 @48 kHz -> ~310 Hz.
    constexpr float kFc   = 4000.0f;
    constexpr int   kTaps = 511;
    const float lp_at  = filter_gain(FILTER_ID_FIR,
        FILTER_TYPE_LOWPASS,  kFc, 0.0f, 1000.0f,  kTaps);
    const float lp_off = filter_gain(FILTER_ID_FIR,
        FILTER_TYPE_LOWPASS,  kFc, 0.0f, 16000.0f, kTaps);
    const float hp_at  = filter_gain(FILTER_ID_FIR,
        FILTER_TYPE_HIGHPASS, kFc, 0.0f, 16000.0f, kTaps);
    const float hp_off = filter_gain(FILTER_ID_FIR,
        FILTER_TYPE_HIGHPASS, kFc, 0.0f, 1000.0f,  kTaps);
    const float lp_fc  = filter_gain(FILTER_ID_FIR,
        FILTER_TYPE_LOWPASS,  kFc, 0.0f, kFc,      kTaps);
    const float hp_fc  = filter_gain(FILTER_ID_FIR,
        FILTER_TYPE_HIGHPASS, kFc, 0.0f, kFc,      kTaps);
    diagf("    fir lp_at=%8.4f lp_off=%8.4f lp_fc=%8.4f\n"
          "        hp_at=%8.4f hp_off=%8.4f hp_fc=%8.4f\n",
          static_cast<double>(lp_at),
          static_cast<double>(lp_off),
          static_cast<double>(lp_fc),
          static_cast<double>(hp_at),
          static_cast<double>(hp_off),
          static_cast<double>(hp_fc));
    return lp_at > 0.90f && lp_off < 0.05f
        && hp_at > 0.90f && hp_off < 0.05f
        && lp_fc > 0.40f && lp_fc < 0.60f
        && hp_fc > 0.40f && hp_fc < 0.60f;
}


// --- A/52: опциональные поля заголовка (compr/langcod/audprodie) -------
struct TestBitWriter {
    std::vector<std::uint8_t> bytes;
    std::size_t pos = 0;

    void put(std::uint32_t v, unsigned n)
    {
        for (unsigned i = 0; i < n; ++i) {
            const std::size_t b = pos >> 3;
            if (b >= bytes.size()) bytes.resize(b + 1, 0);
            const unsigned bit = (v >> (n - 1 - i)) & 1u;
            bytes[b] = static_cast<std::uint8_t>(
                bytes[b] | (bit << (7u - (pos & 7u))));
            ++pos;
        }
    }
};
// syncinfo() prefix through acmod (51 bits): syncword, crc1 placeholder,
// fscod/frmsizecod, bsid/bsmod, acmod. The caller appends the acmod-
// dependent mixlev/dsurmod bits, lfeon and the program words.
// Single source for the four hand-built frames below.
void put_syncinfo(TestBitWriter& w, unsigned bsid, unsigned acmod,
unsigned fscod = 0, unsigned frmsizecod = 20)
{
w.put(AC3_SYNCWORD, 16); w.put(0, 16);
w.put(fscod, 2);   w.put(frmsizecod, 6);
w.put(bsid, 5);    w.put(0, 3);
w.put(acmod, 3);
}
bool check_metadata_conditional_fields()
{
    // Dual mono, bsid 6, DRC + langcod + audprodie в ОБЕИХ программах.
    // Прежний парсер считал эти слова отсутствующими и читал
    // dialnorm2/xbsi со сдвигом на 8..23 бита.
    TestBitWriter w;
    put_syncinfo(w, 6, 0);               // bsid 6, dual mono
    w.put(0, 1);                         // lfeon 0
    w.put(27, 5); w.put(1, 1); w.put(0xAA, 8);
    w.put(1, 1);  w.put(0x55, 8); w.put(1, 1); w.put(0, 7);
    w.put(13, 5); w.put(1, 1); w.put(0x33, 8); w.put(0, 1); w.put(0, 1);
    w.put(0, 1);  w.put(1, 1);           // copyrightb, origbs
    w.put(1, 1);                         // xbsi1e
    w.put(2, 2); w.put(5, 3); w.put(6, 3); w.put(1, 3); w.put(2, 3);
    w.put(1, 1);                         // xbsi2e
    w.put(1, 2); w.put(2, 2); w.put(1, 1); w.put(0, 9);
    w.bytes.resize(768, 0);

    const auto m = parse_ac3_metadata(w.bytes);
    if (!m) {
        diagf("    diag: conditional-field parse failed\n");
        return false;
    }
    const bool ok = m->dialnorm == 27 && m->dialnorm2 == 13
        && m->compre && !m->copyrightb && m->origbs
        && m->xbsi1e && m->xbsi2e
        && m->dmixmod == 2 && m->ltrtcmixlev == 5 && m->ltrtsmixlev == 6
        && m->lorocmixlev == 1 && m->lorosmixlev == 2
        && m->dsurexmod == 1 && m->dheadphonmod == 2 && m->adconvtyp == 1;
    if (!ok)
        diagf("    diag: dn=%u dn2=%u dmix=%u ltrtc=%u\n",
              static_cast<unsigned>(m->dialnorm),
              static_cast<unsigned>(m->dialnorm2),
              static_cast<unsigned>(m->dmixmod),
              static_cast<unsigned>(m->ltrtcmixlev));

    // bsid 8 + compre: xbsi полей нет, вместо них timecod1e/timecod2e.
    TestBitWriter s;
    put_syncinfo(s, 8, 2);               // bsid 8, stereo
    s.put(0, 2); s.put(0, 1);            // dsurmod 0, lfeon 0
    s.put(20, 5); s.put(1, 1); s.put(0x11, 8); s.put(0, 1); s.put(0, 1);
    s.put(0, 1); s.put(1, 1);
    s.put(0, 1); s.put(0, 1);
    s.bytes.resize(768, 0);
    const auto m2 = parse_ac3_metadata(s.bytes);
    if (!m2 || m2->dialnorm != 20 || m2->xbsi1e || m2->xbsi2e) return false;
    if (!m2->compre || m2->copyrightb || !m2->origbs) return false;
    return ok;
}

// --- Наследование метаданных шаблоном тишины ---------------------------
bool check_metadata_inheritance()
{
    Ac3Metadata dual{};
    dual.dialnorm = 27; dual.dialnorm2 = 13;
    const auto f = get_silence_frame(48000, 192, 2, 0, 0, false, dual, 0);
    if (f.empty()) return false;
    const auto m = parse_ac3_metadata(f);
    if (!m || m->dialnorm != 27 || m->dialnorm2 != 13) {
        diagf("    diag: dual mono dialnorm not inherited\n");
        return false;
    }
    if (const auto c = verify_frame_crc(f); !c || !*c) return false;

    Ac3Metadata alt{};
    alt.xbsi1e = true; alt.dmixmod = 2;
    alt.ltrtcmixlev = 5; alt.ltrtsmixlev = 6;
    alt.lorocmixlev = 1; alt.lorosmixlev = 2;
    alt.xbsi2e = true; alt.dsurexmod = 1;
    alt.dheadphonmod = 2; alt.adconvtyp = 1;
    alt.copyrightb = true; alt.origbs = false;
    const auto g = get_silence_frame(48000, 192, 2, 0, 2, false, alt, 0);
    const auto h = parse_ac3_header(g);
    const auto n = parse_ac3_metadata(g);
    if (!h || h->bsid != 6 || !n) return false;
    if (const auto c = verify_frame_crc(g); !c || !*c) return false;
    if (!n->copyrightb || n->origbs) return false;
    return n->xbsi1e && n->xbsi2e && n->dmixmod == 2
        && n->ltrtcmixlev == 5 && n->ltrtsmixlev == 6
        && n->lorocmixlev == 1 && n->lorosmixlev == 2
        && n->dsurexmod == 1 && n->dheadphonmod == 2 && n->adconvtyp == 1;
}

// --- Границы CRC1 на всех трёх ветках fscod ----------------------------
bool check_crc_boundaries()
{
    const std::uint32_t rates[] = {48000u, 44100u, 32000u};
    const std::uint32_t kbps[]  = {96u, 192u, 448u};
    for (const auto sr : rates) {
        for (const auto br : kbps) {
            const auto f = get_silence_frame(sr, br, 2, 0, 2, false);
            if (f.empty()) {
                diagf("    diag: no template %u Hz / %u kbps\n",
                      static_cast<unsigned>(sr), static_cast<unsigned>(br));
                return false;
            }
            const auto c = verify_frame_crc(f);
            if (!c || !*c) {
                diagf("    diag: CRC1 boundary mismatch %u Hz / %u kbps\n",
                      static_cast<unsigned>(sr), static_cast<unsigned>(br));
                return false;
            }
        }
    }
    return true;
}

// --- DRC-детекция: addbsie + dynrnge (регрессия к сдвигу на 1 бит) -----
bool check_drc_detection()
{
    const auto encode = [](DynRngProfile prof,
                           std::vector<std::uint8_t>& out) {
        AftenContext s{};
        st_setup_ctx(s);
        s.params.dynrng_profile = prof;
        if (aften_encode_init(&s) != 0) {
            aften_encode_close(&s);
            return false;
        }
        std::vector<float> pcm(
            static_cast<std::size_t>(A52_SAMPLES_PER_FRAME) * 2u);
        for (std::size_t i = 0; i < pcm.size(); ++i) {
            const double t = static_cast<double>(i / 2u) / 48000.0;
            pcm[i] = static_cast<float>(
                0.8 * std::sin(2.0 * 3.14159265358979 * 1000.0 * t));
        }
        std::array<unsigned char, A52_MAX_CODED_FRAME_SIZE> buf{};
        bool got_frame = false;
        for (int f = 0; f < 4; ++f) {
            const int n = aften_encode_frame(&s, buf.data(), pcm.data());
            if (n <= 0)
                break;
            if (f == 3) {
                out.assign(buf.data(), buf.data() + n);
                got_frame = true;
            }
        }
        aften_encode_close(&s);
        return got_frame;
    };

    std::vector<std::uint8_t> none_fr, drc_fr;
    if (!encode(DYNRNG_PROFILE_NONE, none_fr))
        return false;
    if (!encode(DYNRNG_PROFILE_FILM_STANDARD, drc_fr))
        return false;
    const auto mn = parse_ac3_metadata(none_fr);
    const auto md = parse_ac3_metadata(drc_fr);
    if (!mn || !md)
        return false;
    if (mn->dynrnge) {
        diagf("    diag: DRC none reported dynrnge=1 (addbsie shift?)\n");
        return false;
    }
    if (!md->dynrnge) {
        diagf("    diag: DRC film-standard reported dynrnge=0\n");
        return false;
    }
    return true;
}

// --- Выравненный malloc: параметр alignment покрыт проверкой -----------
bool check_aligned_alloc()
{
    for (const std::size_t a :
         {std::size_t{16}, std::size_t{32}, std::size_t{64}}) {
        void* p = aligned_malloc(256, a);
        if (!p)
            return false;
        const bool aligned =
            (reinterpret_cast<std::uintptr_t>(p) & (a - 1)) == 0;
        aligned_free(p);
        if (!aligned) {
            diagf("    diag: alignment %llu not honoured\n",
                  static_cast<unsigned long long>(a));
            return false;
        }
    }
    return true;
}

// --- SIMD против portable: байт-в-байт идентичный поток ----------------
// Покрывает сразу window / exponents / MDCT dispatch. Кернелы обязаны
// совпадать бит-в-бит (-ffp-contract=off); расхождение даёт слышимые
// артефакты при валидных CRC, которые CRC-тесты не видят.
bool check_simd_bitexact()
{
    const auto encode = [](bool no_simd, std::vector<std::uint8_t>& out) {
        AftenContext s{};
        st_setup_ctx(s);
        s.params.use_bw_filter = 1;
        s.params.use_dc_filter = 1;
        if (no_simd) {
            std::memset(&s.system.wanted_simd_instructions, 0,
                        sizeof(s.system.wanted_simd_instructions));
        }
        if (aften_encode_init(&s) != 0) {
            aften_encode_close(&s);
            return false;
        }
        std::vector<float> pcm(
            static_cast<std::size_t>(A52_SAMPLES_PER_FRAME) * 2u);
        std::array<unsigned char, A52_MAX_CODED_FRAME_SIZE> buf{};
        bool got = false;
        for (int f = 0; f < 6; ++f) {
            for (std::size_t i = 0; i < pcm.size(); ++i) {
                const double t = static_cast<double>(
                    f * A52_SAMPLES_PER_FRAME
                    + static_cast<int>(i / 2u)) / 48000.0;
                pcm[i] = static_cast<float>(
                    0.7 * std::sin(2.0 * 3.14159265358979 * 997.0 * t)
                  + 0.2 * std::sin(2.0 * 3.14159265358979 * 5003.0 * t));
            }
            const int n = aften_encode_frame(&s, buf.data(), pcm.data());
            if (n <= 0)
                break;
            if (f == 5) {
                out.assign(buf.data(), buf.data() + n);
                got = true;
            }
        }
        aften_encode_close(&s);
        return got;
    };
    std::vector<std::uint8_t> a, b;
    if (!encode(false, a) || !encode(true, b))
        return false;
    if (a.size() != b.size() || a != b) {
        diagf("    diag: SIMD/portable differ: %llu vs %llu bytes\n",
              static_cast<unsigned long long>(a.size()),
              static_cast<unsigned long long>(b.size()));
        return false;
    }
    return true;
}


// ---------------------------------------------------------------------------
// regression coverage for the converter core.
// Shared helpers come first so no test re-implements temp-path/writer logic.
// ---------------------------------------------------------------------------
// Private, atomically created directories (CWE-377): predictable /tmp
// names written with ofstream(trunc) are plantable on multi-user hosts.
// The registry is drained by run_selftest().
std::vector<std::filesystem::path> g_st_dirs;
std::filesystem::path st_temp_base(std::string_view tag)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto root = fs::temp_directory_path(ec);
    if (ec) return {};
    const auto dir = create_secure_temp_dir(
        root / ("ac3syncer_st_" + std::string(tag)), ".d");
    if (dir.empty()) return {};
    g_st_dirs.push_back(dir);
    static unsigned seq = 0;
    return dir / ("t" + std::to_string(++seq));
}

void st_append_frames(std::vector<unsigned char>& v,
                      std::span<const std::uint8_t> f, int n)
{
    for (int i = 0; i < n; ++i)
        v.insert(v.end(), f.begin(), f.end());
}

// Header-only frame: valid A/52 header, zero payload. Guarantees that no
// accidental 0x0B77 exists inside the body, so misalignment tests are
// deterministic instead of depending on encoder output.
std::vector<unsigned char> st_bare_frame(std::size_t size)
{
    std::vector<unsigned char> f(size, 0u);
    f[0] = static_cast<unsigned char>(AC3_SYNCWORD >> 8);
f[1] = static_cast<unsigned char>(AC3_SYNCWORD & 0xFF);          // syncword
    f[4] = 0x14;                       // fscod 0 (48 kHz), frmsizecod 20 -> 768 B
    f[5] = 0x40;                       // bsid 8, bsmod 0
    f[6] = 0x40;                       // acmod 2, dsurmod 0, lfeon 0
    return f;
}

// --- leading garbage: inside the probe window, straddling the 8 KiB chunk
//     boundary, and beyond the whole probe window -------------------------
bool check_convert_leading_garbage()
{
    const auto tpl = get_silence_frame(48000, 192, 2, 0, 2, false);
    if (tpl.size() != 768u) return false;
    bool ok = true;
    for (const std::size_t junk :
         {std::size_t{100}, std::size_t{8190}, std::size_t{20000}}) {
        const auto base = st_temp_base("lead");
        if (base.empty()) return false;
        std::filesystem::path src = base; src += "_s.ac3";
        std::filesystem::path dst = base; dst += "_d.ac3";
        TempFileGuard gs, gd;
        std::vector<unsigned char> v(junk);
        st_append_frames(v, tpl, 8);
        if (!write_bytes_file(src, v)) return false;
        gs.arm(src);
        ConvertOptions co;
        co.input = src; co.output = dst;
        co.from_fps = Rational(25); co.to_fps = Rational(25);
        const auto r = convert(co);
        if (!r) {
            diagf("    diag: junk=%llu convert failed: %s\n",
                  static_cast<unsigned long long>(junk), r.error().c_str());
            ok = false; continue;
        }
        gd.arm(dst);
        std::uint64_t n = 0;
        if (r->input_frames != 8u || r->output_frames != 8u
            || !ac3_file_all_crc_valid(dst, &n) || n != 8u) {
            diagf("    diag: junk=%llu in=%llu out=%llu crc=%llu\n",
                  static_cast<unsigned long long>(junk),
                  static_cast<unsigned long long>(r->input_frames),
                  static_cast<unsigned long long>(r->output_frames),
                  static_cast<unsigned long long>(n));
            ok = false;
        }
    }
    return ok;
}

// --- variable frame size / bitrate: per-frame framing must honour every
//     header, and the full scan must observe the variability --------------
bool check_convert_variable_sizes()
{
    const auto a = get_silence_frame(48000, 192, 2, 0, 2, false);
    const auto b = get_silence_frame(48000, 448, 2, 0, 2, false);
    if (a.size() != 768u || b.size() != 1792u) return false;
    const auto base = st_temp_base("vsz");
    if (base.empty()) return false;
    std::filesystem::path src = base; src += "_s.ac3";
    std::filesystem::path dst = base; dst += "_d.ac3";
    TempFileGuard gs, gd;
    std::vector<unsigned char> v;
    for (int i = 0; i < 12; ++i)
        v.insert(v.end(), (i % 2 == 0) ? a.begin() : b.begin(),
                          (i % 2 == 0) ? a.end()   : b.end());
    if (!write_bytes_file(src, v)) return false;
    gs.arm(src);

    const auto info = probe(src, std::nullopt, true, false);
    if (!info) {
        diagf("    diag: vsz probe failed: %s\n", info.error().c_str());
        return false;
    }
    if (!info->crc_was_full_scan || info->crc_frames_seen != 12u
        || info->crc_frames_checked != 12u || info->crc_frames_failed != 0u
        || info->crc_scan_resyncs != 0u || info->crc_scan_truncated
        || !info->variable_frame_size || !info->variable_bitrate
        || info->input_frames != 12u || info->input_frames_estimated) {
        diagf("    diag: vsz scan seen=%llu checked=%llu failed=%llu "
              "resync=%llu var_sz=%d var_br=%d\n",
              static_cast<unsigned long long>(info->crc_frames_seen),
              static_cast<unsigned long long>(info->crc_frames_checked),
              static_cast<unsigned long long>(info->crc_frames_failed),
              static_cast<unsigned long long>(info->crc_scan_resyncs),
              info->variable_frame_size ? 1 : 0,
              info->variable_bitrate ? 1 : 0);
        return false;
    }

    ConvertOptions co;
    co.input = src; co.output = dst;
    co.from_fps = Rational(2); co.to_fps = Rational(3);   // 12 in -> 8 out
    const auto r = convert(co);
    if (!r) {
        diagf("    diag: vsz convert failed: %s\n", r.error().c_str());
        return false;
    }
    gd.arm(dst);
    std::uint64_t n = 0;
    if (r->input_frames != 12u || r->output_frames != 8u
        || !ac3_file_all_crc_valid(dst, &n) || n != 8u) {
        diagf("    diag: vsz in=%llu out=%llu crc=%llu\n",
              static_cast<unsigned long long>(r->input_frames),
              static_cast<unsigned long long>(r->output_frames),
              static_cast<unsigned long long>(n));
        return false;
    }
    std::error_code ec;
    return std::filesystem::file_size(dst, ec) == 10240u && !ec;
}

// --- 32 kHz: the third fscod branch of the A/52 frame-size table ---------
bool check_convert_32k()
{
    const auto tpl = get_silence_frame(32000, 192, 2, 0, 2, false);
    if (tpl.size() != 1152u) {
        diagf("    diag: 32k template=%llu (want 1152)\n",
              static_cast<unsigned long long>(tpl.size()));
        return false;
    }
    const auto base = st_temp_base("32k");
    if (base.empty()) return false;
    std::filesystem::path src = base; src += "_s.ac3";
    std::filesystem::path dst = base; dst += "_d.ac3";
    TempFileGuard gs, gd;
    std::vector<unsigned char> v;
    st_append_frames(v, tpl, 480);
    if (!write_bytes_file(src, v)) return false;
    gs.arm(src);
    ConvertOptions co;
    co.input = src; co.output = dst;
    co.from_fps = *Rational::parse_alias("pal");
    co.to_fps   = *Rational::parse_alias("ntsc-film");
    const auto r = convert(co);
    if (!r) {
        diagf("    diag: 32k convert failed: %s\n", r.error().c_str());
        return false;
    }
    gd.arm(dst);
    std::uint64_t n = 0;
    if (r->input_frames != 480u || r->output_frames != 501u
        || !ac3_file_all_crc_valid(dst, &n) || n != 501u) {
        diagf("    diag: 32k in=%llu out=%llu crc=%llu\n",
              static_cast<unsigned long long>(r->input_frames),
              static_cast<unsigned long long>(r->output_frames),
              static_cast<unsigned long long>(n));
        return false;
    }
    return true;
}

// --- --frame-size override: matching size is a byte-exact path; a
//     misaligned size must fail loudly without --repair -------------------
bool check_convert_frame_size_override()
{
    const auto tpl = get_silence_frame(48000, 192, 2, 0, 2, false);
    if (tpl.size() != 768u) return false;
    const auto base = st_temp_base("ovr");
    if (base.empty()) return false;
    std::filesystem::path src = base; src += "_s.ac3";
    std::filesystem::path dst = base; dst += "_d.ac3";
    TempFileGuard gs, gd;
    std::vector<unsigned char> v;
    st_append_frames(v, tpl, 12);
    if (!write_bytes_file(src, v)) return false;
    gs.arm(src);

    ConvertOptions co;
    co.input = src; co.output = dst;
    co.from_fps = Rational(25); co.to_fps = Rational(25);
    co.frame_size_override = 768u;                 // == header value
    const auto r = convert(co);
    if (!r) {
        diagf("    diag: override(768) failed: %s\n", r.error().c_str());
        return false;
    }
    gd.arm(dst);
    std::uint64_t n = 0;
    if (r->input_frames != 12u || r->output_frames != 12u
        || !ac3_file_all_crc_valid(dst, &n) || n != 12u) {
        diagf("    diag: override(768) in=%llu out=%llu\n",
              static_cast<unsigned long long>(r->input_frames),
              static_cast<unsigned long long>(r->output_frames));
        return false;
    }

    // Header-only frames: no 0x0B77 inside the bodies, so a 640-byte grid
    // is guaranteed to desynchronise on the second block.
    std::filesystem::path bsrc = base; bsrc += "_b.ac3";
    std::filesystem::path bdst = base; bdst += "_bd.ac3";
    TempFileGuard gb, gbd;
    const auto bare = st_bare_frame(768);
    std::vector<unsigned char> bv;
    for (int i = 0; i < 12; ++i)
        bv.insert(bv.end(), bare.begin(), bare.end());
    if (!write_bytes_file(bsrc, bv)) return false;
    gb.arm(bsrc);
    ConvertOptions bo;
    bo.input = bsrc; bo.output = bdst;
    bo.from_fps = Rational(25); bo.to_fps = Rational(25);
    bo.frame_size_override = 640u;                 // legal size, wrong grid
    if (convert(bo)) {
        diagf("    diag: override(640) must fail without --repair\n");
        return false;
    }
    if (std::filesystem::exists(bdst)) {
        diagf("    diag: override(640) left an output file behind\n");
        return false;
    }
    gbd.arm(bdst);   // no-op if absent; keeps the temp dir clean either way
    return true;
}

// --- full CRC scan: failed CRC, resync on a dead header, trailing bytes --
bool check_full_crc_scan()
{
    const auto tpl = get_silence_frame(48000, 192, 2, 0, 2, false);
    if (tpl.size() != 768u) return false;
    const auto base = st_temp_base("scan");
    if (base.empty()) return false;
    std::filesystem::path src = base; src += "_s.ac3";
    TempFileGuard gs;
    std::vector<unsigned char> v;
    st_append_frames(v, tpl, 10);
    v[3 * 768 + 200] = static_cast<unsigned char>(v[3 * 768 + 200] ^ 0xFFu);
    std::memset(v.data() + 6 * 768, 0, 768);
    v.insert(v.end(), 40, static_cast<unsigned char>(0xFFu));
    if (!write_bytes_file(src, v)) return false;
    gs.arm(src);

    const auto s = probe(src, std::nullopt, true, false);
    if (!s) {
        diagf("    diag: full scan failed: %s\n", s.error().c_str());
        return false;
    }
    const bool ok = s->crc_was_full_scan
        && s->crc_frames_seen == 9u && s->crc_frames_checked == 9u
        && s->crc_frames_failed == 1u && s->crc_frames_unverified == 0u
        && s->crc_scan_resyncs == 1u && !s->crc_scan_truncated
        && s->crc_trailing_bytes == 40u && s->input_frames == 9u
        && !s->input_frames_estimated;
    if (!ok)
        diagf("    diag: scan seen=%llu checked=%llu failed=%llu unver=%llu "
              "resync=%llu trunc=%d trail=%llu frames=%llu\n",
              static_cast<unsigned long long>(s->crc_frames_seen),
              static_cast<unsigned long long>(s->crc_frames_checked),
              static_cast<unsigned long long>(s->crc_frames_failed),
              static_cast<unsigned long long>(s->crc_frames_unverified),
              static_cast<unsigned long long>(s->crc_scan_resyncs),
              s->crc_scan_truncated ? 1 : 0,
              static_cast<unsigned long long>(s->crc_trailing_bytes),
              static_cast<unsigned long long>(s->input_frames));
    return ok;
}

// --- regression: a short tail that begins
//     with a valid syncword is a corrupt final frame, not padding --------
bool check_corrupt_tail_frame()
{
    const auto tpl = get_silence_frame(48000, 192, 2, 0, 2, false);
    if (tpl.size() != 768u) return false;
    const auto base = st_temp_base("tail");
    if (base.empty()) return false;
    std::filesystem::path src = base; src += "_s.ac3";
    std::filesystem::path dst = base; dst += "_d.ac3";
    TempFileGuard gs, gd;
    std::vector<unsigned char> v;
    st_append_frames(v, tpl, 4);
    std::vector<unsigned char> t(60, 0u);
    t[0] = static_cast<unsigned char>(AC3_SYNCWORD >> 8);
t[1] = static_cast<unsigned char>(AC3_SYNCWORD & 0xFF);   // real syncword ...
    t[4] = 0xC0;                // ... fscod == 3 (reserved) -> header invalid
    t[5] = 0x40; t[6] = 0x40;
    v.insert(v.end(), t.begin(), t.end());
    if (!write_bytes_file(src, v)) return false;
    gs.arm(src);

    const auto s = probe(src, std::nullopt, true, false);
    if (!s) {
        diagf("    diag: tail probe failed: %s\n", s.error().c_str());
        return false;
    }
    if (!s->crc_scan_truncated || s->crc_trailing_bytes != 0u
        || s->crc_frames_seen != 4u) {
        diagf("    diag: tail trunc=%d trail=%llu seen=%llu "
              "(want trunc=1 trail=0 seen=4)\n",
              s->crc_scan_truncated ? 1 : 0,
              static_cast<unsigned long long>(s->crc_trailing_bytes),
              static_cast<unsigned long long>(s->crc_frames_seen));
        return false;
    }

    ConvertOptions co;
    co.input = src; co.output = dst;
    co.from_fps = Rational(25); co.to_fps = Rational(25);
    if (convert(co)) {
        diagf("    diag: corrupt tail must fail without --repair\n");
        return false;
    }
    co.repair = true;
    const auto r = convert(co);
    if (!r) {
        diagf("    diag: tail repair failed: %s\n", r.error().c_str());
        return false;
    }
    gd.arm(dst);
    std::uint64_t n = 0;
    if (r->output_frames != 5u || r->silenced_frames != 1u
        || r->skipped_frames != 0u
        || !ac3_file_all_crc_valid(dst, &n) || n != 5u) {
        diagf("    diag: tail repair out=%llu sil=%llu skip=%llu crc=%llu\n",
              static_cast<unsigned long long>(r->output_frames),
              static_cast<unsigned long long>(r->silenced_frames),
              static_cast<unsigned long long>(r->skipped_frames),
              static_cast<unsigned long long>(n));
        return false;
    }
    return true;
}

// --- хвост с разрушенным syncword: не паддинг, а повреждённый кадр ----
bool check_corrupt_tail_no_sync()
{
const auto tpl = get_silence_frame(48000, 192, 2, 0, 2, false);
if (tpl.size() != 768u) return false;
const auto base = st_temp_base("tail0");
if (base.empty()) return false;
std::filesystem::path src = base; src += "_s.ac3";
std::filesystem::path dst = base; dst += "_d.ac3";
TempFileGuard gs, gd;
std::vector<unsigned char> v;
st_append_frames(v, tpl, 4);
std::vector<unsigned char> t(60, 0u);
t[0] = 0x00; t[1] = 0x77;   // разрушенный первый байт syncword
v.insert(v.end(), t.begin(), t.end());
if (!write_bytes_file(src, v)) return false;
gs.arm(src);
ConvertOptions co;
co.input = src; co.output = dst;
co.from_fps = Rational(25); co.to_fps = Rational(25);
if (convert(co)) {
diagf("    diag: non-uniform tail must fail without --repair\n");
return false;
}
co.repair = true;
const auto r = convert(co);
if (!r) return false;
gd.arm(dst);
std::uint64_t n = 0;
return r->output_frames == 5u && r->silenced_frames == 1u
&& ac3_file_all_crc_valid(dst, &n) && n == 5u;
}
// --- temp-name collisions + TempFileGuard arm/commit semantics ----------
bool check_temp_names_and_guards()
{
    namespace fs = std::filesystem;
    const auto base = st_temp_base("tmp");
    if (base.empty()) return false;
    const std::vector<unsigned char> one{0u};
        fs::path p0 = base; p0 += ".bak";
    fs::path p1 = p0;   p1 += ".1";
    fs::path p2 = p0;   p2 += ".2";
    fs::path p3 = p0;   p3 += ".3";
    TempFileGuard g0, g1, g2;
    if (!write_bytes_file(p0, one)) return false;
    g0.arm(p0);
    if (!write_bytes_file(p1, one)) return false;
    g1.arm(p1);
    if (!write_bytes_file(p2, one)) return false;
    g2.arm(p2);
    if (unique_backup_path(base) != p3) {
        diagf("    diag: collision walk did not reach .3\n");
        return false;
    }
    // Каталог staging создаётся атомарно и не может быть подменён.
    const auto stage = create_secure_temp_dir(base, ".stage");
    if (stage.empty()) return false;
    TempFileGuard gs; gs.arm_dir(stage);
    const auto stage2 = create_secure_temp_dir(base, ".stage");
    if (stage2.empty() || stage2 == stage) return false;
    TempFileGuard gs2; gs2.arm_dir(stage2);

    fs::path g = base; g += ".guard";
    {
        TempFileGuard t;
        if (!write_bytes_file(g, one)) return false;
        t.arm(g);
    }
    if (fs::exists(g)) { diagf("    diag: guard did not remove\n"); return false; }
    {
        TempFileGuard t;
        if (!write_bytes_file(g, one)) return false;
        t.arm(g);
        t.commit();
    }
    if (!fs::exists(g)) { diagf("    diag: commit removed the file\n"); return false; }
    TempFileGuard gg; gg.arm(g);
    return true;
}

// --- check_output_path(): missing / existing / force / same-file / dir ---
bool check_output_path_contract()
{
    namespace fs = std::filesystem;
    const auto base = st_temp_base("outp");
    if (base.empty()) return false;
    const std::vector<unsigned char> one{0u};
    fs::path in  = base; in  += "_i.ac3";
    fs::path out = base; out += "_o.ac3";
    TempFileGuard gi, go;
    if (!write_bytes_file(in, one)) return false;
    gi.arm(in);
    if (check_output_path(in, out, false).has_value()) return false;
    if (!write_bytes_file(out, one)) return false;
    go.arm(out);
    if (!check_output_path(in, out, false).has_value()) return false;
    if (check_output_path(in, out, true).has_value())   return false;
    if (!check_output_path(in, in,  true).has_value())  return false;
    fs::path dir = base; dir += "_d";
    std::error_code ec;
    fs::create_directory(dir, ec);
    if (ec) return false;
    const bool rejected = check_output_path(in, dir, true).has_value();
    fs::remove(dir, ec);
    return rejected;
}

// --- Кэш шаблонов тишины: все 19 стандартных битрейтов A/52 -----------
// Прямо покрывает размер LRU (kAc3Bitrates.size()). При 4 слотах поток с
// меняющимся битрейтом вытеснял бы шаблоны на каждом повреждённом кадре.
bool check_silence_all_bitrates()
{
    for (const auto br : kAc3Bitrates) {
        const auto f = get_silence_frame(48000, br, 2, 0, 2, false);
        if (f.empty()) {
            diagf("    diag: no template for %u kbps\n",
                  static_cast<unsigned>(br));
            return false;
        }
        const auto h = parse_ac3_header(f);
        if (!h || h->bitrate_kbps != br) {
            diagf("    diag: %u kbps header mismatch\n",
                  static_cast<unsigned>(br));
            return false;
        }
        const auto c = verify_frame_crc(f);
        if (!c || !*c) {
            diagf("    diag: %u kbps CRC mismatch\n",
                  static_cast<unsigned>(br));
            return false;
        }
    }
    // Повторный запрос первого битрейта обязан остаться корректным.
    const auto again =
        get_silence_frame(48000, kAc3Bitrates.front(), 2, 0, 2, false);
    const auto c = verify_frame_crc(again);
    return !again.empty() && c && *c;
}

// --- dual mono: DRC только во второй программе -------------------------
// Регрессия: dynrng2e читался и выбрасывался, --info сообщал "absent".
bool check_dual_mono_dynrng2()
{
    TestBitWriter w;
    put_syncinfo(w, 8, 0);               // bsid 8, dual mono
    w.put(0, 1);                         // lfeon 0
    w.put(27, 5); w.put(0, 1); w.put(0, 1); w.put(0, 1);   // program 1
    w.put(13, 5); w.put(0, 1); w.put(0, 1); w.put(0, 1);   // program 2
    w.put(0, 1);  w.put(1, 1);           // copyrightb 0, origbs 1
    w.put(0, 1);  w.put(0, 1);           // timecod1e / timecod2e
    w.put(0, 1);                         // addbsie
    w.put(0, 2);  w.put(0, 2);           // blksw[2], dithflag[2]
    w.put(0, 1);                         // dynrnge  = 0
    w.put(1, 1);  w.put(0x2A, 8);        // dynrng2e = 1 + dynrng2
    w.bytes.resize(768, 0);

    const auto m = parse_ac3_metadata(w.bytes);
    if (!m) {
        diagf("    diag: dual mono dynrng2 parse failed\n");
        return false;
    }
    if (m->dynrnge || !m->dynrng2e) {
        diagf("    diag: dynrnge=%d dynrng2e=%d (want 0/1)\n",
              m->dynrnge ? 1 : 0, m->dynrng2e ? 1 : 0);
        return false;
    }
    // Симметричный случай: DRC в обеих программах.
    TestBitWriter v;
    put_syncinfo(v, 8, 0);
    v.put(0, 1);                         // lfeon 0
    v.put(27, 5); v.put(0, 1); v.put(0, 1); v.put(0, 1);
    v.put(13, 5); v.put(0, 1); v.put(0, 1); v.put(0, 1);
    v.put(0, 1);  v.put(1, 1);
    v.put(0, 1);  v.put(0, 1);
    v.put(0, 1);
    v.put(0, 2);  v.put(0, 2);
    v.put(1, 1);  v.put(0x11, 8);        // dynrnge  = 1
    v.put(1, 1);  v.put(0x22, 8);        // dynrng2e = 1
    v.bytes.resize(768, 0);
    const auto m2 = parse_ac3_metadata(v.bytes);
    if (!m2 || !m2->dynrnge || !m2->dynrng2e) {
        diagf("    diag: both-program DRC misparsed\n");
        return false;
    }
    // Наблюдаемый симптом: --info обязан показать DRC.
    const auto base = st_temp_base("drc2");
    if (base.empty()) return false;
    std::filesystem::path src = base; src += "_s.ac3";
    TempFileGuard gs;
    if (!write_bytes_file(src, w.bytes)) return false;
    gs.arm(src);
    const auto info = probe(src, std::nullopt, false, false);
    if (!info) {
        diagf("    diag: drc2 probe failed: %s\n", info.error().c_str());
        return false;
    }
    if (!info->drc_present) {
        diagf("    diag: --info reported DRC absent for dynrng2e-only\n");
        return false;
    }
    return true;
}

// --- langcod / audio production info наследуются шаблоном тишины -------
bool check_metadata_production_info()
{
    Ac3Metadata m{};
    m.langcode  = true;  m.langcod  = 0x5A;
    m.audprodie = true;  m.mixlevel = 17;  m.roomtyp = 2;
    const auto f = get_silence_frame(48000, 192, 2, 0, 2, false, m, 0);
    if (f.empty()) {
        diagf("    diag: production-info template not generated\n");
        return false;
    }
    const auto p = parse_ac3_metadata(f);
    if (!p || !p->langcode || p->langcod != 0x5A
        || !p->audprodie || p->mixlevel != 17 || p->roomtyp != 2) {
        diagf("    diag: production info not inherited\n");
        return false;
    }
    // Переполнение учёта бит проявилось бы отказом кодировщика выше;
    // CRC подтверждает, что кадр остался корректным.
    const auto c = verify_frame_crc(f);
    if (!c || !*c) {
        diagf("    diag: production-info frame CRC invalid\n");
        return false;
    }
    // dual mono: программы независимы.
    Ac3Metadata d{};
    d.langcode   = true;  d.langcod   = 0x11;
    d.langcode2  = true;  d.langcod2  = 0x22;
    d.audprodie2 = true;  d.mixlevel2 = 5;  d.roomtyp2 = 1;
    const auto g = get_silence_frame(48000, 192, 2, 0, 0, false, d, 0);
    const auto q = parse_ac3_metadata(g);
    if (!q || !q->langcode || q->langcod != 0x11
        || !q->langcode2 || q->langcod2 != 0x22
        || !q->audprodie2 || q->mixlevel2 != 5 || q->roomtyp2 != 1) {
        diagf("    diag: dual mono production info not inherited\n");
        return false;
    }
    const auto c2 = verify_frame_crc(g);
    return c2.has_value() && *c2;
}

// --- Стресс многопоточного конвейера -----------------------------------
// Общий прогон: подаётся n_frames кадров, затем слив. Возвращает байты
// каждого кадра. Единственная реализация для стресса, короткого входа
// и teardown — тесты не дублируют настройку контекста.

PipelineRun run_pipeline(int n_threads, int n_frames, bool dc_filter)
{
PipelineRun r;
AftenContext s{};
st_setup_ctx(s);
s.system.n_threads = n_threads;
    // Общий между потоками фильтр: его состояние обязано advancing
    // строго в порядке кадров, иначе результат разойдётся с серийным.
    s.params.use_dc_filter = dc_filter ? 1 : 0;
    if (aften_encode_init(&s) != 0) {
        aften_encode_close(&s);
        return r;
    }
    std::vector<float> pcm(
        static_cast<std::size_t>(A52_SAMPLES_PER_FRAME) * 2u);
    std::array<unsigned char, A52_MAX_CODED_FRAME_SIZE> out{};
    bool ok = true;
    const auto take = [&](int n) {
        if (n <= 0) return;
        const std::size_t sz = static_cast<std::size_t>(n);
        r.frames.emplace_back(out.data(), out.data() + sz);
        const auto crc = verify_frame_crc(
            std::span<const unsigned char>(out.data(), sz));
        if (!crc.has_value() || !*crc) ok = false;
    };
    for (int f = 0; f < n_frames && ok; ++f) {
        const double amp = 0.05 + 0.9 * (static_cast<double>(f % 7) / 6.0);
        for (std::size_t i = 0; i < pcm.size(); ++i) {
            const double t = static_cast<double>(
                f * A52_SAMPLES_PER_FRAME
                + static_cast<int>(i / 2u)) / 48000.0;
            pcm[i] = static_cast<float>(
                amp * std::sin(2.0 * 3.14159265358979 * 997.0 * t));
        }
        const int n = aften_encode_frame(&s, out.data(), pcm.data());
        if (n < 0) { ok = false; break; }
        take(n);
    }
    for (;;) {
        const int n = aften_encode_frame(&s, out.data(), nullptr);
        if (n < 0) { ok = false; break; }
        if (n == 0) break;
        take(n);
    }
    aften_encode_close(&s);
    r.ok = ok;
    return r;
}

// 128 кадров на 4 и 8 потоках, сверка байт-в-байт с последовательным
// прогоном. Ловит потерю/дублирование/перестановку кадров и рассинхрон
// общего состояния фильтров — то, что проверка CRC не видит.
bool check_threaded_stress()
{
    constexpr int kFrames = 128;
    const auto ref = run_pipeline(1, kFrames, true);
    if (!ref.ok || ref.frames.size() != static_cast<std::size_t>(kFrames)) {
        diagf("    diag: serial reference produced %llu frames (want %d)\n",
              static_cast<unsigned long long>(ref.frames.size()), kFrames);
        return false;
    }
    bool ok = true;
    for (const int nt : {4, 8}) {
        const auto got = run_pipeline(nt, kFrames, true);
        if (!got.ok
            || got.frames.size() != static_cast<std::size_t>(kFrames)) {
            diagf("    diag: threads=%d produced %llu frames (want %d)\n",
                  nt, static_cast<unsigned long long>(got.frames.size()),
                  kFrames);
            ok = false;
            continue;
        }
        for (int i = 0; i < kFrames; ++i) {
            if (got.frames[static_cast<std::size_t>(i)]
                != ref.frames[static_cast<std::size_t>(i)]) {
                diagf("    diag: threads=%d frame %d differs from serial "
                      "(%llu vs %llu bytes)\n", nt, i,
                      static_cast<unsigned long long>(
                          got.frames[static_cast<std::size_t>(i)].size()),
                      static_cast<unsigned long long>(
                          ref.frames[static_cast<std::size_t>(i)].size()));
                ok = false;
                break;
            }
        }
    }
    return ok;
}

// Вход короче числа потоков: слив не должен обрываться на воркере,
// который ни разу не получал сэмплы.
bool check_threaded_short_input()
{
    struct Case { int threads; int feeds; };
    static constexpr Case kCases[] = {
        {2, 1}, {4, 1}, {4, 3}, {8, 1}, {8, 5},
        {8, 7}, {8, 8}, {8, 10},
    };
    bool ok = true;
    for (const auto& c : kCases) {
        const auto r = run_pipeline(c.threads, c.feeds, false);
        if (!r.ok || r.frames.size() != static_cast<std::size_t>(c.feeds)) {
            diagf("    diag: threads=%d feeds=%d produced=%llu\n",
                  c.threads, c.feeds,
                  static_cast<unsigned long long>(r.frames.size()));
            ok = false;
        }
    }
    return ok;
}

// Закрытие на середине потока: copy_samples() может ждать своей
// очереди, когда публикуется shutdown. Проверяется, что закрытие не
// зависает и не оставляет контекст живым.
bool check_threaded_teardown()
{
    std::vector<float> pcm(
        static_cast<std::size_t>(A52_SAMPLES_PER_FRAME) * 2u, 0.0f);
    std::array<unsigned char, A52_MAX_CODED_FRAME_SIZE> out{};
    for (int iter = 0; iter < 12; ++iter) {
        AftenContext s{};
st_setup_ctx(s);
s.system.n_threads = 4 + (iter % 5);
s.params.use_dc_filter = 1;
        if (aften_encode_init(&s) != 0) {
            aften_encode_close(&s);
            diagf("    diag: teardown iter %d init failed\n", iter);
            return false;
        }
        const int feed = iter % 9;                     // 0..8, в т.ч. < threads
        for (int i = 0; i < feed; ++i)
            (void)aften_encode_frame(&s, out.data(), pcm.data());
        aften_encode_close(&s);                        // без слива
        if (s.private_context != nullptr) {
            diagf("    diag: teardown iter %d leaked context\n", iter);
            return false;
        }
    }
    return true;
}


bool check_revived_api()
{
    namespace fs = std::filesystem;
    const auto tpl = get_silence_frame(48000, 192, 2, 0, 2, false);
    if (tpl.size() != 768u) return false;
    std::vector<std::uint8_t> v(64, 0u);
    v.insert(v.end(), tpl.begin(), tpl.end());
    const auto off = find_ac3_header_offset(v);
    if (!off || *off != 64u) return false;
    const auto base = st_temp_base("revive");
    if (base.empty()) return false;
    fs::path src = base; src += "_s.bin";
    fs::path dst = base; dst += "_d.bin";
    TempFileGuard gs, gd;
    const std::vector<unsigned char> one{1u}, two{2u};
    if (!write_bytes_file(src, one)) return false;
    gs.arm(src);
    if (atomic_replace_file(src, dst, false)) return false;
    gd.arm(dst);
    if (!write_bytes_file(src, two)) return false;
    if (!atomic_replace_file(src, dst, false).has_value()) return false;
    if (atomic_replace_file(src, dst, true)) return false;
    AftenContext s{}; st_setup_ctx(s);
    s.channels = 1; s.acmod = A52_ACMOD_MONO; s.lfe = 0;
    if (aften_encode_init(&s) != 0) { aften_encode_close(&s); return false; }
    std::vector<float> pcm(A52_SAMPLES_PER_FRAME, std::numeric_limits<float>::quiet_NaN());
    pcm[1] = std::numeric_limits<float>::infinity();
    std::array<unsigned char, A52_MAX_CODED_FRAME_SIZE> out{};
    const int n = aften_encode_frame(&s, out.data(), pcm.data());
    bool ok = n > 0;
    if (ok) { const auto c = verify_frame_crc(std::span<const unsigned char>(
out.data(), static_cast<std::size_t>(n))); ok = c.has_value() && *c; }
    aften_encode_close(&s); return ok;
}
// --- resync discards must consume the accumulator budget --------------
bool check_resync_budget()
{
    const auto tpl = get_silence_frame(48000, 192, 2, 0, 2, false);
    if (tpl.size() != 768u) return false;
    const auto base = st_temp_base("rbud");
    if (base.empty()) return false;
    std::filesystem::path src = base; src += "_s.ac3";
    std::filesystem::path dst = base; dst += "_d.ac3";
    TempFileGuard gs, gd;
    std::vector<unsigned char> v;
    st_append_frames(v, tpl, 4);
    v.insert(v.end(), 3u * 768u, 0u);   // 3 dead frame slots, no syncword
    st_append_frames(v, tpl, 4);
    if (!write_bytes_file(src, v)) return false;
    gs.arm(src);
    ConvertOptions co;
    co.input = src; co.output = dst;
    co.from_fps = Rational(25); co.to_fps = Rational(25);
    co.repair = true;
    const auto r = convert(co);
    if (!r) {
        diagf("    diag: rbud convert failed: %s\n", r.error().c_str());
        return false;
    }
    gd.arm(dst);
    std::uint64_t n = 0;
    // 8 good + 3 silence written (bad frame + 2 lost slots reconstructed);
    // the 2 lost frames still count into the input timeline.
    const bool ok = r->output_frames == 11u && r->silenced_frames == 3u
        && r->resync_lost_frames == 2u && r->input_frames == 10u
        && ac3_file_all_crc_valid(dst, &n) && n == 11u;
    if (!ok)
        diagf("    diag: rbud out=%llu sil=%llu lost=%llu in=%llu crc=%llu\n",
              static_cast<unsigned long long>(r->output_frames),
              static_cast<unsigned long long>(r->silenced_frames),
              static_cast<unsigned long long>(r->resync_lost_frames),
              static_cast<unsigned long long>(r->input_frames),
              static_cast<unsigned long long>(n));
    return ok;
}
// --- --frame-size must allow a full scan even with no valid header ------
bool check_full_scan_override()
{
    const auto base = st_temp_base("fsovr");
    if (base.empty()) return false;
    std::filesystem::path src = base; src += "_s.ac3";
    TempFileGuard gs;
    std::vector<unsigned char> v;
    for (int i = 0; i < 12; ++i) {
        auto f = st_bare_frame(768);
        f[4] = 0xC0;                    // fscod 3 -> header invalid everywhere
        v.insert(v.end(), f.begin(), f.end());
    }
    if (!write_bytes_file(src, v)) return false;
    gs.arm(src);
    const auto s = probe(src, 768u, true, false);
    if (!s) {
        diagf("    diag: fsovr probe failed: %s\n", s.error().c_str());
        return false;
    }
    const bool ok = s->crc_was_full_scan && s->crc_scan_truncated
        && s->crc_frames_seen == 0u;
    if (!ok)
        diagf("    diag: fsovr full=%d trunc=%d seen=%llu\n",
              s->crc_was_full_scan ? 1 : 0,
              s->crc_scan_truncated ? 1 : 0,
              static_cast<unsigned long long>(s->crc_frames_seen));
    return ok;
}
// --- Полнота реестра флагов CLI ---------------------------------------
// Каждый флаг из cli::encode_flag_names() обязан доходить до dispatch,
// а не отваливаться как "unknown option". Ловит рассинхрон реестра,
// таблицы булевых флагов и handle_value_flag().
bool check_cli_flag_tables()
{
    bool ok = true;
    for (const auto name : cli::encode_flag_names()) {
        const std::string arg = std::string(name) + "=1";
        std::vector<std::string> args;
        args.emplace_back("AC3Syncer");
        args.emplace_back("--encode");
        args.emplace_back(arg);
        args.emplace_back("a");
        args.emplace_back("b");
        const auto r = cli::parse(args);
        if (r) continue;
        if (r.error() == i18n::trf(i18n::Msg::CliUnknownOption, arg)) {
            diagf("    diag: flag %.*s registered but not dispatched\n",
                  static_cast<int>(name.size()), name.data());
            ok = false;
        }
    }
    return ok;
}

// --- Форма реализации полосового фильтра (--bw-filter-df) -------------
// DF-I и DF-II дают одну АЧХ, но это разные кернелы. FilterContext.id
// делает выбор наблюдаемым, иначе флаг мог бы молча игнорироваться.
bool check_bw_filter_form()
{
    bool ok = true;
    for (int df = 1; df <= 2; ++df) {
        AftenContext s{};
        st_setup_ctx(s);
        s.params.bwcode = 0;
        s.params.use_bw_filter = 1;
        s.params.bw_filter_df = df;
        if (aften_encode_init(&s) != 0) {
            aften_encode_close(&s);
            diagf("    diag: df=%d init failed\n", df);
            return false;
        }
        auto* ctx = static_cast<A52Context*>(s.private_context);
        const int want = (df == 1) ? FILTER_ID_BUTTERWORTH_I
                                   : FILTER_ID_BUTTERWORTH_II;
        const char* fname = ctx ? filter_name(&ctx->bw_filter[0]) : "none";
if (!ctx || ctx->bw_filter[0].id != want
|| std::string_view(fname) == "none") {
diagf("    diag: df=%d id=%d (want %d) name=%s\n",
df,
ctx ? static_cast<int>(ctx->bw_filter[0].id) : -1, want,
fname);
ok = false;
}
        aften_encode_close(&s);
    }
    return ok;
}

// --- RAII move-операции (не вызываются в дереве; контракт типа) ------
bool check_raii_move_ops()
{
namespace fs = std::filesystem;
const auto base = st_temp_base("raii");
if (base.empty()) return false;
fs::path g = base; g += ".guard";
const std::vector<unsigned char> one{1u};
if (!write_bytes_file(g, one)) return false;
{ TempFileGuard a; a.arm(g); TempFileGuard b(std::move(a));
  if (!fs::exists(g)) {
      diagf("    diag: move-ctor deleted the file early\n"); return false; } }
if (fs::exists(g)) { diagf("    diag: moved-to guard did not remove\n"); return false; }
if (!write_bytes_file(g, one)) return false;
{ TempFileGuard a; a.arm(g); TempFileGuard b; b = std::move(a); }
if (fs::exists(g)) { diagf("    diag: move-assign did not remove\n"); return false; }
{ AlignedArray<std::uint8_t> a(16); if (!a.ok()) return false; a[0] = 7;
  AlignedArray<std::uint8_t> b(std::move(a));
  if (a.size() != 0 || !a.ok() || b.size() != 16 || b[0] != 7) return false;
  AlignedArray<std::uint8_t> c; c = std::move(b);
  if (b.size() != 0 || c.size() != 16 || c[0] != 7) return false; }
return true;
}
// --- atomic_replace_file(force): результат обязан существовать -------
bool check_atomic_replace_force()
{
namespace fs = std::filesystem;
const auto base = st_temp_base("arep");
if (base.empty()) return false;
fs::path src = base; src += "_s.bin";
fs::path dst = base; dst += "_d.bin";
fs::path bak = dst;  bak += ".bak";
TempFileGuard gs, gd, gb;
const std::vector<unsigned char> three(3, 1u), two(2, 2u);
if (!write_bytes_file(src, three)) return false;
gs.arm(src);
if (const auto e = atomic_replace_file(src, dst, false)) {
diagf("    diag: arep noforce err=%s\n", e->c_str());
return false; }
gd.arm(dst);
std::error_code e0;
if (!fs::exists(dst, e0) || fs::file_size(dst, e0) != 3u) {
diagf("    diag: arep noforce dst missing or size != 3\n");
return false; }
if (!write_bytes_file(src, two)) return false;
const auto err = atomic_replace_file(src, dst, true);
std::error_code ed, es, eb, ez, ebz;
const bool hd = fs::exists(dst, ed);
const bool hs = fs::exists(src, es);
const bool hb = fs::exists(bak, eb);
const auto sz = hd ? fs::file_size(dst, ez)  : 0ull;
const auto bz = hb ? fs::file_size(bak, ebz) : 0ull;
diagf("    diag: arep force err=%s dst=%d(%llu) src=%d bak=%d(%llu) "
"(want err=none dst=1 size=2 src=0 bak=0)\n",
err ? err->c_str() : "none",
hd ? 1 : 0, static_cast<unsigned long long>(ez  ? 0ull : sz),
hs ? 1 : 0,
hb ? 1 : 0, static_cast<unsigned long long>(ebz ? 0ull : bz));
gb.arm(bak);
return !err && hd && !hs && !ez && sz == 2u;
}
bool check_bitreader()
{
    const std::array<std::uint8_t, 2> b{0xAB, 0xCD};
    BitReader br(std::span<const std::uint8_t>{b});
    if (br.read(4) != 0xA) return false;
    if (br.position() != 4) return false;
    if (br.read(8) != 0xBC) return false;
    if (br.position() != 12) return false;
    br.skip(4);
    if (br.position() != 16 || !br.ok()) return false;
    br.skip(1);
    if (br.ok() || br.read(1) != 0 || br.position() != 16) return false;
    BitReader z(std::span<const std::uint8_t>{b});
    if (z.read(0) != 0 || z.position() != 0 || !z.ok()) return false;
    if (z.read(33) != 0 || z.ok()) return false;
    return true;
}
// --- sync detection: CRC fast-accept + fallback to first parse-valid ---
bool check_sync_crc_fallback()
{
    const auto tpl = get_silence_frame(48000, 192, 2, 0, 2, false);
    if (tpl.size() != 768u) return false;
    const auto base = st_temp_base("syncfb");
    if (base.empty()) return false;
    std::filesystem::path src = base; src += "_s.ac3";
    std::filesystem::path dst = base; dst += "_d.ac3";
    TempFileGuard gs, gd;
    std::vector<unsigned char> v(100, 0u);
    st_append_frames(v, tpl, 1);
    v.insert(v.end(), 768u, 0u);
    st_append_frames(v, tpl, 3);
    if (!write_bytes_file(src, v)) return false;
    gs.arm(src);
    {
        std::ifstream in(src, std::ios::binary);
        std::vector<std::uint8_t> buf(4096);
        in.read(reinterpret_cast<char*>(buf.data()),
                static_cast<std::streamsize>(buf.size()));
        const auto got = static_cast<std::size_t>(in.gcount());
        const auto loc = find_ac3_header(
            std::span<const std::uint8_t>(buf.data(), got));
        if (!loc || loc->offset != 100u) {
            diagf("    diag: syncfb offset=%llu (want 100)\n",
                  loc ? static_cast<unsigned long long>(loc->offset) : 0ull);
            return false;
        }
    }
    ConvertOptions co;
    co.input = src; co.output = dst;
    co.from_fps = Rational(25); co.to_fps = Rational(25);
    co.repair = true;
    const auto r = convert(co);
    if (!r) {
        diagf("    diag: syncfb convert: %s\n", r.error().c_str());
        return false;
    }
    gd.arm(dst);
    std::uint64_t n = 0;
    if (r->input_frames != 5u || r->output_frames != 5u
        || r->silenced_frames != 1u
        || !ac3_file_all_crc_valid(dst, &n) || n != 5u) {
        diagf("    diag: syncfb in=%llu out=%llu sil=%llu crc=%llu\n",
              static_cast<unsigned long long>(r->input_frames),
              static_cast<unsigned long long>(r->output_frames),
              static_cast<unsigned long long>(r->silenced_frames),
              static_cast<unsigned long long>(n));
        return false;
    }
    return true;
}

bool check_sync_fake_crc_reject()
{
    const auto tpl = get_silence_frame(48000, 192, 2, 0, 2, false);
    if (tpl.size() != 768u) return false;
    auto fake = st_bare_frame(768);
    fake[400] = static_cast<unsigned char>(fake[400] ^ 0xFFu);
    const auto base = st_temp_base("syncfake");
    if (base.empty()) return false;
    std::filesystem::path src = base; src += "_s.ac3";
    std::filesystem::path dst = base; dst += "_d.ac3";
    TempFileGuard gs, gd;
    std::vector<unsigned char> v(64, 0u);
    v.insert(v.end(), fake.begin(), fake.end());
    v.insert(v.end(), 32, 0u);
    st_append_frames(v, tpl, 4);
    if (!write_bytes_file(src, v)) return false;
    gs.arm(src);
    ConvertOptions co;
    co.input = src; co.output = dst;
    co.from_fps = Rational(25); co.to_fps = Rational(25);
    const auto r = convert(co);
    if (!r || r->input_frames != 4u || r->output_frames != 4u) {
        diagf("    diag: syncfake in=%llu out=%llu (want 4/4)\n",
              r ? static_cast<unsigned long long>(r->input_frames) : 0ull,
              r ? static_cast<unsigned long long>(r->output_frames) : 0ull);
        return false;
    }
    gd.arm(dst);
    std::uint64_t n = 0;
    return ac3_file_all_crc_valid(dst, &n) && n == 4u;
}


// --- truncated final frame with a VALID header: scan and --repair must
//     classify it as a damaged frame, not as padding --------------------
bool check_truncated_tail_valid_header()
{
    const auto tpl = get_silence_frame(48000, 192, 2, 0, 2, false);
    if (tpl.size() != 768u) return false;
    const auto base = st_temp_base("trunc");
    if (base.empty()) return false;
    std::filesystem::path src = base; src += "_s.ac3";
    std::filesystem::path dst = base; dst += "_d.ac3";
    TempFileGuard gs, gd;
    std::vector<unsigned char> v;
    st_append_frames(v, tpl, 4);
    v.insert(v.end(), tpl.begin(), tpl.begin() + 60);
    if (!write_bytes_file(src, v)) return false;
    gs.arm(src);
    const auto s = probe(src, std::nullopt, true, false);
    if (!s) return false;
    if (!s->crc_was_full_scan || s->crc_scan_truncated
        || s->crc_frames_seen != 5u || s->crc_frames_checked != 4u
        || s->crc_frames_unverified != 1u || s->crc_trailing_bytes != 0u) {
        diagf("    diag: trunc scan seen=%llu checked=%llu unver=%llu trail=%llu\n",
              static_cast<unsigned long long>(s->crc_frames_seen),
              static_cast<unsigned long long>(s->crc_frames_checked),
              static_cast<unsigned long long>(s->crc_frames_unverified),
              static_cast<unsigned long long>(s->crc_trailing_bytes));
        return false;
    }
    ConvertOptions co;
    co.input = src; co.output = dst;
    co.from_fps = Rational(25); co.to_fps = Rational(25);
    co.repair = true;
    const auto r = convert(co);
    if (!r) return false;
    gd.arm(dst);
    std::uint64_t n = 0;
    return r->input_frames == 5u && r->output_frames == 5u
        && r->silenced_frames == 1u
        && ac3_file_all_crc_valid(dst, &n) && n == 5u;
}

// --- from == to: byte-exact copy (documented contract) ------------------
bool check_convert_identity()
{
    const auto tpl = get_silence_frame(48000, 192, 2, 0, 2, false);
    if (tpl.size() != 768u) return false;
    const auto base = st_temp_base("ident");
    if (base.empty()) return false;
    std::filesystem::path src = base; src += "_s.ac3";
    std::filesystem::path dst = base; dst += "_d.ac3";
    TempFileGuard gs, gd;
    std::vector<unsigned char> v;
    st_append_frames(v, tpl, 8);
    if (!write_bytes_file(src, v)) return false;
    gs.arm(src);
    ConvertOptions co;
    co.input = src; co.output = dst;
    co.from_fps = Rational(25); co.to_fps = Rational(25);
    const auto r = convert(co);
    if (!r) return false;
    gd.arm(dst);
    if (r->input_frames != 8u || r->output_frames != 8u) return false;
    std::vector<unsigned char> out(v.size());
    std::ifstream in(dst, std::ios::binary);
    in.read(reinterpret_cast<char*>(out.data()),
            static_cast<std::streamsize>(out.size()));
    return static_cast<std::size_t>(in.gcount()) == out.size() && out == v;
}

}  // namespace
bool run_selftest(bool verbose, std::string_view filter)
{
    g_verbose = verbose;
    bool all = true;
    std::size_t executed = 0;
    const auto run = [&](const char* name, bool (*fn)()) {
        if (!filter.empty()
            && std::string_view(name).find(filter) == std::string_view::npos)
            return;
        ++executed;

        const bool ok = fn();
        report(name, ok);
        all = all && ok;
    };
    run("channel remap (all sample formats)",       &check_remap);
    run("silence template + CRC",                   &check_silence);
    run("44.1 kHz two frame sizes",         &check_441);
    run("threaded encoder priming + flush",         &check_threaded_encode);
    run("threaded encoder: input shorter than threads",
        &check_threaded_short_input);
    run("PCM seek/position API",                    &check_pcm_api);
    run("PCM 24-bit byte order (LE/BE)",
        &check_pcm_24bit_order);
    run("A/52 tables + rational parsing",           &check_tables);
run("BitReader bounds + position()",            &check_bitreader);
    run("MDCT wiring + SIMD bit-exactness",         &check_mdct);
    run("band filters (bandstop/bandpass/allpass)", &check_filters);
    run("bandwidth filter order wiring",
        &check_bw_filter_order);
    run("VBR stream framing + CRC",                 &check_vbr_stream);
    run("exponent set 0 (--expstr-best)",    &check_expstr_best);
    run("one-pole DC removal / DC unity",           &check_dc_filter);
    run("WAV chunk alignment + truncation",         &check_wav_chunks);
    run("convert + repair pipeline",                &check_convert_pipeline);
    run("i18n catalogs",                            &check_catalogs);
run("A/52 metadata + silence inheritance",    &check_metadata);
    run("CLI parser contract",                      &check_cli_parse);
    run("bw filter form", &check_bw_filter_form);
    run("CLI flag tables", &check_cli_flag_tables);
    run("revived API (sync offset / atomic replace / NaN)", &check_revived_api);
    run("encode wrapper (skip/limit/plain)",        &check_encode_wrapper);
    run("44.1 kHz convert pipeline",                &check_convert_441);
    run("FIR filter family",                        &check_fir);
    run("A/52 conditional header fields",        &check_metadata_conditional_fields);
    run("metadata inheritance (dual mono/xbsi)", &check_metadata_inheritance);
    run("CRC1 boundaries across sample rates",   &check_crc_boundaries);
    run("DRC detection (dynrnge/addbsie)",       &check_drc_detection);
    run("aligned allocation (16/32/64)",         &check_aligned_alloc);
    run("SIMD vs portable bit-exact stream",  &check_simd_bitexact);

    run("convert: leading garbage (window/chunk/beyond)",
        &check_convert_leading_garbage);
    run("convert: sync CRC fallback (damage after valid frame)",
        &check_sync_crc_fallback);
    run("convert: sync fake header CRC rejection",
        &check_sync_fake_crc_reject);
    run("convert: variable frame size + bitrate",
        &check_convert_variable_sizes);
    run("convert: 32 kHz pipeline",               &check_convert_32k);
    run("convert: --frame-size override",
        &check_convert_frame_size_override);
    run("convert: full CRC scan + resync + tail", &check_full_crc_scan);
    run("convert: corrupt tail frame (syncword)", &check_corrupt_tail_frame);
run("convert: corrupt tail without syncword", &check_corrupt_tail_no_sync);
    run("path_util: temp names + guards",         &check_temp_names_and_guards);
    run("path_util: check_output_path contract",  &check_output_path_contract);
run("path_util: atomic replace (force)", &check_atomic_replace_force);
    run("A/52 dual mono: dynrng2e-only DRC",
        &check_dual_mono_dynrng2);
    run("A/52 langcod / production info inheritance",
        &check_metadata_production_info);
    run("threaded stress: 128 frames on 4/8 threads",
        &check_threaded_stress);
    run("threaded encoder: teardown under load",
        &check_threaded_teardown);
    run("silence cache: all 19 A/52 bitrates", &check_silence_all_bitrates);
run("RAII move ops (guard/AlignedArray)", &check_raii_move_ops);
    run("repair: resync discards consume budget", &check_resync_budget);
    run("convert: truncated tail with valid header", &check_truncated_tail_valid_header);
    run("convert: from==to byte-exact identity", &check_convert_identity);
    run("full CRC scan with --frame-size, no header", &check_full_scan_override);

    for (const auto& d : g_st_dirs) {
        std::error_code dec;
        std::filesystem::remove_all(d, dec);
    }
    g_st_dirs.clear();
    if (!filter.empty() && executed == 0) {
        std::fprintf(stderr, "selftest: no case matches filter '%.*s'\n",
                     static_cast<int>(filter.size()), filter.data());
        return false;
    }
    return all;
}

}  // namespace ac3syncer