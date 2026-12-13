// Flake++ — cli/batch.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "batch.hpp"
#include "options.hpp"
#include <algorithm>
#include <cctype>
namespace flakepp::cli {
std::vector<std::filesystem::path> collect_files(
    const std::filesystem::path& dir,
    const std::vector<std::string>& exts,
    const Options& opt) {
    namespace fs = std::filesystem;
    std::vector<fs::path> out;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return out;
    for (const auto& e : fs::recursive_directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        if (path_excluded(opt, e.path())) continue;
        std::string ext = e.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c) {
                           return static_cast<char>(std::tolower(c));
                       });
        for (const auto& want : exts) {
            if (ext == want) { out.push_back(e.path()); break; }
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}
} // namespace flakepp::cli
