// Flake++ — test_flac_reference.cpp
// Compares Flake++ lossless output against the reference `flac` CLI,
// when available in PATH. Skipped silently otherwise.
// Inspired by yuroyami/AudioKodec's reference-decoder tests.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/encode.hpp"
#include "test_util.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <vector>

namespace fs = std::filesystem;

namespace {

bool have_flac_cli() {
    return std::system("flac --version >/dev/null 2>&1") == 0;
}

} // namespace

int main() {
    std::printf("test_flac_reference: running ...\n");
    if (!have_flac_cli()) {
        std::printf("test_flac_reference: SKIP (flac CLI not found)\n");
        return 0;
    }

    const auto dir = fs::temp_directory_path() / "flakepp_flac_ref";
    fs::create_directories(dir);
    const auto wav = dir / "in.wav";
    const auto our = dir / "our.flac";
    const auto dec = dir / "ref_dec.wav";

    std::vector<flakepp::i32> samples(8192);
    std::mt19937 rng(0xF1AC);
    for (auto& s : samples) {
        s = static_cast<flakepp::i32>(rng() % 40000) - 20000;
    }
    test_util::write_wav(wav, samples, 1, 44100, 16);

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 2048;
    flakepp::encode::encode_file(wav, our, cfg);
    CHECK(flakepp::encode::verify_flac(our));

    std::string dcmd = "flac -d --silent --force -o \"" +
                       dec.string() + "\" \"" + our.string() + "\"";
    CHECK(std::system(dcmd.c_str()) == 0);

    const auto roundtrip = flakepp::encode::read_wav(dec);
    CHECK(roundtrip.samples == samples);

    fs::remove_all(dir);
    if (test_util::failures() == 0) {
        std::printf("test_flac_reference: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_flac_reference: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
