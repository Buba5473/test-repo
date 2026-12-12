// Flake++ — test_pcm_stream.cpp
// Tests for pcm::StreamReader (WAV + AIFF), io::read_stream, and
// agreement between chunked and full-file decoding.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/aiff.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/io.hpp"
#include "flakepp/pcm_stream.hpp"
#include "flakepp/wav_writer.hpp"
#include "test_util.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::vector<flakepp::i32> make_samples(std::size_t n, int bit_depth,
                                        unsigned seed) {
    const int peak = (1 << (bit_depth - 1)) - 1;
    std::mt19937 rng(seed);
    std::vector<flakepp::i32> out(n);
    for (auto& s : out) {
        s = static_cast<flakepp::i32>(rng() % (2 * peak + 1)) - peak;
    }
    return out;
}

void test_io_read_stream_matches_read_all() {
    const auto tmp = fs::temp_directory_path() / "flakepp_io_rs.bin";
    {
        std::ofstream out(tmp, std::ios::binary);
        for (int i = 0; i < 1000; ++i) {
            out.put(static_cast<char>(i & 0xFF));
        }
    }
    const auto via_path = flakepp::io::read_all(tmp);
    std::ifstream in(tmp, std::ios::binary);
    const auto via_stream = flakepp::io::read_stream(in);
    CHECK(via_path == via_stream);
    fs::remove(tmp);
}

void test_pcm_open_wav() {
    const auto tmp = fs::temp_directory_path() / "flakepp_pcm_open.wav";
    const auto samples = make_samples(2048, 16, 1);
    flakepp::decode::WavWriteOptions wopts;
    wopts.channels = 1;
    wopts.bits_per_sample = 16;
    wopts.sample_rate = 44100;
    flakepp::decode::write_wav(tmp, samples, wopts);

    auto reader = flakepp::pcm::open(tmp);
    const auto info = reader->info();
    CHECK(!info.is_aiff);
    CHECK(info.channels == 1);
    CHECK(info.bits_per_sample == 16);
    CHECK(info.total_frames == 2048);

    std::vector<flakepp::i32> chunk(256);
    std::vector<flakepp::i32> collected;
    std::size_t got;
    while ((got = reader->read_frames(chunk, 256)) > 0) {
        collected.insert(collected.end(), chunk.begin(),
                          chunk.begin() + static_cast<std::ptrdiff_t>(got));
    }
    CHECK(collected.size() == samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        CHECK(collected[i] == samples[i]);
    }
    fs::remove(tmp);
}

void test_pcm_open_aiff() {
    const auto tmp = fs::temp_directory_path() / "flakepp_pcm_open.aiff";
    const auto samples = make_samples(1024, 16, 2);
    flakepp::aiff::write_aiff(tmp, samples, 1, 16, 44100);

    auto reader = flakepp::pcm::open(tmp);
    const auto info = reader->info();
    CHECK(info.is_aiff);
    CHECK(info.bits_per_sample == 16);

    std::vector<flakepp::i32> chunk(512);
    std::vector<flakepp::i32> collected;
    std::size_t got;
    while ((got = reader->read_frames(chunk, 512)) > 0) {
        collected.insert(collected.end(), chunk.begin(),
                          chunk.begin() + static_cast<std::ptrdiff_t>(got));
    }
    CHECK(collected.size() == samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        CHECK(collected[i] == samples[i]);
    }
    fs::remove(tmp);
}

void test_pcm_open_rejects_garbage() {
    const auto tmp = fs::temp_directory_path() / "flakepp_pcm_bad.bin";
    {
        std::ofstream out(tmp, std::ios::binary);
        out.write("JUNKjunkjunk", 12);
    }
    bool threw = false;
    try {
        (void)flakepp::pcm::open(tmp);
    } catch (const flakepp::FormatError&) {
        threw = true;
    }
    CHECK(threw);
    fs::remove(tmp);
}

void test_pcm_stream_matches_read_wav() {
    // pcm::open(WAV) must yield the same samples as encode::read_wav.
    const auto tmp = fs::temp_directory_path() / "flakepp_pcm_match.wav";
    std::vector<flakepp::i32> interleaved(2000);
    std::mt19937 rng(4);
    for (auto& s : interleaved) {
        s = static_cast<flakepp::i32>(rng() % 20000) - 10000;
    }
    flakepp::decode::WavWriteOptions wopts;
    wopts.channels = 2;
    wopts.bits_per_sample = 16;
    wopts.sample_rate = 44100;
    flakepp::decode::write_wav(tmp, interleaved, wopts);

    const auto full = flakepp::encode::read_wav(tmp);

    auto reader = flakepp::pcm::open(tmp);
    std::vector<flakepp::i32> chunk(128 * 2);
    std::vector<flakepp::i32> streamed;
    std::size_t got;
    while ((got = reader->read_frames(chunk, 128)) > 0) {
        streamed.insert(streamed.end(), chunk.begin(),
                         chunk.begin() + static_cast<std::ptrdiff_t>(got) * 2);
    }
    CHECK(streamed == full.samples);
    fs::remove(tmp);
}

} // namespace

int main() {
    std::printf("test_pcm_stream: running ...\n");
    test_io_read_stream_matches_read_all();
    test_pcm_open_wav();
    test_pcm_open_aiff();
    test_pcm_open_rejects_garbage();
    test_pcm_stream_matches_read_wav();
    if (test_util::failures() == 0) {
        std::printf("test_pcm_stream: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_pcm_stream: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
