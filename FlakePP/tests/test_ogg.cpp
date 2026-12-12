// Flake++ — test_ogg.cpp
// Roundtrip and determinism tests for the Ogg container wrapper.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/ogg.hpp"

#include <cstdio>
#include <cstring>
#include <random>
#include <vector>
#include "test_util.hpp"

namespace {

flakepp::encode::AudioBuffer make_audio(int channels, int frames,
                                        int sample_rate, unsigned seed) {
    flakepp::encode::AudioBuffer a;
    a.channels = channels;
    a.bits_per_sample = 16;
    a.sample_rate = sample_rate;
    a.total_frames = static_cast<flakepp::u64>(frames);
    a.samples.resize(static_cast<std::size_t>(frames) *
                     static_cast<std::size_t>(channels));
    std::mt19937 rng(seed);
    for (auto& s : a.samples) {
        s = static_cast<flakepp::i32>(rng() % 30000) - 15000;
    }
    return a;
}

void test_ogg_roundtrip() {
    const auto audio = make_audio(1, 4096, 44100, 1);
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    cfg.container = flakepp::encode::EncoderConfig::Container::Ogg;

    const auto ogg = flakepp::encode::encode_buffer(audio, cfg);
    CHECK(ogg.size() > 4);
    CHECK(ogg[0] == 'O' && ogg[1] == 'g' &&
          ogg[2] == 'g' && ogg[3] == 'S');

    const auto flac = flakepp::ogg::unwrap_flac(ogg);
    CHECK(flac.size() > 4);
    CHECK(flac[0] == 'f' && flac[1] == 'L' &&
          flac[2] == 'a' && flac[3] == 'C');

    CHECK(flakepp::ogg::find_total_samples_ogg(ogg) == 4096);
}

void test_ogg_deterministic() {
    const auto audio = make_audio(2, 2048, 48000, 7);
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 2048;
    cfg.container = flakepp::encode::EncoderConfig::Container::Ogg;

    const auto a = flakepp::encode::encode_buffer(audio, cfg);
    const auto b = flakepp::encode::encode_buffer(audio, cfg);
    CHECK(a.size() == b.size());
    CHECK(std::memcmp(a.data(), b.data(), a.size()) == 0);
}

void test_ogg_serial_stable_across_content() {
    // The serial is a function of stream parameters only; samples
    // must not influence it. Two encodings with identical
    // (sample_rate, channels, bps, total_frames) therefore
    // produce the same serial regardless of the sample data.
    const auto a = make_audio(1, 2048, 44100, 100);
    const auto b = make_audio(1, 2048, 44100, 200);

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 2048;
    cfg.container = flakepp::encode::EncoderConfig::Container::Ogg;

    const auto ogg_a = flakepp::encode::encode_buffer(a, cfg);
    const auto ogg_b = flakepp::encode::encode_buffer(b, cfg);

    auto read_le32 = [](const flakepp::u8* p) -> flakepp::u32 {
        return static_cast<flakepp::u32>(p[0])
             | (static_cast<flakepp::u32>(p[1]) << 8)
             | (static_cast<flakepp::u32>(p[2]) << 16)
             | (static_cast<flakepp::u32>(p[3]) << 24);
    };
    CHECK(read_le32(ogg_a.data() + 14) == read_le32(ogg_b.data() + 14));
}

} // namespace

int main() {
    std::printf("test_ogg: running ...\n");
    test_ogg_roundtrip();
    test_ogg_deterministic();
    test_ogg_serial_stable_across_content();
    if (test_util::failures() == 0) {
        std::printf("test_ogg: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_ogg: %d failure(s)\n",
                 test_util::failures());
    return 1;
}