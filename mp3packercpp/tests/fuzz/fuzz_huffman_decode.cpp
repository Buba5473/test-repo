// libFuzzer: Huffman big_values / count1 decoders on raw bitstreams.
// License: MIT
#include "core/huffman.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    using namespace mp3packer::core;
    if (size < 3) return 0;
    const std::uint8_t table = static_cast<std::uint8_t>(data[0] % 32u);
    const std::size_t  count = std::min<std::size_t>(data[1], 64u);
    BitReader reader{std::span<const std::uint8_t>{data + 2, size - 2}};
    (void)decode_big_values(reader, table, count);
    (void)decode_count1(reader, (data[0] & 0x20u) != 0u, count);
    return 0;
}