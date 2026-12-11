// ============================================================================
//  mp3packercpp — Optimizer verification routines (header)
//  ---------------------------------------------------------------------------
//  License: MIT
// ============================================================================
#ifndef MP3PACKER_CORE_OPTIMIZER_VERIFY_HPP
#define MP3PACKER_CORE_OPTIMIZER_VERIFY_HPP

#include "core/optimizer.hpp"
#include <expected>
#include <span>

namespace mp3packer::core {

// Forward declaration of the helper used by Huffman recompression rollback.
[[nodiscard]] std::expected<void, OptimizeError>
verify_granule_recompression(
    const GranuleChannelSideInfo& gc,
    std::span<const QuantPair>    big_values,
    std::span<const Count1Quad>   count1,
    u32                           sample_rate_hz) noexcept;

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_OPTIMIZER_VERIFY_HPP