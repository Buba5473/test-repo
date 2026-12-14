// Shared argv builder for CLI arg tests (avoids duplicating the helper).
#ifndef MP3PACKER_TESTS_CLI_ARGS_TEST_UTIL_HPP
#define MP3PACKER_TESTS_CLI_ARGS_TEST_UTIL_HPP
#include "cli/args.hpp"
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>
namespace mp3packer::cli::args::testutil {
inline ParseArgsResult parse(std::initializer_list<std::string_view> args) {
    std::vector<std::string> strs;
    strs.reserve(args.size());
    for (auto s : args) strs.emplace_back(s);
    std::vector<char*> argv;
    argv.reserve(strs.size());
    for (auto& s : strs) argv.push_back(s.data());
    return parse_args(static_cast<int>(argv.size()), argv.data());
}
}  // namespace mp3packer::cli::args::testutil
#endif