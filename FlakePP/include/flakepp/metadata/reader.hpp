// Flake++ — metadata/reader.hpp
// Unified metadata reader registry (Symphonia-inspired).
//
// Each MetadataReader handles one *container* (FLAC, Ogg, APEv2-
// tagged file, ID3v2-tagged file) and returns a flat list of
// tag entries. Different from the lower-level parsers in
// metadata.hpp / ape_tag.hpp / id3v2.hpp: those parse a
// specific structure, whereas a reader knows how to locate and
// combine that structure for its container.
//
// The registry is tried in registration order; the first reader
// whose probe() succeeds *and* returns a non-empty result wins.
// Container order matters: Ogg-FLAC must be tried before generic
// FLAC because the Ogg header wraps a FLAC stream.
//
// extraction in tools and CLI, and to serve as the front door
// for future format additions (e.g. RIFF INFO, Matroska).
// Per-track tags (MP4 multi-track) are out of scope; the
// registry returns a flat list, matching Vorbis Comment.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace flakepp::metadata {

struct TagEntry {
    std::string key;
    std::string value;
};

class MetadataReader {
public:
    virtual ~MetadataReader() = default;
    virtual const char* name() const noexcept = 0;
    // True iff this reader recognizes the container in `data`.
    // Must never throw (readers are best-effort).
    virtual bool probe(std::span<const u8> data) const noexcept = 0;
    // Parse; return empty on any error. Must never throw.
    virtual std::vector<TagEntry> read(std::span<const u8> data) const = 0;
};

// Try all registered readers in order. Returns the first
// non-empty result. Never throws; returns {} on total failure.
[[nodiscard]] std::vector<TagEntry> read_tags(std::span<const u8> data);

// Convenience wrapper: slurp the file, then read_tags().
[[nodiscard]] std::vector<TagEntry>
read_tags(const std::filesystem::path& path);

} // namespace flakepp::metadata
