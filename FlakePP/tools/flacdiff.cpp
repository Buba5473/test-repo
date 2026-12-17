// Flake++ — tools/flacdiff.cpp
// Сравнивает два FLAC-файла: метаданные, кадры, MD5.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/core.hpp"
#include "flakepp/recompress.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/detmath.hpp"
#include "flakepp/io.hpp"
#include <unordered_map>

#include <cstdio>
#include <exception>

namespace {
// Empirical entropy of first-order differences (the thesis's error-entropy
// floor) vs the actually coded bits per sample. gap = coded - floor is a
// principled coding-efficiency indicator.
struct EntropyInfo { double floor_bits = 0.0; double coded_bits = 0.0; };
EntropyInfo entropy_of(const char* path) {
    EntropyInfo out;
    const auto bytes = flakepp::io::read_all(path);
    const auto ds = flakepp::decode::decode_stream(bytes);
    if (ds.channels <= 0 || ds.samples.size() < 2) return out;
    const std::size_t ch = static_cast<std::size_t>(ds.channels);
    std::unordered_map<flakepp::i32, std::size_t> hist;
    std::size_t n = 0;
    for (std::size_t c = 0; c < ch; ++c) {
        for (std::size_t i = ch; i < ds.samples.size(); i += ch) {
            ++hist[ds.samples[i] - ds.samples[i - ch]];
            ++n;
        }
    }
    if (n == 0) return out;
    double h = 0.0;
    for (const auto& kv : hist) {
        const double p = static_cast<double>(kv.second) / static_cast<double>(n);
        h -= p * flakepp::detmath::log2(p);
    }
    out.floor_bits = h;
    out.coded_bits = static_cast<double>(bytes.size()) * 8.0 /
                     static_cast<double>(ds.samples.size() / ch);
    return out;
}
} // namespace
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

        const auto ea = entropy_of(argv[1]);
const auto eb = entropy_of(argv[2]);
std::printf("%-18s %18.3f %18.3f\n", "entropy_d1_bits",
            ea.floor_bits, eb.floor_bits);
std::printf("%-18s %18.3f %18.3f\n", "coded_bits/sample",
            ea.coded_bits, eb.coded_bits);
std::printf("%-18s %18.3f %18.3f\n", "gap_to_floor",
            ea.coded_bits - ea.floor_bits,
            eb.coded_bits - eb.floor_bits);
// Zhao-2007 §2.1: code efficiency H/L and redundancy L-H.
std::printf("%-18s %17.1f%% %17.1f%%\n", "code_efficiency",
            ea.coded_bits > 0 ? 100.0 * ea.floor_bits / ea.coded_bits : 0.0,
            eb.coded_bits > 0 ? 100.0 * eb.floor_bits / eb.coded_bits : 0.0);
std::printf("%-18s %18.3f %18.3f\n", "redundancy",
            ea.coded_bits - ea.floor_bits,
            eb.coded_bits - eb.floor_bits);
const bool md5_same = (a.md5 == b.md5);
        std::printf("\nMD5: %s\n", md5_same ? "identical" : "DIFFERS");
        return md5_same ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "flakepp_flacdiff: %s\n", e.what());
        return 1;
    }
}