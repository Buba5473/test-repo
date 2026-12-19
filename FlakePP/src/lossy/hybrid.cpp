// Flake++ — hybrid.cpp
// WavPack-inspired hybrid correction sidecar (v1 raw + v2 Rice-coded).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/lossy/hybrid.hpp"
#include "flakepp/bytes.hpp"
#include "flakepp/entropy.hpp"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace flakepp::lossy::hybrid {

namespace {

constexpr std::size_t kHeaderBytes      = 20;    // magic(4)+ver(4)+ch(4)+sr(4)+n(4)
constexpr std::size_t kRiceBlockSamples = 1024;  // per-block Rice parameter

} // namespace

bool has_lossy_distortion(const HybridCorrection& corr) {
    for (i32 d : corr.deltas) {
        if (d != 0) return true;
    }
    return false;
}

HybridCorrection compute_hybrid(std::span<const i32> original,
                                 std::span<const i32> lossy) {
    HybridCorrection out;
    const std::size_t n = std::min(original.size(), lossy.size());
    out.deltas.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        // 64-bit intermediate: the invariant says |delta| <= 2^k where
        // k is the wasted-bit count, so the cast never truncates in
        // practice; the wide form is defensive.
        out.deltas[i] = static_cast<i32>(
            static_cast<i64>(original[i]) - static_cast<i64>(lossy[i]));
    }
    return out;
}

void apply_hybrid(std::span<i32> lossy, const HybridCorrection& corr) {
    const std::size_t n = std::min(lossy.size(), corr.deltas.size());
    for (std::size_t i = 0; i < n; ++i) {
        lossy[i] = static_cast<i32>(
            static_cast<i64>(lossy[i]) + static_cast<i64>(corr.deltas[i]));
    }
}

void write_correction_file(const std::filesystem::path& path,
                            const HybridCorrection& corr,
                            int channels, int sample_rate) {
    auto parent = path.parent_path();
    if (!parent.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw IoError("hybrid: cannot open " + path.string());
    }

    // Header.
    std::vector<u8> hdr;
    hdr.reserve(kHeaderBytes);
    hdr.push_back('F'); hdr.push_back('C');
    hdr.push_back('O'); hdr.push_back('R');
    bytes::append_le32(hdr, kFormatVersion);
    bytes::append_le32(hdr, static_cast<u32>(channels));
    bytes::append_le32(hdr, static_cast<u32>(sample_rate));
    bytes::append_le32(hdr, static_cast<u32>(corr.deltas.size()));
    out.write(reinterpret_cast<const char*>(hdr.data()),
              static_cast<std::streamsize>(hdr.size()));

    // Body: Rice-coded blocks. Each block starts with a 4-bit Rice
    // parameter (0..14), followed by Rice-coded signed deltas.
    std::vector<u8> body;
BitWriter bw(body);
entropy::RecursiveRiceState rstate; // carried across blocks
for (std::size_t i = 0; i < corr.deltas.size();
         i += kRiceBlockSamples) {
        const std::size_t n = std::min(kRiceBlockSamples,
                                       corr.deltas.size() - i);
        std::span<const i32> chunk(corr.deltas.data() + i, n);
        const int k = entropy::find_rice_param_recursive_stateful(chunk, rstate);
        bw.write_bits(static_cast<u32>(k), 4);
        bw.write_rice_signed_batch(chunk, k);
    }
    bw.flush();

    out.write(reinterpret_cast<const char*>(body.data()),
              static_cast<std::streamsize>(body.size()));
    if (!out) {
        throw IoError("hybrid: write failed for " + path.string());
    }
}

HybridCorrection read_correction_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw IoError("hybrid: cannot open " + path.string());

    u8 hdr[kHeaderBytes];
    if (!in.read(reinterpret_cast<char*>(hdr), kHeaderBytes)) {
        throw FormatError("hybrid: truncated header");
    }
    if (std::memcmp(hdr, "FCOR", 4) != 0) {
        throw FormatError("hybrid: bad magic");
    }
    const u32 version     = bytes::rd_le32(hdr + 4);
    const u32 channels    = bytes::rd_le32(hdr + 8);
    const u32 sample_rate = bytes::rd_le32(hdr + 12);
    const u32 n           = bytes::rd_le32(hdr + 16);

    HybridCorrection out;
    out.channels    = static_cast<int>(channels);
    out.sample_rate = static_cast<int>(sample_rate);
    if (version == 1) {
        // Sanity: v1 body is exactly n * 4 bytes.
        const auto cur = in.tellg();
        in.seekg(0, std::ios::end);
        const auto endp = in.tellg();
        in.seekg(cur);
        if (static_cast<u64>(n) * 4 > static_cast<u64>(endp - cur)) {
            throw FormatError("hybrid: v1 sample count exceeds file");
        }
        out.deltas.resize(n);
        // Legacy raw i32 body.
        std::vector<u8> body(static_cast<std::size_t>(n) * 4);
        if (!in.read(reinterpret_cast<char*>(body.data()),
                     static_cast<std::streamsize>(body.size()))) {
            throw FormatError("hybrid: truncated v1 body");
        }
        for (u32 i = 0; i < n; ++i) {
            out.deltas[i] = static_cast<i32>(
                bytes::rd_le32(body.data() + i * 4));
        }
        return out;
    }

    if (version != 2) {
        throw FormatError("hybrid: unknown format version " +
                          std::to_string(version));
    }

    // Version 2: Rice-coded blocks.
    const std::streampos body_start = in.tellg();
    in.seekg(0, std::ios::end);
    const std::streampos end_pos = in.tellg();
    in.seekg(body_start);
    const std::size_t body_size =
        static_cast<std::size_t>(end_pos - body_start);
    std::vector<u8> body(body_size);
    if (!in.read(reinterpret_cast<char*>(body.data()),
                 static_cast<std::streamsize>(body.size()))) {
        throw FormatError("hybrid: truncated v2 body");
    }

    if (static_cast<u64>(n) > static_cast<u64>(body.size()) * 8 + 1024) {
        throw FormatError("hybrid: v2 sample count exceeds body capacity");
    }
    out.deltas.resize(n);
    BitReader br(body.data(), body.size());
    std::size_t pos = 0;
    while (pos < n) {
        const std::size_t chunk_n = std::min(kRiceBlockSamples,
                                             static_cast<std::size_t>(n) - pos);
        const int k = static_cast<int>(br.read_bits(4));
        if (k > 14) {
            throw FormatError("hybrid: invalid Rice parameter in sidecar");
        }
        for (std::size_t j = 0; j < chunk_n; ++j) {
            out.deltas[pos + j] = br.read_rice_signed(k);
        }
        pos += chunk_n;
    }
    return out;
}

} // namespace flakepp::lossy::hybrid

