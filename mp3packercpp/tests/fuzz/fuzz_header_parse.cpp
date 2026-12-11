// ============================================================================
//  libFuzzer harness for frame header parsing.
//  ---------------------------------------------------------------------------
//  Подаём произвольные 4 байта в FrameHeader::from_bytes.
//
//  License: MIT
// ============================================================================

#include "core/frame_packer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

using namespace mp3packer::core;

extern "C" int
LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size < 4) return 0;
    std::array<std::uint8_t, 4> buf{data[0], data[1], data[2], data[3]};
    (void)FrameHeader::from_bytes(
        std::span<const std::uint8_t, 4>{buf});
    return 0;
}