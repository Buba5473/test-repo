// Flake++ — io.hpp
// Atomic file writing: temporary file in the same directory, fsync,
// rename. On any failure the temporary file is removed and the target
// is left untouched.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <filesystem>
#include <functional>
#include <fstream>
#include <iterator>
#include <span>
#include <system_error>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#  include <fcntl.h>
#  include <unistd.h>
#endif

namespace flakepp::io {

inline void atomic_write(const std::filesystem::path& path,
                         std::span<const u8> data) {
    const auto tmp = path.parent_path() /
        (path.filename().string() + ".flakepp.tmp");

    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw IoError("atomic_write: cannot open " + tmp.string());
        }
        out.write(reinterpret_cast<const char*>(data.data()),
                  static_cast<std::streamsize>(data.size()));
        out.flush();
        if (!out) {
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
            throw IoError("atomic_write: write failed for " + tmp.string());
        }
    }

#if defined(__unix__) || defined(__APPLE__)
    if (int fd = ::open(tmp.c_str(), O_RDONLY); fd >= 0) {
        (void)::fsync(fd);
        (void)::close(fd);
    }
#endif

    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::error_code ec2;
        std::filesystem::remove(tmp, ec2);
        throw IoError("atomic_write: rename failed: " + ec.message());
    }
}

inline void atomic_write(const std::filesystem::path& path,
                         const std::vector<u8>& data) {
    atomic_write(path, std::span<const u8>(data.data(), data.size()));
}

// [API-EXTENSION: AudioKodec pattern] atomic write via a
// callback that receives an ostream, so callers can stream large
// outputs (e.g. StreamingEncoder) without buffering the whole
// payload in memory. The tmp/fsync/rename dance is shared with
// the buffer-based overload above.
inline void atomic_write_stream(
    const std::filesystem::path& path,
    const std::function<void(std::ostream&)>& writer) {
    const auto tmp = path.parent_path() /
        (path.filename().string() + ".flakepp.tmp");
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw IoError("atomic_write_stream: cannot open " +
                          tmp.string());
        }
        // remove tmp if the callback throws.
        try {
            writer(out);
        } catch (...) {
            out.close();
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
            throw;
        }
        out.flush();
        if (!out) {
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
            throw IoError("atomic_write_stream: write failed for " +
                          tmp.string());
        }
    }
#if defined(__unix__) || defined(__APPLE__)
    if (int fd = ::open(tmp.c_str(), O_RDONLY); fd >= 0) {
        (void)::fsync(fd);
        (void)::close(fd);
    }
#endif
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::error_code ec2;
        std::filesystem::remove(tmp, ec2);
        throw IoError("atomic_write_stream: rename failed: " +
                      ec.message());
    }
}

[[nodiscard]] inline std::vector<u8> read_all(
    const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw IoError("io::read_all: cannot open " + path.string());
    }
    in.seekg(0, std::ios::end);
    const auto sz = in.tellg();
    if (sz < 0) {
        throw IoError("io::read_all: cannot get size of " + path.string());
    }
    in.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<std::size_t>(sz));
    if (!in.read(reinterpret_cast<char*>(data.data()),
                 static_cast<std::streamsize>(data.size()))) {
        throw IoError("io::read_all: read failed for " + path.string());
    }
    return data;
}

[[nodiscard]] inline std::vector<u8> read_stream(
    std::istream& in) {
    return std::vector<u8>(
        std::istreambuf_iterator<char>(in),
        std::istreambuf_iterator<char>());
}

} // namespace flakepp::io