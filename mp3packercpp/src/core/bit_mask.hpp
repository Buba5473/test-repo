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

// Single source of truth: one compile-time loop over the canonical masks.
inline constexpr std::array<IndexMask, 13> kHeaderMasks = {
    kMaskSync, kMaskVersion, kMaskLayer, kMaskProtection, kMaskBitrateIndex,
    kMaskSampleRateIdx, kMaskPadding, kMaskPrivate, kMaskChannelMode,
    kMaskModeExt, kMaskCopyright, kMaskOriginal, kMaskEmphasis};
inline constexpr std::array<std::pair<std::uint8_t, std::uint8_t>, 13>
kHeaderMaskExpect = {{
    {21,11},{19,2},{17,2},{16,1},{12,4},{10,2},{9,1},{8,1},
    {6,2},{4,2},{3,1},{2,1},{0,2}}};
constexpr bool header_masks_valid() noexcept {
    for (std::size_t i = 0; i < kHeaderMasks.size(); ++i)
        if (kHeaderMasks[i].offset() != kHeaderMaskExpect[i].first
            || kHeaderMasks[i].width() != kHeaderMaskExpect[i].second) return false;
    return true;
}
static_assert(header_masks_valid(),
              "canonical MPEG header masks must match ISO bit positions");

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_BIT_MASK_HPP