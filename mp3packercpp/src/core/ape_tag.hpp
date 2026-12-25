// ============================================================================
//  mp3packercpp — APEv1 / APEv2 tag handling
//  ---------------------------------------------------------------------------
//  APE tags are a tag container commonly found in lossless audio (Monkey's
//  Audio, WavPack, Musepack) and occasionally appended to MP3 files. When
//  present, they live at the very end of the file, after any ID3v1 tag.
//
//  This module provides:
//    * detection of an APE tag at a given position;
//    * a structured descriptor with the parsed header fields;
//    * the serialized total size, so the optimizer can copy the tag verbatim
//      into the output stream without re-encoding its contents.
//
//  The interface follows the ApeTag class from vbrfix, re-implemented
//  from scratch against the public APEv2 specification.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_APE_TAG_HPP
#define MP3PACKER_CORE_APE_TAG_HPP

#include <array>
#include <cstring>
#include <expected>
#include <optional>
#include <span>

#include "core/types.hpp"

namespace mp3packer::core {

/// 8-byte footer signature: "APETAGEX".
inline constexpr std::array<u8, 8> kApeMagic = {
    'A', 'P', 'E', 'T', 'A', 'G', 'E', 'X'
};

/// Size of the APE footer in bytes.
inline constexpr usize kApeFooterSize = 32;

/// Size of the optional APE header in bytes. The header has the
/// same 32-byte layout as the footer; the two are distinguished
/// only by the flags word (bit 29 = is_header).
inline constexpr usize kApeHeaderSize = kApeFooterSize;

/// APE version encoded in the footer.
enum class ApeVersion : u32 {
    Unknown = 0,
    V1      = 1000,
    V2      = 2000,
};

// Consumed in-tree by `--analyze` (APE tag report); also available
// to external frontends for the same diagnostic output.
[[nodiscard]] constexpr std::string_view
to_string(ApeVersion v) noexcept {
    switch (v) {
        case ApeVersion::V1:      return "APEv1";
        case ApeVersion::V2:      return "APEv2";
        case ApeVersion::Unknown: return "unknown";
    }
    return "?";
}

/// Flags carried in the APE footer header.
struct ApeFlags {
    bool contains_header{false};   ///< bit 31
    /// API extension (external use only): parsed but not consulted by
    /// the optimizer (tags are copied verbatim).
    bool contains_no_footer{false};///< bit 30
    bool is_header{false};         ///< bit 29
};

/// Parsed APE tag descriptor.
struct ApeTag {
    u32        version{0};         ///< 1000 or 2000
    u32        size{0};            ///< tag size per spec: items + footer, excluding the optional header
    u32        item_count{0};
    ApeFlags   flags{};
    usize      offset{0};          ///< byte offset within the source buffer

    /// Total bytes occupied by the tag, including its footer (and header,
    /// if present). This is what the optimizer needs to copy verbatim.
    [[nodiscard]] constexpr usize total_size() const noexcept {
        // APEv2 spec: `size` counts all items PLUS the 32-byte footer and
        // EXCLUDES the optional header. Footprint = size (+ header).
        usize total = static_cast<usize>(size);
        if (flags.contains_header) {
            total += kApeHeaderSize;
        }
        return total;
    }

    // Consumed in-tree by `--analyze` to decide whether to print the
// APE item count. The optimizer itself copies both v1 and v2
// verbatim and does not branch on the generation.
    [[nodiscard]] constexpr bool is_v2() const noexcept {
        return version == static_cast<u32>(ApeVersion::V2);
    }
};

enum class ApeError : u8 {
    Ok = 0,
    BufferTooSmall,
    InvalidMagic,
    InvalidVersion,
    SizeMismatch,
};

[[nodiscard]] constexpr std::string_view
to_string(ApeError e) noexcept
{
    switch (e) {
        case ApeError::Ok:            return "ok";
        case ApeError::BufferTooSmall:return "buffer too small";
        case ApeError::InvalidMagic:  return "invalid APE magic";
        case ApeError::InvalidVersion:return "unsupported APE version";
        case ApeError::SizeMismatch:  return "declared size exceeds buffer";
    }
    return "unknown";
}

/// Try to parse an APE footer at `offset`. Returns `std::nullopt` when the
/// magic does not match, and an error when it does but the descriptor is
/// inconsistent.
[[nodiscard]] inline std::expected<std::optional<ApeTag>, ApeError>
read_ape_footer(ByteView data, usize offset) noexcept
{
    if (offset > data.size() || data.size() - offset < kApeFooterSize) {
        return std::optional<ApeTag>{};
    }
    if (std::memcmp(data.data() + offset, kApeMagic.data(), kApeMagic.size()) != 0) {
        return std::optional<ApeTag>{};
    }

    const u8* p = data.data() + offset;

    ApeTag tag{};
    tag.offset  = offset;
    tag.version = read_be32(p + 8);
    tag.size    = read_be32(p + 12);
    tag.item_count = read_be32(p + 16);

    const u32 raw_flags = read_be32(p + 20);
    tag.flags.contains_header    = (raw_flags & 0x80000000u) != 0;
    tag.flags.contains_no_footer = (raw_flags & 0x40000000u) != 0;
    tag.flags.is_header          = (raw_flags & 0x20000000u) != 0;

    if (tag.version != static_cast<u32>(ApeVersion::V1)
        && tag.version != static_cast<u32>(ApeVersion::V2))
    {
        return std::unexpected(ApeError::InvalidVersion);
    }

    // A footer must not carry the is_header flag (bit 29): that bit
    // distinguishes the optional 32-byte header from the footer.
    if (tag.flags.is_header) {
    return std::unexpected(ApeError::InvalidMagic);
    }
    // If the tag carries its own header, the header must lie inside
    // the buffer. The footer alone is not enough to prove consistency.
    // Header presence is validated by the total_size() bound below.
    // Reject tags whose declared size exceeds their own offset:
    // callers do `cursor -= total_size()` and would underflow
    // (size_t) on a malformed file.
    if (tag.total_size() > offset + kApeFooterSize)
    {
        return std::unexpected(ApeError::SizeMismatch);
    }

    return std::optional<ApeTag>{tag};
}

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_APE_TAG_HPP