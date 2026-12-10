// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (C) 2024 AC3Syncer contributors
//
// ---------------------------------------------------------------------------
// cli.hpp — разбор аргументов командной строки.
//
// Модуль отвечает только за разбор argv и первичную валидацию
// синтаксиса. Семантические проверки (существование файла, корректность
// AC3-заголовка, конфликт путей и т.п.) выполняются в converter.cpp,
// чтобы CLI оставался тонким и легко тестируемым.
//
// Возвращаемое значение — std::expected<Options, std::string>:
//   * успех         — структура Options с заполненными полями;
//   * ошибка        — человекочитаемое сообщение без префикса "error:".
//
// Модуль не завершает процесс и не печатает ничего сам — этим занимается
// main.cpp. Такой контракт позволяет писать юнит-тесты без перехвата
// stdout/stderr.
// ---------------------------------------------------------------------------

#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <vector>
#include <string>

#include "rational.hpp"
#include "encode.hpp"

namespace ac3syncer::cli {

// ---------------------------------------------------------------------------
// Options
// ---------------------------------------------------------------------------

struct Options {
    // --- Режимы (взаимоисключающие) -------------------------------------
    bool show_help     = false;  // -h, --help
    bool show_version  = false;  // --version
    bool show_selftest = false;  // --selftest
    // Подстрока-фильтр имён проверок (--selftest=<substr>); пусто = все.
    std::string selftest_filter;
    bool info_only     = false;  // -i, --info

    // --- Флаги поведения ------------------------------------------------
    bool verbose = false;        // -v, --verbose
    bool force   = false;        // -f, --force
    bool repair  = false;        // --repair: пропускать битые фреймы

    // --- encode mode (--encode) --------------------------------------
    bool encode = false;
    // Все параметры кодировщика живут в EncodeOptions: main.cpp
    // копирует структуру целиком.
    EncodeOptions enc;

// --- Параметры конвертации ------------------------------------------
    // Если frame_size_override задан, он имеет приоритет над значением
    // из AC3-заголовка. Полезно для повреждённых или нестандартных файлов.
    std::optional<std::uint32_t> frame_size_override;

    // Частоты кадров источника и цели. В режиме --info не используются
    // и остаются пустыми; в режиме конвертации обязательны.
    std::optional<Rational> from_fps;
    std::optional<Rational> to_fps;

    // --- Позиционные аргументы ------------------------------------------
    // В режиме --info заполнен только input.
    // В режиме конвертации заполнены оба.
    std::filesystem::path input;
    std::filesystem::path output;
};

// ---------------------------------------------------------------------------
// Публичный API
// ---------------------------------------------------------------------------

// Разбирает argv[1..N-1], переданный как std::span<const std::string>.
// Элемент [0] — имя программы (как argc/argv[0]).
//
// Аргументы должны быть в UTF-8 (на Windows — результат
// wide_to_utf8). Пути внутри Options строятся через utf8_path(),
// поэтому не-ASCII имена файлов сохраняются корректно.
//
// Возвращает:
//   * Options с show_help == true,    если запрошена справка;
//   * Options с show_version == true, если запрошена версия;
//   * Options с info_only == true и заполненным input — для --info;
//   * Options с заполненными input/output/from_fps/to_fps — для конвертации;
//   * std::unexpected{сообщение} — при любой ошибке разбора.
//
// Функция не обращается к файловой системе. Ошибки разбора возвращаются
// через std::unexpected; std::bad_alloc от внутренних аллокаций может
// просочиться и обрабатывается в main() как фатальная ошибка.
[[nodiscard]] std::expected<Options, std::string>
parse(std::span<const std::string> args);

// Имена всех флагов режима --encode. Единый источник для текста
// ошибки о конфликте режимов и для автотеста полноты dispatch.
[[nodiscard]] std::vector<std::string_view> encode_flag_names();

// Текст справки для --help. Возвращается как std::string, чтобы
// вызывающий код мог сам решать, печатать ли его в stdout или stderr.
[[nodiscard]] std::string help_text();

// Текст версии для --version. Версия подставляется из CMake через
// макрос AC3SYNCER_VERSION (см. main.cpp).
[[nodiscard]] std::string version_text();

} // namespace ac3syncer::cli