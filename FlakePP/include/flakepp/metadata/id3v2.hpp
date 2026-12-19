// Flake++ — metadata/id3v2.hpp
// ID3v2 tag parser (v2.2 / v2.3 / v2.4). Previously the FLAC
// pipeline only skipped ID3v2 prefixes (metadata::skip_id3v2);
// this module actually parses the tag so tools can surface it.
//
// Scope: text frames (TIT2, TPE1, TALB, TPE2, TDRC, TYER, TCON,
// TRCK, TPOS, TCOM), comments (COMM), attached pictures (APIC).
// Text encodings 0..3 (Latin-1, UTF-16 w/ BOM, UTF-16BE, UTF-8).
// Unsynchronisation honoured: v2.2/2.3 global flag and v2.4 per-frame
// flag (0x0002). Frame flags are parsed: grouping identity and the
// data length indicator are stripped; compressed and encrypted
// frames are skipped (no zlib / crypto dependency).
// Unknown text frames preserved as raw entries.
//
// No external dependencies. Best-effort: malformed frames are
// skipped rather than throwing, matching the metadata reader
// contract.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace flakepp::metadata::id3v2 {

struct TagEntry {
    std::string key;
    std::string value;
};

struct Tag {
    std::string title;          // TIT2 / TT2
    std::string artist;         // TPE1 / TP1
    std::string album;          // TALB / TAL
    std::string album_artist;   // TPE2 / TP2
    std::string date;           // TDRC / TYER / TYE
    std::string genre;          // TCON / TCO
    std::string track_number;   // TRCK / TRK
    std::string disc_number;    // TPOS / TPA
    std::string composer;       // TCOM / TCM
    std::string comment;        // COMM / COM

    std::vector<TagEntry> extras;  // unknown text frames, preserved

    std::vector<u8> picture_data;
    std::string     picture_mime;

    // Canonical key/value map for downstream consumers. Unknown
    // frames are passed through verbatim.
    [[nodiscard]] std::vector<TagEntry> to_entries() const;
};

// Parse the tag at the start of `data`. Returns nullopt when no
// ID3v2 header is present. Malformed frames inside a well-formed
// header are skipped, not raised.
[[nodiscard]] std::optional<Tag> parse(std::span<const u8> data);

} // namespace flakepp::metadata::id3v2