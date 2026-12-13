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

int main(int argc, char** argv) {
    flakepp::init_allocator();
    flakepp::signal::install();
    try {
        const auto opt = flakepp::cli::parse_args(argc, argv);
        if (opt && opt->version_only) {
            flakepp::cli::print_version(std::cout);
            return 0;
        }
        if (!opt || opt->help) {
            if (opt && !opt->help_topic.empty()) {
                flakepp::cli::print_help_topic(std::cout, opt->help_topic);
            } else if (opt && opt->help_index_only) {
                flakepp::cli::print_help_index(std::cout);
            } else {
                flakepp::cli::print_usage(std::cout);
            }
            return opt ? 0 : 1;
        }
        if (opt->list_presets) return flakepp::cli::run(*opt);
        if (opt->command.empty()) {
            flakepp::cli::print_usage(std::cout);
            return 1;
        }
        return flakepp::cli::run(*opt);
    } catch (const flakepp::signal::CancelledError&) {
        std::cerr << "flakepp: cancelled by user\n";
        return 130;
    } catch (const flakepp::FlakeError& e) {
        std::cerr << "flakepp: " << e.what() << '\n';
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "flakepp: unexpected error: " << e.what() << '\n';
        return 1;
    }
}
