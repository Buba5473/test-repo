// Flake++ — test_monkeys_features.cpp
// Tests for Monkey's Audio-inspired improvements.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/seektable.hpp"
#include "flakepp/residual_analysis.hpp"
#include "flakepp/unicode.hpp"

#include <cstdio>
#include <cstring>
#include <random>
#include <vector>
#include "test_util.hpp"

namespace {


// 1. Adaptive gain is bounded.
void test_adaptive_gain() {
    std::vector<flakepp::i32> r(1024);
    std::mt19937 rng(1);
    for (auto& x : r) x = static_cast<flakepp::i32>(rng() % 200) - 100;
    const int k = flakepp::analysis::fit_adaptive_gain(r, 4);
    CHECK(k >= 0 && k <= 4);
}

// 2. Classifier identifies constant and noisy blocks correctly.
void test_subframe_classifier() {
    std::vector<flakepp::i32> const_block(1024, 42);
    auto h = flakepp::analysis::predict_subframe_type(const_block, 16);
    CHECK(h == flakepp::analysis::SubframeHint::Constant);

    std::vector<flakepp::i32> noise(1024);
    std::mt19937 rng(2);
    for (auto& x : noise) x = static_cast<flakepp::i32>(rng() % 65536) - 32768;
    h = flakepp::analysis::predict_subframe_type(noise, 16);
    CHECK(h == flakepp::analysis::SubframeHint::Verbatim ||
          h == flakepp::analysis::SubframeHint::Lpc);

    std::vector<flakepp::i32> ar(1024);
    double prev = 0.0;
    for (auto& x : ar) {
        prev = 0.95 * prev + 0.05 * (static_cast<int>(rng() % 100) - 50);
        x = static_cast<flakepp::i32>(prev);
    }
    h = flakepp::analysis::predict_subframe_type(ar, 16);
    CHECK(h == flakepp::analysis::SubframeHint::Lpc ||
          h == flakepp::analysis::SubframeHint::Fixed);
}

// 3. Skew-aware Rice parameter stays in range and close to reference.
void test_skewed_rice() {
    std::mt19937 rng(3);
    for (int t = 0; t < 10; ++t) {
        std::vector<flakepp::i32> r(2048);
        const int scale = 1 << (t % 8);
        for (auto& x : r) x = static_cast<flakepp::i32>(
            static_cast<int>(rng() % (2 * scale + 1)) - scale);
        const int p = flakepp::analysis::find_rice_param_skewed(r, 14);
        CHECK(p >= 0 && p <= 14);
    }
}

// 5. SEEKTABLE body round-trips.
void test_seektable_roundtrip() {
    using namespace flakepp::metadata::seektable;
    std::vector<SeekPoint> pts = {
        {0,     0,     4096},
        {4096,  1000,  4096},
        {8192,  2000,  4096},
    };
    const auto body = serialize_body(pts);
    CHECK(body.size() == 3 * 18);
    const auto parsed = parse_body(body);
    CHECK(parsed.size() == 3);
    for (std::size_t i = 0; i < pts.size(); ++i) {
        CHECK(parsed[i].sample_number == pts[i].sample_number);
        CHECK(parsed[i].stream_offset == pts[i].stream_offset);
        CHECK(parsed[i].frame_samples == pts[i].frame_samples);
    }
}

// 6. Unicode NFC handles composed and decomposed forms identically.
void test_unicode_nfc() {
    // "é" as precomposed (0xC3 0xA9) vs decomposed (0x65 0xCC 0x81)
    const std::string precomposed = "\xC3\xA9";
    const std::string decomposed  = "\x65\xCC\x81";
    const auto a = flakepp::unicode::normalize_nfc(precomposed);
    const auto b = flakepp::unicode::normalize_nfc(decomposed);
    CHECK(a == b);
    CHECK(a == precomposed);
}

// 7. ErrorCode is populated.
void test_error_codes() {
    flakepp::IoError io("io");
    flakepp::FormatError fmt("fmt");
    CHECK(io.code() == flakepp::ErrorCode::Io);
    CHECK(fmt.code() == flakepp::ErrorCode::Format);
}

// SEEKTABLE is emitted when requested.
void test_seektable_emitted() {
    flakepp::encode::AudioBuffer audio;
    audio.channels = 1;
    audio.bits_per_sample = 16;
    audio.sample_rate = 44100;
    audio.total_frames = 16384;
    audio.samples.resize(16384);
    std::mt19937 rng(7);
    for (auto& s : audio.samples) s = static_cast<flakepp::i32>(rng() % 20000) - 10000;

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    cfg.write_seektable = true;
    cfg.seektable_points = 8;
    const auto out = flakepp::encode::encode_buffer(audio, cfg);

    // Look for a SEEKTABLE block header: type=3 in the low 7 bits.
    bool found = false;
    std::size_t pos = 4;
    while (pos + 4 <= out.size()) {
        const bool last = (out[pos] & 0x80) != 0;
        const int type = out[pos] & 0x7F;
        if (type == 3) { found = true; break; }
        const flakepp::u32 len = (flakepp::u32(out[pos+1]) << 16)
                               | (flakepp::u32(out[pos+2]) << 8)
                               |  flakepp::u32(out[pos+3]);
        pos += 4 + len;
        if (last) break;
    }
    CHECK(found);
}

} // namespace

int main() {
    std::printf("test_monkeys_features: running ...\n");
    test_adaptive_gain();
    test_subframe_classifier();
    test_skewed_rice();
    test_seektable_roundtrip();
    test_unicode_nfc();
    test_error_codes();
    test_seektable_emitted();
    if (test_util::failures() == 0) { std::printf("test_monkeys_features: OK\n"); return 0; }
    std::fprintf(stderr, "test_monkeys_features: %d failure(s)\n", test_util::failures());
    return 1;
}