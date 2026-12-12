// Flake++ — config.hpp
// Minimal key=value config file with [sections] and # comments.
// Values may be quoted with double quotes to preserve leading/trailing
// whitespace. Loaded once by the CLI before argv parsing; explicit
// command-line flags take precedence.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace flakepp::config {

class Document {
public:
    void load(const std::filesystem::path& path);
    void load_from_string(std::string_view text);

    [[nodiscard]] std::optional<std::string>
    get(std::string_view section, std::string_view key) const;

    [[nodiscard]] int get_int(std::string_view section,
                              std::string_view key,
                              int default_value) const;
    [[nodiscard]] bool get_bool(std::string_view section,
                                std::string_view key,
                                bool default_value) const;
    [[nodiscard]] std::string get_string(std::string_view section,
                                         std::string_view key,
                                         std::string_view default_value) const;

private:
    std::map<std::string, std::map<std::string, std::string>> sections_;
};

} // namespace flakepp::config