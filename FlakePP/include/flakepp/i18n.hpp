// Flake++ — i18n.hpp
// Localisation for the CLI (English / Russian).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace flakepp::i18n {

enum class Lang : unsigned char { Auto = 0, En = 1, Ru = 2 };

Lang detect_system_lang() noexcept;
Lang parse_lang(std::string_view s) noexcept;
const char* lang_code(Lang l) noexcept;
const char* lang_name(Lang l) noexcept;

void set_lang(Lang l) noexcept;
Lang active_lang() noexcept;   // never returns Auto

std::string help_overview();
std::string help_command(std::string_view command);
std::string help_argument(std::string_view arg);
std::string help_topic(std::string_view topic);
std::string help_index();
std::vector<std::string> all_topics();

// CliSpec registry check: returns true iff `flag` (e.g.
// "--decode-range") is registered in the kArgs table.
// Enables runtime debug-build validation that every parsed
// flag appears in `--help`. Single source of truth for the
// CLI surface (see src/core/i18n.cpp kArgs).
[[nodiscard]] bool flag_is_known(std::string_view flag) noexcept;

} // namespace flakepp::i18n
