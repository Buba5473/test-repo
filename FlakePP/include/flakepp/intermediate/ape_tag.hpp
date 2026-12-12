// Flake++ — intermediate/ape_tag.hpp
// APEv2 tag parser and serializer.
// Ported from the official Monkey's Audio SDK (gchudov/MAC_SDK,
// BSD-3-Clause, Copyright (c) 2000-2024 Matthew T. Ashland).
// See NOTICE.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace flakepp::intermediate::ape_tag {

// Per APEv2 spec, the tag lives at the very end of the file. Layout:
//   [Header (32 bytes, optional)]
//   [Item 0] [Item 1] ... [Item N-1]
//   [Footer (32 bytes)]
//
// Each Item: u32 value_size | u32 flags | ASCII key\0 | value bytes
// Header and footer share a 32-byte fixed layout:
//   magic[8] "APETAGEX" | u32 version | u32 size | u32 count |
//   u32 flags | u8 reserved[8]

struct Item {
    enum class Type : u32 {
        Text     = 0,
        Binary   = 1,
        External = 2,
    };
    std::string      key;
    std::vector<u8>  value;
    u32              flags = 0;
    Type             type  = Type::Text;

    // Convenience: interpret value as UTF-8/ASCII text.
    [[nodiscard]] std::string text() const;
};

struct Tag {
    u32              version = 2000;
    u32              flags   = 0;
    std::vector<Item> items;

    [[nodiscard]] std::optional<std::string>
        get_text(std::string_view key) const;
    void set_text(std::string key, std::string value);
};

// Locate the APEv2 tag region within `data`.
// Returns std::nullopt if no valid footer is found or size is implausible.
struct Location {
    u64 start = 0;         // offset of the items region (after header, if any)
    u64 end   = 0;         // == data.size()
    u32 size  = 0;         // the "size" field of the footer
    bool has_header = false;
    bool has_footer = true;
};
[[nodiscard]] std::optional<Location> locate(std::span<const u8> data);

// Parse the tag. Returns std::nullopt if not present or invalid.
[[nodiscard]] std::optional<Tag> parse(std::span<const u8> data);

// Serialize `tag` as a self-contained APEv2 block (header + items + footer).
// The caller is responsible for truncating any bytes that were previously
// after the tag region before appending the new block.
[[nodiscard]] std::vector<u8> serialize(const Tag& tag);

// Strip the tag from a file: returns the audio bytes without the tag region.
[[nodiscard]] std::vector<u8> strip(std::span<const u8> data);

} // namespace flakepp::intermediate::ape_tag
