// libFuzzer: cheap probes (sync scan, first-frame header, tag detectors).
// License: MIT
#include "core/parse.hpp"
#include <cstddef>
#include <cstdint>
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    using namespace mp3packer::core;
const mp3packer::ByteView in{data, size};
    (void)looks_like_mp3(in);
    (void)Mp3Parser::probe_first_frame(in);
    (void)read_id3v2_header(in);
    (void)has_id3v1_trailer(in);
    return 0;
}