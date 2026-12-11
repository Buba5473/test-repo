// ============================================================================
//  mp3packercpp — Shared VBR header constants and descriptors
//  ---------------------------------------------------------------------------
//  Single source of truth for the magic bytes, sizes, and common field
//  layout of the three VBR-metadata containers that appear inside the
//  first audio frame of an MP3 stream:
//
//      XING / Info  — most common, written by LAME, FFmpeg, iTunes
//      VBRI         — Fraunhofer alternative
//      LAME tag     — extension inside XING
//
//  Before this header existed, those constants were duplicated between
//  parse.hpp and lame_header.hpp — a maintenance hazard. The
//  XingInfo struct is also shared: parse.hpp's reader-oriented
//  XingHeader and lame_header.hpp's writer-oriented XingHeaderFull
//  both derive from it.
//
//  This header deliberately depends only on core/types.hpp: it must be
//  includable from lame_header.hpp without pulling the full parser.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_VBR_MAGIC_HPP
#define MP3PACKER_CORE_VBR_MAGIC_HPP

#include <array>
#include <cstddef>
#include <cstdint>

#include "core/types.hpp"

namespace mp3packer::core {

// ---------------------------------------------------------------------------
//  Magic numbers (big-endian when read from disk)
// ---------------------------------------------------------------------------

/// "Xing" — VBR header written by most VBR encoders.
inline constexpr u32 kXingMagic = 0x58696E67u;   // 'X', 'i', 'n', 'g'

/// "Info" — CBR variant of the XING header (identical layout).
inline constexpr u32 kInfoMagic = 0x496E666Fu;   // 'I', 'n', 'f', 'o'

/// "VBRI" — Fraunhofer alternative to XING.
inline constexpr u32 kVbriMagic = 0x56425249u;   // 'V', 'B', 'R', 'I'

/// "LAME" — encoder identification inside the XING body.
inline constexpr u32 kLameMagic = 0x4C414D45u;   // 'L', 'A', 'M', 'E'

// ---------------------------------------------------------------------------
//  Sizes
// ---------------------------------------------------------------------------

/// Minimum valid XING header: 4-byte magic + 4-byte flags.
inline constexpr usize kXingHeaderMinSize = 8;

/// Full seek TOC: exactly 100 bytes, per the XING specification.
inline constexpr usize kXingTocSize = 100;

/// Backward-compatible alias for kXingTocSize, retained for existing
/// code in lame_header.{hpp,cpp} that uses the older name.
inline constexpr usize kSeekTocSize = kXingTocSize;

/// LAME extension tag: 36 bytes, per the LAME specification.
inline constexpr usize kLameTagSize = 36;

/// Byte offset of the VBRI magic within the first frame's main data.
/// Fraunhofer convention (used by FhG encoders, Xing alternative):
/// VBRI sits 32 bytes into the main-data region, not at offset 0.
///
/// Single source of truth — previously duplicated as `constexpr 32`
/// in parse.cpp, optimizer.cpp, and lame_header.cpp.
inline constexpr usize kVbriMainDataOffset = 32;

// ---------------------------------------------------------------------------
//  XING flag bits (stored in the second 32-bit word of the header)
// ---------------------------------------------------------------------------

inline constexpr u32 kXingFlagFrames  = 0x0001u;
inline constexpr u32 kXingFlagBytes   = 0x0002u;
inline constexpr u32 kXingFlagToc     = 0x0004u;
inline constexpr u32 kXingFlagQuality = 0x0008u;

// ---------------------------------------------------------------------------
//  XingInfo — shared field layout
// ---------------------------------------------------------------------------
//  Common ground between the two XING descriptors used by the project:
//
//    * parse.hpp::XingHeader  (alias for XingInfo) — read-only view,
//      used by the parser.
//
//    * lame_header.hpp::XingHeaderFull (derives from XingInfo) —
//      writer-oriented, adds an optional LAME extension.
//
//  Presence of each optional field is a bool, matching the field-naming
//  convention used throughout the project. The raw flags word is
//  available via to_flags()/from_flags().
//

struct XingInfo {
    /// True if the magic is "Info" (CBR stream) rather than "Xing" (VBR).
    bool is_info{false};

    /// Which optional fields are present.
    bool has_frames{true};
    bool has_bytes{true};
    bool has_toc{false};
    bool has_quality{false};

    /// Value fields (valid only when the corresponding has_* is true).
    u32 frame_count{0};
    u32 byte_count{0};
    u8  quality{0};

    /// Seek TOC (100 bytes). Populated when has_toc is true.
    std::array<u8, kXingTocSize> toc{};

    // Set by readers, ignored by writers. Read by the CLI
    // (--analyze -vv) to report the XING body offset; also useful
    // for callers that re-locate the body in the source buffer.
    usize source_offset{0};

    /// Serialized flag word, matching the on-disk layout.
    [[nodiscard]] constexpr u32 to_flags() const noexcept {
        u32 f = 0;
        if (has_frames)  f |= kXingFlagFrames;
        if (has_bytes)   f |= kXingFlagBytes;
        if (has_toc)     f |= kXingFlagToc;
        if (has_quality) f |= kXingFlagQuality;
        return f;
    }

    /// Populate the has_* booleans from a raw flag word.
    constexpr void from_flags(u32 flags) noexcept {
        has_frames  = (flags & kXingFlagFrames)  != 0;
        has_bytes   = (flags & kXingFlagBytes)   != 0;
        has_toc     = (flags & kXingFlagToc)     != 0;
        has_quality = (flags & kXingFlagQuality) != 0;
    }

    /// Size of the XING body implied by the current flags, excluding
    /// any derived payload (e.g. a LAME tag on XingHeaderFull).
    [[nodiscard]] constexpr usize base_size() const noexcept {
        usize size = kXingHeaderMinSize;
        if (has_frames)  size += 4;
        if (has_bytes)   size += 4;
        if (has_toc)     size += kXingTocSize;
        if (has_quality) size += 4;   // quality indicator is a 32-bit BE field
        return size;
    }
};

// ---------------------------------------------------------------------------
//  VbriInfo — общий layout для reader/writer VBRI-дескрипторов
// ---------------------------------------------------------------------------
//  Симметрично XingInfo: parse.hpp::VbriHeader и
//  lame_header.hpp::VbriHeaderFull наследуют этот базовый
//  struct, чтобы поля scalars не дублировались.
//
struct VbriInfo {
    u16 version{1};
    u16 delay{0};
    u16 quality{0};
    u32 byte_count{0};
    u32 frame_count{0};
    u16 toc_entries{0};
    u16 toc_scale{1};
    u16 toc_entry_size{2};
    u16 toc_frames_per_entry{1};
};

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_VBR_MAGIC_HPP