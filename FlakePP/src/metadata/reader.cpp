// Flake++ — src/metadata/reader.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/metadata/reader.hpp"

#include "flakepp/metadata.hpp"
#include "flakepp/metadata/id3v2.hpp"
#include "flakepp/intermediate/ape_tag.hpp"
#include "flakepp/ogg.hpp"
#include "flakepp/io.hpp"

#include <cstring>
#include <memory>

namespace flakepp::metadata {

namespace {

class FlacReader final : public MetadataReader {
public:
    const char* name() const noexcept override { return "FLAC"; }
    bool probe(std::span<const u8> data) const noexcept override {
        return data.size() >= 4
            && std::memcmp(data.data(), "fLaC", 4) == 0;
    }
    std::vector<TagEntry> read(std::span<const u8> data) const override {
        try {
            const auto walk = walk_metadata(data);
            for (const auto& b : walk.blocks) {
                if (b.type != 4) continue;
                const auto body = data.subspan(
                    b.offset + 4, b.length - 4);
                const auto vc = VorbisComment::parse(body);
                std::vector<TagEntry> out;
                out.reserve(vc.entries.size());
                for (const auto& [k, v] : vc.entries) {
                    out.push_back({k, v});
                }
                return out;
            }
        } catch (...) {}
        return {};
    }
};

class OggReader final : public MetadataReader {
public:
    const char* name() const noexcept override { return "Ogg"; }
    bool probe(std::span<const u8> data) const noexcept override {
        return data.size() >= 4
            && std::memcmp(data.data(), "OggS", 4) == 0;
    }
    std::vector<TagEntry> read(std::span<const u8> data) const override {
        try {
            // Single-link Ogg-FLAC only: unwrap to native FLAC,
            // then delegate to FlacReader. Multi-link Ogg returns
            // empty (documented limitation).
            const auto flac = ogg::unwrap_flac(data);
            return FlacReader{}.read(
                std::span<const u8>(flac.data(), flac.size()));
        } catch (...) {}
        return {};
    }
};

class ApeReader final : public MetadataReader {
public:
    const char* name() const noexcept override { return "APEv2"; }
    bool probe(std::span<const u8> data) const noexcept override {
        try {
            return intermediate::ape_tag::locate(data).has_value();
        } catch (...) { return false; }
    }
    std::vector<TagEntry> read(std::span<const u8> data) const override {
        std::vector<TagEntry> out;
        try {
            const auto tag = intermediate::ape_tag::parse(data);
            if (!tag) return out;
            for (const auto& it : tag->items) {
                if (it.type != intermediate::ape_tag::Item::Type::Text)
                    continue;
                out.push_back({it.key, it.text()});
            }
        } catch (...) {}
        return out;
    }
};

class Id3v2Reader final : public MetadataReader {
public:
    const char* name() const noexcept override { return "ID3v2"; }
    bool probe(std::span<const u8> data) const noexcept override {
        return data.size() >= 10
            && data[0] == 'I' && data[1] == 'D' && data[2] == '3';
    }
    std::vector<TagEntry> read(std::span<const u8> data) const override {
        try {
            const auto tag = id3v2::parse(data);
            if (!tag) return {};
const auto src = tag->to_entries();
            std::vector<TagEntry> out;
            out.reserve(src.size());
            for (const auto& en : src) {
                out.push_back({en.key, en.value});
            }
            return out;
        } catch (...) {}
        return {};
    }
};

std::vector<std::unique_ptr<MetadataReader>> make_readers() {
    std::vector<std::unique_ptr<MetadataReader>> r;
    // Order matters: Ogg before FLAC because Ogg-FLAC has both
    // "OggS" at offset 0 and a nested "fLaC" later.
    r.push_back(std::make_unique<OggReader>());
    r.push_back(std::make_unique<FlacReader>());
    r.push_back(std::make_unique<ApeReader>());
    r.push_back(std::make_unique<Id3v2Reader>());
    return r;
}

} // namespace

std::vector<TagEntry> read_tags(std::span<const u8> data) {
    static const auto readers = make_readers();
    for (const auto& r : readers) {
        try {
            if (r->probe(data)) {
                auto tags = r->read(data);
                if (!tags.empty()) return tags;
            }
        } catch (...) {}
    }
    return {};
}

std::vector<TagEntry> read_tags(const std::filesystem::path& path) {
    try {
        const auto data = io::read_all(path);
        return read_tags(std::span<const u8>(data.data(), data.size()));
    } catch (...) {
        return {};
    }
}

} // namespace flakepp::metadata