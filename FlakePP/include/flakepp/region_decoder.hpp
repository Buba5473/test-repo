// Flake++ — region_decoder.hpp
// Region-limited decoder wrapper: yields only frames within [start, end).
// Modeled on SFBAudioEngine's SFBAudioRegionDecoder.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/streaming_decoder.hpp"

#include <memory>
#include <span>

namespace flakepp::decode {

class RegionDecoder {
public:
    // Non-owning: caller keeps the base decoder alive.
    RegionDecoder(StreamingDecoder& base, u64 start, u64 end);

    // Owning: constructs its own StreamingDecoder over `native_flac`.
    RegionDecoder(std::span<const u8> native_flac, u64 start, u64 end);

    ~RegionDecoder();

    RegionDecoder(const RegionDecoder&)            = delete;
    RegionDecoder& operator=(const RegionDecoder&) = delete;

    // Returns the next frame clipped to [start, end).
    // Returns an empty Frame at end of region.
    [[nodiscard]] Frame nextFrame();

    [[nodiscard]] ProbeInfo info() const noexcept;
    [[nodiscard]] u64 start() const noexcept { return start_; }
    [[nodiscard]] u64 end()   const noexcept { return end_; }
    [[nodiscard]] u64 position() const noexcept { return pos_; }
    [[nodiscard]] bool eof() const noexcept { return eof_ || pos_ >= end_; }

private:
    StreamingDecoder*                 base_  = nullptr;
    std::unique_ptr<StreamingDecoder> owned_;
    u64 start_ = 0;
    u64 end_   = 0;
    u64 pos_   = 0;
    bool eof_  = false;
};

} // namespace flakepp::decode
