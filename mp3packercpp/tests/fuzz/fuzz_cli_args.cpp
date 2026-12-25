// ============================================================================
//  libFuzzer target: CLI argument parser.
//  License: MIT
// ============================================================================
#include "cli/args.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    std::vector<std::string> tokens;
    tokens.emplace_back("mp3packer");
    std::string cur;
    for (std::size_t i = 0; i < size && tokens.size() < 24; ++i) {
        const char c = static_cast<char>(data[i]);
        if (c == '\0') {
            if (!cur.empty() && cur.size() <= 128) tokens.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty() && cur.size() <= 128 && tokens.size() < 24)
        tokens.push_back(cur);
    std::vector<char*> argv;
    argv.reserve(tokens.size());
    for (auto& t : tokens) argv.push_back(t.data());
    (void)mp3packer::cli::args::parse_args(
        static_cast<int>(argv.size()), argv.data());
    return 0;
}