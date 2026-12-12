// Flake++ — wave_metadata.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/metadata/wave_metadata.hpp"
#include "flakepp/metadata.hpp"

#include <cstring>

namespace flakepp::metadata::wave_preserve {

namespace {
constexpr char kMagic[12] = {
    'F','l','a','k','e','P','P','\0','W','A','V','E'};
}

std::vector<u8> serialize(const Chunks& c) {
    std::vector<u8> p;
    p.reserve(20 + c.head.size() + c.tail.size());
    p.insert(p.end(), kMagic, kMagic + 12);
    const u32 hl = static_cast<u32>(c.head.size());
    const u32 tl = static_cast<u32>(c.tail.size());
    for (int i = 3; i >= 0; --i)
        p.push_back(static_cast<u8>((hl >> (i * 8)) & 0xFFu));
    for (int i = 3; i >= 0; --i)
        p.push_back(static_cast<u8>((tl >> (i * 8)) & 0xFFu));
    p.insert(p.end(), c.head.begin(), c.head.end());
    p.insert(p.end(), c.tail.begin(), c.tail.end());
    return p;
}

bool deserialize(std::span<const u8> payload, Chunks& out) {
    if (payload.size() < 20) return false;
    if (std::memcmp(payload.data(), kMagic, 12) != 0) return false;
    const u32 hl = (static_cast<u32>(payload[12]) << 24)
                 | (static_cast<u32>(payload[13]) << 16)
                 | (static_cast<u32>(payload[14]) <<  8)
                 |  static_cast<u32>(payload[15]);
    const u32 tl = (static_cast<u32>(payload[16]) << 24)
                 | (static_cast<u32>(payload[17]) << 16)
                 | (static_cast<u32>(payload[18]) <<  8)
                 |  static_cast<u32>(payload[19]);
    if (20u + hl + tl > payload.size()) return false;
    out.head.assign(payload.begin() + 20,
                    payload.begin() + 20
                        + static_cast<std::ptrdiff_t>(hl));
    out.tail.assign(payload.begin() + 20
                        + static_cast<std::ptrdiff_t>(hl),
                    payload.begin() + 20
                        + static_cast<std::ptrdiff_t>(hl + tl));
    return true;
}

bool extract_from_flac(std::span<const u8> flac, Chunks& out) {
    if (flac.size() < 8) return false;
    if (std::memcmp(flac.data(), "fLaC", 4) != 0) return false;
    std::size_t pos = 4;
    while (auto h = read_block_header(flac, pos)) {
        if (h->type == 2 && h->length >= 20) {
            const auto body = flac.subspan(h->header_offset + 4, h->length);
            if (deserialize(body, out)) return true;
        }
        if (h->is_last) break;
    }
    return false;
}

} // namespace flakepp::metadata::wave_preserve
