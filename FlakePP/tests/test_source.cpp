// Flake++ — test_source.cpp
// Tests for flakepp::io::Source and the pcm::open(Source&) overload.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/decode.hpp"
#include "flakepp/io/source.hpp"
#include "flakepp/pcm_stream.hpp"
#include "flakepp/wav_writer.hpp"
#include "test_util.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <sstream>
#include <vector>

namespace {

void test_memory_source() {
    std::vector<flakepp::u8> data = {1, 2, 3, 4, 5};
    auto src = flakepp::io::make_memory_source(
        std::span<const flakepp::u8>(data.data(), data.size()));
    CHECK(src->size() == 5);
    CHECK(src->tell() == 0);
    flakepp::u8 buf[3] = {};
    CHECK(src->read(std::span<flakepp::u8>(buf, 3)) == 3);
    CHECK(buf[0] == 1 && buf[1] == 2 && buf[2] == 3);
    src->seek(1);
    CHECK(src->read(std::span<flakepp::u8>(buf, 2)) == 2);
    CHECK(buf[0] == 2 && buf[1] == 3);
    src->seek(5);
    CHECK(src->at_end());
    CHECK(src->read(std::span<flakepp::u8>(buf, 1)) == 0);
}

void test_stream_source() {
    std::string text = "hello, world";
    std::istringstream in(text);
    auto src = flakepp::io::make_stream_source(in);
    flakepp::u8 buf[5] = {};
    CHECK(src->read(std::span<flakepp::u8>(buf, 5)) == 5);
    CHECK(std::memcmp(buf, "hello", 5) == 0);
}

void test_drain() {
    std::vector<flakepp::u8> data(10000);
    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<flakepp::u8>(i & 0xFF);
    }
    auto src = flakepp::io::make_memory_source(
        std::span<const flakepp::u8>(data.data(), data.size()));
    auto got = flakepp::io::drain(*src);
    CHECK(got == data);
}

void test_source_istream() {
    std::vector<flakepp::u8> data = {'a', 'b', 'c', 'd', 'e'};
    auto src = flakepp::io::make_memory_source(
        std::span<const flakepp::u8>(data.data(), data.size()));
    flakepp::io::SourceIstream in(*src);
    char buf[3] = {};
    in.read(buf, 3);
    CHECK(in.gcount() == 3);
    CHECK(std::memcmp(buf, "abc", 3) == 0);
    in.read(buf, 3);
    CHECK(in.gcount() == 2);
    CHECK(std::memcmp(buf, "de", 2) == 0);
}

void test_pcm_open_source() {
    const auto tmp = std::filesystem::temp_directory_path()
        / "flakepp_pcm_source_test.wav";
    std::vector<flakepp::i32> samples(512);
    std::mt19937 rng(1);
    for (auto& s : samples) {
        s = static_cast<flakepp::i32>(rng() % 20000) - 10000;
    }
    flakepp::decode::WavWriteOptions wopts;
    wopts.channels = 1;
    wopts.bits_per_sample = 16;
    wopts.sample_rate = 44100;
    flakepp::decode::write_wav(tmp, samples, wopts);

    std::ifstream fin(tmp, std::ios::binary);
    std::vector<flakepp::u8> data(
        (std::istreambuf_iterator<char>(fin)),
        std::istreambuf_iterator<char>());
    fin.close();

    auto src = flakepp::io::make_memory_source(
        std::span<const flakepp::u8>(data.data(), data.size()));
    auto reader = flakepp::pcm::open(*src);
    CHECK(reader != nullptr);
    const auto info = reader->info();
    CHECK(info.channels == 1);
    CHECK(info.bits_per_sample == 16);
    CHECK(info.total_frames == 512);

    std::vector<flakepp::i32> chunk(512);
    const std::size_t got = reader->read_frames(chunk, 512);
    CHECK(got == 512);
    for (std::size_t i = 0; i < 512; ++i) {
        CHECK(chunk[i] == samples[i]);
    }

    std::filesystem::remove(tmp);
}

void test_pcm_open_file_matches_source() {
    // pcm::open(path) and pcm::open(Source&) must produce identical
    // StreamInfo and identical sample streams for the same file.
    const auto tmp = std::filesystem::temp_directory_path()
        / "flakepp_pcm_path_vs_source.wav";
    std::vector<flakepp::i32> samples(1024);
    std::mt19937 rng(2);
    for (auto& s : samples) {
        s = static_cast<flakepp::i32>(rng() % 10000) - 5000;
    }
    flakepp::decode::WavWriteOptions wopts;
    wopts.channels = 1;
    wopts.bits_per_sample = 16;
    wopts.sample_rate = 44100;
    flakepp::decode::write_wav(tmp, samples, wopts);

    auto r1 = flakepp::pcm::open(tmp);
    auto r2 = flakepp::pcm::open(tmp);
    CHECK(r1->info().total_frames == r2->info().total_frames);
    CHECK(r1->info().bits_per_sample == r2->info().bits_per_sample);

    std::ifstream fin(tmp, std::ios::binary);
    std::vector<flakepp::u8> data(
        (std::istreambuf_iterator<char>(fin)),
        std::istreambuf_iterator<char>());
    fin.close();
    auto src = flakepp::io::make_memory_source(
        std::span<const flakepp::u8>(data.data(), data.size()));
    auto r3 = flakepp::pcm::open(*src);
    CHECK(r3->info().channels == r1->info().channels);
    CHECK(r3->info().bits_per_sample == r1->info().bits_per_sample);
    CHECK(r3->info().total_frames == r1->info().total_frames);

    std::vector<flakepp::i32> c1(1024);
    std::vector<flakepp::i32> c3(1024);
    CHECK(r1->read_frames(c1, 1024) == 1024);
    CHECK(r3->read_frames(c3, 1024) == 1024);
    CHECK(c1 == c3);

    std::filesystem::remove(tmp);
}

} // namespace

int main() {
    std::printf("test_source: running ...\n");
    test_memory_source();
    test_stream_source();
    test_drain();
    test_source_istream();
    test_pcm_open_source();
    test_pcm_open_file_matches_source();
    if (test_util::failures() == 0) {
        std::printf("test_source: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_source: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
