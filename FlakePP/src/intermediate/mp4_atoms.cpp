// Flake++ — src/intermediate/mp4_atoms.cpp
// MP4 atom walker + stbl helpers. Extracted from alac.cpp.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/mp4_atoms.hpp"

#include "flakepp/bytes.hpp"

#include <cstring>

namespace flakepp::intermediate::mp4 {

using flakepp::bytes::rd_be16;
using flakepp::bytes::rd_be32;
using flakepp::bytes::rd_be64;

bool read_atom(std::span<const u8> data, std::size_t off, Atom& out) {
    if (off + 8 > data.size()) return false;
    u64 size = rd_be32(data.data() + off);
    const u32 type = rd_be32(data.data() + off + 4);
    std::size_t header = 8;
    if (size == 1) {
        if (off + 16 > data.size()) return false;
        size = rd_be64(data.data() + off + 8);
        header = 16;
    } else if (size == 0) {
        size = data.size() - off;
    }
    if (size < header || off + size > data.size()) return false;
    out.type    = type;
    out.size    = static_cast<std::size_t>(size);
    out.header  = off;
    out.payload = off + header;
    out.body    = static_cast<std::size_t>(size) - header;
    return true;
}

bool find_child(std::span<const u8> data, std::size_t parent_off,
                std::size_t parent_body, u32 want, Atom& out) {
    std::size_t off = parent_off;
    const std::size_t end = parent_off + parent_body;
    while (off + 8 <= end) {
        Atom a;
        if (!read_atom(data, off, a)) return false;
        if (a.type == want) { out = a; return true; }
        off += a.size;
    }
    return false;
}

bool find_path(std::span<const u8> data, std::size_t start,
               std::size_t len, std::span<const u32> path, Atom& out) {
    Atom cur;
    cur.payload = start;
    cur.body = len;
    for (u32 want : path) {
        Atom found;
        if (!find_child(data, cur.payload, cur.body, want, found)) {
            return false;
        }
        cur = found;
    }
    out = cur;
    return true;
}

void parse_stsd(std::span<const u8> data, const Atom& stsd,
                std::span<const u8>* alac_cookie_out) {
    if (alac_cookie_out) *alac_cookie_out = {};
    if (stsd.body < 8) return;
    const u8* p = data.data() + stsd.payload;
    const u32 n = rd_be32(p + 4);
    std::size_t off = stsd.payload + 8;
    for (u32 e = 0; e < n && off < stsd.payload + stsd.body; ++e) {
        Atom entry;
        if (!read_atom(data, off, entry)) return;
        // QuickTime sound sample description: v0 has 28 bytes before
        // child atoms; v1 adds 16, v2 adds 32.
        std::size_t extra = 0;
        if (entry.body >= 10) {
            const u16 ver = rd_be16(data.data() + entry.payload + 8);
            if (ver == 1) extra = 16;
            else if (ver == 2) extra = 32;
        }
        std::size_t inner = off + 8 + 28 + extra;
        const std::size_t inner_end = off + entry.size;
        while (inner + 8 <= inner_end) {
            Atom sub;
            if (!read_atom(data, inner, sub)) break;
            if (sub.type == kAlac) {
                if (alac_cookie_out) {
                    *alac_cookie_out = data.subspan(sub.payload,
                                                     sub.body);
                }
                return;
            }
            inner += sub.size;
        }
        off += entry.size;
    }
}

void parse_stsz(std::span<const u8> data, const Atom& stsz,
                std::vector<u32>& sample_sizes) {
    sample_sizes.clear();
    if (stsz.body < 12) return;
    const u8* p = data.data() + stsz.payload;
    const u32 default_size = rd_be32(p + 4);
    const u32 n            = rd_be32(p + 8);
    if (default_size != 0) {
        if (n > (1u << 24)) return; // bound allocation
        sample_sizes.assign(n, default_size);
        return;
    }
    if (stsz.body < 12u + std::size_t(n) * 4u) return;
    sample_sizes.resize(n);
    for (u32 i = 0; i < n; ++i) {
        sample_sizes[i] = rd_be32(p + 12 + i * 4);
    }
}

void parse_stco(std::span<const u8> data, const Atom& stco,
                std::vector<u64>& chunk_offsets) {
    chunk_offsets.clear();
    if (stco.body < 8) return;
    const u8* p = data.data() + stco.payload;
    const u32 n = rd_be32(p + 4);
    if (stco.body < 8u + std::size_t(n) * 4u) return;
    chunk_offsets.resize(n);
    for (u32 i = 0; i < n; ++i) {
        chunk_offsets[i] = rd_be32(p + 8 + i * 4);
    }
}

void parse_co64(std::span<const u8> data, const Atom& co64,
                std::vector<u64>& chunk_offsets) {
    chunk_offsets.clear();
    if (co64.body < 8) return;
    const u8* p = data.data() + co64.payload;
    const u32 n = rd_be32(p + 4);
    if (co64.body < 8u + std::size_t(n) * 8u) return;
    chunk_offsets.resize(n);
    for (u32 i = 0; i < n; ++i) {
        chunk_offsets[i] = rd_be64(p + 8 + i * 8);
    }
}

void parse_stsc(std::span<const u8> data, const Atom& stsc,
                std::vector<u32>& first_chunk,
                std::vector<u32>& samples_per_chunk) {
    first_chunk.clear();
    samples_per_chunk.clear();
    if (stsc.body < 8) return;
    const u8* p = data.data() + stsc.payload;
    const u32 n = rd_be32(p + 4);
    if (stsc.body < 8u + std::size_t(n) * 12u) return;
    first_chunk.resize(n);
    samples_per_chunk.resize(n);
    for (u32 i = 0; i < n; ++i) {
        first_chunk[i]        = rd_be32(p + 8 + i * 12);
        samples_per_chunk[i]  = rd_be32(p + 8 + i * 12 + 4);
    }
}

std::vector<std::pair<std::size_t, std::size_t>>
enumerate_samples(const std::vector<u64>& chunk_offsets,
                   const std::vector<u32>& sample_sizes,
                   const std::vector<u32>& stsc_first_chunk,
                   const std::vector<u32>& stsc_samples_per_chunk) {
    std::vector<std::pair<std::size_t, std::size_t>> out;
    if (chunk_offsets.empty() || sample_sizes.empty()
        || stsc_first_chunk.empty()) return out;
    std::size_t sample_idx = 0;
    for (std::size_t ci = 0; ci < chunk_offsets.size(); ++ci) {
        u32 spc = 0;
        for (std::size_t si = 0; si < stsc_first_chunk.size(); ++si) {
            if (u32(ci + 1) >= stsc_first_chunk[si]) {
                spc = stsc_samples_per_chunk[si];
            } else {
                break;
            }
        }
        if (chunk_offsets[ci] >
static_cast<u64>(std::numeric_limits<std::size_t>::max()))
throw FormatError("mp4: chunk offset exceeds address space");
std::size_t off = static_cast<std::size_t>(chunk_offsets[ci]);
        for (u32 s = 0; s < spc && sample_idx < sample_sizes.size(); ++s) {
            const std::size_t sz =
                static_cast<std::size_t>(sample_sizes[sample_idx]);
            out.emplace_back(off, sz);
            off += sz;
            ++sample_idx;
        }
    }
    return out;
}

std::string read_handler_type(std::span<const u8> data, const Atom& hdlr) {
    if (hdlr.body < 12) return {};
    const u8* p = data.data() + hdlr.payload;
    // hdlr: version(1)+flags(3)+predefined(4)+handler(4)+reserved(12)+name
    // handler type is at offset 8..12.
    char t[5] = {};
    std::memcpy(t, p + 8, 4);
    return std::string(t, 4);
}

bool parse_mdhd(std::span<const u8> data, const Atom& mdhd,
                MdhdInfo& out) {
    if (mdhd.body < 20) return false;
    const u8* p = data.data() + mdhd.payload;
    if (p[0] == 0) {
        out.timescale = rd_be32(p + 12);
        out.duration  = rd_be32(p + 16);
        return true;
    }
    if (p[0] == 1 && mdhd.body >= 32) {
        out.timescale = rd_be32(p + 20);
        out.duration  = rd_be64(p + 24);
        return true;
    }
    return false;
}
} // namespace flakepp::intermediate::mp4