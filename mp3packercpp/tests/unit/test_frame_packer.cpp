// ============================================================================
//  Unit tests for frame header parsing / serialization.
//  ---------------------------------------------------------------------------
//  License: MIT
// ============================================================================

#include "core/frame_packer.hpp"
#include "core/crc_table.hpp"

#include <gtest/gtest.h>

#include <array>

using namespace mp3packer;       // ByteView, kMaxFrameBytes, etc.
using namespace mp3packer::core; // FrameHeader, MpegVersion, etc.

TEST(FrameHeader, RoundTripMPEG1Stereo) {
    FrameHeader h{};
    h.version        = MpegVersion::Mpeg1;
    h.layer          = MpegLayer::Layer3;
    h.has_crc        = false;
    h.bitrate_idx    = 9;   // 128 kbps
    h.samplerate_idx = 0;   // 44100
    h.padding        = false;
    h.mode           = ChannelMode::Stereo;
    h.emphasis       = Emphasis::None;

    const auto word = h.to_u32();
    auto parsed = FrameHeader::from_u32(word);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->version,        MpegVersion::Mpeg1);
    EXPECT_EQ(parsed->layer,          MpegLayer::Layer3);
    EXPECT_EQ(parsed->bitrate_idx,    9u);
    EXPECT_EQ(parsed->samplerate_idx, 0u);
    EXPECT_EQ(parsed->mode,           ChannelMode::Stereo);
}

TEST(FrameHeader, RoundTripMPEG1Mono) {
    FrameHeader h{};
    h.version        = MpegVersion::Mpeg1;
    h.layer          = MpegLayer::Layer3;
    h.bitrate_idx    = 14;  // 320 kbps
    h.samplerate_idx = 1;   // 48000
    h.mode           = ChannelMode::Mono;

    auto parsed = FrameHeader::from_u32(h.to_u32());
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->mode, ChannelMode::Mono);
}

TEST(FrameHeader, FrameBytes128At44k) {
    FrameHeader h{};
    h.version        = MpegVersion::Mpeg1;
    h.layer          = MpegLayer::Layer3;
    h.bitrate_idx    = 9;
    h.samplerate_idx = 0;
    h.padding        = false;
    EXPECT_EQ(h.frame_bytes(), 417u);
}

TEST(FrameHeader, FrameBytes128At32kExact) {
    FrameHeader h{};
    h.version        = MpegVersion::Mpeg1;
    h.layer          = MpegLayer::Layer3;
    h.bitrate_idx    = 9;
    h.samplerate_idx = 2;   // 32000
    h.padding        = false;
    EXPECT_EQ(h.frame_bytes(), 576u);
}

TEST(FrameHeader, NoSyncRejected) {
    auto h = FrameHeader::from_u32(0x00000000u);
    EXPECT_FALSE(h.has_value());
}

TEST(FrameHeader, FreeFormatBitrateRejected) {
    FrameHeader h{};
    h.version        = MpegVersion::Mpeg1;
    h.layer          = MpegLayer::Layer3;
    h.bitrate_idx    = 0;   // free-format
    h.samplerate_idx = 0;
    auto parsed = FrameHeader::from_u32(h.to_u32());
    EXPECT_FALSE(parsed.has_value());
}

TEST(FrameHeader, ReservedBitrateRejected) {
    FrameHeader h{};
    h.version        = MpegVersion::Mpeg1;
    h.layer          = MpegLayer::Layer3;
    h.bitrate_idx    = 15;  // reserved
    h.samplerate_idx = 0;
    auto parsed = FrameHeader::from_u32(h.to_u32());
    EXPECT_FALSE(parsed.has_value());
}

TEST(FrameHeader, MainDataBytesLessThanFrame) {
    FrameHeader h{};
    h.version        = MpegVersion::Mpeg1;
    h.layer          = MpegLayer::Layer3;
    h.bitrate_idx    = 9;
    h.samplerate_idx = 0;
    h.mode           = ChannelMode::Stereo;
    EXPECT_LT(h.main_data_bytes(), h.frame_bytes());
    EXPECT_GT(h.main_data_bytes(), 300u);
}

TEST(FramePacker, CrcFallbackComputesFresh) {
    // Build a minimal valid DecodedFrame with has_crc = true
    // but frame.crc = nullopt. recompute_crc = false should
    // trigger the two-byte fallback (compute fresh).
    DecodedFrame frame{};
    frame.header.version        = MpegVersion::Mpeg1;
    frame.header.layer          = MpegLayer::Layer3;
    frame.header.has_crc        = true;
    frame.header.bitrate_idx    = 9;   // 128 kbps
    frame.header.samplerate_idx = 0;   // 44100 Hz
    frame.header.mode           = ChannelMode::Stereo;
    frame.header.padding        = false;
    frame.crc = std::nullopt;

    std::array<std::uint8_t, kMaxFrameBytes> buf{};
    FramePackerConfig pcfg;
    pcfg.recompute_crc = false;   // <- fallback path
    FramePacker packer{pcfg};

    auto rc = packer.pack_frame(
        frame, 0, std::span<std::uint8_t>{buf});
    ASSERT_TRUE(rc.has_value());
    EXPECT_EQ(packer.stats().crc_fallback_computed, 1u);
    EXPECT_EQ(packer.stats().crc_recomputed, 0u);

    const std::uint16_t crc =
        (static_cast<std::uint16_t>(buf[4]) << 8) | buf[5];
    EXPECT_NE(crc, 0u);   // computed checksum is nonzero
}

TEST(FramePacker, CrcPreservedWhenRecomputeOff) {
    // Same frame but with a source CRC present; recompute_crc
    // false should preserve it verbatim, no fallback.
    DecodedFrame frame{};
    frame.header.version        = MpegVersion::Mpeg1;
    frame.header.layer          = MpegLayer::Layer3;
    frame.header.has_crc        = true;
    frame.header.bitrate_idx    = 9;
    frame.header.samplerate_idx = 0;
    frame.header.mode           = ChannelMode::Stereo;
    frame.crc = static_cast<std::uint16_t>(0x1234u);

    std::array<std::uint8_t, kMaxFrameBytes> buf{};
    FramePackerConfig pcfg;
    pcfg.recompute_crc = false;
    FramePacker packer{pcfg};

    auto rc = packer.pack_frame(
        frame, 0, std::span<std::uint8_t>{buf});
    ASSERT_TRUE(rc.has_value());
    EXPECT_EQ(packer.stats().crc_fallback_computed, 0u);
    const std::uint16_t crc =
        (static_cast<std::uint16_t>(buf[4]) << 8) | buf[5];
    EXPECT_EQ(crc, 0x1234u);
}

TEST(FramePacker, CrcMismatchDetected) {
    // Wrong CRC + recompute_crc=false => pack_frame writes the
    // supplied value verbatim, then verify_round_trip=true
    // recomputes it from the produced bytes and detects the
    // mismatch. Without real CRC verification in
    // verify_packed_frame() this test would silently pass with
    // a corrupted frame.
    DecodedFrame frame{};
    frame.header.version        = MpegVersion::Mpeg1;
    frame.header.layer          = MpegLayer::Layer3;
    frame.header.has_crc        = true;
    frame.header.bitrate_idx    = 9;
    frame.header.samplerate_idx = 0;
    frame.header.mode           = ChannelMode::Stereo;
    frame.crc = static_cast<std::uint16_t>(0xDEADu);

    std::array<std::uint8_t, kMaxFrameBytes> buf{};
    FramePackerConfig pcfg;
    pcfg.recompute_crc     = false;
    pcfg.verify_round_trip = true;
    FramePacker packer{pcfg};

    auto rc = packer.pack_frame(
        frame, 0, std::span<std::uint8_t>{buf});
    ASSERT_FALSE(rc.has_value());
    EXPECT_EQ(rc.error(), FrameError::CrcMismatch);
}

TEST(FrameHeader, IsStructurallyValidRejectsReserved) {
    FrameHeader h{};
    h.version = MpegVersion::Reserved;
    EXPECT_FALSE(h.is_structurally_valid());
    h.version = MpegVersion::Mpeg1;
    h.layer = MpegLayer::Layer2;
    EXPECT_FALSE(h.is_structurally_valid());
    h.layer = MpegLayer::Layer3;
    h.bitrate_idx = 0;
    EXPECT_FALSE(h.is_structurally_valid());
    h.bitrate_idx = 15;
    EXPECT_FALSE(h.is_structurally_valid());
    h.bitrate_idx = 9;
    h.samplerate_idx = 3;
    EXPECT_FALSE(h.is_structurally_valid());
    h.samplerate_idx = 0;
    h.emphasis = Emphasis::Reserved;
    EXPECT_FALSE(h.is_structurally_valid());
    h.emphasis = Emphasis::None;
    EXPECT_TRUE(h.is_structurally_valid());
}

// -----------------------------------------------------------------
//  CRC-16 coverage regression (ISO/IEC 11172-3 §2.4.1.4 / LAME).
//  The CRC protects header bytes 2..3 (bitrate_index..emphasis) plus
//  side info — NOT sync/version/layer/protection. Toggling the
//  protection bit (byte 1) must not change the computed CRC.
// -----------------------------------------------------------------
TEST(FrameCrc, CoversOnlyLastTwoHeaderBytes) {
const std::array<u8, 4> a{0xFF, 0xFB, 0x90, 0x00};
const std::array<u8, 4> b{0xFF, 0xFA, 0x90, 0x00};  // protection bit differs
const std::array<u8, 32> si{};
EXPECT_EQ(crc16::frame_crc(a.data(), si.data(), si.size()),
crc16::frame_crc(b.data(), si.data(), si.size()));
}