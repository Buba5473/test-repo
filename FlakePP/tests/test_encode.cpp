// Flake++ — test_encode.cpp
// Юнит-тесты для модуля encode: чтение WAV, кодирование FLAC,
// структурная валидность выходного потока.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/encode.hpp"
#include "flakepp/core.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <vector>
#include "test_util.hpp"

namespace {


// Записать минимальный WAV (PCM, little-endian) на диск.
void write_wav(const std::filesystem::path& path,
               const std::vector<flakepp::i32>& samples,
               int channels, int sample_rate, int bits) {
    test_util::write_wav(path, samples, channels, sample_rate, bits);
}

// Проверка, что первые 4 байта — маркер "fLaC".
bool starts_with_flac_marker(const std::vector<flakepp::u8>& data) {
    return data.size() >= 4 &&
           data[0] == 'f' && data[1] == 'L' &&
           data[2] == 'a' && data[3] == 'C';
}

// ---------------------------------------------------------------------------
// encode_buffer: базовые свойства
// ---------------------------------------------------------------------------
void test_encode_buffer_minimal() {
    flakepp::encode::AudioBuffer audio;
    audio.channels = 1;
    audio.bits_per_sample = 16;
    audio.sample_rate = 44100;
    audio.total_frames = 4096;

    std::mt19937 rng(1);
    std::uniform_int_distribution<int> dist(-10000, 10000);
    audio.samples.resize(4096);
    for (auto& s : audio.samples) s = dist(rng);

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;

    const auto out = flakepp::encode::encode_buffer(audio, cfg);

    CHECK(starts_with_flac_marker(out));
    CHECK(out.size() > 4 + 34); // маркер + STREAMINFO как минимум
}

// ---------------------------------------------------------------------------
// encode_buffer: MD5 совпадает для одного и того же сигнала
// ---------------------------------------------------------------------------
void test_encode_deterministic() {
    flakepp::encode::AudioBuffer audio;
    audio.channels = 1;
    audio.bits_per_sample = 16;
    audio.sample_rate = 44100;
    audio.total_frames = 2048;
    audio.samples.resize(2048);

    std::mt19937 rng(42);
    std::uniform_int_distribution<int> dist(-5000, 5000);
    for (auto& s : audio.samples) s = dist(rng);

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;

    const auto out1 = flakepp::encode::encode_buffer(audio, cfg);
    const auto out2 = flakepp::encode::encode_buffer(audio, cfg);

    CHECK(out1.size() == out2.size());
    CHECK(std::memcmp(out1.data(), out2.data(), out1.size()) == 0);
}

// ---------------------------------------------------------------------------
// WAV round-trip: записали WAV → прочитали → проверили сэмплы
// ---------------------------------------------------------------------------
void test_wav_roundtrip() {
    const auto tmp = std::filesystem::temp_directory_path() /
                     "flakepp_test_wav_roundtrip.wav";

    std::vector<flakepp::i32> samples(1000);
    std::mt19937 rng(7);
    std::uniform_int_distribution<int> dist(-32000, 32000);
    for (auto& s : samples) s = dist(rng);

    write_wav(tmp, samples, 1, 44100, 16);

    const auto audio = flakepp::encode::read_wav(tmp);

    CHECK(audio.channels == 1);
    CHECK(audio.bits_per_sample == 16);
    CHECK(audio.sample_rate == 44100);
    CHECK(audio.total_frames == 1000);
    CHECK(audio.samples.size() == 1000);

    for (std::size_t i = 0; i < samples.size(); ++i) {
        CHECK(audio.samples[i] == samples[i]);
    }

    std::filesystem::remove(tmp);
}

// ---------------------------------------------------------------------------
// WAV с двумя каналами
// ---------------------------------------------------------------------------
void test_wav_stereo() {
    const auto tmp = std::filesystem::temp_directory_path() /
                     "flakepp_test_wav_stereo.wav";

    std::vector<flakepp::i32> samples(2000);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        samples[i] = static_cast<flakepp::i32>((i % 100) - 50);
    }

    write_wav(tmp, samples, 2, 48000, 16);

    const auto audio = flakepp::encode::read_wav(tmp);
    CHECK(audio.channels == 2);
    CHECK(audio.sample_rate == 48000);
    CHECK(audio.total_frames == 1000); // 2000 сэмплов / 2 канала
    CHECK(audio.samples.size() == 2000);

    std::filesystem::remove(tmp);
}

// ---------------------------------------------------------------------------
// encode_file → verify_flac
// ---------------------------------------------------------------------------
void test_encode_file_and_verify() {
    const auto tmp_wav = std::filesystem::temp_directory_path() /
                         "flakepp_test_encode_in.wav";
    const auto tmp_flac = std::filesystem::temp_directory_path() /
                          "flakepp_test_encode_out.flac";

    std::vector<flakepp::i32> samples(8192);
    std::mt19937 rng(11);
    std::uniform_int_distribution<int> dist(-8000, 8000);
    for (auto& s : samples) s = dist(rng);

    write_wav(tmp_wav, samples, 1, 44100, 16);

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 2048;
    cfg.verify = true;

    const auto stats = flakepp::encode::encode_file(tmp_wav, tmp_flac, cfg);

    CHECK(stats.output_bytes > 0);
    CHECK(stats.input_samples == 8192);
    CHECK(stats.compression_ratio > 0.0);
    CHECK(!stats.md5.empty());
    CHECK(stats.md5.size() == 32);

    CHECK(flakepp::encode::verify_flac(tmp_flac));

    std::filesystem::remove(tmp_wav);
    std::filesystem::remove(tmp_flac);
}

// ---------------------------------------------------------------------------
// verify_flac на мусоре должен вернуть false
// ---------------------------------------------------------------------------
void test_verify_rejects_garbage() {
    const auto tmp = std::filesystem::temp_directory_path() /
                     "flakepp_test_garbage.flac";

    std::ofstream out(tmp, std::ios::binary);
    out.write("not a flac file at all", 22);
    out.close();

    CHECK(!flakepp::encode::verify_flac(tmp));

    std::filesystem::remove(tmp);
}

} // namespace

int main() {
    std::printf("test_encode: running ...\n");

    test_encode_buffer_minimal();
    test_encode_deterministic();
    test_wav_roundtrip();
    test_wav_stereo();
    test_encode_file_and_verify();
    test_verify_rejects_garbage();

    if (test_util::failures() == 0) {
        std::printf("test_encode: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test: %d failure(s)\n", test_util::failures());
    return 1;
}