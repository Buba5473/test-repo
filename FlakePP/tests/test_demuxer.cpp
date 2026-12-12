// Flake++ — tests/test_demuxer.cpp
// Tests for Demuxer / PacketDecoder and the SeekMode overloads.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/demuxer.hpp"
#include "flakepp/streaming_decoder.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/io/source.hpp"
#include "test_util.hpp"

#include <cmath>
#include <random>
#include <vector>

namespace {

flakepp::encode::AudioBuffer make_audio(std::size_t n_frames,
                                         int channels,
                                         unsigned seed) {
    flakepp::encode::AudioBuffer a;
    a.channels        = channels;
    a.bits_per_sample = 16;
    a.sample_rate     = 44100;
    a.total_frames    = n_frames;
    a.samples.resize(n_frames * static_cast<std::size_t>(channels));
    std::mt19937 rng(seed);
    for (auto& s : a.samples) {
        s = static_cast<flakepp::i32>(rng() % 30000) - 15000;
    }
    return a;
}

void test_flac_demuxer_roundtrip() {
    const auto audio = make_audio(16384, 1, 1u);
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    const auto flac = flakepp::encode::encode_buffer(audio, cfg);

    auto src = flakepp::io::make_memory_source(
        std::span<const flakepp::u8>(flac.data(), flac.size()));
    auto demux = flakepp::intermediate::make_demuxer(*src);
    CHECK(demux != nullptr);
    demux->open(*src);

    const auto tracks = demux->tracks();
    CHECK(tracks.size() == 1);
    CHECK(tracks[0].codec == flakepp::intermediate::Codec::Flac);
    CHECK(tracks[0].channels == 1);
    CHECK(tracks[0].bits_per_sample == 16);
    CHECK(tracks[0].total_frames == 16384);

    auto dec = flakepp::intermediate::make_packet_decoder(
        flakepp::intermediate::Codec::Flac);
    dec->configure(tracks[0]);

    std::vector<flakepp::i32> collected;
    std::size_t n_packets = 0;
    while (auto pkt = demux->next_packet()) {
        ++n_packets;
        auto buf = dec->decode(*pkt);
        collected.insert(collected.end(),
                         buf.samples.begin(), buf.samples.end());
    }
    // 16384 samples / 4096 frame = 4 frames
    CHECK(n_packets == 4);
    CHECK(collected.size() == audio.samples.size());
    CHECK(collected == audio.samples);
}

void test_flac_demuxer_seek() {
    const auto audio = make_audio(16384, 1, 2u);
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    const auto flac = flakepp::encode::encode_buffer(audio, cfg);

    auto src = flakepp::io::make_memory_source(
        std::span<const flakepp::u8>(flac.data(), flac.size()));
    auto demux = flakepp::intermediate::make_demuxer(*src);
    demux->open(*src);
    CHECK(demux->can_seek());

    // Fast seek to 5000 — lands at frame boundary 4096.
    demux->seek(0, 5000, flakepp::SeekMode::Fast);
    CHECK(demux->current_timestamp().samples == 4096);

    // Accurate seek to 5000 — impossible (inside frame), must throw.
    bool threw = false;
    try {
        demux->seek(0, 5000, flakepp::SeekMode::Accurate);
    } catch (const flakepp::FormatError&) {
        threw = true;
    }
    CHECK(threw);

    // Accurate seek to 8192 — exact frame boundary, succeeds.
    demux->seek(0, 8192, flakepp::SeekMode::Accurate);
    CHECK(demux->current_timestamp().samples == 8192);
}

void test_single_shot_rejects_unknown() {
    std::vector<flakepp::u8> junk(32, 0);
    auto src = flakepp::io::make_memory_source(
        std::span<const flakepp::u8>(junk.data(), junk.size()));
    auto demux = flakepp::intermediate::make_demuxer(*src);
    bool threw = false;
    try {
        demux->open(*src);
    } catch (const flakepp::FormatError&) {
        threw = true;
    }
    CHECK(threw);
}

void test_unknown_codec_rejected() {
    bool threw = false;
    try {
        (void)flakepp::intermediate::make_packet_decoder(
            flakepp::intermediate::Codec::Alac);
    } catch (const flakepp::FormatError&) {
        threw = true;
    }
    CHECK(threw);
}

void test_streaming_decoder_seek_mode() {
    const auto audio = make_audio(16384, 1, 3u);
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    const auto flac = flakepp::encode::encode_buffer(audio, cfg);

    flakepp::decode::StreamingDecoder dec(
        std::span<const flakepp::u8>(flac.data(), flac.size()));

    // Accurate to an exact frame boundary: succeeds.
    dec.clear_seek_error();
    dec.seek(4096, flakepp::SeekMode::Accurate);
    CHECK(dec.currentSample() == 4096);
    CHECK(!dec.seek_failed());

    // Accurate to a non-boundary: sets seek_failed but lands at floor.
    dec.clear_seek_error();
    dec.seek(5000, flakepp::SeekMode::Accurate);
    CHECK(dec.currentSample() == 4096);
    CHECK(dec.seek_failed());

    // Fast to a non-boundary: lands at floor, no failure flag.
    dec.clear_seek_error();
    dec.seek(5000, flakepp::SeekMode::Fast);
    CHECK(dec.currentSample() == 4096);
    CHECK(!dec.seek_failed());
}

void test_stream_timestamp_seconds() {
    flakepp::intermediate::StreamTimestamp t;
    t.track_id    = 0;
    t.samples     = 44100;
    t.sample_rate = 44100;
    CHECK(t.seconds() == 1.0);

    t.samples = 22050;
    CHECK(std::fabs(t.seconds() - 0.5) < 1e-9);

    t.sample_rate = 0;   // defensive
    CHECK(t.seconds() == 0.0);
}

} // namespace

int main() {
    std::printf("test_demuxer: running ...\n");
    test_flac_demuxer_roundtrip();
    test_flac_demuxer_seek();
    test_single_shot_rejects_unknown();
    test_unknown_codec_rejected();
    test_streaming_decoder_seek_mode();
    test_stream_timestamp_seconds();
    if (test_util::failures() == 0) {
        std::printf("test_demuxer: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_demuxer: %d failure(s)\n",
                 test_util::failures());
    return 1;
}
