// Flake++ — ape_tag.cpp
// APEv2 tag parser + serializer.
// Ported from MAC_SDK (BSD-3-Clause, Matthew T. Ashland). See NOTICE.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/ape_tag.hpp"
#include "flakepp/bytes.hpp"

#include <algorithm>
#include <cstring>

namespace flakepp::intermediate::ape_tag {

namespace {

constexpr char kMagic[8] = {'A','P','E','T','A','G','E','X'};
constexpr std::size_t kHeaderSize = 32;
constexpr std::size_t kFooterSize = 32;
constexpr u32 kFlagHasHeader = 0x80000000u;
constexpr u32 kFlagIsHeader  = 0x20000000u;
constexpr u32 kTypeMask      = 0x00000006u;
constexpr u32 kTypeShift     = 1;
constexpr u32 kMaxSize       = 16u * 1024u * 1024u;  // 16 MiB, per SDK
constexpr u32 kMaxItems      = 1024u;

// Byte I/O delegated to flakepp::bytes (single source of truth).
u32 rd_u32(const u8* p) noexcept {
    return flakepp::bytes::rd_le32(p);
}

} // namespace

std::string Item::text() const {
    return std::string(value.begin(), value.end());
}

std::optional<std::string> Tag::get_text(std::string_view key) const {
    for (const auto& it : items) {
        if (it.type == Item::Type::Text && it.key == key) {
            return it.text();
        }
    }
    return std::nullopt;
}

void Tag::set_text(std::string key, std::string value) {
    for (auto& it : items) {
        if (it.key == key) {
            it.type = Item::Type::Text;
            it.value.assign(value.begin(), value.end());
            return;
        }
    }
    Item it;
    it.key = std::move(key);
    it.value.assign(value.begin(), value.end());
    it.type = Item::Type::Text;
    items.push_back(std::move(it));
}

std::optional<Location> locate(std::span<const u8> data) {
    if (data.size() < kFooterSize) return std::nullopt;
    const std::size_t footer_off = data.size() - kFooterSize;
    if (std::memcmp(data.data() + footer_off, kMagic, 8) != 0) {
        return std::nullopt;
    }
    const u32 size = rd_u32(data.data() + footer_off + 12);
    if (size < kFooterSize || size > kMaxSize) return std::nullopt;
    if (size > data.size()) return std::nullopt;

    const u32 flags = rd_u32(data.data() + footer_off + 20);
    Location loc;
    loc.end = data.size();
    loc.size = size;
    loc.has_footer = true;
    // Items start = footer_off + footer_size - size.
    const u64 items_start = static_cast<u64>(data.size()) - size;
    loc.start = items_start;
    loc.has_header = (flags & kFlagHasHeader) != 0;
    // Sanity: if header claimed, verify magic. If not found, be lenient.
    if (loc.has_header) {
        if (items_start < kHeaderSize) {
            loc.has_header = false;
        } else if (std::memcmp(data.data() + items_start - kHeaderSize,
                                kMagic, 8) != 0) {
            loc.has_header = false;
        }
    }
    return loc;
}

std::optional<Tag> parse(std::span<const u8> data) {
    const auto loc = locate(data);
    if (!loc) return std::nullopt;

    Tag tag;
    const std::size_t footer_off = data.size() - kFooterSize;
    tag.version = rd_u32(data.data() + footer_off + 8);
    tag.flags   = rd_u32(data.data() + footer_off + 20) & ~kFlagIsHeader;
    const u32 count = rd_u32(data.data() + footer_off + 16);
    if (count > kMaxItems) return std::nullopt;

    std::size_t pos = static_cast<std::size_t>(loc->start);
    for (u32 i = 0; i < count; ++i) {
        if (pos + 8 > footer_off) break;
        const u32 vlen = rd_u32(data.data() + pos);
        const u32 iflags = rd_u32(data.data() + pos + 4);
        pos += 8;

        const std::size_t key_start = pos;
        while (pos < footer_off && data[pos] != 0) ++pos;
        if (pos >= footer_off) break;
        const std::size_t key_len = pos - key_start;
        ++pos;  // skip null terminator

        if (pos + vlen > footer_off) break;

        Item it;
        it.key.assign(reinterpret_cast<const char*>(
                          data.data() + key_start), key_len);
        it.flags = iflags;
        it.type = static_cast<Item::Type>(
            (iflags & kTypeMask) >> kTypeShift);
        it.value.assign(data.begin() + static_cast<std::ptrdiff_t>(pos),
                        data.begin() + static_cast<std::ptrdiff_t>(pos + vlen));
        pos += vlen;

        tag.items.push_back(std::move(it));
    }
    return tag;
}

std::vector<u8> serialize(const Tag& tag) {
    // Build the items region first.
    std::vector<u8> items;
    for (const auto& it : tag.items) {
        bytes::append_le32(items, static_cast<u32>(it.value.size()));
        u32 iflags = it.flags;
        iflags &= ~kTypeMask;
        iflags |= (static_cast<u32>(it.type) << kTypeShift) & kTypeMask;
        bytes::append_le32(items, iflags);
        items.insert(items.end(), it.key.begin(), it.key.end());
        items.push_back(0);
        items.insert(items.end(), it.value.begin(), it.value.end());
    }

    const u32 count = static_cast<u32>(tag.items.size());
    // Per spec: size covers items + footer (not the header).
    const u32 size = static_cast<u32>(items.size()) + static_cast<u32>(kFooterSize);

    std::vector<u8> out;
    out.reserve(kHeaderSize + items.size() + kFooterSize);

    auto emit_block = [&](bool is_header) {
        out.insert(out.end(), kMagic, kMagic + 8);
        bytes::append_le32(out, 2000);       // version
        bytes::append_le32(out, size);
        bytes::append_le32(out, count);
        u32 flags = tag.flags & ~(kFlagIsHeader | kFlagHasHeader);
        flags |= kFlagHasHeader;
        if (is_header) flags |= kFlagIsHeader;
        bytes::append_le32(out, flags);
        for (int i = 0; i < 8; ++i) out.push_back(0);   // reserved
    };

    emit_block(true);
    out.insert(out.end(), items.begin(), items.end());
    emit_block(false);
    return out;
}

std::vector<u8> strip(std::span<const u8> data) {
    const auto loc = locate(data);
    if (!loc) return std::vector<u8>(data.begin(), data.end());
    std::size_t cut = static_cast<std::size_t>(loc->start);
    if (loc->has_header && cut >= kHeaderSize) cut -= kHeaderSize;
    return std::vector<u8>(data.begin(),
                           data.begin() + static_cast<std::ptrdiff_t>(cut));
}

} // namespace flakepp::intermediate::ape_tag
