// Flake++ — output.cpp
// Единый CLI с подкомандами: encode, recompress, split, info, verify,
// cpu, version. SPDX-License-Identifier: GPL-3.0-or-later

#include "cli_common.hpp"

namespace flakepp::cli {
namespace fs = std::filesystem;
using flakepp::IoError;
using flakepp::FlakeError;
using flakepp::u64;

std::string escape_json(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x",
                        static_cast<unsigned>(
                            static_cast<unsigned char>(c)));
                    out += buf;
                } else {
                    out.push_back(c);
                }
        }
    }
    return out;
}

void print_usage(std::ostream& os) {
    os << flakepp::i18n::help_overview();
}

void print_help_index(std::ostream& os) {
    os << flakepp::i18n::help_index();
}

void print_help_topic(std::ostream& os, std::string_view topic) {
    const std::string text = flakepp::i18n::help_topic(topic);
    if (text.empty()) {
        os << "flakepp: unknown help topic: " << topic << "\n";
        os << flakepp::i18n::help_index();
        std::exit(1);
    }
    os << text;
}

void print_version(std::ostream& os) {
    os << "flakepp " << flakepp::build_info() << '\n';
}

void print_cpu(std::ostream& os) {
    const auto& f = flakepp::cpu_features();
    auto yn = [](bool b) { return b ? "yes" : "no"; };

    os << "CPU features:\n"
       << "  vendor            = " << (f.vendor.empty() ? "(unknown)" : f.vendor) << '\n'
       << "  brand             = " << (f.brand.empty()  ? "(unknown)" : f.brand)  << '\n'
       << "  logical cores     = " << f.logical_cores << '\n'
       << "  physical cores    = " << f.physical_cores << '\n'
       << "  sse2              = " << yn(f.sse2) << '\n'
       << "  sse4.1            = " << yn(f.sse41) << '\n'
       << "  avx               = " << yn(f.avx) << '\n'
       << "  avx2              = " << yn(f.avx2) << '\n'
       << "  fma               = " << yn(f.fma) << '\n'
       << "  bmi1              = " << yn(f.bmi1) << '\n'
       << "  bmi2              = " << yn(f.bmi2) << '\n'
       << "  avx512f           = " << yn(f.avx512f) << '\n'
       << "  avx512bw          = " << yn(f.avx512bw) << '\n'
       << "  avx512vl          = " << yn(f.avx512vl) << '\n'
       << '\n'
       << "SIMD dispatch level = "
       << flakepp::simd::level_name(flakepp::simd::current_level()) << '\n';

    {
        const char* an = flakepp::allocator_name();
        const int   av = flakepp::allocator_version();
        char abuf[64];
        if (av > 0) {
            std::snprintf(abuf, sizeof(abuf), "%s %d.%d.%d",
                          an, av / 100, (av / 10) % 10, av % 10);
        } else {
            std::snprintf(abuf, sizeof(abuf), "%s", an);
        }
        os << "allocator           = " << abuf << '\n';
    }
}

std::vector<flakepp::u8> slurp_stream(std::istream& in) {
    return flakepp::io::read_stream(in);
}

bool stderr_is_tty() {
#if defined(_WIN32)
    return _isatty(_fileno(stderr)) != 0;
#else
    return isatty(fileno(stderr)) != 0;
#endif
}

} // namespace flakepp::cli
