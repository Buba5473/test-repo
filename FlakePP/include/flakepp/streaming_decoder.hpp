// Flake++ — streaming_decoder.hpp
// Streaming FLAC decoder with sample-accurate seek.
//
// Architecture adapted from yuroyami/AudioKodec: probe() reads only
// the header and builds an index; open() creates a block-pulling
// decoder; seek() is sample-accurate; nextFrame() returns one block.
//
// FLAC files without loading them into memory.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/seek_mode.hpp"

#include <array>
#include <filesystem>
#include <span>

namespace flakepp::decode {

struct ProbeInfo {
    int channels = 0;
    int bits_per_sample = 0;
    int sample_rate = 0;
    u64 total_samples = 0;
    std::size_t audio_start = 0;
    std::array<u8, 16> stored_md5{};
    bool has_md5 = false;
};
// concept of "where are we" from the seek interface. Symphonia's
// Timestamp / SeekMode distinction: callers can query position
// without performing a seek, and future SeekMode variants can
// trade precision for speed.
struct Timestamp {
    u32 track_id    = 0;
    u64 samples     = 0;
    int sample_rate = 0;

    [[nodiscard]] double seconds() const noexcept {
        return (sample_rate > 0)
            ? static_cast<double>(samples)
              / static_cast<double>(sample_rate)
            : 0.0;
    }
};


[[nodiscard]] ProbeInfo probe(std::span<const u8> native_flac);

class StreamingDecoder {
public:
    struct DamageItem {
        flakepp::u64 sample_position = 0;
        flakepp::u64 sample_size     = 0;
    };
    using DamageCallback =
        std::function<void(const DamageItem&)>;
    enum class DamagePolicy { Fail, Silence, Skip };

    struct DecodeStats {
        flakepp::u64 stream_samples  = 0;
        flakepp::u64 read_samples    = 0;
        flakepp::u64 damaged_samples = 0;
        flakepp::u32 skipped_frames = 0;
        flakepp::u32 total_frames   = 0;
        bool md5_verified = false;
        bool md5_matches  = false;
        // Trailing zero samples dropped because they exceeded
        // STREAMINFO.total_samples (see decode_stream).
        std::size_t truncated_samples = 0;
        // Frames that could not be decoded.
        std::size_t damaged_frames = 0;
        // Sample position of the first damaged frame (0 if none).
        flakepp::u64 first_error_offset = 0;
    };

    // Damage policy for corrupt frames. `verify --details` selects Skip;
// the default is Silence (zero-fill and continue).
void set_damage_policy(DamagePolicy p);
    // Damage notification hook; used by `verify --details` to report offsets.
void set_damage_callback(DamageCallback cb);
    void enable_md5_check(bool on = true);
    DecodeStats stats() const;
    flakepp::u32 last_frame_bits() const;
    // True if the most recent seek() could not be satisfied
    // (no SEEKTABLE, index empty, or damaged stream). Modelled
    // on SFBAudioEngine: callers must not continue decoding
    // from a position they could not seek to.
    [[nodiscard]] bool seek_failed() const noexcept;
    void clear_seek_error() noexcept;
    StreamingDecoder(std::span<const u8> native_flac,
                     std::size_t max_allocation_bytes = 0);
    ~StreamingDecoder();

    StreamingDecoder(const StreamingDecoder&) = delete;
    StreamingDecoder& operator=(const StreamingDecoder&) = delete;

    [[nodiscard]] const ProbeInfo& info() const noexcept { return info_; }

    // seek() is frame-aligned (floor): it lands on the frame boundary
// at or before the target. Use seek(target, SeekMode::Accurate) to
// detect intra-frame targets via seek_failed(); RegionDecoder skips
// the remainder for sample-accurate output.
    void seek(u64 target_sample);
    // SeekMode overload (Symphonia-inspired).
    //   Fast     — frame-aligned (same as the plain seek).
    //   Accurate — Fast + verify currentSample() == target;
    //              if target falls inside a frame, seek_failed()
    //              is set to true (position stays at floor).
    void seek(u64 target_sample, SeekMode mode);
    [[nodiscard]] Frame nextFrame();

    [[nodiscard]] u64 currentSample() const noexcept { return current_sample_; }
    [[nodiscard]] Timestamp current_timestamp() const noexcept {
        Timestamp t;
        t.samples     = current_sample_;
        t.sample_rate = info_.sample_rate;
        return t;
    }

    [[nodiscard]] bool eof() const noexcept { return eof_; }

    void set_max_allocation_bytes(std::size_t bytes) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    ProbeInfo info_;
    u64 current_sample_ = 0;
    bool eof_ = false;
};

} // namespace flakepp::decode