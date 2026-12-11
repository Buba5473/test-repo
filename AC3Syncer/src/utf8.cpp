// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// utf8.cpp — реализация UTF-8 ↔ filesystem::path.
// ---------------------------------------------------------------------------
#include "utf8.hpp"

#include <utility>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace ac3syncer {

std::filesystem::path
utf8_path(std::string_view utf8)
{
#ifdef _WIN32
    return std::filesystem::path(std::u8string(
        reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
#else
    return std::filesystem::path(std::string(utf8));
#endif
}

std::string
path_to_utf8(const std::filesystem::path& p)
{
#ifdef _WIN32
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()),
                       u8.size());
#else
    return p.string();
#endif
}

#ifdef _WIN32
std::string
wide_to_utf8(std::wstring_view w)
{
    if (w.empty())
        return {};
    const int n = ::WideCharToMultiByte(
        CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
        nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        std::string lossy; lossy.reserve(w.size());
        for (wchar_t c : w)
            lossy.push_back((c > 0 && c < 0x80) ? static_cast<char>(c) : '?');
        return lossy;
    }
    std::string out(static_cast<std::size_t>(n), '\0');
    ::WideCharToMultiByte(
        CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
        out.data(), n, nullptr, nullptr);
    return out;
}

namespace {

// FormatMessageW возвращает сообщения с завершающими \r\n и
// точкой; обрезаем их для компактности вывода.
std::string
trim_win32_message(std::string s)
{
    while (!s.empty()) {
        const char c = s.back();
        if (c == '\r' || c == '\n' || c == ' ' || c == '\t'
                || c == '.')
            s.pop_back();
        else
            break;
    }
    return s;
}

}  // namespace
#endif

std::string
error_message_to_utf8(const std::error_code& ec)
{
#ifdef _WIN32
    // Win32-сообщения хранятся в MUI-ресурсах локали системы.
    // LANG_NEUTRAL|SUBLANG_DEFAULT выбирает язык UI пользователя;
    // если ресурса нет, FormatMessageW вернёт 0, и мы упадём
    // обратно на ec.message() (обычно английский).
    // Только system_category: generic_category хранит errno, а не
    // код Win32 — FormatMessageW выдал бы текст от чужой ошибки.
    if (ec.value() != 0
    && ec.category() == std::system_category()) {

        const DWORD code = static_cast<DWORD>(ec.value());
        LPWSTR buf = nullptr;
        const DWORD n = ::FormatMessageW(
            FORMAT_MESSAGE_ALLOCATE_BUFFER
            | FORMAT_MESSAGE_FROM_SYSTEM
            | FORMAT_MESSAGE_IGNORE_INSERTS,
            nullptr, code,
            MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
            reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
        if (n > 0 && buf) {
            std::string msg = wide_to_utf8(
                std::wstring_view(buf, n));
            (void)::LocalFree(buf);
            return trim_win32_message(std::move(msg));
        }
        if (buf)
            (void)::LocalFree(buf);
    }
#endif
    return ec.message();
}

}  // namespace ac3syncer