// Flake++ — seektable.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/seektable.hpp"
#include "flakepp/core.hpp"
#include "flakepp/bytes.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

namespace flakepp::metadata::seektable {

namespace {

u64 rd_be64(const u8* p) {
    return bytes::rd_be64(p);
}

u16 rd_be16(const u8* p) {
    return bytes::rd_be16(p);
}

} // namespace

std::vector<u8> serialize_body(const std::vector<SeekPoint>& points) {
    std::vector<u8> out;
    out.reserve(points.size() * 18);
    for (const auto& p : points) {
        bytes::append_be64(out, p.sample_number);
        bytes::append_be64(out, p.stream_offset);
        bytes::append_be16(out, p.frame_samples);
    }
    return out;
}

std::vector<SeekPoint> parse_body(std::span<const u8> data) {
    if (data.size() % 18 != 0)
        throw FormatError("seektable: body size not a multiple of 18");
    std::vector<SeekPoint> out;
    out.reserve(data.size() / 18);
    for (std::size_t i = 0; i + 18 <= data.size(); i += 18) {
        SeekPoint p;
        p.sample_number = rd_be64(data.data() + i);
        p.stream_offset = rd_be64(data.data() + i + 8);
        p.frame_samples = rd_be16(data.data() + i + 16);
        out.push_back(p);
    }
    return out;
}

std::vector<SeekPoint> pick_evenly(const std::vector<SeekPoint>& candidates,
                                   std::size_t n_points,
                                   u64 total_samples) {
    std::vector<SeekPoint> out;
    if (candidates.empty() || n_points == 0 || total_samples == 0) return out;

    out.reserve(n_points);
    std::size_t ci = 0;
    for (std::size_t k = 0; k < n_points; ++k) {
        const u64 target = (total_samples * k) / n_points;
        while (ci + 1 < candidates.size() &&
               candidates[ci + 1].sample_number <= target) {
            ++ci;
        }
        // Avoid duplicate points for the same target.
        if (!out.empty() &&
            out.back().sample_number == candidates[ci].sample_number) {
            continue;
        }
        out.push_back(candidates[ci]);
    }

    // libFLAC 1.5.0 semantics (RFC 9639 §8.5): points whose
    // sample_number exceeds total_samples are placeholders.
    // A placeholder is encoded as sample_number = 2^64-1 with all
    // other fields zeroed.
    for (auto& pt : out) {
        if (pt.sample_number > total_samples) {
            pt.sample_number = std::numeric_limits<u64>::max();
            pt.stream_offset = 0;
            pt.frame_samples = 0;
        }
    }
    return out;
}

} // namespace flakepp::metadata::seektable