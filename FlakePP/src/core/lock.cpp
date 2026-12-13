// Flake++ — lock.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/lock.hpp"

#if defined(__unix__) || defined(__APPLE__)
#  include <fcntl.h>
#  include <sys/file.h>
#  include <unistd.h>
#endif

namespace flakepp {

DirectoryLock::DirectoryLock(std::filesystem::path dir)
    : lock_path_(std::move(dir) / ".flakepp.lock") {
#if defined(__unix__) || defined(__APPLE__)
    std::error_code ec;
    std::filesystem::create_directories(lock_path_.parent_path(), ec);
    fd_ = ::open(lock_path_.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (fd_ < 0) {
        throw IoError("DirectoryLock: cannot open " + lock_path_.string());
    }
    if (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd_);
        fd_ = -1;
        throw IoError("DirectoryLock: another process holds " +
                      lock_path_.string());
    }
#else
    (void)dir;
#endif
}

DirectoryLock::~DirectoryLock() { release(); }

// Manual move: default move would copy fd_ without clearing
// the source, causing double-close on destruction.
DirectoryLock::DirectoryLock(DirectoryLock&& other) noexcept
    : lock_path_(std::move(other.lock_path_)), fd_(other.fd_) {
    other.fd_ = -1;
}

DirectoryLock& DirectoryLock::operator=(
    DirectoryLock&& other) noexcept {
    if (this != &other) {
        release();
        lock_path_ = std::move(other.lock_path_);
        fd_ = other.fd_;
        other.fd_ = -1;
    }
    return *this;
}

void DirectoryLock::release() noexcept {
#if defined(__unix__) || defined(__APPLE__)
    if (fd_ >= 0) {
        (void)::flock(fd_, LOCK_UN);
        (void)::close(fd_);
        fd_ = -1;
    }
#endif
}

} // namespace flakepp