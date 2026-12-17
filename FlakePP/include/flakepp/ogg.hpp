// Flake++ — ogg.hpp
// Минимальный Ogg-контейнер для FLAC. SPDX-License-Identifier: GPL-3.0-or-later
//
// Формат Ogg-страницы: 27-байтный заголовок + сегмент-таблица + payload.
// FLAC-in-Ogg mapping (RFC 5334):
//   * BOS-страница: "\x7fFLAC" версия 1 число-заголовков(1) + STREAMINFO
//   * далее — обычные FLAC-фреймы, порезанные на страницы (макс. 255*255)
//   * EOS-страница в конце
#pragma once

#include "flakepp/core.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace flakepp::ogg {

// Ogg page wrapper.
struct Page {
    u8  header_type = 0;     // 0x01 continued, 0x02 BOS, 0x04 EOS
    u64 granule = 0;
    u32 serial  = 0;
    u32 seqno   = 0;
    std::vector<u8> body;
};

// CRC-32 (Ogg variant: poly 0x04C11DB7, init 0, no reflect, no xor).
u32 crc32(std::span<const u8> data);

// Сериализация одной страницы.
std::vector<u8> write_page(const Page& p, bool packet_continues = false);

// Обёртка: FLAC-поток → Ogg-контейнер.
// flac_stream — байты от "fLaC" до конца (включая все metadata-блоки и
// аудио-фреймы). Результат — корректный Ogg-файл.
std::vector<u8> wrap_flac(std::span<const u8> flac_stream, u32 serial);
// Deterministic Ogg serial (FNV-1a). Single source of truth.
[[nodiscard]] u32 deterministic_serial(u64 sample_rate, u64 channels,
u64 bits_per_sample, u64 total_frames);

// Разбор Ogg-файла обратно в чистый FLAC-поток. Бросает FormatError
// при повреждении контейнера.
std::vector<u8> unwrap_flac(std::span<const u8> ogg_stream);

// ---------------------------------------------------------------------------
// Chained Ogg FLAC (RFC 5334 + FLAC 1.5.0 semantics).
//
// A chained Ogg file contains multiple logical streams, each a complete
// FLAC stream, distinguished by the 32-bit serial number in the page
// header. The functions below expose chained decoding and a lightweight
// seek-to-end helper that mirrors libFLAC 1.5.0's find_total_samples().
// ---------------------------------------------------------------------------

// Per-link description returned by unwrap_flac_chained().
struct ChainedInfo {
    struct Link {
        u64 byte_offset = 0;    // offset of this link's FLAC stream in the
                                // concatenated output
        u64 byte_length = 0;    // length of this link's FLAC stream
        u64 total_samples = 0;  // total samples in this link (granule)
    };
    std::vector<Link> links;
};

// Decode a (possibly chained) Ogg FLAC byte stream. Returns the
// concatenation of each link's native FLAC bytes (each begins with the
// "fLaC" marker). When `out_info` is non-null it is filled with the
// per-link layout of the returned buffer.
std::vector<u8> unwrap_flac_chained(std::span<const u8> ogg_stream,
                                    ChainedInfo* out_info = nullptr);

// Sum of all links' total samples, computed by walking page headers
// (no frame decoding). Equivalent to libFLAC 1.5.0's
// FLAC__stream_decoder_find_total_samples() on Ogg input.
u64 find_total_samples_ogg(std::span<const u8> ogg_stream);


} // namespace flakepp::ogg