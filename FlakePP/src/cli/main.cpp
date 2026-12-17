// Flake++ — main.cpp
// Единый CLI с подкомандами: encode, recompress, split, info, verify,
// cpu, version. SPDX-License-Identifier: GPL-3.0-or-later

#include "cli_common.hpp"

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
if (opt->dump_config) {
flakepp::cli::Options o = *opt; o.command = "encode";
return flakepp::cli::run(o);
}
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
