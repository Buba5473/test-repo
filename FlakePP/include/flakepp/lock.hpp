// Flake++ — lock.hpp
// RAII directory lock. Prevents two concurrent Flake++ processes from
// writing into the same output directory. Uses flock() on Unix;
// no-op on platforms without advisory locks.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <filesystem>

namespace flakepp {

class DirectoryLock {
public:
    explicit DirectoryLock(std::filesystem::path dir);
    ~DirectoryLock();

    DirectoryLock(const DirectoryLock&)            = delete;
    DirectoryLock& operator=(const DirectoryLock&) = delete;
    DirectoryLock(DirectoryLock&&) noexcept;
    DirectoryLock& operator=(DirectoryLock&&) noexcept;

    void release() noexcept;
    [[nodiscard]] bool held() const noexcept { return fd_ >= 0; }

private:
    std::filesystem::path lock_path_;
    int fd_ = -1;
};

} // namespace flakepp