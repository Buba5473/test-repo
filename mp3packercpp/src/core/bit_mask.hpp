// ============================================================================
//  mp3packercpp — IndexMask: typed access to bit-fields inside a word
//  ---------------------------------------------------------------------------
//  A tiny zero-cost helper that encapsulates (offset, width) pairs for
//  reading and writing bit-fields inside a 32-bit MPEG header word.
//
//  This utility is modelled on the `IndexMask` class from vbrfix. It makes
//  `FrameHeader::to_u32()` and `FrameHeader::from_u32()` noticeably more
//  readable without sacrificing codegen quality — both GetIndex and
//  SetIndex compile to a shift + mask pair.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_BIT_MASK_HPP
#define MP3PACKER_CORE_BIT_MASK_HPP

#include <cstdint>
#include <cstddef>

#include "core/types.hpp"

namespace mp3packer::core {

/// A (offset, width) descriptor for a bit-field inside a 32-bit word.
/// Bits are numbered from the least-significant bit (bit 0).
class IndexMask {
public:
    constexpr IndexMask(std::uint8_t offset, std::uint8_t width) noexcept
        : offset_(offset), width_(width) {}

    /// Extract the field from `word`.
    [[nodiscard]] constexpr std::uint32_t
    get(std::uint32_t word) const noexcept
    {
        if (width_ == 0u) return 0u;
        if (width_ >= 32u) return word >> offset_;
        const std::uint32_t mask = (1u << width_) - 1u;
        return (word >> offset_) & mask;
    }

    /// Replace the field inside `word` with `value`. Higher bits of `value`
    /// are discarded.
    constexpr void
    set(std::uint32_t& word, std::uint32_t value) const noexcept
    {
        if (width_ == 0u) return;
        if (width_ >= 32u) { word = value; return; }
        const std::uint32_t mask = ((1u << width_) - 1u) << offset_;
        word = (word & ~mask) | ((value << offset_) & mask);
    }

    /// True if any bit in the field is set.
    [[nodiscard]] constexpr bool
    is_on(std::uint32_t word) const noexcept
    {
        return get(word) != 0u;
    }

    [[nodiscard]] constexpr std::uint8_t offset() const noexcept {
        return offset_;
    }
    [[nodiscard]] constexpr std::uint8_t width() const noexcept {
        return width_;
    }

private:
    std::uint8_t offset_;
    std::uint8_t width_;
};

// ---- Canonical masks for the MPEG-1/2 Layer III frame header --------------
//
//  These mirror the bit positions from ISO/IEC 11172-3 §2.4.1.3.
//  Keeping them here lets every translation unit reference the same
//  authoritative constants.
//
inline constexpr IndexMask kMaskSync          {21, 11};
inline constexpr IndexMask kMaskVersion       {19,  2};
inline constexpr IndexMask kMaskLayer         {17,  2};
inline constexpr IndexMask kMaskProtection    {16,  1};
inline constexpr IndexMask kMaskBitrateIndex  {12,  4};
inline constexpr IndexMask kMaskSampleRateIdx {10,  2};
inline constexpr IndexMask kMaskPadding       { 9,  1};
inline constexpr IndexMask kMaskPrivate       { 8,  1};
inline constexpr IndexMask kMaskChannelMode   { 6,  2};
inline constexpr IndexMask kMaskModeExt       { 4,  2};
inline constexpr IndexMask kMaskCopyright     { 3,  1};
inline constexpr IndexMask kMaskOriginal      { 2,  1};
inline constexpr IndexMask kMaskEmphasis      { 0,  2};

// Compile-time audit of the ISO/IEC 11172-3 §2.4.1.3 bit positions.
// Exercises IndexMask::offset()/width() so the accessors are checked
// rather than merely declared.
static_assert(kMaskSync.offset() == 21 && kMaskSync.width() == 11);
static_assert(kMaskVersion.offset() == 19 && kMaskVersion.width() == 2);
static_assert(kMaskLayer.offset() == 17 && kMaskLayer.width() == 2);
static_assert(kMaskProtection.offset() == 16 && kMaskProtection.width() == 1);
static_assert(kMaskBitrateIndex.offset() == 12 && kMaskBitrateIndex.width() == 4);
static_assert(kMaskSampleRateIdx.offset() == 10 && kMaskSampleRateIdx.width() == 2);
static_assert(kMaskPadding.offset() == 9 && kMaskPadding.width() == 1);
static_assert(kMaskChannelMode.offset() == 6 && kMaskChannelMode.width() == 2);
static_assert(kMaskModeExt.offset() == 4 && kMaskModeExt.width() == 2);
static_assert(kMaskEmphasis.offset() == 0 && kMaskEmphasis.width() == 2);

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_BIT_MASK_HPP