// Flake++ — main.cpp
// Единый CLI с подкомандами: encode, recompress, split, info, verify,
// cpu, version. SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/core.hpp"
#include "flakepp/region_decoder.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/encode/lossy_config.hpp"
#include "flakepp/recompress.hpp"
#include "flakepp/simd.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/stereo.hpp"
#include <iterator>
#if defined(_WIN32)
#  include <io.h>
#else
#  include <unistd.h>
#endif
#include "flakepp/metadata.hpp"
#include "flakepp/split.hpp"
#include "flakepp/config.hpp"
#include "flakepp/glob.hpp"
#include "flakepp/signal.hpp"
#include "flakepp/i18n.hpp"
#include "flakepp/presets.hpp"
#include "flakepp/replaygain.hpp"
#include "self_test.hpp"
#include "flakepp/wav_writer.hpp"
#include "flakepp/ogg.hpp"
#include "flakepp/cue.hpp"
#include "flakepp/lossy/hybrid.hpp"
#include "flakepp/io.hpp"
#include "flakepp/aiff.hpp"
#include "flakepp/caf.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/intermediate/ape.hpp"
#include "flakepp/intermediate/tak.hpp"
#include "flakepp/metadata/wave_metadata.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <map>
#include <set>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "options.hpp"
#include "output.hpp"
#include "batch.hpp"
#include "commands.hpp"

namespace flakepp::cli {
namespace fs = std::filesystem;
using flakepp::IoError;
using flakepp::FlakeError;
using flakepp::u64;

int run(const Options& opt) {
    validate_options_for_command(opt);
    if (opt.self_test) return flakepp::cli::run_self_tests();
    if (opt.jobs > 0) {
        flakepp::set_global_threads(static_cast<unsigned>(opt.jobs));
    }
    const std::string& cmd = opt.command;

    if (opt.list_presets) {
        const bool ru =
            flakepp::i18n::active_lang() ==
            flakepp::i18n::Lang::Ru;
        auto print_full = [](const std::string& full) {
            std::size_t start = 0;
            while (start < full.size()) {
                const std::size_t nl = full.find('\n', start);
                const std::size_t end = (nl == std::string::npos)
                    ? full.size() : nl;
                std::fwrite("    ", 1, 4, stdout);
                std::fwrite(full.data() + start, 1,
                            end - start, stdout);
                std::fputc('\n', stdout);
                if (nl == std::string::npos) break;
                start = end + 1;
            }
        };
        std::printf(ru
            ? "Пресеты lossless (от быстрого к медленному):\n"
            : "Lossless presets (fastest to slowest):\n");
        for (const auto& n : flakepp::presets::lossless_names()) {
            std::printf("  %-14s %s\n", n.c_str(),
                flakepp::presets::describe_lossless(n, ru).c_str());
            if (opt.verbose) print_full(
                flakepp::presets::describe_lossless_full(n, ru));
        }
        std::printf("\n");
        std::printf(ru
            ? "Пресеты lossy (от агрессивного к прозрачному):\n"
            : "Lossy presets (aggressive to near-transparent):\n");
        for (const auto& n : flakepp::presets::lossy_names()) {
            std::printf("  %-14s %s\n", n.c_str(),
                flakepp::presets::describe_lossy(n, ru).c_str());
            if (opt.verbose) print_full(
                flakepp::presets::describe_lossy_full(n, ru));
        }
        return 0;
    }
    if (cmd == "help") {
        if (opt.input.empty()) { print_usage(std::cout); }
        else { print_help_topic(std::cout, opt.input); }
        return 0;
    }
    if (cmd == "version" || cmd == "--version") { print_version(std::cout); return 0; }
    if (cmd == "cpu")    { print_cpu(std::cout); return 0; }

    if (cmd == "decode")     return cmd_decode(opt);
    if (cmd == "meta")       return cmd_meta(opt);
    if (cmd == "ogg")        return cmd_ogg(opt);
    if (cmd == "cue")        return cmd_cue(opt);
    if (cmd == "apply-correction") return cmd_apply_correction(opt);
    if (cmd == "simd")       return cmd_simd(opt);
    if (cmd == "self-test")  return flakepp::cli::run_self_tests();
    if (cmd == "encode")     return cmd_encode(opt);
    if (cmd == "recompress") return cmd_recompress(opt);
    if (cmd == "split")      return cmd_split(opt);
    if (cmd == "library")    return cmd_library(opt);
    if (cmd == "info")       return cmd_info(opt);
    if (cmd == "verify")     return cmd_verify(opt);

    std::cerr << "flakepp: unknown command: " << cmd << "\n\n";
    print_usage(std::cerr);
    return 2;
}
} // namespace flakepp::cli
