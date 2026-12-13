// Flake++ — cli/output.hpp
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "flakepp/core.hpp"
#include <istream>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>
namespace flakepp::cli {
[[nodiscard]] std::string escape_json(std::string_view s);
void print_usage(std::ostream& os);
void print_help_index(std::ostream& os);
void print_help_topic(std::ostream& os, std::string_view topic);
void print_version(std::ostream& os);
void print_cpu(std::ostream& os);
[[nodiscard]] std::vector<flakepp::u8> slurp_stream(std::istream& in);
[[nodiscard]] bool stderr_is_tty();
} // namespace flakepp::cli
