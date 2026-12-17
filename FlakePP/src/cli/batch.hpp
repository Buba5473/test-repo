// Flake++ — cli/batch.hpp
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "flakepp/core.hpp"
#include "flakepp/signal.hpp"
#include <atomic>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>
namespace flakepp::cli {
struct Options;
[[nodiscard]] std::vector<std::filesystem::path> collect_files(
    const std::filesystem::path& dir,
    const std::vector<std::string>& exts,
    const Options& opt);
template <typename Fn>
int parallel_batch(const std::vector<std::filesystem::path>& files,
                   int jobs, Fn&& fn) {
    namespace fs = std::filesystem;
    if (files.empty()) return 0;
    auto run_one = [&](const fs::path& f) -> int {
        if (flakepp::signal::is_cancelled()) return 130;
        try {
            return fn(f);
        } catch (const flakepp::signal::CancelledError&) {
            return 130;
        } catch (const std::exception& e) {
            std::cerr << "flakepp: " << f << ": " << e.what() << '\n';
            return 1;
        }
    };
    if (jobs <= 1 || files.size() < 2) {
        int rc = 0;
        for (const auto& f : files) {
            const int r = run_one(f);
            if (r != 0) rc = r;
            if (r == 130) break;
        }
        return rc;
    }
    const unsigned saved = flakepp::global_threads();
struct ThreadRestore { unsigned s; ~ThreadRestore(){
flakepp::set_global_threads(s); } } guard{saved};
flakepp::set_global_threads(1);
    std::atomic<int> rc{0};
    flakepp::ThreadPool pool(static_cast<unsigned>(jobs));
    pool.parallel_for(files.size(), [&](std::size_t i) {
        if (flakepp::signal::is_cancelled()) { rc.store(130); return; }
        const int r = run_one(files[i]);
        if (r == 130) rc.store(130);
        else if (r != 0 && rc.load() != 130) rc.store(r);
    });
    (void)guard;
return rc.load();
}
} // namespace flakepp::cli
