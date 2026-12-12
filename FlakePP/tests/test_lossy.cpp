// Flake++ — test_lossy.cpp
// Ensures that lossy mode produces smaller output, remains decodable,
// and that lossless mode is unaffected.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/encode.hpp"
#include "flakepp/recompress.hpp"
#include "flakepp/lossy.hpp"
#include "flakepp/core.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <vector>
#include "test_util.hpp"

namespace {


void write_wav(const std::filesystem::path& path,
               const std::vector<flakepp::i32>& samples,
               int channels, int sample_rate, int bits) {
    test_util::write_wav(path, samples, channels, sample_rate, bits);
}

std::filesystem::path make_input(const std::filesystem::path& dir,
                                 unsigned seed, std::size_t n) {
    const auto wav = dir / "in.wav";
    std::mt19937 rng(seed);
    // Sine + noise so that lossy makes a visible difference.
    std::vector<flakepp::i32> s(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i);
        const double v = 0.6 * std::sin(2*3.14159265358979*440.0*t/44100.0)
                       + 0.05 * (static_cast<double>(rng()%2000)/1000.0 - 1.0);
        s[i] = static_cast<flakepp::i32>(v * 30000.0);
    }
    write_wav(wav, s, 1, 44100, 16);
    return wav;
}

void test_lossy_smaller_than_lossless() {
    const auto dir = std::filesystem::temp_directory_path() / "flakepp_lossy_t";
    std::filesystem::create_directories(dir);
    const auto wav = make_input(dir, 1, 16384);

    flakepp::encode::EncoderConfig ll;
    ll.block_size = 4096;
    const auto out_ll = flakepp::encode::encode_file(
        wav, dir / "ll.flac", ll);

    flakepp::encode::EncoderConfig ly = ll;
    ly.lossy = true;
    ly.lossy_quality = 0;   // aggressive
    ly.lossy_mode = flakepp::encode::EncoderConfig::LossyMode::Fixed;
    ly.lossy_bits = 4;
    ly.lossy_noise_shaping = true;
    const auto out_ly = flakepp::encode::encode_file(
        wav, dir / "ly.flac", ly);

    CHECK(out_ly.output_bytes < out_ll.output_bytes);
    CHECK(flakepp::encode::verify_flac(dir / "ly.flac"));

    std::filesystem::remove_all(dir);
}

void test_encode_deterministic() {
    // Two encodes of the same input must be bit-identical.
    const auto dir = std::filesystem::temp_directory_path() / "flakepp_lossy_u";
    std::filesystem::create_directories(dir);
    const auto wav = make_input(dir, 2, 8192);

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    const auto a = flakepp::encode::encode_buffer(
        flakepp::encode::read_wav(wav), cfg);
    const auto b = flakepp::encode::encode_buffer(
        flakepp::encode::read_wav(wav), cfg);
    CHECK(a == b);

    std::filesystem::remove_all(dir);
}

void test_lossy_roundtrip_decodes() {
    // Lossy output must decode cleanly through the shared parser.
    const auto dir = std::filesystem::temp_directory_path() / "flakepp_lossy_d";
    std::filesystem::create_directories(dir);
    const auto wav = make_input(dir, 3, 16384);

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    cfg.lossy = true;
    cfg.lossy_quality = 3;
    cfg.lossy_mode = flakepp::encode::EncoderConfig::LossyMode::Fixed;
    cfg.lossy_bits = 2;

    const auto flac = dir / "out.flac";
    flakepp::encode::encode_file(wav, flac, cfg);
    CHECK(flakepp::encode::verify_flac(flac));

    const auto parsed = flakepp::recompress::parse_flac(flac);
    CHECK(!parsed.frames.empty());
    CHECK(parsed.total_samples == 16384);

    // Recompressing without lossy must preserve MD5 of the lossy stream.
    flakepp::recompress::RecompressConfig rcfg;
    rcfg.effort = 8;
    rcfg.verify = true;
    const auto flac2 = dir / "out_rc.flac";
    flakepp::recompress::recompress_file(flac, flac2, rcfg);

    const auto parsed2 = flakepp::recompress::parse_flac(flac2);
    CHECK(parsed.md5 == parsed2.md5);

    std::filesystem::remove_all(dir);
}

void test_wasted_bits_present_in_lossy() {
    // Verify that at least one subframe declares wasted bits.
    const auto dir = std::filesystem::temp_directory_path() / "flakepp_lossy_w";
    std::filesystem::create_directories(dir);
    const auto wav = make_input(dir, 4, 8192);

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    cfg.lossy = true;
    cfg.lossy_quality = 0;
    cfg.lossy_mode = flakepp::encode::EncoderConfig::LossyMode::Fixed;
    cfg.lossy_bits = 5;

    const auto out = flakepp::encode::encode_buffer(
        flakepp::encode::read_wav(wav), cfg);

    // Locate first frame.
    std::size_t pos = 4;
    while (pos + 4 <= out.size()) {
        const bool last = (out[pos] & 0x80) != 0;
        const flakepp::u32 len = (flakepp::u32(out[pos+1]) << 16)
                               | (flakepp::u32(out[pos+2]) << 8)
                               |  flakepp::u32(out[pos+3]);
        pos += 4 + len;
        if (last) break;
    }

    flakepp::BitReader br(out.data() + pos, out.size() - pos);
    (void)br.read_bits(14); (void)br.read_bits(1);
    (void)br.read_bits(1);  (void)br.read_bits(4);
    (void)br.read_bits(4);  (void)br.read_bits(4);
    (void)br.read_bits(3);  (void)br.read_bits(1);
    (void)br.read_bits(8);
    (void)br.read_bits(8);
    // First subframe:
    (void)br.read_bits(1);   // zero bit
    (void)br.read_bits(6);   // type
    const bool has_wasted = br.read_bits(1) != 0;
    CHECK(has_wasted);

    std::filesystem::remove_all(dir);
}

} // namespace

int main() {
    std::printf("test_lossy: running ...\n");
    test_encode_deterministic();
    test_lossy_smaller_than_lossless();
    test_lossy_roundtrip_decodes();
    test_wasted_bits_present_in_lossy();
    if (test_util::failures() == 0) {
        std::printf("test_lossy: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_lossy: %d failure(s)\n", test_util::failures());
    return 1;
}