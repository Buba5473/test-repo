// Flake++ — test_intermediate.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/encode.hpp"
#include "test_util.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <vector>

namespace fs = std::filesystem;

namespace {

void test_detection() {
    // WavPack
    {
        flakepp::u8 b[12] = {'w', 'v', 'p', 'k', 0,0,0,0, 0,0,0,0};
        CHECK(flakepp::intermediate::detect(
            std::span<const flakepp::u8>(b, 12))
              == flakepp::intermediate::Format::WavPack);
    }
    // Monkey's
    {
        flakepp::u8 b[12] = {'M', 'A', 'C', ' ', 0,0,0,0, 0,0,0,0};
        CHECK(flakepp::intermediate::detect(
            std::span<const flakepp::u8>(b, 12))
              == flakepp::intermediate::Format::Monkey);
    }
    // WMA
    {
        flakepp::u8 b[16] = {
            0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
            0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C
        };
        CHECK(flakepp::intermediate::detect(
            std::span<const flakepp::u8>(b, 16))
              == flakepp::intermediate::Format::WmaLossless);
    }
    // MP4
    {
        flakepp::u8 b[12] = {0,0,0,0x20, 'f','t','y','p','M','4','A',' '};
        CHECK(flakepp::intermediate::detect(
            std::span<const flakepp::u8>(b, 12))
              == flakepp::intermediate::Format::Alac);
    }
    // Unknown
    {
        flakepp::u8 b[12] = {0,0,0,0,0,0,0,0,0,0,0,0};
        CHECK(flakepp::intermediate::detect(
            std::span<const flakepp::u8>(b, 12))
              == flakepp::intermediate::Format::Unknown);
    }
}

void test_stubs_throw() {
    // The header is enough for detect() to return WavPack;
    // decode() then either runs the real decoder (which throws
    // "wavpack: no audio blocks found") or the stub (which
    // mentions "WavPack" in its roadmap). Both paths MUST throw
    // FormatError — that is the invariant this test guards.
    flakepp::u8 wv[16] = {'w','v','p','k', 0,0,0,0, 0,0,0,0, 0,0,0,0};
    bool threw = false;
    try {
        (void)flakepp::intermediate::decode(
            std::span<const flakepp::u8>(wv, 16));
    } catch (const flakepp::FormatError&) {
        threw = true;
    }
    CHECK(threw);
}

bool have_ffmpeg() {
    return std::system("ffmpeg -version >/dev/null 2>&1") == 0;
}

// Generate an ALAC file via ffmpeg, decode with our ALAC decoder, and
// compare sample-for-sample against the WAV that ffmpeg decoded natively.
// Cross-check WavPack against ffmpeg.
void test_wavpack_via_ffmpeg() {
    if (!have_ffmpeg()) {
        std::printf("  (skipped: ffmpeg not found)\n");
        return;
    }
    // Full DECORR_SAMPLES path: assert bit-exactness, not just size.
    const auto dir = fs::temp_directory_path() / "flakepp_wv_test";
    fs::create_directories(dir);
    const auto wav = dir / "in.wav";
    const auto wv  = dir / "in.wv";
    const auto ref = dir / "ref.wav";

    std::vector<flakepp::i32> samples(4096 * 2);
    std::mt19937 rng(2);
    for (auto& s : samples) {
        s = static_cast<flakepp::i32>(rng() % 40000) - 20000;
    }
    test_util::write_wav(wav, samples, 2, 44100, 16);
    const std::string enc_cmd =
        "ffmpeg -y -i \"" + wav.string() + "\" -c:a wavpack \""
        + wv.string() + "\" >/dev/null 2>&1";
    if (std::system(enc_cmd.c_str()) != 0) {
        std::printf("  (skipped: ffmpeg WavPack encode failed)\n");
        fs::remove_all(dir);
        return;
    }
    const std::string ref_cmd =
        "ffmpeg -y -i \"" + wv.string() + "\" \"" + ref.string()
        + "\" >/dev/null 2>&1";
    if (std::system(ref_cmd.c_str()) != 0) {
        std::printf("  (skipped: ffmpeg WavPack decode failed)\n");
        fs::remove_all(dir);
        return;
    }
    const auto expected = flakepp::encode::read_wav(ref);
    const auto decoded  = flakepp::intermediate::decode_file(wv);
    CHECK(decoded.channels == expected.channels);
    CHECK(decoded.bits_per_sample == expected.bits_per_sample);
    CHECK(decoded.sample_rate == expected.sample_rate);
    CHECK(decoded.samples.size() == expected.samples.size());
    if (decoded.samples.size() == expected.samples.size()) {
        // Bit-exact cross-check with a precise first-mismatch
        // report. The check counts ALL mismatches (not just the
        // first) so a systematic entropy/predictor error is
        // visible in the test output.
        std::size_t n_mismatch = 0;
        std::size_t first = 0;
        for (std::size_t i = 0; i < decoded.samples.size(); ++i) {
            if (decoded.samples[i] != expected.samples[i]) {
                if (n_mismatch == 0) first = i;
                ++n_mismatch;
            }
        }
        if (n_mismatch > 0) {
            std::fprintf(stderr,
                "  WavPack: %zu mismatch(es), first at %zu: "
                "got %d, want %d\n",
                n_mismatch, first,
                decoded.samples[first],
                expected.samples[first]);
        }
        CHECK(n_mismatch == 0);
    }
    fs::remove_all(dir);
}

// Cross-check APE against ffmpeg.
void test_ape_via_ffmpeg() {
    if (!have_ffmpeg()) {
        std::printf("  (skipped: ffmpeg not found)\n");
        return;
    }
    // Full counts_3980 range-coder path: assert bit-exactness.
    const auto dir = fs::temp_directory_path() / "flakepp_ape_test";
    fs::create_directories(dir);
    const auto wav = dir / "in.wav";
    const auto ape = dir / "in.ape";
    const auto ref = dir / "ref.wav";

    std::vector<flakepp::i32> samples(4096 * 2);
    std::mt19937 rng(3);
    for (auto& s : samples) {
        s = static_cast<flakepp::i32>(rng() % 40000) - 20000;
    }
    test_util::write_wav(wav, samples, 2, 44100, 16);
    const std::string enc_cmd =
        "ffmpeg -y -i \"" + wav.string() + "\" -c:a ape \""
        + ape.string() + "\" >/dev/null 2>&1";
    if (std::system(enc_cmd.c_str()) != 0) {
        std::printf("  (skipped: ffmpeg APE encode failed)\n");
        fs::remove_all(dir);
        return;
    }
    const std::string ref_cmd =
        "ffmpeg -y -i \"" + ape.string() + "\" \"" + ref.string()
        + "\" >/dev/null 2>&1";
    if (std::system(ref_cmd.c_str()) != 0) {
        std::printf("  (skipped: ffmpeg APE decode failed)\n");
        fs::remove_all(dir);
        return;
    }
    const auto expected = flakepp::encode::read_wav(ref);
    const auto decoded  = flakepp::intermediate::decode_file(ape);
    CHECK(decoded.channels == expected.channels);
    CHECK(decoded.bits_per_sample == expected.bits_per_sample);
    CHECK(decoded.sample_rate == expected.sample_rate);
    CHECK(decoded.samples.size() == expected.samples.size());
    if (decoded.samples.size() == expected.samples.size()) {
        std::size_t n_mismatch = 0;
        std::size_t first = 0;
        for (std::size_t i = 0; i < decoded.samples.size(); ++i) {
            if (decoded.samples[i] != expected.samples[i]) {
                if (n_mismatch == 0) first = i;
                ++n_mismatch;
            }
        }
        if (n_mismatch > 0) {
            std::fprintf(stderr,
                "  APE: %zu mismatch(es), first at %zu: "
                "got %d, want %d\n",
                n_mismatch, first,
                decoded.samples[first],
                expected.samples[first]);
        }
        CHECK(n_mismatch == 0);
    }
    fs::remove_all(dir);
}

void test_alac_via_ffmpeg() {
    if (!have_ffmpeg()) {
        std::printf("  (skipped: ffmpeg not found)\n");
        return;
    }
    const auto dir = fs::temp_directory_path() / "flakepp_alac_test";
    fs::create_directories(dir);
    const auto wav = dir / "in.wav";
    const auto m4a = dir / "in.m4a";
    const auto ref = dir / "ref.wav";

    std::vector<flakepp::i32> samples(4096 * 2);
    std::mt19937 rng(1);
    for (auto& s : samples) {
        s = static_cast<flakepp::i32>(rng() % 40000) - 20000;
    }
    test_util::write_wav(wav, samples, 2, 44100, 16);

    const std::string enc_cmd =
        "ffmpeg -y -i \"" + wav.string() + "\" -c:a alac \""
        + m4a.string() + "\" >/dev/null 2>&1";
    if (std::system(enc_cmd.c_str()) != 0) {
        std::printf("  (skipped: ffmpeg ALAC encode failed)\n");
        fs::remove_all(dir);
        return;
    }
    const std::string ref_cmd =
        "ffmpeg -y -i \"" + m4a.string() + "\" \"" + ref.string()
        + "\" >/dev/null 2>&1";
    if (std::system(ref_cmd.c_str()) != 0) {
        std::printf("  (skipped: ffmpeg decode failed)\n");
        fs::remove_all(dir);
        return;
    }

    const auto expected = flakepp::encode::read_wav(ref);
    const auto decoded  = flakepp::intermediate::decode_file(m4a);

    CHECK(decoded.channels == expected.channels);
    CHECK(decoded.bits_per_sample == expected.bits_per_sample);
    CHECK(decoded.sample_rate == expected.sample_rate);
    CHECK(decoded.samples.size() == expected.samples.size());
    if (decoded.samples.size() == expected.samples.size()) {
        bool equal = true;
        for (std::size_t i = 0; i < decoded.samples.size(); ++i) {
            if (decoded.samples[i] != expected.samples[i]) {
                std::fprintf(stderr,
                    "  ALAC mismatch at %zu: got %d, want %d\n",
                    i, decoded.samples[i], expected.samples[i]);
                equal = false;
                break;
            }
        }
        CHECK(equal);
    }
    fs::remove_all(dir);
}


// Cross-check WMA Lossless against ffmpeg.  Skipped silently when
// ffmpeg is missing, the WMA decoder is not compiled in, or the
// local ffmpeg build lacks the experimental wmalossless encoder.
//
// Also exercises probe_file(): header-only parsing must report the
// same channels / bits / sample_rate as the full decode, and its
// total_frames estimate must be in a sane range around the actual
// frame count (header-only cannot be exact: it derives the count
// from play_duration, which includes any preroll padding).
void test_wma_via_ffmpeg() {
    if (!have_ffmpeg()) {
        std::printf("  (skipped: ffmpeg not found)\n");
        return;
    }
    if (!flakepp::intermediate::available(
            flakepp::intermediate::Format::WmaLossless)) {
        std::printf("  (skipped: WMA decoder not compiled in)\n");
        return;
    }

    const auto dir = fs::temp_directory_path() / "flakepp_wma_test";
    fs::create_directories(dir);
    const auto wav = dir / "in.wav";
    const auto wma = dir / "in.wma";
    const auto ref = dir / "ref.wav";

    std::vector<flakepp::i32> samples(4096 * 2);
    std::mt19937 rng(4);
    for (auto& s : samples) {
        s = static_cast<flakepp::i32>(rng() % 40000) - 20000;
    }
    test_util::write_wav(wav, samples, 2, 44100, 16);

    // FFmpeg marks the wmalossless encoder experimental; older
    // builds require -strict, newer ones accept it unconditionally.
    const std::string enc_cmd =
        "ffmpeg -y -strict experimental -i \"" + wav.string()
        + "\" -c:a wmalossless \"" + wma.string()
        + "\" >/dev/null 2>&1";
    if (std::system(enc_cmd.c_str()) != 0) {
        std::printf(
            "  (skipped: ffmpeg WMA Lossless encode failed)\n");
        fs::remove_all(dir);
        return;
    }
    const std::string ref_cmd =
        "ffmpeg -y -i \"" + wma.string() + "\" \"" + ref.string()
        + "\" >/dev/null 2>&1";
    if (std::system(ref_cmd.c_str()) != 0) {
        std::printf(
            "  (skipped: ffmpeg WMA Lossless decode failed)\n");
        fs::remove_all(dir);
        return;
    }

    const auto expected = flakepp::encode::read_wav(ref);

    // 1. probe_file(): header-only, samples empty, format correct.
    const auto probed = flakepp::intermediate::probe_file(wma);
    CHECK(probed.channels        == expected.channels);
    CHECK(probed.bits_per_sample == expected.bits_per_sample);
    CHECK(probed.sample_rate     == expected.sample_rate);
    CHECK(probed.samples.empty());
    CHECK(probed.total_frames > 0);
    // Header-only estimate: within 2x of the actual frame count.
    // Tighter tolerance would flag legitimate preroll padding.
    const auto actual = expected.total_frames;
    if (actual > 0) {
        CHECK(probed.total_frames >= actual / 2);
        CHECK(probed.total_frames <= actual * 2);
    }

    // 2. Full decode: bit-exact against the ffmpeg reference.
    const auto decoded = flakepp::intermediate::decode_file(wma);
    CHECK(decoded.channels        == expected.channels);
    CHECK(decoded.bits_per_sample == expected.bits_per_sample);
    CHECK(decoded.sample_rate     == expected.sample_rate);
    CHECK(decoded.samples.size()  == expected.samples.size());
    if (decoded.samples.size() == expected.samples.size()) {
        std::size_t n_mismatch = 0;
        std::size_t first = 0;
        for (std::size_t i = 0; i < decoded.samples.size(); ++i) {
            if (decoded.samples[i] != expected.samples[i]) {
                if (n_mismatch == 0) first = i;
                ++n_mismatch;
            }
        }
        if (n_mismatch > 0) {
            std::fprintf(stderr,
                "  WMA: %zu mismatch(es), first at %zu: "
                "got %d, want %d\n",
                n_mismatch, first,
                decoded.samples[first],
                expected.samples[first]);
        }
        CHECK(n_mismatch == 0);
    }
    fs::remove_all(dir);
}

} // namespace

int main() {
    std::printf("test_intermediate: running ...\n");
    test_detection();
    test_stubs_throw();
    test_alac_via_ffmpeg();
    test_wavpack_via_ffmpeg();
    test_ape_via_ffmpeg();
    test_wma_via_ffmpeg();
    if (test_util::failures() == 0) {
        std::printf("test_intermediate: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_intermediate: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
