// Flake++ — disk.hpp
// Disk space pre-check. Used by split and recursive batch operations
// to fail early with a clear error instead of running out of space
// mid-write.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <filesystem>

namespace flakepp::disk {

[[nodiscard]] u64 available_bytes(const std::filesystem::path& dir);
[[nodiscard]] u64 total_bytes(const std::filesystem::path& dir);

// Throws IoError if available space is below required * safety_factor.
void check_space(const std::filesystem::path& dir, u64 required,
                 double safety_factor = 1.1);

} // namespace flakepp::disk