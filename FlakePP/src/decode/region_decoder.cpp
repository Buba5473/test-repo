// Flake++ — region_decoder.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/region_decoder.hpp"

#include <algorithm>

namespace flakepp::decode {

RegionDecoder::RegionDecoder(StreamingDecoder& base, u64 start, u64 end)
    : base_(&base), start_(start), end_(end), pos_(start) {
    if (end_ <= start_) eof_ = true;
    if (!eof_) base_->seek(start);
}

RegionDecoder::RegionDecoder(std::span<const u8> native_flac,
                              u64 start, u64 end)
    : owned_(std::make_unique<StreamingDecoder>(native_flac)),
      base_(owned_.get()), start_(start), end_(end), pos_(start) {
    if (end_ <= start_) eof_ = true;
    if (!eof_) base_->seek(start);
}

RegionDecoder::~RegionDecoder() = default;

ProbeInfo RegionDecoder::info() const noexcept {
    return base_ ? base_->info() : ProbeInfo{};
}

Frame RegionDecoder::nextFrame() {
    if (eof_) return {};
    while (!base_->eof()) {
        Frame fr = base_->nextFrame();
        if (fr.channels == 0) { eof_ = true; return {}; }
        const u64 fs = base_->currentSample();
        const u64 fe = fs + static_cast<u64>(fr.block_size);
        if (fe <= start_) continue;
        if (fs >= end_)  { eof_ = true; return {}; }

        const u64 out_start = std::max(fs, start_);
        const u64 out_end   = std::min(fe, end_);
        const int n_out     = static_cast<int>(out_end - out_start);
        const std::size_t ch = static_cast<std::size_t>(fr.channels);

        if (out_start == fs && n_out == fr.block_size) {
            pos_ = out_end;
            return fr;
        }

        Frame out;
        out.channels        = fr.channels;
        out.bits_per_sample = fr.bits_per_sample;
        out.block_size      = n_out;
        out.samples.resize(static_cast<std::size_t>(n_out) * ch);
        const std::size_t skip = static_cast<std::size_t>(out_start - fs);
        const std::size_t take = static_cast<std::size_t>(n_out) * ch;
        std::copy_n(fr.samples.begin() + static_cast<std::ptrdiff_t>(skip * ch),
                    take, out.samples.begin());
        pos_ = out_end;
        return out;
    }
    eof_ = true;
    return {};
}

} // namespace flakepp::decode
