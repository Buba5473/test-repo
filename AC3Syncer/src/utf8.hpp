// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// utf8.hpp — UTF-8 ↔ filesystem::path conversion helpers.
//
// На Windows std::filesystem::path(const char*) интерпретирует узкую
// строку в ANSI-кодировке системы, а не в UTF-8. Для не-ASCII путей
// (кириллица, CJK, эмодзи) это приводит к повреждению имени файла,
// невозможности открыть его или падению std::system_error в
// path::string().
//
// Эти хелперы:
//   * utf8_path()      — строит path из UTF-8 байтов (через u8string
//                        на Windows);
//   * path_to_utf8()   — безопасно извлекает UTF-8 из path (через
//                        u8string на Windows, string на POSIX).
//
// На POSIX обе функции почти тождественны: путь и есть байты UTF-8.
// ---------------------------------------------------------------------------
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace ac3syncer {

// Строит std::filesystem::path из байтов, закодированных в UTF-8.
[[nodiscard]] std::filesystem::path
utf8_path(std::string_view utf8);

// Возвращает UTF-8 представление пути. Безопасен для любых символов,
// включая те, что не представимы в системной ANSI-кодировке.
[[nodiscard]] std::string
path_to_utf8(const std::filesystem::path& p);

// Возвращает сообщение std::error_code в UTF-8. На Windows
// std::error_code::message() возвращает ANSI-строку, которая
// искажает не-ASCII текст и зависит от активной кодовой страницы.
// Эта обёртка использует FormatMessageW и возвращает стабильный
// UTF-8. На POSIX эквивалентна ec.message().
[[nodiscard]] std::string
error_message_to_utf8(const std::error_code& ec);

#ifdef _WIN32
// Преобразует широкую строку (UTF-16 на Windows) в UTF-8.
[[nodiscard]] std::string
wide_to_utf8(std::wstring_view w);
#endif

}  // namespace ac3syncer
