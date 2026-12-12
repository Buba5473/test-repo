// Flake++ — test_recompress.cpp
// Юнит-тесты для модуля recompress: парсинг FLAC, декодирование кадров,
// повторное кодирование, round-trip.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/encode.hpp"
#include "flakepp/recompress.hpp"
#include "flakepp/core.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <vector>
#include "test_util.hpp"

namespace {


// Вспомогательная функция: записать WAV.
void write_wav(const std::filesystem::path& path,
               const std::vector<flakepp::i32>& samples,
               int channels, int sample_rate, int bits) {
    test_util::write_wav(path, samples, channels, sample_rate, bits);
}

// Сгенерировать FLAC-файл через encoder для дальнейших тестов.
void make_flac(const std::filesystem::path& wav_path,
               const std::filesystem::path& flac_path,
               unsigned seed,
               std::size_t n_samples = 8192) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> dist(-8000, 8000);
    std::vector<flakepp::i32> samples(n_samples);
    for (auto& s : samples) s = dist(rng);

    write_wav(wav_path, samples, 1, 44100, 16);

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 2048;
    flakepp::encode::encode_file(wav_path, flac_path, cfg);
}

// ---------------------------------------------------------------------------
// parse_flac: базовые поля
// ---------------------------------------------------------------------------
void test_parse_flac_basic() {
    const auto tmp_wav  = std::filesystem::temp_directory_path() /
                          "flakepp_test_parse_in.wav";
    const auto tmp_flac = std::filesystem::temp_directory_path() /
                          "flakepp_test_parse.flac";

    make_flac(tmp_wav, tmp_flac, 1);

    const auto parsed = flakepp::recompress::parse_flac(tmp_flac);

    CHECK(parsed.channels == 1);
    CHECK(parsed.sample_rate == 44100);
    CHECK(parsed.bits_per_sample == 16);
    CHECK(parsed.total_samples == 8192);
    CHECK(!parsed.frames.empty());
    CHECK(!parsed.metadata_blocks.empty());
    CHECK(parsed.md5.size() == 32);

    std::filesystem::remove(tmp_wav);
    std::filesystem::remove(tmp_flac);
}

// ---------------------------------------------------------------------------
// parse_flac на не-FLAC файле должен бросить
// ---------------------------------------------------------------------------
void test_parse_flac_rejects_garbage() {
    const auto tmp = std::filesystem::temp_directory_path() /
                     "flakepp_test_garbage_not_flac.bin";

    std::ofstream out(tmp, std::ios::binary);
    out.write("XXXX not flac", 13);
    out.close();

    bool threw = false;
    try {
        flakepp::recompress::parse_flac(tmp);
    } catch (const flakepp::FormatError&) {
        threw = true;
    }

    CHECK(threw);

    std::filesystem::remove(tmp);
}

// ---------------------------------------------------------------------------
// recompress_file: базовый round-trip
// ---------------------------------------------------------------------------
void test_recompress_roundtrip() {
    const auto tmp_wav  = std::filesystem::temp_directory_path() /
                          "flakepp_test_rc_in.wav";
    const auto tmp_flac = std::filesystem::temp_directory_path() /
                          "flakepp_test_rc_in.flac";
    const auto tmp_out  = std::filesystem::temp_directory_path() /
                          "flakepp_test_rc_out.flac";

    make_flac(tmp_wav, tmp_flac, 2);

    flakepp::recompress::RecompressConfig cfg;
    cfg.effort = 8;
    cfg.verify = true;

    const auto stats =
        flakepp::recompress::recompress_file(tmp_flac, tmp_out, cfg);

    CHECK(stats.input_bytes > 0);
    CHECK(stats.output_bytes > 0);
    CHECK(stats.frames_reencoded > 0);

    // Выходной файл должен быть валидным FLAC.
    CHECK(flakepp::encode::verify_flac(tmp_out));

    // MD5 аудиоданных должен совпасть.
    const auto parsed = flakepp::recompress::parse_flac(tmp_out);
    CHECK(!parsed.md5.empty());
    CHECK(parsed.total_samples == 8192);

    std::filesystem::remove(tmp_wav);
    std::filesystem::remove(tmp_flac);
    std::filesystem::remove(tmp_out);
}

// ---------------------------------------------------------------------------
// recompress_file: MD5 сохраняется после перекомпрессии
// ---------------------------------------------------------------------------
void test_recompress_preserves_md5() {
    const auto tmp_wav  = std::filesystem::temp_directory_path() /
                          "flakepp_test_md5_in.wav";
    const auto tmp_flac = std::filesystem::temp_directory_path() /
                          "flakepp_test_md5_in.flac";
    const auto tmp_out  = std::filesystem::temp_directory_path() /
                          "flakepp_test_md5_out.flac";

    make_flac(tmp_wav, tmp_flac, 3);

    const auto in = flakepp::recompress::parse_flac(tmp_flac);

    flakepp::recompress::RecompressConfig cfg;
    cfg.effort = 5;
    cfg.verify = true;

    flakepp::recompress::recompress_file(tmp_flac, tmp_out, cfg);
    const auto out = flakepp::recompress::parse_flac(tmp_out);

    CHECK(in.md5 == out.md5);
    CHECK(in.total_samples == out.total_samples);

    std::filesystem::remove(tmp_wav);
    std::filesystem::remove(tmp_flac);
    std::filesystem::remove(tmp_out);
}

// ---------------------------------------------------------------------------
// recompress_in_place: файл на месте, MD5 сохранён
// ---------------------------------------------------------------------------
void test_recompress_in_place() {
    const auto tmp_wav  = std::filesystem::temp_directory_path() /
                          "flakepp_test_ip_in.wav";
    const auto tmp_flac = std::filesystem::temp_directory_path() /
                          "flakepp_test_ip.flac";

    make_flac(tmp_wav, tmp_flac, 4);

    const auto before = flakepp::recompress::parse_flac(tmp_flac);

    flakepp::recompress::RecompressConfig cfg;
    cfg.effort = 8;
    cfg.verify = true;

    flakepp::recompress::recompress_in_place(tmp_flac, cfg);

    CHECK(std::filesystem::exists(tmp_flac));

    const auto after = flakepp::recompress::parse_flac(tmp_flac);

    CHECK(before.md5 == after.md5);
    CHECK(before.total_samples == after.total_samples);
    CHECK(before.channels == after.channels);
    CHECK(before.sample_rate == after.sample_rate);

    // Временные файлы должны быть удалены.
    const auto bak = std::filesystem::path(tmp_flac.string() + ".flakepp.bak");
    const auto tmp = std::filesystem::path(tmp_flac.string() + ".flakepp.tmp");
    CHECK(!std::filesystem::exists(bak));
    CHECK(!std::filesystem::exists(tmp));

    std::filesystem::remove(tmp_wav);
    std::filesystem::remove(tmp_flac);
}

// ---------------------------------------------------------------------------
// try_reuse_frame
// ---------------------------------------------------------------------------
void test_try_reuse_frame() {
    std::vector<flakepp::u8> existing = {1, 2, 3, 4, 5};
    std::vector<flakepp::u8> out;

    // new_bits больше существующего — переиспользуем.
    CHECK(flakepp::recompress::try_reuse_frame(existing, 100, out));
    CHECK(out == existing);

    // new_bits меньше существующего — не переиспользуем.
    out.clear();
    CHECK(!flakepp::recompress::try_reuse_frame(existing, 10, out));
    CHECK(out.empty());
}

// ---------------------------------------------------------------------------
// Разные уровни усилия дают валидный FLAC
// ---------------------------------------------------------------------------
void test_effort_levels() {
    const auto tmp_wav  = std::filesystem::temp_directory_path() /
                          "flakepp_test_eff_in.wav";
    const auto tmp_flac = std::filesystem::temp_directory_path() /
                          "flakepp_test_eff_in.flac";

    make_flac(tmp_wav, tmp_flac, 5);

    for (int effort : {0, 3, 6, 10}) {
        const auto tmp_out = std::filesystem::temp_directory_path() /
                             ("flakepp_test_eff_" + std::to_string(effort) + ".flac");

        flakepp::recompress::RecompressConfig cfg;
        cfg.effort = effort;

        flakepp::recompress::recompress_file(tmp_flac, tmp_out, cfg);

        CHECK(flakepp::encode::verify_flac(tmp_out));

        std::filesystem::remove(tmp_out);
    }

    std::filesystem::remove(tmp_wav);
    std::filesystem::remove(tmp_flac);
}

} // namespace

int main() {
    std::printf("test_recompress: running ...\n");

    test_parse_flac_basic();
    test_parse_flac_rejects_garbage();
    test_recompress_roundtrip();
    test_recompress_preserves_md5();
    test_recompress_in_place();
    test_try_reuse_frame();
    test_effort_levels();

    if (test_util::failures() == 0) {
        std::printf("test_recompress: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test: %d failure(s)\n", test_util::failures());
    return 1;
}