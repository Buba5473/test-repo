// Flake++ — pcm_common.hpp
// Unified PCM sample decoder for WAV (LE, unsigned 8-bit) and
// AIFF (BE, signed 8-bit).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include <vector>

namespace flakepp::pcm_common {

// Decode one PCM sample to i32.
//   bits        — container bit width (8, 16 or 24)
//   big_endian  — true for AIFF, false for WAV
//   signed_8bit — true for AIFF, false for WAV (unsigned 8-bit)
[[nodiscard]] inline i32 decode_sample(
    const u8* p, int bits, bool big_endian, bool signed_8bit) noexcept {
    switch (bits) {
        case 8:
            return signed_8bit
                ? static_cast<i32>(static_cast<i8>(p[0]))
                : static_cast<i32>(static_cast<int>(p[0]) - 128);
        case 16: {
            const u16 u = big_endian
                ? static_cast<u16>((static_cast<u16>(p[0]) << 8) | p[1])
                : static_cast<u16>((static_cast<u16>(p[1]) << 8) | p[0]);
            return static_cast<i32>(static_cast<i16>(u));
        }
        case 24: {
            i32 v = big_endian
                ? ((static_cast<i32>(p[0]) << 16)
                 | (static_cast<i32>(p[1]) << 8)
                 |  static_cast<i32>(p[2]))
                : ((static_cast<i32>(p[2]) << 16)
                 | (static_cast<i32>(p[1]) << 8)
                 |  static_cast<i32>(p[0]));
            if (v & 0x00800000) v |= static_cast<i32>(0xFF000000);
            return v;
        }
        case 32: {
            // 32-bit PCM: reinterpret the four bytes as two's-complement.
            // RFC 9639 §9.1.4 uses code 0 for bps>24 (read from STREAMINFO).
            const u32 u = big_endian
                ? ((static_cast<u32>(p[0]) << 24)
                 | (static_cast<u32>(p[1]) << 16)
                 | (static_cast<u32>(p[2]) << 8)
                 |  static_cast<u32>(p[3]))
                : ((static_cast<u32>(p[3]) << 24)
                 | (static_cast<u32>(p[2]) << 16)
                 | (static_cast<u32>(p[1]) << 8)
                 |  static_cast<u32>(p[0]));
            return static_cast<i32>(u);
        }
        default: return 0;
    }
}

// Decode a whole interleaved PCM block into i32 samples.
// Single source of truth for the four identical per-container
// loops previously inlined in wav_reader, aiff_reader,
// caf_reader and encoder.cpp's AU/Wave64 helpers.
[[nodiscard]] inline std::vector<i32> decode_frames(
    std::span<const u8> pcm,
    int channels,
    int container_bits,
    int valid_bits,
    bool big_endian,
    bool signed_8bit,
    std::size_t total_frames) {
    if (channels <= 0 || total_frames == 0) return {};
    const int cb = container_bits / 8;
    if (cb <= 0) return {};
    const std::size_t frame_bytes =
        static_cast<std::size_t>(cb)
      * static_cast<std::size_t>(channels);
    if (pcm.size() < total_frames * frame_bytes) return {};
    const int shift = container_bits - valid_bits;
    std::vector<i32> out(total_frames
                         * static_cast<std::size_t>(channels));
    const u8* p = pcm.data();
    for (std::size_t i = 0; i < total_frames; ++i) {
        for (int c = 0; c < channels; ++c) {
            i32 s = decode_sample(
                p, container_bits, big_endian, signed_8bit);
            if (shift > 0) s >>= shift;
            out[i * static_cast<std::size_t>(channels)
                + static_cast<std::size_t>(c)] = s;
            p += cb;
        }
    }
    return out;
}

// Serialize one i32 sample into `bytes` little-endian bytes
// at `dst`. `bytes` must be in [1, 4]. Canonical replacement
// for the four inline loops that previously duplicated this
// logic (md5.cpp::compute_audio_md5_digest,
// decoder.cpp::DecodedStream::raw_bytes, and the two sites in
// encoder.cpp: verify_flac_native + StreamingEncoder's
// update_md5_decoded). Per-size unrolled writers in wav_writer /
// aiff_writer / caf_writer keep their specialised switch-based
// loops because the hot-path volume makes the difference
// measurable; the size-parameterised writer below is 2-4x
// slower but eliminates seven lines of duplication at every
// call site that only writes a handful of samples per call.
inline void pack_i32_le(u8* dst, i32 value, int bytes) noexcept {
    const u32 u = static_cast<u32>(value);
    for (int b = 0; b < bytes; ++b) {
        dst[b] = static_cast<u8>((u >> (b * 8)) & 0xFFu);
    }
}

} // namespace flakepp::pcm_common
