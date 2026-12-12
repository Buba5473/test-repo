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
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#include "utf8.hpp"
#include "i18n.hpp"
#include <string_view>
#include <cstdio>
#include <cstdint>
#include <atomic>
#include <chrono>

#ifdef _WIN32
#  include <io.h>
#  include <fcntl.h>
#else
#  include <fcntl.h>
#  include <unistd.h>
#  include <cerrno>
#  if defined(__linux__)
#    include <sys/syscall.h>
#  endif
#endif
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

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
    // towlower() зависит от локали и сворачивает по одному code point;
    // NTFS использует полное ordinal-сравнение без учёта регистра.
// NTFS stores names verbatim (no NFC/NFD folding) and compares with the
// ordinal upcase table; CompareStringOrdinal(TRUE) matches that exactly.
// A linguistic/normalized comparison would report DIFFERENT files as
// equal, so it must not be used for same-file detection.
    const std::wstring wa = ca.wstring();
    const std::wstring wb = cb.wstring();
    return ::CompareStringOrdinal(
               wa.c_str(), static_cast<int>(wa.size()),
               wb.c_str(), static_cast<int>(wb.size()),
               TRUE) == CSTR_EQUAL;
#else
    return ca == cb;
#endif
}

// Shared output-path validation for convert(), encode_wav_to_ac3() and the
// encode+convert combo in main.cpp. Returns a human-readable error, or
// std::nullopt when the output may be written. `input_is_stream` skips the
// same-file comparison for stdin input. Single source of truth.
[[nodiscard]] inline std::optional<std::string>
check_output_path(const std::filesystem::path& input,
                  const std::filesystem::path& output,
                  bool force,
                  bool input_is_stream = false)
{
    namespace fs = std::filesystem;
    // One status() call instead of is_directory() + exists(): a missing
    // output is the expected case here, not an error.
    std::error_code ec;
    const fs::file_status st = fs::status(output, ec);
    if (ec && ec != std::errc::no_such_file_or_directory
           && ec != std::errc::not_a_directory)
        return i18n::trf(i18n::Msg::ErrCannotStat, path_to_utf8(output),
                         error_message_to_utf8(ec));
    ec.clear();
    if (fs::is_directory(st))
        return i18n::trf(i18n::Msg::ErrOutputIsDirectory, path_to_utf8(output));
    const bool exists = fs::exists(st);
    if (exists && !force)
        return i18n::trf(i18n::Msg::ErrOutputExists, path_to_utf8(output));
    if (!input_is_stream && exists
        && paths_refer_to_same_file(input, output, ec))
        return i18n::trf(i18n::Msg::ErrSameFile, path_to_utf8(output));
    if (ec)
        return i18n::trf(i18n::Msg::ErrCannotComparePaths,
                         error_message_to_utf8(ec));
    return std::nullopt;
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
    // Move: владение переходит, источник разоружается (часть RAII-контракта).
    TempFileGuard(TempFileGuard&& other) noexcept
        : path_(std::move(other.path_)),
          active_(other.active_),
          committed_(other.committed_), dir_(other.dir_) {
        other.active_ = false;
    }
    TempFileGuard& operator=(TempFileGuard&& other) noexcept {
        if (this != &other) {
            cleanup();
            path_      = std::move(other.path_);
            active_    = other.active_;
            committed_ = other.committed_;
            dir_       = other.dir_;
            other.active_ = false;
        }
        return *this;
    }

    ~TempFileGuard() noexcept { cleanup(); }

    void commit() noexcept { committed_ = true; }

// Взводит охрану ПОСЛЕ успешного создания файла. Если
// конструировать guard до open(), неудачное открытие удалит
// уже существовавший пользовательский файл с тем же именем.
void arm(std::filesystem::path p) noexcept {
cleanup();
path_      = std::move(p);
active_    = true;
committed_ = false;
    dir_      = false;
    }

    // Взводит охрану на каталог: удаление рекурсивное (staging-файлы).
    void arm_dir(std::filesystem::path p) noexcept {
        cleanup();
        path_      = std::move(p);
        active_    = true;
        committed_ = false;
        dir_       = true;
    }

private:
    void cleanup() noexcept {
        if (active_ && !committed_) {
            std::error_code ec;
            if (dir_) std::filesystem::remove_all(path_, ec);
            else      std::filesystem::remove(path_, ec);
        }
        active_ = false;
    }

    std::filesystem::path path_;
    bool active_    = false;
    bool committed_ = false;
    bool dir_       = false;
};

// Picks a free name: base+suffix, base+suffix.1, base+suffix.2, ...
// An existing user file is never overwritten or removed. Single source
// of truth for both backup (.bak) and staging (.tmp) names.
// Returns an empty path when no free name can be established (FS error
// or 10000 collisions); callers MUST treat that as a fatal error.
[[nodiscard]] inline std::filesystem::path
unique_suffix_path(const std::filesystem::path& base, std::string_view suffix)
{
namespace fs = std::filesystem;
std::error_code ec;
fs::path p = base;
p += std::string(suffix);
for (unsigned n = 1; n < 10000u; ++n) {
ec.clear();
const bool taken = fs::exists(p, ec);
// Ошибка FS: занятость не установлена — возвращать путь нельзя,
// иначе open()/TempFileGuard усыновили бы чужой файл.
if (ec)
    return {};
if (!taken)
    return p;

p = base;
p += std::string(suffix);
p += "." + std::to_string(n);
}
// Все 10000 имён заняты: не возвращаем потенциально занятый
// путь, иначе open()/TempFileGuard усыновили бы чужой файл.
ec.clear();
if (fs::exists(p, ec) || ec)
    return {};
return p;
}

[[nodiscard]] inline std::filesystem::path
unique_backup_path(const std::filesystem::path& dst)
{
return unique_suffix_path(dst, ".bak");
}


// RAII owner of a std::FILE*, shared by
// converter.cpp and encode.cpp so neither hand-rolls a closer.
class ScopedFile {
public:
    ScopedFile() noexcept = default;
    explicit ScopedFile(std::FILE* f) noexcept : f_(f) {}
    ~ScopedFile() noexcept { if (f_) std::fclose(f_); }
    ScopedFile(const ScopedFile&)            = delete;
    ScopedFile& operator=(const ScopedFile&) = delete;
    ScopedFile(ScopedFile&& o) noexcept : f_(o.f_) { o.f_ = nullptr; }
    ScopedFile& operator=(ScopedFile&& o) noexcept {
        if (this != &o) {
            if (f_) std::fclose(f_);
            f_ = o.f_;
            o.f_ = nullptr;
        }
        return *this;
    }
    [[nodiscard]] std::FILE* get() const noexcept { return f_; }
    std::FILE* release() noexcept { std::FILE* p = f_; f_ = nullptr; return p; }
private:
    std::FILE* f_ = nullptr;
};

struct SecureTemp {
    std::filesystem::path path;
    ScopedFile            file;
    std::error_code       error;
};


// Atomically create a private staging *directory* next to `dst`.
// create_directory() fails when the name exists, so — unlike a name picker —
// the caller owns the directory and nothing can be pre-planted inside it.
// Used by the encode+convert combo. Empty path means failure.
[[nodiscard]] inline std::string
secure_temp_random_hex()
{
    static std::atomic<std::uint64_t> seq{0};
    std::uint64_t x = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    x ^= reinterpret_cast<std::uintptr_t>(&x) * 0x9E3779B97F4A7C15ull;
    x += seq.fetch_add(1, std::memory_order_relaxed) * 0xD1B54A32D192ED03ull;
    x ^= x >> 33; x *= 0xFF51AFD7ED558CCDull; x ^= x >> 33;
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(x));
    return std::string(buf);
}
[[nodiscard]] inline std::filesystem::path
secure_temp_candidate(const std::filesystem::path& base,
                      std::string_view suffix, unsigned attempt)
{
    std::filesystem::path p = base;
    p += std::string(suffix);
    if (attempt != 0) { p += "."; p += secure_temp_random_hex(); }
    return p;
}
[[nodiscard]] inline std::filesystem::path create_secure_temp_dir(const std::filesystem::path& dst,
                       std::string_view suffix = ".stage")
{
    namespace fs = std::filesystem;
    for (unsigned n = 0; n < 64u; ++n) {
        const fs::path p = secure_temp_candidate(dst, suffix, n);
        std::error_code ec;
        if (!fs::create_directory(p, ec) || ec)
            continue;
#ifndef _WIN32
        fs::permissions(p, fs::perms::owner_all,
                        fs::perm_options::replace, ec);
#endif
        return p;
    }
    return {};
}

// Atomically create a brand-new file next to `dst` (CWE-377). The name is
// accepted only after O_EXCL / CREATE_NEW succeeded, so a pre-planted
// symlink or a concurrent run can never be adopted or truncated.
// Empty path / null handle means "no name could be created" - fatal.
[[nodiscard]] inline SecureTemp
create_secure_temp(const std::filesystem::path& dst,
                   std::string_view suffix = ".tmp")
{
    namespace fs = std::filesystem;
    for (unsigned n = 0; n < 64u; ++n) {
        const fs::path p = secure_temp_candidate(dst, suffix, n);
#ifdef _WIN32
        HANDLE h = ::CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr,
                                 CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            const DWORD e = ::GetLastError();
            if (e == ERROR_FILE_EXISTS || e == ERROR_ALREADY_EXISTS) continue;
            SecureTemp st; st.error = std::error_code(static_cast<int>(e), std::system_category()); return st;
        }
        const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_WRONLY);
        if (fd < 0) { ::CloseHandle(h); SecureTemp st; st.error = std::error_code(static_cast<int>(::GetLastError()), std::system_category()); return st; }
        std::FILE* fp = _fdopen(fd, "wb");
        if (!fp) { _close(fd); SecureTemp st; st.error = std::error_code(errno, std::generic_category()); return st; }
        return { std::move(p), ScopedFile(fp), {} };
#else
        const int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0) {
            if (errno == EEXIST) continue;
            SecureTemp st; st.error = std::error_code(errno, std::generic_category()); return st;
        }
        std::FILE* fp = ::fdopen(fd, "wb");
        if (!fp) { const int e = errno; ::close(fd); SecureTemp st; st.error = std::error_code(e, std::generic_category()); return st; }
        return { std::move(p), ScopedFile(fp), {} };
#endif
    }
    return {};
}

// Replace `dst` with `src` (usually a temp file).
//   POSIX  : rename() over an existing target is atomic; a failed rename
//            leaves dst untouched, so no backup window is required.
//   Windows: MoveFileExW(MOVEFILE_REPLACE_EXISTING) is the primary
//            atomic replace. A backup dance is kept only as a fallback
//            for filesystems that refuse a replacing move (FAT, network).
// CONTRACT: success is reported only after the target is verified present.
// A failed replace must never leave the destination missing: the
// target is verified present before any backup is discarded.
// std::nullopt means success. `force` is enforced by check_output_path().
[[nodiscard]] inline std::optional<std::string>
atomic_replace_file(const std::filesystem::path& src,
                    const std::filesystem::path& dst,
                    bool force)
{
namespace fs = std::filesystem;
std::error_code ec;

#ifndef _WIN32
    // Без --force замена обязана быть no-clobber: между
    // check_output_path() и rename() цель может появиться (TOCTOU).
    // link() атомарно отказывает с EEXIST; rename() молча перезаписал бы.
    if (!force) {
        if (::link(src.c_str(), dst.c_str()) == 0) {
        std::error_code uec;
        fs::remove(src, uec);   // это наш собственный temp
        if (uec)
            i18n::warn(i18n::Msg::WarnTempLeft, path_to_utf8(src),
                       error_message_to_utf8(uec));
        return std::nullopt;
    }
        if (errno == EEXIST)
            return i18n::trf(i18n::Msg::ErrOutputExists, path_to_utf8(dst));
        #if defined(__linux__) && defined(SYS_renameat2)
        // Kernel-level no-clobber replace: works even without hard links.
        // renameat2() MOVES src, so no unlink is needed on success.
        if (::syscall(SYS_renameat2, AT_FDCWD, src.c_str(),
                      AT_FDCWD, dst.c_str(), 1u /* RENAME_NOREPLACE */) == 0)
            return std::nullopt;
        if (errno == EEXIST)
            return i18n::trf(i18n::Msg::ErrOutputExists, path_to_utf8(dst));
        // ENOSYS/EINVAL: old kernel or unsupported fs -> last resort below.
#endif
        // ФС без hard links и без renameat2: повторная проверка существования
        // сужает окно TOCTOU перед обычным rename (полностью не закрывает).
        {
            std::error_code tec;
            if (fs::exists(dst, tec) || tec)
                return i18n::trf(i18n::Msg::ErrOutputExists, path_to_utf8(dst));
        }
    }
    fs::rename(src, dst, ec);
if (ec)
return error_message_to_utf8(ec);
return std::nullopt;
#else
    // !force: no-clobber even under TOCTOU. MoveFileExW without
    // MOVEFILE_REPLACE_EXISTING fails atomically if dst appeared after
    // check_output_path().
    if (!force) {
        if (::MoveFileExW(src.c_str(), dst.c_str(), 0))
            return std::nullopt;
        const DWORD me0 = ::GetLastError();
        if (me0 == ERROR_ALREADY_EXISTS || me0 == ERROR_FILE_EXISTS)
            return i18n::trf(i18n::Msg::ErrOutputExists, path_to_utf8(dst));
        return i18n::trf(i18n::Msg::ErrRenameOutput, path_to_utf8(dst),
                         error_message_to_utf8(std::error_code(
                             static_cast<int>(me0), std::system_category())));
    }

    // force: one atomic replacing move — the same primitive
    // std::filesystem::rename uses. No .bak round-trip, so there is no
    // window in which the only copy of the data can be discarded.
    if (::MoveFileExW(src.c_str(), dst.c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code pec1;
        const bool present = fs::exists(dst, pec1);
        if (!present || pec1)
            return i18n::trf(i18n::Msg::ErrRenameOutput, path_to_utf8(dst),
                             std::string("target missing after replace"));
        return std::nullopt;
    }

    // Fallback for filesystems that refuse a replacing move: move dst
    // aside, move src in, restore dst on any failure.
    std::error_code xec;
    if (!fs::exists(dst, xec) || xec) {
        ec.clear();
        fs::rename(src, dst, ec);
        if (ec)
            return i18n::trf(i18n::Msg::ErrRenameOutput, path_to_utf8(dst),
                             error_message_to_utf8(ec));
        return std::nullopt;
    }
    const fs::path bak = unique_backup_path(dst);
    if (bak.empty())
        return i18n::trf(i18n::Msg::ErrTempNameExhausted, path_to_utf8(dst));
    if (!::MoveFileExW(dst.c_str(), bak.c_str(), 0))
        return i18n::trf(i18n::Msg::ErrAtomicBackup, path_to_utf8(dst),
                         error_message_to_utf8(std::error_code(
                             static_cast<int>(::GetLastError()),
                             std::system_category())));
    ec.clear();
    fs::rename(src, dst, ec);
    if (ec) {
        std::string detail = error_message_to_utf8(ec);
        std::error_code rrc;
        fs::rename(bak, dst, rrc);
        if (rrc)
            detail += i18n::trf(i18n::Msg::ErrAtomicBackupPreserved,
                                path_to_utf8(bak),
                                error_message_to_utf8(rrc));
        return detail;
    }
    // Verify the target BEFORE discarding the only copy of the old data.
    std::error_code pec2;
    if (!fs::exists(dst, pec2) || pec2) {
        std::error_code rrc;
        fs::rename(bak, dst, rrc);
        return i18n::trf(i18n::Msg::ErrRenameOutput, path_to_utf8(dst),
                         std::string("target missing after replace"));
    }
    std::error_code drc;
    fs::remove(bak, drc);
    if (drc)
        i18n::warn(i18n::Msg::WarnBackupLeft, path_to_utf8(bak),
                   error_message_to_utf8(drc));
    return std::nullopt;
#endif
}
} // namespace ac3syncer