// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// path_util.hpp — filesystem helpers shared across modules.
//
// Centralises path comparison so that converter.cpp and encode.cpp
// agree on what "the same file" means (hard links, symlinks, and
// case-insensitive Windows paths).
// ---------------------------------------------------------------------------

#pragma once

#include <cstddef>
#include <cwctype>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#include "utf8.hpp"

namespace ac3syncer {

// Returns true if paths a and b refer to the same file, taking into
// account hard links, symbolic links, and (on Windows) case folding.
// On filesystem error, sets ec and returns false.
[[nodiscard]] inline bool
paths_refer_to_same_file(const std::filesystem::path& a,
                         const std::filesystem::path& b,
                         std::error_code& ec)
{
    ec.clear();
    namespace fs = std::filesystem;

    const bool a_exists = fs::exists(a, ec) && !ec;
    if (ec) return false;
    const bool b_exists = fs::exists(b, ec) && !ec;
    if (ec) return false;

    if (a_exists && b_exists) {
        std::error_code eq_ec;
        const bool eq = fs::equivalent(a, b, eq_ec);
        if (!eq_ec) return eq;
    }

    const auto ca = fs::weakly_canonical(a, ec);
    if (ec) return false;
    const auto cb = fs::weakly_canonical(b, ec);
    if (ec) return false;

#ifdef _WIN32
    std::wstring wa = ca.wstring();
    std::wstring wb = cb.wstring();
    for (auto& ch : wa) ch = static_cast<wchar_t>(std::towlower(ch));
    for (auto& ch : wb) ch = static_cast<wchar_t>(std::towlower(ch));
    return wa == wb;
#else
    return ca == cb;
#endif
}

// RAII guard for a temporary file. The file is removed on destruction
// unless commit() was called. Intended for atomic-write patterns where
// a temp file is renamed into place on success:
//
//   TempFileGuard guard(tmp);
//   write_to(tmp);
//   fs::rename(tmp, final);
//   guard.commit();       // temp is now final, don't delete
//
// For staging files that should be deleted even on success
// (e.g. combo encode→convert), simply don't call commit().
class TempFileGuard {
public:
    TempFileGuard() noexcept = default;
    explicit TempFileGuard(std::filesystem::path p)
        : path_(std::move(p)), active_(true) {}

    TempFileGuard(const TempFileGuard&)            = delete;
    TempFileGuard& operator=(const TempFileGuard&) = delete;

    TempFileGuard(TempFileGuard&& other) noexcept
        : path_(std::move(other.path_)),
          active_(other.active_),
          committed_(other.committed_) {
        other.active_ = false;
    }
    TempFileGuard& operator=(TempFileGuard&& other) noexcept {
        if (this != &other) {
            cleanup();
            path_      = std::move(other.path_);
            active_    = other.active_;
            committed_ = other.committed_;
            other.active_ = false;
        }
        return *this;
    }

    ~TempFileGuard() noexcept { cleanup(); }

    void commit() noexcept { committed_ = true; }

private:
    void cleanup() noexcept {
        if (active_ && !committed_) {
            std::error_code ec;
            std::filesystem::remove(path_, ec);
        }
        active_ = false;
    }

    std::filesystem::path path_;
    bool active_    = false;
    bool committed_ = false;
};

// Atomically replace `dst` with `src` (usually a temp file).
// If `force` is true and `dst` exists, `dst` is first renamed to
// `dst.bak`. On success, `src` no longer exists and the backup
// (if any) is removed. On failure, the backup is restored and the
// error detail is returned. std::nullopt means success.
//
// This is the single source of truth for the rename/backup dance
// used by converter.cpp and encode.cpp; both used to duplicate it.
[[nodiscard]] inline std::optional<std::string>
atomic_replace_file(const std::filesystem::path& src,
                    const std::filesystem::path& dst,
                    bool force)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path bak;
    if (force && fs::exists(dst, ec) && !ec) {
        bak = dst;
        bak += ".bak";
        std::error_code brc;
        fs::remove(bak, brc);
        brc.clear();
        fs::rename(dst, bak, brc);
        if (brc) {
            return std::string("cannot back up '") +
                   path_to_utf8(dst) + "': " +
                   error_message_to_utf8(brc);
        }
    }
    ec.clear();
    fs::rename(src, dst, ec);
    if (ec) {
        std::string detail = error_message_to_utf8(ec);
        if (!bak.empty()) {
            std::error_code rrc;
            fs::rename(bak, dst, rrc);
            if (rrc) {
                detail += "; backup preserved at '"
                        + path_to_utf8(bak) + "': "
                        + error_message_to_utf8(rrc);
            }
        }
        return detail;
    }
    if (!bak.empty()) {
        std::error_code drc;
        fs::remove(bak, drc);
    }
    return std::nullopt;
}

} // namespace ac3syncer
