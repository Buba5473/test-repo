// Flake++ — tools/flacdiff.cpp
// Сравнивает два FLAC-файла: метаданные, кадры, MD5.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/core.hpp"
#include "flakepp/recompress.hpp"

#include <cstdio>
#include <exception>

int main(int argc, char** argv) {
    flakepp::init_allocator();
    if (argc < 3) {
        std::fprintf(stderr, "Usage: flakepp_flacdiff A.flac B.flac\n");
        return 2;
    }
    try {
        const auto a = flakepp::recompress::parse_flac(argv[1]);
        const auto b = flakepp::recompress::parse_flac(argv[2]);

        std::printf("%-18s %18s %18s\n", "field", argv[1], argv[2]);
        std::printf("%-18s %18d %18d\n", "channels",
                    a.channels, b.channels);
        std::printf("%-18s %18d %18d\n", "sample_rate",
                    a.sample_rate, b.sample_rate);
        std::printf("%-18s %18d %18d\n", "bits_per_sample",
                    a.bits_per_sample, b.bits_per_sample);
        std::printf("%-18s %18llu %18llu\n", "total_samples",
                    static_cast<unsigned long long>(a.total_samples),
                    static_cast<unsigned long long>(b.total_samples));
        std::printf("%-18s %18zu %18zu\n", "frames",
                    a.frames.size(), b.frames.size());
        std::printf("%-18s %18zu %18zu\n", "metadata_bytes",
                    a.metadata_blocks.size(), b.metadata_blocks.size());
        std::printf("%-18s %18s %18s\n", "md5",
                    a.md5.c_str(), b.md5.c_str());

        const bool md5_same = (a.md5 == b.md5);
        std::printf("\nMD5: %s\n", md5_same ? "identical" : "DIFFERS");
        return md5_same ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "flakepp_flacdiff: %s\n", e.what());
        return 1;
    }
}