// Flake++ — test_wma_mclms.cpp
// Cross-checks the WMA Lossless decoder (including MCLMS) against
// ffmpeg's native decoder. Skipped if ffmpeg is missing or if the
// local ffmpeg build has no wmalossless encoder.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/encode.hpp"
#include "test_util.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <vector>

namespace fs = std::filesystem;

namespace {

bool have_ffmpeg() {
    return std::system("ffmpeg -version >/dev/null 2>&1") == 0;
}

// Generate a 5.1 test signal: FL/FR sine, FC/Sub sine at different
// frequencies, BL/BR noise. Correlated enough for MCLMS to kick in
// on most encoders.
std::vector<flakepp::i32> make_5_1(std::size_t n, unsigned seed) {
    std::mt19937 rng(seed);
    std::vector<flakepp::i32> s(n * 6);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / 44100.0;
        const double fl = 20000.0 * std::sin(2 * 3.14159265 * 440.0 * t);
        const double fr = 20000.0 * std::sin(2 * 3.14159265 * 440.0 * t
                                              + 0.05);
        const double fc = 18000.0 * std::sin(2 * 3.14159265 * 660.0 * t);
        const double lf = 15000.0 * std::sin(2 * 3.14159265 *  80.0 * t);
        const double bl = static_cast<double>(rng() % 20000) - 10000.0;
        const double br = static_cast<double>(rng() % 20000) - 10000.0;
        s[i * 6 + 0] = static_cast<flakepp::i32>(fl);
        s[i * 6 + 1] = static_cast<flakepp::i32>(fr);
        s[i * 6 + 2] = static_cast<flakepp::i32>(fc);
        s[i * 6 + 3] = static_cast<flakepp::i32>(lf);
        s[i * 6 + 4] = static_cast<flakepp::i32>(bl);
        s[i * 6 + 5] = static_cast<flakepp::i32>(br);
    }
    return s;
}

void test_wma_mclms_5_1() {
    if (!have_ffmpeg()) {
        std::printf("  (skipped: ffmpeg not found)\n");
        return;
    }
    if (!flakepp::intermediate::available(
            flakepp::intermediate::Format::WmaLossless)) {
        std::printf("  (skipped: WMA decoder not compiled in)\n");
        return;
    }

    const auto dir = fs::temp_directory_path() / "flakepp_wma_mclms";
    fs::create_directories(dir);
    const auto wav  = dir / "in.wav";
    const auto wma  = dir / "in.wma";
    const auto ref  = dir / "ref.wav";

    const std::size_t frames = 8192;
    const auto samples = make_5_1(frames, 0xC0FFEEu);
    test_util::write_wav(wav, samples, 6, 44100, 16);

    // Try -strict experimental; older ffmpeg needs it for wmalossless.
    const std::string enc_cmd =
        "ffmpeg -y -strict experimental -i \"" + wav.string() +
        "\" -c:a wmalossless \"" + wma.string() +
        "\" >/dev/null 2>&1";
    if (std::system(enc_cmd.c_str()) != 0) {
        std::printf("  (skipped: ffmpeg wmalossless encode failed)\n");
        fs::remove_all(dir);
        return;
    }
    const std::string ref_cmd =
        "ffmpeg -y -i \"" + wma.string() + "\" \"" +
        ref.string() + "\" >/dev/null 2>&1";
    if (std::system(ref_cmd.c_str()) != 0) {
        std::printf("  (skipped: ffmpeg wma decode failed)\n");
        fs::remove_all(dir);
        return;
    }

    const auto expected = flakepp::encode::read_wav(ref);
    const auto decoded  = flakepp::intermediate::decode_file(wma);

    CHECK(decoded.channels        == 6);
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
                "  WMA MCLMS: %zu mismatch(es), first at %zu: "
                "got %d, want %d\n",
                n_mismatch, first,
                decoded.samples[first],
                expected.samples[first]);
        }
        CHECK(n_mismatch == 0);
    }
    fs::remove_all(dir);
}

void test_wma_probe_5_1() {
    if (!have_ffmpeg()) {
        std::printf("  (skipped: ffmpeg not found)\n");
        return;
    }
    const auto dir = fs::temp_directory_path() / "flakepp_wma_probe";
    fs::create_directories(dir);
    const auto wav = dir / "in.wav";
    const auto wma = dir / "in.wma";

    const auto samples = make_5_1(4096, 1u);
    test_util::write_wav(wav, samples, 6, 48000, 16);
    const std::string cmd =
        "ffmpeg -y -strict experimental -i \"" + wav.string() +
        "\" -c:a wmalossless \"" + wma.string() +
        "\" >/dev/null 2>&1";
    if (std::system(cmd.c_str()) != 0) {
        fs::remove_all(dir);
        return;
    }
    const auto probed = flakepp::intermediate::probe_file(wma);
    CHECK(probed.channels        == 6);
    CHECK(probed.sample_rate     == 48000);
    CHECK(probed.samples.empty());
    fs::remove_all(dir);
}

} // namespace

int main() {
    std::printf("test_wma_mclms: running ...\n");
    test_wma_mclms_5_1();
    test_wma_probe_5_1();
    if (test_util::failures() == 0) {
        std::printf("test_wma_mclms: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_wma_mclms: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
