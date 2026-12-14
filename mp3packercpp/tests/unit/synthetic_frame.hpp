// ============================================================================
//  tests/unit/synthetic_frame.hpp — shared test helper
//  ---------------------------------------------------------------------------
//  Single source of truth for the "empty MPEG-1 Layer III frame" fixture
//  used across test_parse / test_parser_robustness / test_determinism /
//  test_streaming. Previously duplicated verbatim in four test files.
//
//  The frame has a valid header, zero side info, zero main data.
//  Structurally valid: Mp3Parser accepts it, BitReader reads cleanly.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_TESTS_UNIT_SYNTHETIC_FRAME_HPP
#define MP3PACKER_TESTS_UNIT_SYNTHETIC_FRAME_HPP

#include "core/frame_packer.hpp"
#include "core/types.hpp"

#include <cstdint>
#include <vector>

namespace mp3packer::test {

[[nodiscard]] inline std::vector<std::uint8_t>
make_frame(core::ChannelMode mode = core::ChannelMode::Stereo)
{
    core::FrameHeader h{};
    h.version        = core::MpegVersion::Mpeg1;
    h.layer          = core::MpegLayer::Layer3;
    h.has_crc        = false;
    h.bitrate_idx    = 9;    // 128 kbps
    h.samplerate_idx = 0;    // 44100 Hz
    h.padding        = false;
    h.mode           = mode;
    h.emphasis       = core::Emphasis::None;

    std::vector<std::uint8_t> buf(h.frame_bytes(), 0);
    const std::uint32_t word = h.to_u32();
    buf[0] = static_cast<std::uint8_t>(word >> 24);
    buf[1] = static_cast<std::uint8_t>(word >> 16);
    buf[2] = static_cast<std::uint8_t>(word >>  8);
    buf[3] = static_cast<std::uint8_t>(word      );
    return buf;
}


/// Concatenate `n` empty 128 kbps / 44.1 kHz frames into a stream.
/// Single source of truth — previously duplicated verbatim in
/// test_determinism, test_fill_reservoir and test_streaming.
[[nodiscard]] inline std::vector<std::uint8_t>
make_stream(std::size_t n)
{
    std::vector<std::uint8_t> s;
    s.reserve(n * 417u);
    for (std::size_t i = 0; i < n; ++i) {
        const auto f = make_frame();
        s.insert(s.end(), f.begin(), f.end());
    }
    return s;
}
} // namespace mp3packer::test

#endif // MP3PACKER_TESTS_UNIT_SYNTHETIC_FRAME_HPP