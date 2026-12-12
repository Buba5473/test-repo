// Flake++ — test_reference_decoder.cpp
// Cross-checks the independent ref_flac decoder against the
// production flakepp::decode decoder. Any disagreement is either
// a decoder bug or an encoder/decoder "wrong together" bug that
// only an independent implementation can catch.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/decode.hpp"
#include "flakepp/encode.hpp"
#include "reference_flac_decoder.hpp"
#include "test_util.hpp"

#include <cstdio>
#include <random>
#include <vector>

namespace {

using flakepp::i32;
using flakepp::i64;

void check_case(int bits, int channels, int block_size, unsigned seed) {
    const std::size_t n = 4096;
    std::vector<i32> samples(n * static_cast<std::size_t>(channels));
    std::mt19937 rng(seed);

    const i64 peak = (i64{1} << (bits - 1)) - 1;
    const i64 lo   = -(i64{1} << (bits - 1));
    std::uniform_int_distribution<i32> dist(
        static_cast<i32>(lo), static_cast<i32>(peak));
    for (auto& s : samples) s = dist(rng);

    flakepp::encode::AudioBuffer buf;
    buf.samples = samples;
    buf.channels = channels;
    buf.bits_per_sample = bits;
    buf.sample_rate = 44100;
    buf.total_frames = n;

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = block_size;

    const auto flac = flakepp::encode::encode_buffer(buf, cfg);

    // Production decoder.
    auto prod = flakepp::decode::decode_stream(flac);

    // Independent reference decoder.
    auto ref = ref_flac::decode(
        std::span<const flakepp::u8>(flac.data(), flac.size()));

    CHECK(prod.channels == ref.info.channels);
    CHECK(prod.bits_per_sample == ref.info.bits_per_sample);
    CHECK(prod.total_samples == ref.info.total_samples);
    CHECK(prod.samples.size() == ref.samples.size());
    CHECK(prod.samples == ref.samples);
}

} // namespace

int main() {
    std::printf("test_reference_decoder: running ...\n");
    check_case(8,  1, 4096, 1);
    check_case(8,  2, 2048, 9);
    check_case(16, 1, 4096, 2);
    check_case(16, 2, 2048, 3);
    check_case(16, 2, 1024, 4);
    check_case(24, 1, 2048, 5);
    check_case(24, 2, 1024, 6);
    // 32-bit: encoder forces verbatim; header uses ss_code=0.
    check_case(32, 1, 1024, 7);
    check_case(32, 2, 512,  8);
    if (test_util::failures() == 0) {
        std::printf("test_reference_decoder: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_reference_decoder: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
