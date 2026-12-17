// Flake++ — test_property_based.cpp
// Property-based fuzz-тесты: инварианты, которые обязаны выполняться
// для ЛЮБОГО валидного входа.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/frame.hpp"
#include "flakepp/ogg.hpp"
#include "flakepp/recompress.hpp"
#include "flakepp/metadata.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <span>
#include <vector>
#include "test_util.hpp"

namespace fs = std::filesystem;
using flakepp::i32;
using flakepp::i64;
using flakepp::u8;

namespace {

enum class SigKind {
    Noise, Sine, AR1, Silence, Constant, SquareWave,
};

const char* sig_name(SigKind k) {
    switch (k) {
        case SigKind::Noise:      return "noise";
        case SigKind::Sine:       return "sine";
        case SigKind::AR1:        return "ar1";
        case SigKind::Silence:    return "silence";
        case SigKind::Constant:   return "constant";
        case SigKind::SquareWave: return "square";
    }
    return "?";
}

std::vector<i32> make_signal(SigKind kind, std::size_t n_frames,
                              int bits, int channels, unsigned seed) {
    const i64 peak    = (i64{1} << (bits - 1)) - 1;
    const i64 min_val = -(i64{1} << (bits - 1));

    std::vector<i32> out(
        n_frames * static_cast<std::size_t>(channels));
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> unif(
        static_cast<int>(min_val), static_cast<int>(peak));
    std::uniform_real_distribution<double> runif(-1.0, 1.0);

    double ar = 0.0;
    for (std::size_t i = 0; i < n_frames; ++i) {
        for (int c = 0; c < channels; ++c) {
            i32 v = 0;
            switch (kind) {
                case SigKind::Noise:
                    v = static_cast<i32>(unif(rng));
                    break;
                case SigKind::Sine: {
                    const double t = static_cast<double>(i);
                    const double amp = static_cast<double>(peak) * 0.8;
                    const double val = amp * std::sin(
                        2.0 * 3.14159265358979 * (440.0 + 100.0 * c)
                        * t / 44100.0);
                    v = static_cast<i32>(val);
                    break;
                }
                case SigKind::AR1: {
                    ar = 0.95 * ar
                       + 0.05 * runif(rng) * static_cast<double>(peak);
                    const double clamped = std::clamp(
                        ar, static_cast<double>(min_val),
                        static_cast<double>(peak));
                    v = static_cast<i32>(clamped);
                    break;
                }
                case SigKind::Silence:
                    v = 0;
                    break;
                case SigKind::Constant:
                    v = static_cast<i32>(peak / 2);
                    break;
                case SigKind::SquareWave:
                    v = (i / 16) % 2
                        ? static_cast<i32>(peak / 2)
                        : static_cast<i32>(min_val / 2);
                    break;
            }
            out[i * static_cast<std::size_t>(channels) + c] = v;
        }
    }
    return out;
}

std::vector<i32> decode_all_frames(const std::vector<u8>& flac,
                                    int stream_bps) {
    std::vector<i32> out;
    std::size_t pos = test_util::find_audio_start(flac);
    while (pos + 2 <= flac.size()) {
        if (!(flac[pos] == 0xFFu &&
              (flac[pos + 1] & 0xFEu) == 0xF8u)) {
            break;
        }
        const std::size_t end = flakepp::frame::find_frame_end(
            flac.data(), flac.size(), pos, stream_bps);
        if (end == flakepp::frame::npos) break;
        auto fr = flakepp::decode::decode_frame(
            std::span<const u8>(flac.data() + pos, end - pos),
            stream_bps);
        out.insert(out.end(), fr.samples.begin(), fr.samples.end());
        pos = end;
    }
    return out;
}

void property_lossless_roundtrip() {
    struct Case { int bits; int channels; SigKind kind; };
    const Case cases[] = {
        {8,  1, SigKind::Noise},
        {8,  2, SigKind::Sine},
        {16, 1, SigKind::Noise},
        {16, 2, SigKind::Noise},
        {16, 2, SigKind::Sine},
        {16, 2, SigKind::AR1},
        {16, 2, SigKind::SquareWave},
        {16, 1, SigKind::Silence},
        {16, 1, SigKind::Constant},
        {24, 1, SigKind::Noise},
        {24, 2, SigKind::Sine},
        // full-range 32-bit and >2-channel coverage.
        {32, 1, SigKind::Sine},
        {32, 2, SigKind::Sine},
        {32, 2, SigKind::Noise},
        {32, 2, SigKind::SquareWave},
        {20, 2, SigKind::Sine},
        {12, 2, SigKind::Noise},
        {16, 6, SigKind::Sine},
        {24, 8, SigKind::AR1},
    };
    for (const auto& c : cases) {
        for (unsigned seed : {1u, 7u, 0xC0FFEEu}) {
            const std::size_t n_frames = 2048;
            auto samples = make_signal(
                c.kind, n_frames, c.bits, c.channels, seed);

            flakepp::encode::AudioBuffer buf;
            buf.samples         = samples;
            buf.channels        = c.channels;
            buf.bits_per_sample = c.bits;
            buf.sample_rate     = 44100;
            buf.total_frames    = n_frames;

            flakepp::encode::EncoderConfig cfg;
            cfg.block_size = 1024;
            cfg.lossy      = false;

            const auto flac = flakepp::encode::encode_buffer(buf, cfg);
            const auto decoded = decode_all_frames(flac, c.bits);

            CHECK(decoded.size() == samples.size());
            if (decoded.size() == samples.size()) {
                bool match = true;
                for (std::size_t i = 0; i < samples.size(); ++i) {
                    if (decoded[i] != samples[i]) {
                        std::fprintf(stderr,
                            "  mismatch: %s bits=%d ch=%d seed=%u "
                            "at %zu: got %d, want %d\n",
                            sig_name(c.kind), c.bits, c.channels, seed,
                            i, decoded[i], samples[i]);
                        match = false;
                        break;
                    }
                }
                CHECK(match);
            }
        }
    }
}

void property_encode_deterministic() {
    const std::size_t n_frames = 1024;
    auto samples = make_signal(SigKind::Noise, n_frames, 16, 2, 42);

    flakepp::encode::AudioBuffer buf;
    buf.samples         = samples;
    buf.channels        = 2;
    buf.bits_per_sample = 16;
    buf.sample_rate     = 44100;
    buf.total_frames    = n_frames;

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 512;

    const auto a = flakepp::encode::encode_buffer(buf, cfg);
    const auto b = flakepp::encode::encode_buffer(buf, cfg);

    CHECK(a.size() == b.size());
    if (a.size() == b.size()) {
        CHECK(std::memcmp(a.data(), b.data(), a.size()) == 0);
    }
}

void property_bounded_expansion() {
    const int bit_depths[] = {8, 16, 24};
    for (int bits : bit_depths) {
        const std::size_t n_frames = 4096;
        auto samples = make_signal(SigKind::Noise, n_frames, bits, 1, 99);

        flakepp::encode::AudioBuffer buf;
        buf.samples         = samples;
        buf.channels        = 1;
        buf.bits_per_sample = bits;
        buf.sample_rate     = 44100;
        buf.total_frames    = n_frames;

        flakepp::encode::EncoderConfig cfg;
        cfg.block_size = 1024;

        const auto flac = flakepp::encode::encode_buffer(buf, cfg);

        const std::size_t raw_bytes =
            samples.size() * static_cast<std::size_t>((bits + 7) / 8);
        const std::size_t limit = raw_bytes * 2 + 65536;

        if (flac.size() > limit) {
            std::fprintf(stderr,
                "  expansion exceeded: flac=%zu, limit=%zu "
                "(bits=%d raw=%zu)\n",
                flac.size(), limit, bits, raw_bytes);
            ++test_util::failures();
        }
    }
}

void property_stored_md5_matches() {
    const std::size_t n_frames = 2048;
    auto samples = make_signal(SigKind::Noise, n_frames, 16, 2, 3);

    flakepp::encode::AudioBuffer buf;
    buf.samples         = samples;
    buf.channels        = 2;
    buf.bits_per_sample = 16;
    buf.sample_rate     = 44100;
    buf.total_frames    = n_frames;

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;

    const auto flac = flakepp::encode::encode_buffer(buf, cfg);

    flakepp::metadata::BlockWalk walk;
    try {
        walk = flakepp::metadata::walk_metadata(flac);
    } catch (const flakepp::FormatError&) {
        CHECK(false);
        return;
    }
    CHECK(walk.found_streaminfo);
    if (!walk.found_streaminfo) return;

    const auto si = flakepp::metadata::StreamInfo::parse(
        std::span<const u8>(
            flac.data() + walk.streaminfo_body_pos,
            walk.streaminfo_body_len));

    const auto expected = flakepp::compute_audio_md5_digest(samples, 16);
    CHECK(si.md5 == expected);
}

void property_ogg_roundtrip_bytes() {
    const std::size_t n_frames = 2048;
    auto samples = make_signal(SigKind::Sine, n_frames, 16, 1, 5);

    flakepp::encode::AudioBuffer buf;
    buf.samples         = samples;
    buf.channels        = 1;
    buf.bits_per_sample = 16;
    buf.sample_rate     = 44100;
    buf.total_frames    = n_frames;

    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 1024;

    const auto native = flakepp::encode::encode_buffer(buf, cfg);

    cfg.container =
        flakepp::encode::EncoderConfig::Container::Ogg;
    const auto ogg = flakepp::encode::encode_buffer(buf, cfg);

    const auto unwrapped = flakepp::ogg::unwrap_flac(ogg);

    CHECK(unwrapped.size() == native.size());
    if (unwrapped.size() == native.size()) {
        CHECK(std::memcmp(unwrapped.data(), native.data(),
                          native.size()) == 0);
    }
}

void property_recompress_preserves_md5() {
    const std::size_t n_frames = 4096;
    auto samples = make_signal(SigKind::AR1, n_frames, 16, 1, 11);

    const auto wav   = fs::temp_directory_path() /
                       "flakepp_prop_rc_in.wav";
    const auto flac1 = fs::temp_directory_path() /
                       "flakepp_prop_rc_1.flac";
    const auto flac2 = fs::temp_directory_path() /
                       "flakepp_prop_rc_2.flac";

    test_util::write_wav(wav, samples, 1, 44100, 16);

    flakepp::encode::EncoderConfig ecfg;
    ecfg.block_size = 1024;
    flakepp::encode::encode_file(wav, flac1, ecfg);

    const auto p1 = flakepp::recompress::parse_flac(flac1);

    flakepp::recompress::RecompressConfig rcfg;
    rcfg.effort = 10;
    rcfg.verify = true;
    flakepp::recompress::recompress_file(flac1, flac2, rcfg);

    const auto p2 = flakepp::recompress::parse_flac(flac2);

    CHECK(p1.md5           == p2.md5);
    CHECK(p1.total_samples == p2.total_samples);

    fs::remove(wav);
    fs::remove(flac1);
    fs::remove(flac2);
}

} // namespace

int main() {
    std::printf("test_property_based: running ...\n");
    try {
        property_lossless_roundtrip();
        property_encode_deterministic();
        property_bounded_expansion();
        property_stored_md5_matches();
        property_ogg_roundtrip_bytes();
        property_recompress_preserves_md5();
    } catch (const std::exception& e) {
        std::fprintf(stderr,
            "test_property_based: EXCEPTION: %s\n", e.what());
        return 1;
    }
    if (test_util::failures() == 0) {
        std::printf("test_property_based: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_property_based: %d failure(s)\n",
                 test_util::failures());
    return 1;
}