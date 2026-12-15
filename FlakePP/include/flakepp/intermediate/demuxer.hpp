// Flake++ — intermediate/demuxer.hpp
// Demuxer / PacketDecoder separation, Symphonia-inspired (MPL-2.0
// pattern only — no code copied). See:
//   - Demuxer: opens a container, exposes tracks, yields packets
//   - PacketDecoder: turns packets into AudioBuffer
//
// The older intermediate::decode() (span -> AudioBuffer) stays as
// a one-shot convenience. The new interface adds streaming,
// multi-track, and per-packet timestamps without breaking existing
// callers.
//
// Implementations in demuxer.cpp:
//   - FlacDemuxer: native FLAC / Ogg-FLAC. One frame per packet.
//     Seek uses a lazily built frame index (O(frames) first seek,
//     O(log n) thereafter).
//   - SingleShotDemuxer: adapts the eager formats (ALAC, WavPack,
//     APE, WMA Lossless, TTA, DSD, Shorten, TAK, Bonk) by decoding
//     the entire file at open() and emitting ONE PCM packet.
//     Memory O(file); seek unsupported. For genuinely streaming
//     decode of those formats, a per-format Demuxer is required
//     (tracked as follow-up).
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/io/source.hpp"
#include "flakepp/seek_mode.hpp"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace flakepp::intermediate {

// Codec identifier for TrackInfo. Container-level entries (Alac,
// WavPack, ...) exist so future streaming demuxers can advertise
// the native codec; the current implementations either decode
// eagerly (SingleShotDemuxer -> Codec::PcmI32le) or stream native
// FLAC frames (FlacDemuxer -> Codec::Flac).
enum class Codec : int {
    Unknown = 0,
    Flac,       // raw FLAC frame (starts with 0xFF 0xF8 sync)
    PcmI32le,   // interleaved i32, little-endian
    Alac,
    WavPack,
    Monkey,
    WmaLossless,
    Tta,
    Dsd,
    Shorten,
    Tak,
    Bonk,
};

//   Flac   (stateful FrameScanner, bounded memory)
//   Alac   (MP4 atom walk, per-track)
//   WavPack (block-per-packet)
//   Ape    (all blocks via ApeFrameDecoder; predictor state
//           carried across blocks)
//   Tak    (sync-based split; per-frame decode)
//   Dsf    (fixed-block split; per-block decimation)
//
// Remaining SingleShotDemuxer-only formats (TTA, Shorten,
// Bonk, WMA, DFF) require stateful decoders that carry
// bitstream and predictor state across calls. That refactor
// is tracked but not in this release; those files still decode
// correctly via intermediate::decode() (one-shot, O(file)).


// Per-track static information. Populated by Demuxer::open().
struct TrackInfo {
    u32         id              = 0;
    Codec       codec           = Codec::Unknown;
    int         channels        = 0;
    int         bits_per_sample = 0;
    int         sample_rate     = 0;
    u64         total_frames    = 0;
    u32         channel_mask    = 0;

    std::string language;       // BCP-47, empty = unknown
    std::string title;          // track title, empty = unknown

    // Optional per-format extras. Absent when the format has no
    // analogue. Consumers must use has_value().
    std::optional<int>  encoder_version;
    std::optional<int>  preset;
    std::optional<u64>  last_frame_pos;
    std::optional<u32>  last_frame_size;
    std::optional<std::array<u8, 16>> md5;
    std::vector<u8> extradata;
};

// One coded unit. `data` is codec-specific: FlacDemuxer emits raw
// FLAC frames; SingleShotDemuxer emits i32-LE PCM bytes. The
// matching PacketDecoder knows how to interpret.
struct Packet {
    u32             track_id    = 0;
    u64             pts         = 0;    // presentation timestamp (samples)
    u64             duration    = 0;    // samples
    std::vector<u8> data;
    bool            is_keyframe = false;
    bool            is_last     = false;
};

// Position within a stream. `track_id` disambiguates in multi-track
// containers; existing implementations are single-track (id == 0).
struct StreamTimestamp {
    u32 track_id    = 0;
    u64 samples     = 0;
    int sample_rate = 0;

    [[nodiscard]] double seconds() const noexcept {
        return sample_rate > 0
            ? static_cast<double>(samples)
              / static_cast<double>(sample_rate)
            : 0.0;
    }
};

class Demuxer {
public:
    virtual ~Demuxer() = default;

    // Reads the container header. For FlacDemuxer this is cheap
    // (metadata chain only). For SingleShotDemuxer this decodes
    // the whole file (documented limitation). `src` must be at
    // position 0.
    virtual void open(io::Source& src) = 0;

    // Tracks discovered during open(). At least one entry for any
    // valid container.
    virtual std::span<const TrackInfo> tracks() const = 0;

    // Pull the next coded unit. Returns std::nullopt at EOF.
    // The returned Packet has `is_last = true` on the final data
    // packet; the call after that returns std::nullopt.
    virtual std::optional<Packet> next_packet() = 0;

    // Seek on one track. Accurate may throw FormatError when the
    // codec's granularity (whole frames) cannot represent the
    // target sample; Fast never throws for well-formed input.
    virtual void seek(u32 track_id, u64 sample, SeekMode mode) = 0;

    // False for adapters that only produce a single packet.
    virtual bool can_seek() const noexcept = 0;

    // Current position on the primary track (usually id 0).
    virtual StreamTimestamp current_timestamp() const = 0;

    // Human-readable container name for logs and error messages.
    virtual const char* container_name() const noexcept = 0;
};

class PacketDecoder {
public:
    virtual ~PacketDecoder() = default;

    // Called once with the Demuxer's TrackInfo before decode().
    virtual void configure(const TrackInfo& info) = 0;

    // Decode one packet. Throws FormatError on malformed data.
    virtual encode::AudioBuffer decode(const Packet& pkt) = 0;

    // Clear codec state (predictor history, entropy state). Config
    // is preserved. Called between independent streams.
    virtual void reset() = 0;
};

// Choose a Demuxer for `src`. FLAC / Ogg-FLAC use FlacDemuxer;
// everything else uses SingleShotDemuxer. `hint` is passed to
// intermediate::detect() when magic bytes are inconclusive.
[[nodiscard]] std::unique_ptr<Demuxer> make_demuxer(
    io::Source& src, std::string_view hint = {});

// Choose a PacketDecoder for `codec`. Only Flac and PcmI32le have
// concrete decoders today. Other codec IDs throw FormatError
// until their streaming demuxer lands.
[[nodiscard]] std::unique_ptr<PacketDecoder> make_packet_decoder(
    Codec codec);

} // namespace flakepp::intermediate