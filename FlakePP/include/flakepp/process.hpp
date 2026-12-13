// Flake++ — process.hpp
// Запуск внешнего процесса без оболочки (no cmd.exe, no /bin/sh).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "flakepp/core.hpp"
#include <filesystem>
#include <string>
#include <vector>
namespace flakepp::process {
struct Result {
    bool started   = false;
    int  exit_code = -1;
};
[[nodiscard]] Result run(const std::filesystem::path& exe,
                         const std::vector<std::string>& args);
} // namespace flakepp::process
