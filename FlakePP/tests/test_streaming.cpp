// Flake++ — test_streaming.cpp
// Tests for the StreamingEncoder progress API.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/encode.hpp"
#include "flakepp/metadata.hpp"
#include "test_util.hpp"

#include <cstdio>
#include <random>
#include <sstream>
#include <vector>

namespace {

void test_progress_unknown_total() {
    std::ostringstream os;
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;

    flakepp::encode::StreamingEncoder enc(os, cfg);
    enc.begin(1, 16, 44100);
    CHECK(enc.total_frames() == 0);
    CHECK(enc.progress() < 0.0);
    CHECK(enc.frames_written() == 0);

    std::vector<flakepp::i32> samples(2048, 0);
    enc.push(samples);
    CHECK(enc.frames_written() == 2048);
    CHECK(enc.progress() < 0.0);  // still unknown

    enc.finish();
}

void test_progress_known_total() {
    std::ostringstream os;
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;

    flakepp::encode::StreamingEncoder enc(os, cfg);
    enc.begin(1, 16, 44100, 8192);
    CHECK(enc.total_frames() == 8192);
    CHECK(enc.progress() == 0.0);

    std::vector<flakepp::i32> samples(1024, 0);
    enc.push(samples);
    CHECK(enc.frames_written() == 1024);
    const double p1 = enc.progress();
    CHECK(p1 > 0.12 && p1 < 0.13);

    enc.push(samples);
    enc.push(samples);
    enc.push(samples);
    CHECK(enc.frames_written() == 4096);
    const double p2 = enc.progress();
    CHECK(p2 > 0.49 && p2 < 0.51);

    enc.push(samples);
    enc.push(samples);
    enc.push(samples);
    enc.push(samples);
    CHECK(enc.frames_written() == 8192);
    CHECK(enc.progress() == 1.0);

    enc.finish();
}

void test_progress_overshoot() {
    // Pushing more than declared: progress() is a raw ratio.
    // Callers should clamp. Documented behaviour.
    std::ostringstream os;
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;

    flakepp::encode::StreamingEncoder enc(os, cfg);
    enc.begin(1, 16, 44100, 1024);

    std::vector<flakepp::i32> samples(2048, 0);
    enc.push(samples);
    CHECK(enc.frames_written() == 2048);
    CHECK(enc.progress() >= 1.0);

    enc.finish();
}

void test_encode_streaming_sets_total() {
    flakepp::encode::AudioBuffer audio;
    audio.channels = 1;
    audio.bits_per_sample = 16;
    audio.sample_rate = 44100;
    audio.total_frames = 4096;
    audio.samples.resize(4096);
    std::mt19937 rng(1);
    for (auto& s : audio.samples) {
        s = static_cast<flakepp::i32>(rng() % 20000) - 10000;
    }

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;

    std::ostringstream os;
    auto stats = flakepp::encode::encode_streaming(os, audio, cfg);
    CHECK(stats.input_samples == 4096);
    CHECK(stats.output_bytes > 0);
    CHECK(stats.md5.size() == 32);
}

void test_progress_after_finish() {
    std::ostringstream os;
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;

    flakepp::encode::StreamingEncoder enc(os, cfg);
    enc.begin(1, 16, 44100, 2048);

    std::vector<flakepp::i32> samples(2048, 0);
    enc.push(samples);
    enc.finish();

    // After finish() values are frozen.
    CHECK(enc.frames_written() == 2048);
    CHECK(enc.progress() == 1.0);
}


void test_encode_file_streaming_invokes_progress() {
    const auto tmp_wav = std::filesystem::temp_directory_path() /
                         "flakepp_prog_in.wav";
    const auto tmp_flac = std::filesystem::temp_directory_path() /
                          "flakepp_prog_out.flac";

    std::vector<flakepp::i32> samples(8192);
    std::mt19937 rng(42);
    for (auto& s : samples) {
        s = static_cast<flakepp::i32>(rng() % 20000) - 10000;
    }
    test_util::write_wav(tmp_wav, samples, 1, 44100, 16);

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;
    int calls = 0;
    flakepp::u64 last_done = 0;
    flakepp::u64 last_total = 0;
    cfg.progress = [&](flakepp::u64 /*bytes*/, flakepp::u64 done,
                       flakepp::u64 total) {
        ++calls;
        CHECK(done >= last_done);   // monotone non-decreasing
        last_done = done;
        last_total = total;
    };

    flakepp::encode::encode_file_streaming(tmp_wav, tmp_flac, cfg);

    CHECK(calls >= 2);              // one per block + final
    CHECK(last_done == 8192);       // reached total
    CHECK(last_total == 8192);

    std::filesystem::remove(tmp_wav);
    std::filesystem::remove(tmp_flac);
}

void test_streaming_strips_streaminfo_from_metadata() {
    // A caller may feed StreamingEncoder a metadata chain that
    // already contains a STREAMINFO. The output must still have
    // exactly one STREAMINFO block (the encoder's own).
    std::ostringstream os;
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;

    flakepp::metadata::MetadataChain chain;
    std::vector<flakepp::u8> si(34, 0);
    si[0] = 0x10; si[1] = 0x00;
    si[2] = 0x10; si[3] = 0x00;
    chain.add_raw_block(flakepp::metadata::BlockType::StreamInfo,
                        std::move(si));
    cfg.metadata = std::move(chain);

    flakepp::encode::StreamingEncoder enc(os, cfg);
    enc.begin(1, 16, 44100, 1024);
    std::vector<flakepp::i32> samples(1024, 0);
    enc.push(samples);
    enc.finish();

    const std::string data = os.str();
    std::size_t pos = 4;
    int si_count = 0;
    while (pos + 4 <= data.size()) {
        const flakepp::u8 first =
            static_cast<flakepp::u8>(data[pos]);
        const bool last = (first & 0x80u) != 0;
        const int type = first & 0x7Fu;
        const flakepp::u32 len =
            (flakepp::u32(static_cast<flakepp::u8>(data[pos+1])) << 16)
          | (flakepp::u32(static_cast<flakepp::u8>(data[pos+2])) << 8)
          |  flakepp::u32(static_cast<flakepp::u8>(data[pos+3]));
        if (type == 0) ++si_count;
        pos += 4 + len;
        if (last) break;
    }
    CHECK(si_count == 1);
}

void test_target_latency_caps_block_size() {
    std::ostringstream os;
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    flakepp::encode::StreamingEncoder enc(os, cfg);
    enc.set_target_latency_frames(256);
    enc.begin(1, 16, 44100, 8192);
    // 8192 samples pushed; block size capped at 256 -> 32 frames.
    std::vector<flakepp::i32> samples(8192, 0);
    enc.push(samples);
    enc.finish();
    CHECK(enc.frames_written() == 8192);
    // Header must be present.
    const std::string data = os.str();
    CHECK(data.size() > 4);
    CHECK(data[0] == 'f' && data[1] == 'L'
          && data[2] == 'a' && data[3] == 'C');
}

void test_target_latency_rejects_after_begin() {
    std::ostringstream os;
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;
    flakepp::encode::StreamingEncoder enc(os, cfg);
    enc.begin(1, 16, 44100, 1024);
    bool threw = false;
    try {
        enc.set_target_latency_frames(256);
    } catch (const flakepp::FlakeError&) {
        threw = true;
    }
    CHECK(threw);
    enc.finish();
}

} // namespace

int main() {
    std::printf("test_streaming: running ...\n");
    test_progress_unknown_total();
    test_progress_known_total();
    test_progress_overshoot();
    test_encode_streaming_sets_total();
    test_progress_after_finish();
    test_encode_file_streaming_invokes_progress();
    test_streaming_strips_streaminfo_from_metadata();
    test_target_latency_caps_block_size();
    test_target_latency_rejects_after_begin();
    if (test_util::failures() == 0) {
        std::printf("test_streaming: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_streaming: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
