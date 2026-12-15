// Flake++ — intermediate/decoder.hpp
// Lossless input-format decoders (ALAC, WavPack, Monkey's, WMA Lossless).
//
// ALAC, WavPack and Monkey's Audio are implemented in this
// release; ALAC is cross-checked against ffmpeg in
// tests/test_intermediate.cpp. WMA Lossless uses the native
// decoder (src/intermediate/wma_lossless.cpp).
//
// The main idea is WaxFlow's: a single decode path over a unified
// buffer that returns AudioBuffer, so callers of encode::read_pcm()
// get the same shape they'd get from a WAV.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"

#include <array>
#include <optional>
#include <filesystem>
#include <span>

namespace flakepp::intermediate {

// Lossless input formats decoded natively (WaxFlow-inspired
// unified AudioBuffer contract).
enum class Format {
    Unknown = 0,
    Alac,       // MP4/M4A/M4B with Apple Lossless
    WavPack,    // .wv
    Monkey,     // .ape
    WmaLossless, // .wma (ASF with WMA Lossless stream)
    Tta,        // .tta
    Dsd,        // .dsf / .dff

    Shorten,    // .shn
    Tak,        // .tak
    Bonk,       // .bonk
};

// Capability flags for a decoder format. Modelled on
// SFBAudioEngine's SFBAudioDecodingPropertiesKey: lets
// callers query supported operations before attempting
// them, instead of discovering at runtime that a streaming
// decoder cannot seek or that a probe decodes the whole
// file.
struct FormatCapabilities {
    enum class OutputKind { Pcm, Dsd };
    OutputKind output            = OutputKind::Pcm;
    // for future containers with upfront indexes (MP4 with
    // moov before mdat, ASF with full index). Consumers must
    // check this before calling seek() on a streaming wrapper.
    bool       supports_seek     = false;
    bool       supports_streaming = false;
    bool       probe_is_header_only = false;
};

[[nodiscard]] FormatCapabilities capabilities(Format f) noexcept;

// Extended decoder properties. Superset of the fields
// returned by probe(), with optional per-format extras
// (encoder version, MD5, last-frame position). Kept
// separate from AudioBuffer so evolving it does not break
// callers.
struct DecoderProperties {
    int  channels        = 0;
    int  bits_per_sample = 0;
    int  sample_rate     = 0;
    u64  total_frames    = 0;
    u32  channel_mask    = 0;
    std::optional<int>               encoder_version;
    std::optional<int>               preset;
    std::optional<u64>               last_frame_pos;
    std::optional<u32>               last_frame_size;
    std::optional<std::array<u8, 16>> md5;
};

[[nodiscard]] DecoderProperties probe_extended(
    Format f, std::span<const u8> data);

// Sniff magic bytes. Does NOT need a full file; 12 bytes are enough.
[[nodiscard]] Format detect(std::span<const u8> head) noexcept;

// Probe-with-hint overload. Magic-byte detection runs first;
// `hint` (typically the file extension without the leading
// dot) is only consulted when magic detection returns
// Format::Unknown. This lets a caller disambiguate formats
// with weak magic signatures without weakening magic-first
// detection. Symphonia-inspired Probe::with_hint() pattern.
[[nodiscard]] Format detect(std::span<const u8> head,
                             std::string_view hint) noexcept;

// Human-readable format name (for logs and errors).
[[nodiscard]] const char* name(Format f) noexcept;

// True iff a native decoder is compiled in for `f`.
[[nodiscard]] bool available(Format f) noexcept;

// Single struct describing a format's decoder. One entry per
// Format, populated statically in src/intermediate/registry.cpp.
// Replaces the previous switch-based dispatch in decode()/probe()
// and the ad-hoc availability checks scattered across the tree.
// Pattern adapted from XLD's XLDDecoder.h.
struct DecoderPlugin {
    Format              format;
    const char*         name;
    FormatCapabilities  caps;
    bool (*available)() noexcept;
    encode::AudioBuffer (*probe)(std::span<const u8>);
    encode::AudioBuffer (*decode)(std::span<const u8>);
};

// Lookup the plugin for `f`, or nullptr for Format::Unknown.
// The returned pointer is valid for the lifetime of the process.
[[nodiscard]] const DecoderPlugin* find_plugin(Format f) noexcept;

// Decode an in-memory file. Throws FormatError with a precise
// message for stubbed or unsupported inputs.
[[nodiscard]] encode::AudioBuffer decode(std::span<const u8> data);

// Probe: header-only for APE / TTA / WavPack / Shorten /
// TAK / Bonk (fast); falls back to full decode for ALAC /
// WMA / DSD. Returned AudioBuffer has samples empty and
// metadata fields filled.
[[nodiscard]] encode::AudioBuffer probe(std::span<const u8> data);

// Convenience: read a file, sniff, decode. Throws IoError on
// read failure and FormatError on unsupported/malformed input.
[[nodiscard]] encode::AudioBuffer decode_file(
    const std::filesystem::path& path);

// Header-only probe from a file path. Reads ~256 KiB for APE /
// TTA / WavPack / DSD / Shorten / TAK / Bonk; falls back to
// full read for ALAC / WMA (their atom/object walks need
// whole-file access).
[[nodiscard]] encode::AudioBuffer probe_file(
    const std::filesystem::path& path);

// Demuxer / decoder separation (Symphonia pattern).
// Implemented in flakepp/intermediate/demuxer.hpp:
//   - Demuxer: open / tracks / next_packet / seek /
//              can_seek / current_timestamp
//   - PacketDecoder: configure / decode / reset
// FlacDemuxer is the reference streaming implementation;
// SingleShotDemuxer adapts the eager formats (ALAC,
// WavPack, APE, WMA, TTA, DSD, Shorten, TAK, Bonk) to the
// same interface at O(file) memory cost.

} // namespace flakepp::intermediate