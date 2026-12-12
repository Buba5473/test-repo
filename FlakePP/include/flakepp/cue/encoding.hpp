// Flake++ — cue/encoding.hpp
// Automatic character-set detection for CUE files.
// Ported from Flacon (LGPL-2.1+), which uses libuchardet.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include <string>
#include <string_view>

namespace flakepp::cue {

// Detect the encoding of raw CUE bytes.
// Returns a canonical encoding name ("UTF-8", "Windows-1251", "ISO-8859-1",
// etc.). If libuchardet is unavailable, falls back to a BOM / heuristic
// check (UTF-8 validity → UTF-8, otherwise Windows-1251 as the most
// common legacy CUE encoding in the wild).
//
// The returned name is suitable for passing to reencode().
[[nodiscard]] std::string detect_encoding(std::string_view raw);

// Re-encode raw CUE text from `from_encoding` to UTF-8.
// If `from_encoding` is empty or equals "UTF-8", the input is returned
// unchanged after UTF-8 validation. Invalid sequences are replaced with
// U+FFFD, mirroring Flacon's TextCodec behaviour.
[[nodiscard]] std::string reencode_to_utf8(std::string_view raw,
                                            std::string_view from_encoding);

} // namespace flakepp::cue
