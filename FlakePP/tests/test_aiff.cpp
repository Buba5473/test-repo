// Flake++ — test_aiff.cpp
// Round-trip and edge-case tests for the AIFF reader/writer and
// WAV wValidBitsPerSample handling.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/aiff.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/wav_writer.hpp"
#include "flakepp/pcm_stream.hpp"
#include "flakepp/recompress.hpp"
#include "test_util.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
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

// ---- AIFF write/read round-trip ----
void test_aiff_roundtrip_16bit() {
    const auto tmp = fs::temp_directory_path() / "flakepp_aiff_rt16.aiff";
    const auto samples = make_samples(4096, 16, 1);
    flakepp::aiff::write_aiff(tmp, samples, 1, 16, 44100);
    const auto audio = flakepp::aiff::read_aiff(tmp);
    CHECK(audio.channels == 1);
    CHECK(audio.bits_per_sample == 16);
    CHECK(audio.sample_rate == 44100);
    CHECK(audio.total_frames == 4096);
    CHECK(audio.samples.size() == samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        CHECK(audio.samples[i] == samples[i]);
    }
    fs::remove(tmp);
}

void test_aiff_roundtrip_24bit() {
    const auto tmp = fs::temp_directory_path() / "flakepp_aiff_rt24.aiff";
    const auto samples = make_samples(2048, 24, 2);
    flakepp::aiff::write_aiff(tmp, samples, 1, 24, 48000);
    const auto audio = flakepp::aiff::read_aiff(tmp);
    CHECK(audio.bits_per_sample == 24);
    CHECK(audio.sample_rate == 48000);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        CHECK(audio.samples[i] == samples[i]);
    }
    fs::remove(tmp);
}

void test_aiff_roundtrip_12bit() {
    const auto tmp = fs::temp_directory_path() / "flakepp_aiff_rt12.aiff";
    const auto samples = make_samples(2048, 12, 3);
    flakepp::aiff::write_aiff(tmp, samples, 1, 12, 44100);
    const auto audio = flakepp::aiff::read_aiff(tmp);
    CHECK(audio.bits_per_sample == 12);
    CHECK(audio.total_frames == 2048);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        CHECK(audio.samples[i] == samples[i]);
    }
    fs::remove(tmp);
}

void test_aiff_roundtrip_20bit() {
    const auto tmp = fs::temp_directory_path() / "flakepp_aiff_rt20.aiff";
    const auto samples = make_samples(2048, 20, 4);
    flakepp::aiff::write_aiff(tmp, samples, 1, 20, 96000);
    const auto audio = flakepp::aiff::read_aiff(tmp);
    CHECK(audio.bits_per_sample == 20);
    CHECK(audio.sample_rate == 96000);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        CHECK(audio.samples[i] == samples[i]);
    }
    fs::remove(tmp);
}

void test_aiff_stereo() {
    const auto tmp = fs::temp_directory_path() / "flakepp_aiff_st.aiff";
    auto interleaved = make_samples(2048 * 2, 16, 5);
    flakepp::aiff::write_aiff(tmp, interleaved, 2, 16, 44100);
    const auto audio = flakepp::aiff::read_aiff(tmp);
    CHECK(audio.channels == 2);
    CHECK(audio.total_frames == 2048);
    CHECK(audio.samples.size() == interleaved.size());
    for (std::size_t i = 0; i < interleaved.size(); ++i) {
        CHECK(audio.samples[i] == interleaved[i]);
    }
    fs::remove(tmp);
}

// ---- AIFF rejects garbage ----
void test_aiff_rejects_garbage() {
    const auto tmp = fs::temp_directory_path() / "flakepp_aiff_bad.aiff";
    {
        std::ofstream out(tmp, std::ios::binary);
        out.write("JUNKnotanaiff", 13);
    }
    bool threw = false;
    try {
        (void)flakepp::aiff::read_aiff(tmp);
    } catch (const flakepp::FormatError&) {
        threw = true;
    }
    CHECK(threw);
    fs::remove(tmp);
}

// ---- AIFF -> FLAC -> AIFF ----
void test_aiff_flac_aiff() {
    const auto tmp_aiff1 = fs::temp_directory_path() / "flakepp_af1.aiff";
    const auto tmp_flac  = fs::temp_directory_path() / "flakepp_af1.flac";
    const auto tmp_aiff2 = fs::temp_directory_path() / "flakepp_af2.aiff";

    const auto samples = make_samples(4096, 16, 6);
    flakepp::aiff::write_aiff(tmp_aiff1, samples, 1, 16, 44100);

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;
    cfg.verify = true;
    flakepp::encode::encode_file(tmp_aiff1, tmp_flac, cfg);

    CHECK(flakepp::encode::verify_flac(tmp_flac));

    // Decode via the public decoder and compare samples.
    std::ifstream in(tmp_flac, std::ios::binary);
    std::vector<flakepp::u8> data(
        (std::istreambuf_iterator<char>(in)),
        std::istreambuf_iterator<char>());
    auto ds = flakepp::decode::decode_stream(data);
    CHECK(ds.channels == 1);
    CHECK(ds.bits_per_sample == 16);
    CHECK(ds.samples.size() == samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        CHECK(ds.samples[i] == samples[i]);
    }

    flakepp::aiff::write_aiff(tmp_aiff2, ds.samples, ds.channels,
                              ds.bits_per_sample, ds.sample_rate);
    const auto final_audio = flakepp::aiff::read_aiff(tmp_aiff2);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        CHECK(final_audio.samples[i] == samples[i]);
    }

    fs::remove(tmp_aiff1);
    fs::remove(tmp_flac);
    fs::remove(tmp_aiff2);
}

// ---- pcm::StreamReader: AIFF chunked ----
void test_pcm_stream_aiff() {
    const auto tmp = fs::temp_directory_path() / "flakepp_ps.aiff";
    const auto samples = make_samples(1000, 16, 7);
    flakepp::aiff::write_aiff(tmp, samples, 1, 16, 44100);

    auto reader = flakepp::pcm::open(tmp);
    const auto info = reader->info();
    CHECK(info.is_aiff);
    CHECK(info.bits_per_sample == 16);
    CHECK(info.total_frames == 1000);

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

void test_pcm_stream_aiff_20bit() {
    const auto tmp = fs::temp_directory_path() / "flakepp_ps20.aiff";
    const auto samples = make_samples(512, 20, 8);
    flakepp::aiff::write_aiff(tmp, samples, 1, 20, 44100);

    auto reader = flakepp::pcm::open(tmp);
    const auto info = reader->info();
    CHECK(info.is_aiff);
    CHECK(info.bits_per_sample == 20);

    std::vector<flakepp::i32> chunk(512);
    const std::size_t got = reader->read_frames(chunk, 512);
    CHECK(got == 512);
    for (std::size_t i = 0; i < 512; ++i) {
        CHECK(chunk[i] == samples[i]);
    }
    fs::remove(tmp);
}

// ---- WAV wValidBitsPerSample: 12/20-bit round-trip ----
void test_wav_valid_bits_12() {
    const auto tmp = fs::temp_directory_path() / "flakepp_wav12.wav";
    std::vector<flakepp::i32> samples = make_samples(1024, 12, 9);

    // Write via WAV writer (should produce WAVE_FORMAT_EXTENSIBLE).
    flakepp::decode::WavWriteOptions wopts;
    wopts.channels = 1;
    wopts.bits_per_sample = 12;
    wopts.sample_rate = 44100;
    flakepp::decode::write_wav(tmp, samples, wopts);

    const auto audio = flakepp::encode::read_wav(tmp);
    CHECK(audio.bits_per_sample == 12);
    CHECK(audio.channels == 1);
    CHECK(audio.total_frames == 1024);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        CHECK(audio.samples[i] == samples[i]);
    }
    fs::remove(tmp);
}

void test_wav_valid_bits_20() {
    const auto tmp = fs::temp_directory_path() / "flakepp_wav20.wav";
    std::vector<flakepp::i32> samples = make_samples(1024, 20, 10);

    flakepp::decode::WavWriteOptions wopts;
    wopts.channels = 1;
    wopts.bits_per_sample = 20;
    wopts.sample_rate = 48000;
    flakepp::decode::write_wav(tmp, samples, wopts);

    const auto audio = flakepp::encode::read_wav(tmp);
    CHECK(audio.bits_per_sample == 20);
    CHECK(audio.total_frames == 1024);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        CHECK(audio.samples[i] == samples[i]);
    }
    fs::remove(tmp);
}

// ---- read_pcm auto-detection ----
void test_read_pcm_dispatches() {
    const auto aiff_path = fs::temp_directory_path() / "flakepp_rd.aiff";
    const auto wav_path  = fs::temp_directory_path() / "flakepp_rd.wav";
    const auto samples = make_samples(256, 16, 11);

    flakepp::aiff::write_aiff(aiff_path, samples, 1, 16, 44100);
    auto a = flakepp::encode::read_pcm(aiff_path);
    CHECK(a.channels == 1);
    CHECK(a.samples.size() == samples.size());

    flakepp::decode::WavWriteOptions wopts;
    wopts.channels = 1; wopts.bits_per_sample = 16; wopts.sample_rate = 44100;
    flakepp::decode::write_wav(wav_path, samples, wopts);
    auto w = flakepp::encode::read_pcm(wav_path);
    CHECK(w.channels == 1);
    CHECK(w.samples.size() == samples.size());

    fs::remove(aiff_path);
    fs::remove(wav_path);
}

void test_aifc_sowt() {
    // Minimal AIFC "sowt" (little-endian 16-bit PCM) file
    // with 4 samples. Verifies that read_aiff honours the
    // AIFC compression type instead of assuming big-endian.
    const flakepp::u8 file[] = {
        'F','O','R','M', 0,0,0,0, 'A','I','F','C',
        'C','O','M','M', 0,0,0,23,
        0,1,
        0,0,0,4,
        0,16,
        0x40,0x0E,0xAC,0x44,0,0,0,0,0,0,
        's','o','w','t',
        0,
        'S','S','N','D', 0,0,0,16,
        0,0,0,0,
        0,0,0,0,
        0x00,0x01, 0xFF,0xFE, 0x00,0x80, 0xFF,0x7F
    };
    std::vector<flakepp::u8> data(file, file + sizeof(file));
    const flakepp::u32 form_size =
        static_cast<flakepp::u32>(data.size() - 8);
    data[4] = static_cast<flakepp::u8>((form_size >> 24) & 0xFF);
    data[5] = static_cast<flakepp::u8>((form_size >> 16) & 0xFF);
    data[6] = static_cast<flakepp::u8>((form_size >>  8) & 0xFF);
    data[7] = static_cast<flakepp::u8>( form_size        & 0xFF);

    const auto tmp = fs::temp_directory_path()
        / "flakepp_aifc_sowt.aifc";
    {
        std::ofstream out(tmp, std::ios::binary);
        out.write(reinterpret_cast<const char*>(data.data()),
                  static_cast<std::streamsize>(data.size()));
    }

    const auto audio = flakepp::aiff::read_aiff(tmp);
    CHECK(audio.channels == 1);
    CHECK(audio.bits_per_sample == 16);
    CHECK(audio.sample_rate == 44100);
    CHECK(audio.total_frames == 4);
    if (audio.samples.size() == 4) {
        CHECK(audio.samples[0] == 256);
        CHECK(audio.samples[1] == -257);
        CHECK(audio.samples[2] == -32768);
        CHECK(audio.samples[3] == 32767);
    }
    fs::remove(tmp);
}

} // namespace

int main() {
    std::printf("test_aiff: running ...\n");
    test_aiff_roundtrip_16bit();
    test_aiff_roundtrip_24bit();
    test_aiff_roundtrip_12bit();
    test_aiff_roundtrip_20bit();
    test_aiff_stereo();
    test_aiff_rejects_garbage();
    test_aiff_flac_aiff();
    test_aifc_sowt();
    test_pcm_stream_aiff();
    test_pcm_stream_aiff_20bit();
    test_wav_valid_bits_12();
    test_wav_valid_bits_20();
    test_read_pcm_dispatches();
    if (test_util::failures() == 0) {
        std::printf("test_aiff: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_aiff: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
