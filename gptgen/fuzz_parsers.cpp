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
    // keepmbr=true compares the sector against an INDEPENDENT reference: feeding
// the same buffer twice made that branch vacuous. Two distinct 512-byte
// windows (zero-padded) exercise "-m but sector 0 changed" for real.
Bytes s0(512, 0), o0(512, 0);
std::copy_n(data, std::min<std::size_t>(size, 512), s0.begin());
if (size > 256) std::copy_n(data + 256, std::min<std::size_t>(size - 256, 512), o0.begin());
(void)check_boot_sector(s0, o0, false, size);
(void)check_boot_sector(s0, o0, true, size);
// Layout validators over Part structs derived from the input: untrusted
// type/start/len must never escape the overflow and containment rules.
if (size >= 32) {
    std::vector<Part> parts;
    for (std::size_t i = 0; i + 24 <= size && parts.size() < 8; i += 24) {
        Part q{};
        q.type = data[i];
        q.active = (data[i + 1] & 1u) != 0;
        q.start = read_le<std::uint64_t>(b, i + 8);
        q.len = read_le<std::uint64_t>(b, i + 16);
        parts.push_back(q);
    }
    const std::uint64_t disk_len = read_le<std::uint64_t>(b, 0);
    (void)validate_layout(parts, disk_len, 32, 128);
    (void)validate_logical(parts, 0, Extent{disk_len / 2, disk_len / 4});
}

    if (size >= 36) {
        Guid g{};
        (void)guid_from_string(std::string_view(reinterpret_cast<const char*>(data), 36), g);
    }
    return 0;
}
