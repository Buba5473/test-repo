// libFuzzer: full frame decode path (side info + Huffman + scalefactors).
// License: MIT
#include "core/parse.hpp"
#include <cstddef>
#include <cstdint>
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size > 65536) return 0;
    mp3packer::core::ParseConfig cfg;
    cfg.tolerate_bad_frames = true;
    cfg.decode_huffman      = true;
    cfg.decode_scalefactors = (size & 1u) != 0u;
    cfg.verify_crc          = (size & 2u) != 0u;
    cfg.repair_part2_3      = (size & 4u) != 0u;
    cfg.max_frames          = 64;
    mp3packer::core::Mp3Parser parser{cfg};
    (void)parser.parse(mp3packer::ByteView{data, size});
    return 0;
}