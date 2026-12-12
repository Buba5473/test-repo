// Flake++ — test_decode.cpp
// Tests for the public decode API.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/decode.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/frame.hpp"
#include "flakepp/core.hpp"
#include "test_util.hpp"

#include <random>
#include <span>
#include <vector>

namespace {

void test_decode_mono() {
    flakepp::encode::AudioBuffer audio;
    audio.channels = 1;
    audio.bits_per_sample = 16;
    audio.sample_rate = 44100;
    audio.total_frames = 4096;
    audio.samples.resize(4096);
    std::mt19937 rng(1);
    for (auto& s : audio.samples) {
        s = static_cast<flakepp::i32>(rng() % 30000) - 15000;
    }
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    const auto flac = flakepp::encode::encode_buffer(audio, cfg);
    const std::size_t pos = test_util::find_audio_start(flac);
    const auto fr = flakepp::decode::decode_frame(
        std::span<const flakepp::u8>(flac.data() + pos, flac.size() - pos),
        audio.bits_per_sample);
    CHECK(fr.channels == 1);
    CHECK(fr.bits_per_sample == 16);
    CHECK(fr.block_size == 4096);
    CHECK(fr.samples.size() == 4096);
    for (std::size_t i = 0; i < audio.samples.size(); ++i) {
        CHECK(fr.samples[i] == audio.samples[i]);
    }
}

void test_decode_stereo() {
    flakepp::encode::AudioBuffer audio;
    audio.channels = 2;
    audio.bits_per_sample = 16;
    audio.sample_rate = 48000;
    audio.total_frames = 2048;
    audio.samples.resize(4096);
    std::mt19937 rng(7);
    for (std::size_t i = 0; i < 2048; ++i) {
        const flakepp::i32 l =
            static_cast<flakepp::i32>(rng() % 20000) - 10000;
        audio.samples[i * 2 + 0] = l;
        audio.samples[i * 2 + 1] =
            l + static_cast<flakepp::i32>(rng() % 200) - 100;
    }
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 2048;
    const auto flac = flakepp::encode::encode_buffer(audio, cfg);
    const std::size_t pos = test_util::find_audio_start(flac);
    const auto fr = flakepp::decode::decode_frame(
        std::span<const flakepp::u8>(flac.data() + pos, flac.size() - pos),
        audio.bits_per_sample);
    CHECK(fr.channels == 2);
    CHECK(fr.block_size == 2048);
    CHECK(fr.samples.size() == 4096);
    for (std::size_t i = 0; i < audio.samples.size(); ++i) {
        CHECK(fr.samples[i] == audio.samples[i]);
    }
}

} // namespace

int main() {
    std::printf("test_decode: running ...\n");
    test_decode_mono();
    test_decode_stereo();
    if (test_util::failures() == 0) {
        std::printf("test_decode: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_decode: %d failure(s)\n",
                 test_util::failures());
    return 1;
}