// Flake++ — glob.hpp
// Minimal glob matching for --exclude patterns. Supports:
//   *          any run of characters except '/'
//   ?          one character except '/'
//   **         any run of characters including '/'
// The pattern is also matched against the trailing path component,
// so "--exclude *.wav" works without "**/" prefix.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string_view>

namespace flakepp::glob {

[[nodiscard]] bool matches(std::string_view pattern,
                           std::string_view path);

} // namespace flakepp::glob