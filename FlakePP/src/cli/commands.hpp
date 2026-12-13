// Flake++ — cli/commands.hpp
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
namespace flakepp::cli {
struct Options;
int run(const Options& opt);
int cmd_encode(const Options& opt);
int cmd_decode(const Options& opt);
int cmd_apply_correction(const Options& opt);
int cmd_recompress(const Options& opt);
int cmd_library(const Options& opt);
int cmd_split(const Options& opt);
int cmd_meta(const Options& opt);
int cmd_info(const Options& opt);
int cmd_verify(const Options& opt);
int cmd_ogg(const Options& opt);
int cmd_cue(const Options& opt);
int cmd_simd(const Options& opt);
} // namespace flakepp::cli
