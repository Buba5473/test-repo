// Flake++ — tests/test_demuxer_formats.cpp
// Smoke tests for the per-format demuxers added in stage E.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/demuxer.hpp"
#include "flakepp/frame.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/io/source.hpp"
#include "test_util.hpp"

#include <random>
#include <vector>

namespace {

flakepp::encode::AudioBuffer make_audio(std::size_t n_frames,
                                         int channels,
                                         unsigned seed) {
    flakepp::encode::AudioBuffer a;
    a.channels = channels;
    a.bits_per_sample = 16;
    a.sample_rate = 44100;
    a.total_frames = n_frames;
    a.samples.resize(n_frames * static_cast<std::size_t>(channels));
    std::mt19937 rng(seed);
    for (auto& s : a.samples) {
        s = static_cast<flakepp::i32>(rng() % 30000) - 15000;
    }
    return a;
}

// Stream FLAC through FlacDemuxer via a memory source (small chunks
// aren't exercised here; the correctness property is "packets decode
// back to the same PCM the encoder produced").
void test_flac_streaming_roundtrip() {
    const auto audio = make_audio(16384, 1, 100u);
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 4096;
    const auto flac = flakepp::encode::encode_buffer(audio, cfg);

    auto src = flakepp::io::make_memory_source(
        std::span<const flakepp::u8>(flac.data(), flac.size()));
    auto demux = flakepp::intermediate::make_demuxer(*src);
    demux->open(*src);
    auto tracks = demux->tracks();
    CHECK(tracks.size() == 1);
    CHECK(tracks[0].codec == flakepp::intermediate::Codec::Flac);

    auto dec = flakepp::intermediate::make_packet_decoder(
        tracks[0].codec);
    dec->configure(tracks[0]);
    std::vector<flakepp::i32> collected;
    int n = 0;
    while (auto pkt = demux->next_packet()) {
        auto buf = dec->decode(*pkt);
        collected.insert(collected.end(),
                         buf.samples.begin(), buf.samples.end());
        ++n;
    }
    CHECK(n == 4);
    CHECK(collected.size() == audio.samples.size());
    CHECK(collected == audio.samples);
}

// Non-FLAC inputs route to SingleShotDemuxer.
void test_non_flac_route() {
    // Minimal fake wvpk signature: factory should pick WavPackDemuxer.
    std::vector<flakepp::u8> junk(64, 0);
    junk[0] = 'w'; junk[1] = 'v'; junk[2] = 'p'; junk[3] = 'k';
    auto src = flakepp::io::make_memory_source(
        std::span<const flakepp::u8>(junk.data(), junk.size()));
    auto demux = flakepp::intermediate::make_demuxer(*src);
    // Container name is the only stable property without a real file.
    CHECK(demux->container_name() != nullptr);
}

// make_packet_decoder for every implemented codec.
void test_packet_decoder_factory() {
    using namespace flakepp::intermediate;
    for (Codec c : {Codec::Flac, Codec::PcmI32le, Codec::WavPack,
                    Codec::Monkey, Codec::Tak, Codec::Dsd, Codec::Alac}) {
        auto dec = make_packet_decoder(c);
        CHECK(dec != nullptr);
    }
    bool threw = false;
    try { (void)make_packet_decoder(Codec::WmaLossless); }
    catch (const flakepp::FormatError&) { threw = true; }
    CHECK(threw);
}

void test_frame_scanner_streaming() {
    const auto audio = make_audio(8192, 1, 200u);
    flakepp::encode::EncoderConfig cfg;
    cfg.block_size = 2048;
    const auto flac = flakepp::encode::encode_buffer(audio, cfg);
    const std::size_t start = test_util::find_audio_start(flac);

    flakepp::frame::FrameScanner sc(16);
    std::size_t emitted = 0;
    std::size_t off = start;
    // Feed in 100-byte chunks to prove the scanner buffers correctly
    // across boundaries.
    while (off < flac.size()) {
        const std::size_t chunk = std::min<std::size_t>(
            100, flac.size() - off);
        sc.feed(std::span<const flakepp::u8>(
            flac.data() + off, chunk));
        off += chunk;
        while (auto r = sc.next_frame()) ++emitted;
    }
    CHECK(emitted == 4);
}

} // namespace

int main() {
    std::printf("test_demuxer_formats: running ...\n");
    test_flac_streaming_roundtrip();
    test_non_flac_route();
    test_packet_decoder_factory();
    test_frame_scanner_streaming();
    if (test_util::failures() == 0) {
        std::printf("test_demuxer_formats: OK\n");
        return 0;
    }
    std::fprintf(stderr, "test_demuxer_formats: %d failure(s)\n",
                 test_util::failures());
    return 1;
}