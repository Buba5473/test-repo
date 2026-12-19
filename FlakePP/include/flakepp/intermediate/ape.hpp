// Flake++ — intermediate/ape.hpp
// Native Monkey's Audio decoder (versions 3.98 / 3.99, "modern" header).
//
// Scope of this release:
//   * APE >= 3980 (the "modern" header that starts with 'MAC ')
//   * Compression levels 1000..5000 (Fast .. Insane)
//   * 8/16/24-bit integer samples
//   * Mono and stereo (including the M/S decorrelation used by APE)
//   * Range coder + adaptive predictor of the modern APE
//
// Not supported (raise FormatError with a precise message):
//   * APE < 3980 (legacy header, obsolete; no real-world files)
//   * Multichannel / 32-bit / DSD (APE does not define them)
//
// Reference: the APE decoder in FFmpeg (GPL-2.0-or-later) is the
// de-facto specification; the APE bitstream was never formally
// published. This implementation is written from scratch using only
// the publicly documented structures (header layout, range-coder
// state machine, predictor adaptation rules).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"

#include <array>
#include <optional>
#include <span>

namespace flakepp::intermediate::ape {

[[nodiscard]] encode::AudioBuffer decode(std::span<const u8> data);

// Header-only probe: fills channels / bits_per_sample /
// sample_rate / total_frames; leaves samples empty.
// Falls back to full decode for formats whose header requires
// walking complex containers (ALAC, WMA, DSD).
[[nodiscard]] encode::AudioBuffer probe(std::span<const u8> data);
// Frame layout from the modern header (shared by decode/probe/demuxer).
struct FrameLayout {
u32 audio_start = 0;
u32 blocks_per_frame = 0;
u32 final_frame_blocks = 0;
// Number of APE frames (blocks) — NOT PCM samples.
u32 total_frames = 0;
// PCM sample count: (total_frames-1)*blocks_per_frame + final_frame_blocks.
u32 total_pcm_frames = 0;
u16 compression = 0;
};
[[nodiscard]] FrameLayout frame_layout(std::span<const u8> data);

// APEv2 tag access (ported from MAC_SDK, BSD-3-Clause).
// These wrappers keep the tag namespace private so callers
// do not need to know about ape_tag::Item internals.
struct TagEntry {
    std::string key;
    std::string value;   // UTF-8 text; binary items skipped
};

[[nodiscard]] std::vector<TagEntry> read_tags(std::span<const u8> data);

// Replace the APEv2 tag at the end of `data` with the given
// key/value pairs. The old tag (if any) is stripped; a new
// one is appended. Returns the resulting file bytes.
// Public APEv2 tag writer. Exercised by `meta --action set|remove` on
// APE inputs; also a stable public API for external taggers.
[[nodiscard]] std::vector<u8> write_tags(
    std::span<const u8> data,
    std::span<const TagEntry> tags);

// Extended verification / range-decode API.
// Inspired by OMBS-IO/ape-decoder and OxideAV/oxideav-ape.
struct VerifyResult {
    bool blocks_ok = true;
    u32  blocks_verified = 0;
    u32  blocks_failed   = 0;
    u64  total_frames    = 0;
    std::optional<std::array<u8, 16>> computed_md5;
};

// Structural check: verifies block boundaries and sizes
// without decoding PCM. O(block_count) — seconds even for
// multi-GB files. Returns blocks_ok=false on the first
// inconsistency.
[[nodiscard]] VerifyResult verify_structure(std::span<const u8> data);

// Full decode + PCM MD5. Returns the computed digest for
// caller comparison (APE never stores PCM MD5 in-header,
// so there is nothing to compare against without an
// external reference). Peak memory O(total_frames).
[[nodiscard]] VerifyResult compute_md5(std::span<const u8> data);

// Decode only [start, start+count) frames. Currently
// implemented as full decode + slice (memory O(total)); a
// streaming variant is planned. count == 0 means "to end".
// API-EXTENSION: range decode; not called by the CLI today.
[[nodiscard]] encode::AudioBuffer decode_range(
    std::span<const u8> data, u64 start, u64 count);


// Stateful APE frame decoder: one APE audio block per call.
// Per-channel CascadeFilter state carries across blocks (matches
// the reference stream contract: predictor history is continuous).
//
// LIMITATION: block boundary is determined by range-coder EOF,
// не по frame header. Для точного frame_samples используйте
// decode_range() из ape.cpp (one-shot).
class ApeFrameDecoder {
public:
    ApeFrameDecoder();
    ~ApeFrameDecoder();
    ApeFrameDecoder(const ApeFrameDecoder&) = delete;
    ApeFrameDecoder& operator=(const ApeFrameDecoder&) = delete;

    void configure(int channels, int bits_per_sample, int sample_rate,
                   int compression_level);
    encode::AudioBuffer decode_block(std::span<const u8> block);
    // Decode one block with an explicit sample count. Use when the
    // demuxer knows the exact frame length (from the APE header);
    // otherwise the range coder EOF terminates the block.
    encode::AudioBuffer decode_block(std::span<const u8> block,
                                      u32 expected_samples);

    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace flakepp::intermediate::ape