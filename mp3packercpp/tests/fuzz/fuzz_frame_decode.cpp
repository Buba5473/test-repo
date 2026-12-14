// ============================================================================
//  libFuzzer harness for full-stream MP3 parse.
//  ---------------------------------------------------------------------------
//  Произвольные байты подаются в Mp3Parser::parse. Цель — убедиться,
//  что парсер не паникует и возвращает std::expected.
//
//  License: MIT
// ============================================================================

#include "core/parse.hpp"

#include <cstddef>
#include <cstdint>

using namespace mp3packer::core;

extern "C" int
LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size == 0) return 0;
    Mp3Parser parser{};
    (void)parser.parse(ByteView{data, size});
    return 0;
}