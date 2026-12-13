// Flake++ — test_frame.cpp
// Тесты для shared frame parser: согласованность с encoder, корректность
// границ кадров, идентичность с recompressor.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/encode.hpp"
#include "flakepp/frame.hpp"
#include "flakepp/recompress.hpp"
#include "flakepp/core.hpp"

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

std::filesystem::path make_flac(const std::filesystem::path& dir,
                                const std::string& name,
                                unsigned seed,
                                std::size_t n_samples,
                                int channels = 1,
                                int sample_rate = 44100) {
    const auto wav  = dir / (name + ".wav");
    const auto flac = dir / (name + ".flac");

    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> dist(-8000, 8000);
    std::vector<flakepp::i32> samples(n_samples * channels);
    for (auto& s : samples) s = dist(rng);

    write_wav(wav, samples, channels, sample_rate, 16);

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 2048;
    cfg.verify = true;
    flakepp::encode::encode_file(wav, flac, cfg);
    return flac;
}

// --- frame parser должен найти границы всех кадров ---
void test_frame_boundaries() {
    const auto dir = std::filesystem::temp_directory_path() / "flakepp_test_frame";
    std::filesystem::create_directories(dir);

    const auto flac = make_flac(dir, "boundaries", 11, 8192);

    std::ifstream in(flac, std::ios::binary);
    std::vector<flakepp::u8> data((std::istreambuf_iterator<char>(in)),
                                  std::istreambuf_iterator<char>());

    // Locate audio start (skip fLaC + metadata blocks).
    std::size_t pos = 4;
    while (pos + 4 <= data.size()) {
        const bool last = (data[pos] & 0x80) != 0;
        const flakepp::u32 len = (flakepp::u32(data[pos+1]) << 16)
                               | (flakepp::u32(data[pos+2]) << 8)
                               |  flakepp::u32(data[pos+3]);
        pos += 4 + len;
        if (last) break;
    }

    std::size_t frames_seen = 0;
    while (pos < data.size()) {
        const std::size_t end = flakepp::frame::find_frame_end(
            data.data(), data.size(), pos, 16);
        CHECK(end != flakepp::frame::npos);
        if (end == flakepp::frame::npos) break;
        ++frames_seen;
        pos = end;
    }
    CHECK(frames_seen >= 4);  // 8192 / 2048

    std::filesystem::remove_all(dir);
}

// --- header fields соответствуют encoder-настройкам ---
void test_header_fields() {
    const auto dir = std::filesystem::temp_directory_path() / "flakepp_test_hdr";
    std::filesystem::create_directories(dir);

    const auto flac = make_flac(dir, "hdr", 22, 4096, /*ch=*/2, /*sr=*/48000);

    std::ifstream in(flac, std::ios::binary);
    std::vector<flakepp::u8> data((std::istreambuf_iterator<char>(in)),
                                  std::istreambuf_iterator<char>());

    std::size_t pos = 4;
    while (pos + 4 <= data.size()) {
        const bool last = (data[pos] & 0x80) != 0;
        const flakepp::u32 len = (flakepp::u32(data[pos+1]) << 16)
                               | (flakepp::u32(data[pos+2]) << 8)
                               |  flakepp::u32(data[pos+3]);
        pos += 4 + len;
        if (last) break;
    }

    flakepp::BitReader br(data.data() + pos, data.size() - pos);
    const auto h = flakepp::frame::parse_header(br, 16);

    CHECK(h.channels == 2);
    CHECK(h.bits_per_sample == 16);
    CHECK(h.block_size == 2048);
    CHECK(h.sample_rate == 48000);

    std::filesystem::remove_all(dir);
}

// --- Совместимость с parse_flac (recompressor) ---
void test_frame_matches_recompressor() {
    const auto dir = std::filesystem::temp_directory_path() / "flakepp_test_cmp";
    std::filesystem::create_directories(dir);

    const auto flac = make_flac(dir, "cmp", 33, 16384);
    const auto parsed = flakepp::recompress::parse_flac(flac);

    CHECK(!parsed.frames.empty());
    CHECK(parsed.total_samples == 16384);

    // Каждый кадр должен распознаваться shared-parser'ом.
    for (const auto& f : parsed.frames) {
        CHECK(flakepp::frame::find_frame_end(f.data(), f.size(), 0, 16)
              == f.size());
    }

    std::filesystem::remove_all(dir);
}

// --- Полный конвейер: encode → verify → recompress → compare MD5 ---
void test_full_pipeline() {
    const auto dir = std::filesystem::temp_directory_path() / "flakepp_test_pipe";
    std::filesystem::create_directories(dir);

    const auto flac1 = make_flac(dir, "pipe", 44, 32768);
    CHECK(flakepp::encode::verify_flac(flac1));

    const auto parsed1 = flakepp::recompress::parse_flac(flac1);

    const auto flac2 = dir / "pipe_rc.flac";
    flakepp::recompress::RecompressConfig rcfg;
    rcfg.effort = 10;
    rcfg.verify = true;  // проверяет входной MD5 — декодирует все кадры
    flakepp::recompress::recompress_file(flac1, flac2, rcfg);

    CHECK(flakepp::encode::verify_flac(flac2));

    const auto parsed2 = flakepp::recompress::parse_flac(flac2);
    CHECK(parsed1.md5 == parsed2.md5);
    CHECK(parsed1.total_samples == parsed2.total_samples);

    std::filesystem::remove_all(dir);
}

} // namespace

int main() {
    std::printf("test_frame: running ...\n");

    test_frame_boundaries();
    test_header_fields();
    test_frame_matches_recompressor();
    test_full_pipeline();

    if (test_util::failures() == 0) {
        std::printf("test_frame: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test: %d failure(s)\n", test_util::failures());
    return 1;
}