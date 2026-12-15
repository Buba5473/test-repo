// Flake++ — test_reanim_fixes.cpp
// Regression tests for the reanimation patch.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/frame.hpp"
#include "flakepp/ogg.hpp"
#include "flakepp/metadata.hpp"
#include "flakepp/wav_writer.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/lossy/hybrid.hpp"
#include "flakepp/rice_cost.hpp"
#include "flakepp/bytes.hpp"
#include "flakepp/io.hpp"
#include "test_util.hpp"
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <vector>
namespace fs = std::filesystem;
using namespace flakepp;

static void test_utf8_long_variable_stream() {
    encode::AudioBuffer a;
    a.channels = 1; a.bits_per_sample = 16; a.sample_rate = 44100;
    a.total_frames = 64; a.samples.assign(64, 0);
    encode::EncoderConfig cfg;
    cfg.block_size = 64;
    cfg.variable_block = true;
    cfg.frame_number_offset = (1ull << 30) + 7; // forces 6-byte lead 0xFD
    const auto flac = encode::encode_buffer(a, cfg);
    const auto ds = decode::decode_stream(flac);
    CHECK(ds.channels == 1);
    CHECK(ds.samples == a.samples);
}

static void test_wav_riff_size() {
    const auto tmp = fs::temp_directory_path() / "flakepp_reanim.wav";
    std::vector<i32> s(100, 1234);
    decode::WavWriteOptions o; o.channels = 1; o.bits_per_sample = 16;
    o.sample_rate = 44100;
    decode::write_wav(tmp, s, o);
    const auto data = io::read_all(tmp);
    const u32 riff = bytes::rd_le32(data.data() + 4);
    CHECK(riff == data.size() - 8);
    fs::remove(tmp);
}

static void test_bonk_name_caps() {
    CHECK(std::string(intermediate::name(intermediate::Format::Bonk)) == "Bonk");
    CHECK(!intermediate::capabilities(intermediate::Format::Bonk).supports_streaming);
    CHECK(intermediate::capabilities(intermediate::Format::Alac).supports_seek);
}

static void test_hybrid_forged_count() {
    const auto tmp = fs::temp_directory_path() / "flakepp_reanim.fcor";
    {
        std::ofstream out(tmp, std::ios::binary);
        const char magic[4] = {'F','C','O','R'};
        out.write(magic, 4);
        u32 v = 2; out.write(reinterpret_cast<char*>(&v), 4);
        v = 1; out.write(reinterpret_cast<char*>(&v), 4);
        v = 44100; out.write(reinterpret_cast<char*>(&v), 4);
        v = 0xFFFFFFF0u; out.write(reinterpret_cast<char*>(&v), 4);
        out.put(0);
    }
    bool threw = false;
    try { (void)lossy::hybrid::read_correction_file(tmp); }
    catch (const FormatError&) { threw = true; }
    CHECK(threw);
    fs::remove(tmp);
}

static void test_flush_partial_short_guard() {
    std::ostringstream os;
    encode::EncoderConfig cfg; cfg.block_size = 4096;
    encode::StreamingEncoder enc(os, cfg);
    enc.begin(1, 16, 44100, 64);
    std::vector<i32> five(5, 7);
    enc.push(five);
    enc.flush_partial();           // must NOT emit a <16 mid-stream frame
    std::vector<i32> rest(59, 9);
    enc.push(rest);
    enc.finish();
    const std::string data = os.str();
    std::vector<u8> bytes(data.begin(), data.end());
    const auto ds = decode::decode_stream(bytes);
    CHECK(ds.samples.size() == 64);
    metadata::BlockWalk w = metadata::walk_metadata(bytes);
    auto si = metadata::StreamInfo::parse(std::span<const u8>(
        bytes.data() + w.streaminfo_body_pos, w.streaminfo_body_len));
    CHECK(si.min_block_size >= 16);
}

static void test_rice_per_k_overflow() {
    std::vector<i32> r(4096, INT32_MAX);
    entropy::PrefixRiceCostTable t(r);
    auto [k, bits] = t.best_k(0, r.size());
    CHECK(bits == entropy::rice_cost_exact(r, k));
}

static void test_ogg_large_picture_multipage() {
    encode::AudioBuffer a;
    a.channels = 1; a.bits_per_sample = 16; a.sample_rate = 44100;
    a.total_frames = 1024; a.samples.assign(1024, 42);
    // Packet body = 46 + pic_size (block header + Picture fields).
// 200000: ordinary multi-page. 130004 -> body 130050 (2*65025)
// and 64979 -> body 65025 (1*65025): exact-multiple terminal page.
for (std::size_t pic_size :
{std::size_t{200000}, std::size_t{130004},
std::size_t{64979}}) {
        metadata::MetadataChain chain;
        metadata::Picture pic;
        pic.mime_type = "image/jpeg";
        pic.data.assign(pic_size, 0xAB);
        chain.add_picture(pic);
        encode::EncoderConfig cfg;
        cfg.block_size = 1024;
        cfg.metadata = chain;
        const auto native = encode::encode_buffer(a, cfg);
        cfg.container = encode::EncoderConfig::Container::Ogg;
        const auto ogg = encode::encode_buffer(a, cfg);
        const auto unwrapped = ogg::unwrap_flac(ogg);
        CHECK(unwrapped == native);
    }
}

int main() {
    std::printf("test_reanim_fixes: running ...\n");
    test_utf8_long_variable_stream();
    test_wav_riff_size();
    test_bonk_name_caps();
    test_hybrid_forged_count();
    test_flush_partial_short_guard();
    test_rice_per_k_overflow();
    test_ogg_large_picture_multipage();
    if (test_util::failures() == 0) {
        std::printf("test_reanim_fixes: OK\n"); return 0;
    }
    std::fprintf(stderr, "test_reanim_fixes: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
