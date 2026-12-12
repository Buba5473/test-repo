// Flake++ — disk.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/disk.hpp"

#include <system_error>

namespace flakepp::disk {

u64 available_bytes(const std::filesystem::path& dir) {
    std::error_code ec;
    const auto info = std::filesystem::space(dir, ec);
    if (ec) {
        throw IoError("disk::available_bytes: " + ec.message());
    }
    return static_cast<u64>(info.available);
}

u64 total_bytes(const std::filesystem::path& dir) {
    std::error_code ec;
    const auto info = std::filesystem::space(dir, ec);
    if (ec) {
        throw IoError("disk::total_bytes: " + ec.message());
    }
    return static_cast<u64>(info.capacity);
}

void check_space(const std::filesystem::path& dir, u64 required,
                 double safety_factor) {
    const u64 avail = available_bytes(dir);
    const u64 need = static_cast<u64>(
        static_cast<double>(required) * safety_factor);
    if (avail < need) {
        throw IoError("disk::check_space: need " +
                      std::to_string(need) + " bytes, have " +
                      std::to_string(avail));
    }
}

} // namespace flakepp::disk