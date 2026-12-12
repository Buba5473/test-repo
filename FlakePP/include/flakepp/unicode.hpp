// Flake++ — unicode.hpp
// Minimal Unicode normalisation for Vorbis Comment entries. Covers the
// Latin-1 / Latin Extended-A composition cases that dominate real-world
// metadata; unknown code points pass through unchanged.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <string_view>

namespace flakepp::unicode {

// Return the NFC normalised form of `in`. If any code point cannot be
// normalised with the built-in table, it is copied verbatim.
std::string normalize_nfc(std::string_view in);

} // namespace flakepp::unicode