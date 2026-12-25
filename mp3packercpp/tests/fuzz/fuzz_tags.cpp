// ============================================================================
//  libFuzzer target: tag / metadata readers.
//  License: MIT
// ============================================================================
#include "core/ape_tag.hpp"
#include "core/lame_header.hpp"
#include "core/lyrics_tag.hpp"
#include "core/parse.hpp"
#include "core/types.hpp"
#include <cstddef>
#include <cstdint>
using namespace mp3packer;
using namespace mp3packer::core;
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    const ByteView in{data, size};
    (void)read_id3v2_header(in);
    (void)has_id3v1_trailer(in);
    (void)looks_like_mp3(in);
    for (std::size_t off : {std::size_t{0}, size / 2,
                            size > 32 ? size - 32 : std::size_t{0}}) {
        if (off <= size) (void)read_ape_footer(in, off);
    }
    for (std::size_t end : {size, size > 128 ? size - 128 : std::size_t{0}}) {
        (void)read_lyrics_tag(in, end);
    }
    (void)parse_xing_header(std::span<const u8>{data, size}, true);
    (void)parse_xing_header_full(std::span<const u8>{data, size}, true);
    (void)parse_vbri_header(std::span<const u8>{data, size});
    if (size >= 8) {
        (void)is_xing_at(in, 0);
        (void)is_vbri_at(in, 0);
        (void)is_lame_at(in, 0);
        (void)validate_xing_size(in, 0);
    }
    return 0;
}