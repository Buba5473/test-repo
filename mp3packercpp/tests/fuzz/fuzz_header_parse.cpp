// libFuzzer: header validation / geometry at every 4-byte window.
// License: MIT
#include "core/frame_packer.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    using namespace mp3packer::core;
    const std::size_t limit = size > 4096 ? size - 4096 : 0;
    for (std::size_t i = limit; i + 4 <= size; ++i) {
        const std::array<std::uint8_t, 4> b{
            data[i], data[i + 1], data[i + 2], data[i + 3]};
        auto h = FrameHeader::from_bytes(std::span<const std::uint8_t, 4>{b});
        if (!h.has_value()) continue;
        (void)h->frame_bytes();
        (void)h->main_data_bytes();
        (void)h->side_info_bytes();
        (void)h->to_u32();
        (void)h->is_structurally_valid();
    }
    return 0;
}