// ============================================================================
//  mp3packercpp — Shared filesystem I/O
//  ---------------------------------------------------------------------------
//  A single, allocation-conscious wrapper around the standard C file API,
//  used by both the single-file CLI path and the batch directory processor.
//
//  Единая точка входа для файлового I/O проекта: используется как
//  одиночным CLI-путём, так и пакетным обработчиком директорий.
//  Дизайн (простая result-структура, без исключений, явный флаг
//  overwrite) вдохновлён FileBuffer из проекта vbrfix.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_FILE_IO_HPP
#define MP3PACKER_CORE_FILE_IO_HPP

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <format>
#include <limits>
#include <new>
#include <string>
#include <system_error>
#include <utility>

#include "core/types.hpp"

// paths_equal() из platform/unicode_path.hpp нужен
// is_input_safe_to_delete() для case-insensitive guard.
#include "platform/unicode_path.hpp"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <io.h>
#  include <fcntl.h>
#  include <sys/stat.h>
#else
#  include <unistd.h>
#  include <fcntl.h>
#endif

namespace mp3packer::core::file_io {

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
//  Unicode-aware file open
// ---------------------------------------------------------------------------
//  На Windows std::fopen интерпретирует путь в ANSI-кодировке и
//  не открывает файлы с не-ASCII именами. Используем _wfopen с
//  широкой строкой. На POSIX std::fopen корректен для UTF-8.
//

#if defined(_WIN32)

[[nodiscard]] inline std::FILE*
open_file(const fs::path& path, const char* mode) noexcept
{
    // Скопировать ASCII-режим ("rb", "wb", ...) в широкий буфер,
    // завершив нулём. wmode инициализирован нулями, поэтому
    // длина строки mode (≤ 7) гарантирует корректный терминатор.
    wchar_t wmode[8] = {};
    for (int i = 0; mode[i] != '\0' && i < 7; ++i) {
        wmode[i] = static_cast<wchar_t>(
            static_cast<unsigned char>(mode[i]));
    }
    const fs::path eff = (path.native().size() > 240)
    ? platform::upath::to_extended_path(path) : path;
return ::_wfopen(eff.wstring().c_str(), wmode);
}

#else  // POSIX

[[nodiscard]] inline std::FILE*
open_file(const fs::path& path, const char* mode) noexcept
{
    return std::fopen(path.string().c_str(), mode);
}

#endif

namespace detail {
/// std::format that cannot throw (read/write_file_bytes are noexcept).
template <typename... Args>
[[nodiscard]] inline std::string
safe_format(const char* fallback, std::format_string<Args...> fmt,
Args&&... args) noexcept
{
try { return std::format(fmt, std::forward<Args>(args)...); }
catch (...) { return std::string{fallback}; }
}
/// std::string construction that cannot throw (noexcept call sites).
[[nodiscard]] inline std::string
safe_string(std::string_view s) noexcept
{
try { return std::string{s}; } catch (...) { return std::string{}; }
}
} // namespace detail
// ---------------------------------------------------------------------------
//  Result types
// ---------------------------------------------------------------------------

struct ReadResult {
    bool        ok{false};
    ByteVector  data;
    std::string error;
    u64         reported_size{0};
};

struct WriteResult {
    bool        ok{false};
    std::string error;
};

// ---------------------------------------------------------------------------
//  read_file_bytes
// ---------------------------------------------------------------------------
//  Читает весь файл в ByteVector. Никогда не бросает исключений.
//  На ошибке заполняет `error`; на успехе выставляет `ok = true`
//  и `reported_size` (размер из fs::file_size, до чтения).
//

[[nodiscard]] inline ReadResult
read_file_bytes(const fs::path& path) noexcept
{
    ReadResult result;

    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec) {
        result.error = detail::safe_format("cannot stat", "cannot stat: {}", ec.message());
        return result;
    }
    if (size == 0) {
        result.error = "file is empty";
        return result;
    }
    // size — u64, numeric_limits<usize>::max() — size_t.
    // На 64-битных оба 64-битные; на 32-битных u64 шире, и
    // сравнение корректно расширяет usize. Приведение к u64
    // было useless-cast.
    if (size > std::numeric_limits<usize>::max()) {
        result.error = "file too large for this build";
        return result;
    }
    result.reported_size = size;

    try {
        result.data.resize(static_cast<usize>(size));
    } catch (const std::bad_alloc&) {
        result.error = "out of memory";
        return result;
    }

    std::FILE* fp = open_file(path, "rb");
    if (fp == nullptr) {
        result.error = "cannot open for reading";
        return result;
    }

    const usize read = std::fread(result.data.data(), 1,
                                  result.data.size(), fp);
    const int   ferr = std::ferror(fp);
    std::fclose(fp);

    if (read != result.data.size() || ferr != 0) {
        result.error = "short read";
        return result;
    }

    result.ok = true;
    return result;
}

// ---------------------------------------------------------------------------
//  write_file_bytes
// ---------------------------------------------------------------------------
//  Записывает буфер на диск. Если `overwrite == false` и файл уже
//  существует — возвращает ошибку, не трогая файл.
//
//  Родительские каталоги создаются автоматически, если отсутствуют.
//  При короткой записи файл удаляется, чтобы не оставлять мусор.
//

[[nodiscard]] inline WriteResult
write_file_bytes(const fs::path& path,
                 ByteView        data,
                 bool            overwrite) noexcept
{
    WriteResult result;

    std::error_code ec;
    if (fs::exists(path, ec) && !overwrite) {
        result.error = "output exists (use --force)";
        return result;
    }

    const fs::path parent = platform::upath::parent_dir(path);
    if (!parent.empty()) {
        std::error_code dir_ec;
        if (!fs::exists(parent, dir_ec)) {
            fs::create_directories(parent, dir_ec);
            if (dir_ec) {
                result.error = detail::safe_format("cannot create output dir",
                     "cannot create output dir: {}", dir_ec.message());
                return result;
            }
        }
    }

    // Secure temporary sibling: short random name in the target
    // directory (a suffix-appended name could exceed NAME_MAX),
    // created with O_EXCL / _O_EXCL so a pre-planted symlink cannot
    // be followed. A failed write never destroys an existing output.
    static std::atomic<unsigned long> tmp_counter{0};
    #if defined(_WIN32)
    const unsigned long pid = ::GetCurrentProcessId();
    #else
    const unsigned long pid = static_cast<unsigned long>(::getpid());
    #endif
    fs::path tmp;
    std::FILE* fp = nullptr;
    for (int attempt = 0; attempt < 100 && fp == nullptr; ++attempt) {
        const auto ticks = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        const std::string leaf = ".mp3packer-" + std::to_string(pid)
            + "-" + std::to_string(
                tmp_counter.fetch_add(1, std::memory_order_relaxed))
            + "-" + std::to_string(ticks) + ".tmp";
        tmp = parent.empty() ? fs::path{leaf} : parent / leaf;
    #if defined(_WIN32)
        const fs::path eff = platform::upath::to_extended_path(tmp);
        const int fd = ::_wopen(eff.wstring().c_str(),
            _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY | _O_NOINHERIT,
            _S_IREAD | _S_IWRITE);
        if (fd >= 0) fp = ::_wfdopen(fd, L"wb");
        if (fd >= 0 && fp == nullptr) { ::_close(fd); std::error_code ec2; fs::remove(tmp, ec2); }
        if (fd < 0 && errno != EEXIST) break;
    #else
        const int fd = ::open(tmp.c_str(),
            O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd >= 0) fp = ::fdopen(fd, "wb");
        if (fd >= 0 && fp == nullptr) ::close(fd);
        if (fd < 0 && errno != EEXIST) break;
    #endif
    }
    if (fp == nullptr) {
        result.error = "cannot open for writing";
        return result;
    }
const usize written = std::fwrite(data.data(), 1, data.size(), fp);
const int   ferr    = std::ferror(fp);
std::fflush(fp);
#if defined(_WIN32)
const int   synced  = ::_commit(::_fileno(fp));
#else
const int   synced  = ::fsync(::fileno(fp));
#endif
const int   closed  = std::fclose(fp);
if (written != data.size() || ferr != 0 || closed != 0 || synced != 0) {
    result.error = "short write";
    std::error_code rm_ec;
    fs::remove(tmp, rm_ec);
    return result;
}
// Narrow the TOCTOU window: re-check right before rename.
if (!overwrite) {
    std::error_code exist_ec;
    if (fs::exists(path, exist_ec) && !exist_ec) {
        std::error_code rm_ec;
        fs::remove(tmp, rm_ec);
        result.error = "output exists (use --force)";
        return result;
    }
}
std::error_code ren_ec;
#if defined(_WIN32)
const fs::path tmp_eff = platform::upath::to_extended_path(tmp);
const fs::path dst_eff = platform::upath::to_extended_path(path);
if (!::MoveFileExW(tmp_eff.wstring().c_str(), dst_eff.wstring().c_str(),
                   MOVEFILE_REPLACE_EXISTING)) {
    ren_ec = std::error_code(static_cast<int>(::GetLastError()),
                             std::system_category());
}
#else
fs::rename(tmp, path, ren_ec);
#endif
if (ren_ec) {
    std::error_code rm_ec;
    fs::remove(tmp, rm_ec);
    result.error = detail::safe_format("cannot rename into place",
                     "cannot rename into place: {}", ren_ec.message());
    return result;
}
result.ok = true;
return result;
}

// ---------------------------------------------------------------------------
//  is_input_safe_to_delete
// ---------------------------------------------------------------------------
//  Guard for --delete-input: refuse if the input and output paths
//  alias (fs::equivalent, or lexically identical). Removing the
//  "input" after writing "output" when they refer to the same
//  physical file destroys the freshly written data. Extracted to
//  remove the duplicated equivalent() + operator== check that
//  lived in dir_processor.cpp and main.cpp.
//
[[nodiscard]] inline bool
is_input_safe_to_delete(const fs::path& input,
                        const fs::path& output) noexcept
{
    std::error_code ec;
    if (fs::equivalent(input, output, ec) && !ec) {
        return false;   // same inode: hard link or symlink
    }
    if (input == output) {
        return false;   // lexically identical
    }
    // Case-insensitive guard: catches Windows/macOS aliases
    // (foo.mp3 vs FOO.mp3) that fs::equivalent misses when the
    // output does not yet exist.
    if (platform::upath::paths_equal(input, output)) {
        return false;
    }
    return true;
}

} // namespace mp3packer::core::file_io

#endif // MP3PACKER_CORE_FILE_IO_HPP