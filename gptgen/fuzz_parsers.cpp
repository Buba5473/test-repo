// libFuzzer target for the parsers that consume untrusted on-disk bytes.
// Build (Clang only):
//   cmake -S . -B build-fuzz -DGPTGEN_FUZZ=ON -DCMAKE_CXX_COMPILER=clang++
//   cmake --build build-fuzz --target fuzz_parsers
//   ./build-fuzz/fuzz_parsers -max_total_time=60 corpus/
// ISC license; see LICENSE.
#include "gptgen_core.hpp"

extern "C" int LLVMFuzzerTestOneInput(const unsigned char* data, std::size_t size)
{
    if (size == 0) return 0;
    const std::span<const unsigned char> b(data, size);
    {
        std::vector<Part> out;
        Extent container{};
        (void)parse_tbl(b, 0, 0, out, &container);
    }
    {
        std::vector<Part> out;
        (void)parse_tbl(b, 2048, 2048, out);
    }
    (void)crc32_header(b);
    (void)check_header(b, 1, size - 1, 2, size, 32, 128, 0, "fuzz");
    (void)validate_entries(b, 128, 34, 131038);
    (void)check_boot_sector(b, b, false, size);
    (void)check_boot_sector(b, b, true, size);
    if (size >= 36) {
        Guid g{};
        (void)guid_from_string(std::string_view(reinterpret_cast<const char*>(data), 36), g);
    }
    return 0;
}
