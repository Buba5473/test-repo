// Flake++ — test_caf.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/caf.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/pcm_stream.hpp"
#include "flakepp/wav_writer.hpp"
#include "test_util.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <random>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::vector<flakepp::i32> make_samples(std::size_t n, int bits,
                                        unsigned seed) {
    const int peak = (1 << (bits - 1)) - 1;
    std::mt19937 rng(seed);
    std::vector<flakepp::i32> out(n);
    for (auto& s : out) {
        s = static_cast<flakepp::i32>(rng() % (2 * peak + 1)) - peak;
    }
    return out;
}

void test_caf_roundtrip_16() {
    const auto tmp = fs::temp_directory_path() / "flakepp_caf16.caf";
    const auto s = make_samples(4096, 16, 1);
    flakepp::caf::write_caf(tmp, s, 1, 16, 44100);
    const auto a = flakepp::caf::read_caf(tmp);
    CHECK(a.channels == 1);
    CHECK(a.bits_per_sample == 16);
    CHECK(a.sample_rate == 44100);
    CHECK(a.total_frames == 4096);
    CHECK(a.samples == s);
    fs::remove(tmp);
}

void test_caf_roundtrip_24_stereo() {
    const auto tmp = fs::temp_directory_path() / "flakepp_caf24.caf";
    const auto s = make_samples(2048 * 2, 24, 2);
    flakepp::caf::write_caf(tmp, s, 2, 24, 48000);
    const auto a = flakepp::caf::read_caf(tmp);
    CHECK(a.channels == 2);
    CHECK(a.bits_per_sample == 24);
    CHECK(a.total_frames == 2048);
    CHECK(a.samples == s);
    fs::remove(tmp);
}

void test_caf_roundtrip_12_20() {
    for (int bits : {12, 20}) {
        const auto tmp = fs::temp_directory_path() /
                         ("flakepp_caf" + std::to_string(bits) + ".caf");
        const auto s = make_samples(1024, bits, 3);
        flakepp::caf::write_caf(tmp, s, 1, bits, 44100);
        const auto a = flakepp::caf::read_caf(tmp);
        CHECK(a.bits_per_sample == bits);
        CHECK(a.samples == s);
        fs::remove(tmp);
    }
}

void test_pcm_open_caf() {
    const auto tmp = fs::temp_directory_path() / "flakepp_pcm_caf.caf";
    const auto s = make_samples(1024, 16, 4);
    flakepp::caf::write_caf(tmp, s, 1, 16, 44100);

    auto reader = flakepp::pcm::open(tmp);
    const auto info = reader->info();
    CHECK(info.channels == 1);
    CHECK(info.bits_per_sample == 16);
    CHECK(info.total_frames == 1024);

    std::vector<flakepp::i32> chunk(256);
    std::vector<flakepp::i32> got;
    std::size_t n;
    while ((n = reader->read_frames(chunk, 256)) > 0) {
        got.insert(got.end(), chunk.begin(),
                   chunk.begin() + static_cast<std::ptrdiff_t>(n));
    }
    CHECK(got == s);
    fs::remove(tmp);
}

void test_read_pcm_caf() {
    const auto tmp = fs::temp_directory_path() / "flakepp_rd_caf.caf";
    const auto s = make_samples(512, 16, 5);
    flakepp::caf::write_caf(tmp, s, 1, 16, 44100);
    const auto a = flakepp::encode::read_pcm(tmp);
    CHECK(a.channels == 1);
    CHECK(a.samples == s);
    fs::remove(tmp);
}

void test_caf_rejects_float() {
    // Hand-crafted CAF with IsFloat flag.
    const auto tmp = fs::temp_directory_path() / "flakepp_caf_float.caf";
    std::vector<flakepp::u8> raw = {
        'c','a','f','f', 0,1, 0,0,
        'd','e','s','c', 0,0,0,0,0,0,0,32,
        0x40,0xE5,0x88,0,0,0,0,0,   // 44100.0
        'l','p','c','m',
        0,0,0,1,                    // IsFloat
        0,0,0,4, 0,0,0,1, 0,0,0,1, 0,0,0,32,
        'd','a','t','a', 0,0,0,0,0,0,0,8,
        0,0,0,0, 0,0,0,0
    };
    std::ofstream out(tmp, std::ios::binary);
    out.write(reinterpret_cast<const char*>(raw.data()),
              static_cast<std::streamsize>(raw.size()));
    out.close();
    bool threw = false;
    try { (void)flakepp::caf::read_caf(tmp); }
    catch (const flakepp::FormatError&) { threw = true; }
    CHECK(threw);
    fs::remove(tmp);
}

void test_caf_real_spec_little_endian() {
// Crafted per Apple CAF spec: mFormatFlags bit1 = little-endian.
const flakepp::u8 raw[] = {
'c','a','f','f', 0,1, 0,0,
'd','e','s','c', 0,0,0,0,0,0,0,32,
0x40,0xE5,0x88,0,0,0,0,0,
'l','p','c','m',
0,0,0,2,
0,0,0,2, 0,0,0,1, 0,0,0,1, 0,0,0,16,
'd','a','t','a', 0,0,0,0,0,0,0,8,
0,0,0,0,
0xE8,0x03, 0x18,0xFC};
const auto tmp = fs::temp_directory_path() / "flakepp_caf_le.caf";
{ std::ofstream o(tmp, std::ios::binary);
o.write(reinterpret_cast<const char*>(raw), sizeof(raw)); }
const auto a = flakepp::caf::read_caf(tmp);
CHECK(a.bits_per_sample == 16);
CHECK(a.total_frames == 2);
if (a.samples.size() == 2) {
CHECK(a.samples[0] == 1000);
CHECK(a.samples[1] == -1000);
}
fs::remove(tmp);
}
} // namespace

int main() {
    std::printf("test_caf: running ...\n");
    test_caf_roundtrip_16();
    test_caf_roundtrip_24_stereo();
    test_caf_roundtrip_12_20();
    test_pcm_open_caf();
    test_read_pcm_caf();
    test_caf_rejects_float();
test_caf_real_spec_little_endian();
    if (test_util::failures() == 0) {
        std::printf("test_caf: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_caf: %d failure(s)\n",
                 test_util::failures());
    return 1;
}