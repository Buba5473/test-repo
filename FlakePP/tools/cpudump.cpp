// Flake++ — tools/cpudump.cpp
// Печатает возможности CPU и активный SIMD-уровень.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/core.hpp"
#include "flakepp/simd.hpp"

#include <cstdio>
#include <cstring>
#include <string_view>

namespace {

const char* yn(bool b) { return b ? "yes" : "no"; }
const char* jn(bool b) { return b ? "true" : "false"; }

void print_plain() {
    const auto& f = flakepp::cpu_features();
    std::printf("vendor            = %s\n",
                f.vendor.empty() ? "(unknown)" : f.vendor.c_str());
    std::printf("brand             = %s\n",
                f.brand.empty() ? "(unknown)" : f.brand.c_str());
    std::printf("logical cores     = %d\n", f.logical_cores);
    std::printf("physical cores    = %d\n", f.physical_cores);
    std::printf("sse2              = %s\n", yn(f.sse2));
    std::printf("sse4.1            = %s\n", yn(f.sse41));
    std::printf("avx               = %s\n", yn(f.avx));
    std::printf("avx2              = %s\n", yn(f.avx2));
    std::printf("fma               = %s\n", yn(f.fma));
    std::printf("bmi1              = %s\n", yn(f.bmi1));
    std::printf("bmi2              = %s\n", yn(f.bmi2));
    std::printf("avx512f           = %s\n", yn(f.avx512f));
    std::printf("avx512bw          = %s\n", yn(f.avx512bw));
    std::printf("avx512vl          = %s\n", yn(f.avx512vl));
    std::printf("simd level        = %s\n",
                flakepp::simd::level_name(flakepp::simd::current_level()));
}

void print_json() {
    const auto& f = flakepp::cpu_features();
    std::printf("{\n");
    std::printf("  \"vendor\": \"%s\",\n", f.vendor.c_str());
    std::printf("  \"brand\": \"%s\",\n", f.brand.c_str());
    std::printf("  \"logical_cores\": %d,\n", f.logical_cores);
    std::printf("  \"physical_cores\": %d,\n", f.physical_cores);
    std::printf("  \"sse2\": %s,\n", jn(f.sse2));
    std::printf("  \"sse41\": %s,\n", jn(f.sse41));
    std::printf("  \"avx\": %s,\n", jn(f.avx));
    std::printf("  \"avx2\": %s,\n", jn(f.avx2));
    std::printf("  \"fma\": %s,\n", jn(f.fma));
    std::printf("  \"bmi1\": %s,\n", jn(f.bmi1));
    std::printf("  \"bmi2\": %s,\n", jn(f.bmi2));
    std::printf("  \"avx512f\": %s,\n", jn(f.avx512f));
    std::printf("  \"avx512bw\": %s,\n", jn(f.avx512bw));
    std::printf("  \"avx512vl\": %s,\n", jn(f.avx512vl));
    std::printf("  \"simd_level\": \"%s\"\n",
                flakepp::simd::level_name(flakepp::simd::current_level()));
    std::printf("}\n");
}

} // namespace

int main(int argc, char** argv) {
    flakepp::init_allocator();
    bool json = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--json") json = true;
        else if (a == "-h" || a == "--help") {
            std::printf("Usage: flakepp_cpudump [--json]\n");
            return 0;
        } else {
            std::fprintf(stderr, "flakepp_cpudump: unknown option: %s\n",
                         argv[i]);
            return 2;
        }
    }
    if (json) print_json();
    else      print_plain();
    return 0;
}