// Flake++ — bytes.hpp
// Header-only little-endian / big-endian byte I/O helpers.
// Available for adoption by metadata / ogg / seektable / wav_reader
// to eliminate their private byte-accessor copies.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include <vector>

namespace flakepp::bytes {

[[nodiscard]] inline u16 rd_le16(const u8* p) noexcept {
    return static_cast<u16>(static_cast<u16>(p[0])
                          | (static_cast<u16>(p[1]) << 8));
}
[[nodiscard]] inline u32 rd_le32(const u8* p) noexcept {
    return static_cast<u32>(p[0])
         | (static_cast<u32>(p[1]) << 8)
         | (static_cast<u32>(p[2]) << 16)
         | (static_cast<u32>(p[3]) << 24);
}
[[nodiscard]] inline u64 rd_le64(const u8* p) noexcept {
    u64 v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
[[nodiscard]] inline u16 rd_be16(const u8* p) noexcept {
    return static_cast<u16>((static_cast<u16>(p[0]) << 8) | p[1]);
}
[[nodiscard]] inline u32 rd_be32(const u8* p) noexcept {
    return (static_cast<u32>(p[0]) << 24)
         | (static_cast<u32>(p[1]) << 16)
         | (static_cast<u32>(p[2]) << 8)
         |  static_cast<u32>(p[3]);
}
[[nodiscard]] inline u64 rd_be64(const u8* p) noexcept {
    u64 v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
    return v;
}

inline void wr_le16(u8* p, u16 v) noexcept {
    p[0] = static_cast<u8>(v & 0xFFu);
    p[1] = static_cast<u8>((v >> 8) & 0xFFu);
}
inline void wr_le32(u8* p, u32 v) noexcept {
    p[0] = static_cast<u8>(v & 0xFFu);
    p[1] = static_cast<u8>((v >> 8) & 0xFFu);
    p[2] = static_cast<u8>((v >> 16) & 0xFFu);
    p[3] = static_cast<u8>((v >> 24) & 0xFFu);
}
// API-EXTENSION: fixed-position BE16 writer; append_be16 is the growable form.
inline void wr_be16(u8* p, u16 v) noexcept {
    p[0] = static_cast<u8>((v >> 8) & 0xFFu);
    p[1] = static_cast<u8>(v & 0xFFu);
}
inline void wr_be32(u8* p, u32 v) noexcept {
    p[0] = static_cast<u8>((v >> 24) & 0xFFu);
    p[1] = static_cast<u8>((v >> 16) & 0xFFu);
    p[2] = static_cast<u8>((v >> 8) & 0xFFu);
    p[3] = static_cast<u8>(v & 0xFFu);
}

// --- vector append helpers (shared by metadata / ogg / seektable) ---
//
// These wrap the fixed-position writers above for the common case of
// building a growable byte buffer. They are the canonical replacements
// for the per-file wr_le*/wr_be* copies that used to live in
// metadata.cpp, ogg.cpp and seektable.cpp.

inline void append_le16(std::vector<u8>& o, u16 v) {
    o.push_back(static_cast<u8>( v        & 0xFFu));
    o.push_back(static_cast<u8>((v >>  8) & 0xFFu));
}
inline void append_le32(std::vector<u8>& o, u32 v) {
    o.push_back(static_cast<u8>( v        & 0xFFu));
    o.push_back(static_cast<u8>((v >>  8) & 0xFFu));
    o.push_back(static_cast<u8>((v >> 16) & 0xFFu));
    o.push_back(static_cast<u8>((v >> 24) & 0xFFu));
}
inline void append_le64(std::vector<u8>& o, u64 v) {
    for (int i = 0; i < 8; ++i) {
        o.push_back(static_cast<u8>((v >> (i * 8)) & 0xFFu));
    }
}
inline void append_be16(std::vector<u8>& o, u16 v) {
    o.push_back(static_cast<u8>((v >>  8) & 0xFFu));
    o.push_back(static_cast<u8>( v        & 0xFFu));
}
inline void append_be32(std::vector<u8>& o, u32 v) {
    o.push_back(static_cast<u8>((v >> 24) & 0xFFu));
    o.push_back(static_cast<u8>((v >> 16) & 0xFFu));
    o.push_back(static_cast<u8>((v >>  8) & 0xFFu));
    o.push_back(static_cast<u8>( v        & 0xFFu));
}
inline void append_be64(std::vector<u8>& o, u64 v) {
    for (int i = 7; i >= 0; --i) {
        o.push_back(static_cast<u8>((v >> (i * 8)) & 0xFFu));
    }
}
// API-EXTENSION: fixed-position LE64 writer; append_le64 is the growable form.
inline void wr_le64(u8* p, u64 v) noexcept {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<u8>((v >> (i * 8)) & 0xFFu);
    }
}
inline void wr_be64(u8* p, u64 v) noexcept {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<u8>((v >> ((7 - i) * 8)) & 0xFFu);
    }
}

} // namespace flakepp::bytes