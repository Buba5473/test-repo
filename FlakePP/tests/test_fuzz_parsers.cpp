// Flake++ — test_fuzz_parsers.cpp
// Fuzz-тесты для parse_flac() и frame::find_frame_end().
// Гарантирует, что парсеры не падают и не приводят к неопределённому
// поведению: некорректный ввод либо отвергается через FlakeError,
// либо разбирается до конца без segfault/abort.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/frame.hpp"
#include "flakepp/recompress.hpp"
#include "flakepp/aiff.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <vector>
#include "test_util.hpp"

namespace fs = std::filesystem;
using flakepp::u8;
using flakepp::i32;

namespace {

fs::path temp_path(const char* name) {
    return fs::temp_directory_path() / name;
}

void write_bytes(const fs::path& p, const std::vector<u8>& data) {
    std::ofstream out(p, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()),
              static_cast<std::streamsize>(data.size()));
}

// --- (1) Чисто случайные байты -> parse_flac() -------------------------
// Допустимые исходы: либо FlakeError (ожидаемо), либо успех
// (пустой/нулевой файл). Любое другое исключение — провал.
void test_fuzz_random_bytes_parse_flac() {
    std::mt19937 rng(0xF00Du);
    const auto p = temp_path("flakepp_fuzz_random.flac");
    for (int trial = 0; trial < 100; ++trial) {
        const std::size_t n = rng() % 512;
        std::vector<u8> data(n);
        for (auto& b : data) b = static_cast<u8>(rng() & 0xFFu);
        write_bytes(p, data);
        try {
            (void)flakepp::recompress::parse_flac(p);
        } catch (const flakepp::FlakeError&) {
            // ok
        } catch (const std::exception& e) {
            std::fprintf(stderr,
                "FAIL fuzz_random trial %d: unexpected std::exception: %s\n",
                trial, e.what());
            ++test_util::failures();
        } catch (...) {
            std::fprintf(stderr,
                "FAIL fuzz_random trial %d: non-std exception\n", trial);
            ++test_util::failures();
        }
    }
    fs::remove(p);
}

// --- (2) Валидный FLAC с мутациями ------------------------------------
void test_fuzz_mutated_valid_flac() {
    flakepp::encode::AudioBuffer audio;
    audio.channels = 1;
    audio.bits_per_sample = 16;
    audio.sample_rate = 44100;
    audio.total_frames = 1024;
    audio.samples.resize(1024);
    std::mt19937 rng(0x42u);
    for (auto& s : audio.samples) s = static_cast<i32>(rng() % 20000) - 10000;

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;
    const auto base = flakepp::encode::encode_buffer(audio, cfg);

    const auto p = temp_path("flakepp_fuzz_mutated.flac");
    for (int trial = 0; trial < 200; ++trial) {
        auto data = base;
        const int nmut = 1 + static_cast<int>(rng() % 5);
        for (int k = 0; k < nmut && !data.empty(); ++k) {
            const std::size_t pos = rng() % data.size();
            data[pos] = static_cast<u8>(rng() & 0xFFu);
        }
        if ((rng() & 1u) && data.size() > 8) {
            const std::size_t new_size = 4 + rng() % (data.size() - 4);
            data.resize(new_size);
        }
        write_bytes(p, data);
        try {
            (void)flakepp::recompress::parse_flac(p);
        } catch (const flakepp::FlakeError&) {
            // ok
        } catch (const std::exception& e) {
            std::fprintf(stderr,
                "FAIL fuzz_mutated trial %d: unexpected std::exception: %s\n",
                trial, e.what());
            ++test_util::failures();
        }
    }
    fs::remove(p);
}

// --- (3) find_frame_end() на случайных байтах -------------------------
void test_fuzz_find_frame_end_random() {
    std::mt19937 rng(0xBEEFu);
    for (int trial = 0; trial < 500; ++trial) {
        const std::size_t n = 1 + (rng() % 256);
        std::vector<u8> data(n);
        for (auto& b : data) b = static_cast<u8>(rng() & 0xFFu);
        if ((rng() & 3u) == 0 && n >= 2) {
            data[0] = 0xFF;
            data[1] = 0xF8;
        }
        const std::size_t start = rng() % n;
        const std::size_t end = flakepp::frame::find_frame_end(
            data.data(), data.size(), start, 16);
        CHECK(end == flakepp::frame::npos || end <= data.size());
    }
}

// --- (4) find_frame_end() на валидном кадре с MSB-флипами -------------
void test_fuzz_find_frame_end_bitflips() {
    flakepp::encode::AudioBuffer audio;
    audio.channels = 1;
    audio.bits_per_sample = 16;
    audio.sample_rate = 44100;
    audio.total_frames = 1024;
    audio.samples.resize(1024);
    std::mt19937 rng(0x7u);
    for (auto& s : audio.samples) s = static_cast<i32>(rng() % 10000) - 5000;

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;
    const auto flac = flakepp::encode::encode_buffer(audio, cfg);
    const std::size_t pos = test_util::find_audio_start(flac);
    const std::size_t frame_end = flakepp::frame::find_frame_end(
        flac.data(), flac.size(), pos, 16);
    CHECK(frame_end != flakepp::frame::npos);
    if (frame_end == flakepp::frame::npos) return;

    const std::size_t frame_size = frame_end - pos;
    for (std::size_t i = 0; i < frame_size; ++i) {
        auto mutated = flac;
        mutated[pos + i] ^= 0x80u;
        const std::size_t e = flakepp::frame::find_frame_end(
            mutated.data(), mutated.size(), pos, 16);
        // Повреждение должно отвергаться (npos) либо, в крайне редком
        // случае коллизии CRC-16, давать тот же конец. Любое иное
        // значение — баг find_frame_end().
        CHECK(e == flakepp::frame::npos || e == frame_end);
    }
}


// --- (5) AIFF parser: random and mutated input -------------------------
void test_fuzz_aiff_random() {
    std::mt19937 rng(0xA1FFu);
    for (int trial = 0; trial < 100; ++trial) {
        const std::size_t n = 12 + (rng() % 256);
        std::vector<u8> data(n);
        for (auto& b : data) b = static_cast<u8>(rng() & 0xFFu);
        if ((trial & 1) == 0 && n >= 12) {
            std::memcpy(data.data() + 0, "FORM", 4);
            std::memcpy(data.data() + 8, "AIFF", 4);
        }
        try {
            (void)flakepp::aiff::parse_info(
                std::span<const flakepp::u8>(data.data(), data.size()));
        } catch (const flakepp::FlakeError&) {
        } catch (const std::exception& e) {
            std::fprintf(stderr,
                "FAIL fuzz_aiff_random trial %d: %s\n", trial, e.what());
            ++test_util::failures();
        }
    }
}

void test_fuzz_aiff_mutated() {
    const auto tmp = fs::temp_directory_path() / "flakepp_fuzz_aiff.aiff";
    std::vector<flakepp::i32> samples(1024);
    std::mt19937 rng(0xA1FEu);
    for (auto& s : samples) {
        s = static_cast<flakepp::i32>(rng() % 60000) - 30000;
    }
    flakepp::aiff::write_aiff(tmp, samples, 1, 16, 44100);

    std::ifstream in(tmp, std::ios::binary);
    std::vector<flakepp::u8> base(
        (std::istreambuf_iterator<char>(in)),
        std::istreambuf_iterator<char>());
    in.close();

    for (int trial = 0; trial < 200; ++trial) {
        auto data = base;
        const int nmut = 1 + static_cast<int>(rng() % 5);
        for (int k = 0; k < nmut && !data.empty(); ++k) {
            data[rng() % data.size()] = static_cast<flakepp::u8>(rng() & 0xFFu);
        }
        if ((rng() & 1) && data.size() > 16) {
            data.resize(12 + rng() % (data.size() - 12));
        }
        try {
            (void)flakepp::aiff::parse_info(
                std::span<const flakepp::u8>(data.data(), data.size()));
        } catch (const flakepp::FlakeError&) {
        } catch (const std::exception& e) {
            std::fprintf(stderr,
                "FAIL fuzz_aiff_mutated trial %d: %s\n", trial, e.what());
            ++test_util::failures();
        }
    }
    fs::remove(tmp);
}

} // namespace

int main() {
    std::printf("test_fuzz_parsers: running ...\n");
    test_fuzz_random_bytes_parse_flac();
    test_fuzz_mutated_valid_flac();
    test_fuzz_find_frame_end_random();
    test_fuzz_find_frame_end_bitflips();
    test_fuzz_aiff_random();
    test_fuzz_aiff_mutated();
    if (test_util::failures() == 0) {
        std::printf("test_fuzz_parsers: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_fuzz_parsers: %d failure(s)\n",
                 test_util::failures());
    return 1;
}