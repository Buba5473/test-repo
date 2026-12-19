// Flake++ — intermediate/mp4_atoms.hpp
// Minimal MP4 atom walker + stbl helpers, extracted from alac.cpp so
// both the one-shot ALAC decoder and the streaming Mp4Demuxer can
// share a single implementation.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <array>
#include <span>
#include <string>
#include <vector>

namespace flakepp::intermediate::mp4 {

// One MP4 atom (big-endian size + 4-char type). payload = offset
// of the atom's body within the source buffer; body = body length.
struct Atom {
    u32         type    = 0;
    // 64-bit atoms (size==1 escape) exist; a u32 field truncated them.
    std::size_t         size    = 0;
    std::size_t header  = 0;    // offset of the atom header
    std::size_t payload = 0;    // offset of the body
    std::size_t body    = 0;    // body length
};

// Atom type constants for the boxes we care about.
inline constexpr u32 kFtyp = 0x66747970u;   // 'ftyp'
inline constexpr u32 kMoov = 0x6D6F6F76u;   // 'moov'
inline constexpr u32 kMdat = 0x6D646174u;   // 'mdat'
inline constexpr u32 kTrak = 0x7472616Bu;   // 'trak'
inline constexpr u32 kMdia = 0x6D646961u;   // 'mdia'
inline constexpr u32 kMinf = 0x6D696E66u;   // 'minf'
inline constexpr u32 kStbl = 0x7374626Cu;   // 'stbl'
inline constexpr u32 kStsd = 0x73747364u;   // 'stsd'
inline constexpr u32 kStsz = 0x7374737Au;   // 'stsz'
inline constexpr u32 kStco = 0x7374636Fu;   // 'stco'
inline constexpr u32 kCo64 = 0x636F3634u;   // 'co64'
inline constexpr u32 kStsc = 0x73747363u;   // 'stsc'
inline constexpr u32 kHdlr = 0x68646C72u;   // 'hdlr'
inline constexpr u32 kMdhd = 0x6D646864u;   // 'mdhd'
inline constexpr u32 kAlac = 0x616C6163u;   // 'alac'

// Read one atom at `off`. Returns false on truncation.
[[nodiscard]] bool read_atom(std::span<const u8> data,
                              std::size_t off, Atom& out);

// Iterate direct children of the atom whose payload starts at
// [parent_off, parent_off + parent_body). Returns the first child
// whose type matches `want`.
[[nodiscard]] bool find_child(std::span<const u8> data,
                              std::size_t parent_off,
                              std::size_t parent_body,
                              u32 want, Atom& out);

// Navigate a chain of atom types (e.g. trak/mdia/minf/stbl).
[[nodiscard]] bool find_path(std::span<const u8> data,
                             std::size_t start, std::size_t len,
                             std::span<const u32> path, Atom& out);

// Iterate every direct child of [parent_off, parent_off + parent_body)
// with type == want, calling `fn` for each.
template <typename Fn>
void for_each_child(std::span<const u8> data,
                     std::size_t parent_off,
                     std::size_t parent_body,
                     u32 want, Fn&& fn) {
    std::size_t off = parent_off;
    const std::size_t end = parent_off + parent_body;
    while (off + 8 <= end) {
        Atom a;
        if (!read_atom(data, off, a)) return;
        if (a.type == want) fn(a);
        off += a.size;
    }
}

// --- stbl helpers ---
// Each fills the corresponding struct member; returns silently on
// truncation (best-effort, matching ALAC decoder tolerance).

void parse_stsd(std::span<const u8> data, const Atom& stsd,
                std::span<const u8>* alac_cookie_out);

void parse_stsz(std::span<const u8> data, const Atom& stsz,
                std::vector<u32>& sample_sizes);

void parse_stco(std::span<const u8> data, const Atom& stco,
                std::vector<u64>& chunk_offsets);

void parse_co64(std::span<const u8> data, const Atom& co64,
                std::vector<u64>& chunk_offsets);

void parse_stsc(std::span<const u8> data, const Atom& stsc,
                std::vector<u32>& first_chunk,
                std::vector<u32>& samples_per_chunk);

// Combine stco/co64 + stsz + stsc into (offset, length) pairs,
// one per MP4 sample.
[[nodiscard]] std::vector<std::pair<std::size_t, std::size_t>>
enumerate_samples(const std::vector<u64>& chunk_offsets,
                   const std::vector<u32>& sample_sizes,
                   const std::vector<u32>& stsc_first_chunk,
                   const std::vector<u32>& stsc_samples_per_chunk);

// Read the 4-character handler type from an 'hdlr' box. Returns
// empty string on truncation. Handler 'soun' means audio track.
struct MdhdInfo {
    u32 timescale = 0;
    u64 duration  = 0;
};
[[nodiscard]] bool parse_mdhd(std::span<const u8> data,
                              const Atom& mdhd,
                              MdhdInfo& out);

[[nodiscard]] std::string read_handler_type(std::span<const u8> data,
                                             const Atom& hdlr);

} // namespace flakepp::intermediate::mp4