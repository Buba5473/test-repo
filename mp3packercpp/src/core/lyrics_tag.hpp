// ============================================================================
//  mp3packercpp — Lyrics3 v1 / v2 tag handling
//  ---------------------------------------------------------------------------
//  Lyrics3 tags are a legacy lyric container that lives immediately before
//  an ID3v1 trailer. They were widely used in the late 1990s and still
//  appear in older MP3 collections.
//
//  Layout (v2):
//      [6 bytes] "LYRICSBEGIN"
//      [ ... ]   fields (e.g. "LYR" blocks)
//      [9 bytes] "LYRICS200"
//      [6 bytes] ASCII decimal size of everything before "LYRICS200"
//
//  We only need to detect the tag and know its total size, so the optimizer
//  can copy it verbatim.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_LYRICS_TAG_HPP
#define MP3PACKER_CORE_LYRICS_TAG_HPP

#include <array>
#include <cstring>
#include <optional>
#include <string_view>

#include "core/types.hpp"

namespace mp3packer::core {

inline constexpr std::array<u8, 11> kLyricsBegin = {
    'L','Y','R','I','C','S','B','E','G','I','N'
};
inline constexpr std::array<u8, 9> kLyricsEnd = {
    'L','Y','R','I','C','S','2','0','0'
};
inline constexpr usize kLyrics3v2EndSize   = 15;   // "LYRICS200" + 6 size digits
inline constexpr usize kLyrics3v1EndSize   = 9;    // "LYRICSEND"

/// Parsed Lyrics3 descriptor.
struct LyricsTag {
    u32   version{2};
    usize offset{0};      ///< byte offset of the "LYRICSBEGIN" marker
    usize total_size{0};  ///< full tag size including terminators

    // Consumed in-tree by `--analyze` (Lyrics3 report); also available
// to external frontends.
    [[nodiscard]] constexpr std::string_view
    version_string() const noexcept {
        switch (version) {
            case 1: return "Lyrics3v1";
            case 2: return "Lyrics3v2";
            default: return "unknown";
        }
    }
};

/// Try to detect a Lyrics3 tag that *ends* at `end_offset` (exclusive).
/// Returns `std::nullopt` when no tag is present.
[[nodiscard]] inline std::optional<LyricsTag>
read_lyrics_tag(ByteView data, usize end_offset) noexcept
{
    if (end_offset < kLyrics3v2EndSize) {
        return std::nullopt;
    }

    // ---- Lyrics3 v2 ----------------------------------------------------
    const usize v2_marker = end_offset - kLyrics3v2EndSize;
    if (std::memcmp(data.data() + v2_marker,
                    kLyricsEnd.data(), kLyricsEnd.size()) == 0)
    {
        // Six ASCII digits follow the marker.
        u32 size_digits = 0;
        for (usize i = 0; i < 6; ++i) {
            const u8 c = data[v2_marker + kLyricsEnd.size() + i];
            if (c < '0' || c > '9') return std::nullopt;
            size_digits = size_digits * 10u + (c - '0');
        }

        // The size field counts everything from "LYRICSBEGIN" up to but
        // not including the trailing "LYRICS200" marker.
        const usize total = static_cast<usize>(size_digits) + kLyrics3v2EndSize;
        if (total > end_offset) return std::nullopt;

        LyricsTag tag{};
        tag.version    = 2;
        tag.total_size = total;
        tag.offset     = end_offset - total;

        if (tag.offset + kLyricsBegin.size() > data.size()) return std::nullopt;
        if (std::memcmp(data.data() + tag.offset,
                        kLyricsBegin.data(), kLyricsBegin.size()) != 0)
        {
            return std::nullopt;
        }
        return tag;
    }

    // ---- Lyrics3 v1 ----------------------------------------------------
    if (end_offset >= kLyrics3v1EndSize) {
        const usize v1_marker = end_offset - kLyrics3v1EndSize;
        static constexpr std::array<u8, 9> kEnd = {
            'L','Y','R','I','C','S','E','N','D'
        };
        if (std::memcmp(data.data() + v1_marker,
            kEnd.data(), kEnd.size()) == 0) {
            // Lyrics3 v1 carries no length field. The spec bounds the body
            // at 5100 bytes, so scan backwards within that window for the
            // "LYRICSBEGIN" marker and derive the exact size.
            constexpr usize kMaxV1Body = 5100;
            const usize window = kMaxV1Body + kLyricsBegin.size();
            const usize lowest =
                (v1_marker > window) ? (v1_marker - window) : 0;
            for (usize p = v1_marker; p-- > lowest; ) {
                if (p + kLyricsBegin.size() > data.size()) continue;
                if (std::memcmp(data.data() + p, kLyricsBegin.data(),
                                kLyricsBegin.size()) != 0) continue;
                LyricsTag tag{};
                tag.version    = 1;
                tag.offset     = p;
                tag.total_size = (v1_marker + kLyrics3v1EndSize) - p;
                return tag;
            }
            // End marker present but no BEGIN in the legal window.
            return std::nullopt;
        }
    }

    return std::nullopt;
}

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_LYRICS_TAG_HPP