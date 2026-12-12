// Flake++ — presets.hpp
// Named lossless and lossy compression presets.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace flakepp::presets {

// Apply a lossless preset (fastest to most thorough).
// Returns true if `name` was recognised.
bool apply_lossless(encode::EncoderConfig& cfg, std::string_view name);

// Apply a lossy preset (most aggressive to near-transparent).
// Also sets cfg.lossy = true.
bool apply_lossy(encode::EncoderConfig& cfg, std::string_view name);

// Preset names, ordered fastest -> slowest / aggressive -> transparent.
[[nodiscard]] std::vector<std::string> lossless_names();
[[nodiscard]] std::vector<std::string> lossy_names();

// Human-readable one-line description, localised.
[[nodiscard]] std::string describe_lossless(std::string_view name,
                                             bool russian);
[[nodiscard]] std::string describe_lossy(std::string_view name,
                                          bool russian);

// Build a complete EncoderConfig for a named
// preset. Returns std::nullopt if the name is unknown. The
// returned config is the same one --profile would produce
// (default config + preset overrides). Useful for tools that
// need to inspect a preset's effective settings without
// encoding, and for --list-presets --verbose / --dump-config.
[[nodiscard]] std::optional<encode::EncoderConfig>
build_lossless(std::string_view name);
[[nodiscard]] std::optional<encode::EncoderConfig>
build_lossy(std::string_view name);

// Multi-line description of a preset, including
// the full list of settings it produces. Suitable for
// --help=preset:<name> and --list-presets --verbose. Empty
// string if the name is unknown.
[[nodiscard]] std::string describe_lossless_full(
    std::string_view name, bool russian);  // used by --list-presets --verbose.
[[nodiscard]] std::string describe_lossy_full(
    std::string_view name, bool russian);

// Format a complete EncoderConfig as
// key=value lines. `header` is printed on the first line (may
// be empty). Used by --dump-config and by describe_*_full
// above. Field ordering is stable across releases so the
// output is diffable.
[[nodiscard]] std::string format_encoder_config(
    const encode::EncoderConfig& cfg, bool russian);

} // namespace flakepp::presets
