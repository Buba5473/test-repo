// ============================================================================
//  Unit tests for BitReader / BitWriter state machine.
//  ---------------------------------------------------------------------------
//  Регресс-тесты на ранее исправленные баги:
//    * skip() не загружал current_byte_ при bit_pos_ == 0;
//    * skip() не проверял byte_pos_ + whole > data_.size();
//    * bit_position() возвращал byte_pos_ * 8 + bit_pos_ (off-by-8);
//    * read(32) at EOF использовал result << 32 — UB;
//    * peek()/peek32() должны корректно восстанавливать состояние.
//
//  License: MIT
// ============================================================================

#include "core/huffman.hpp"

#include <gtest/gtest.h>

#include <array>

using namespace mp3packer::core;

TEST(BitReader, ReadSequentialBits) {
    const std::array<std::uint8_t, 2> buf{0xAA, 0xF0};
    BitReader r{std::span<const std::uint8_t>{buf}};

    EXPECT_EQ(r.read(4), 0xAu);
    EXPECT_EQ(r.read(4), 0xAu);
    EXPECT_EQ(r.read(8), 0xF0u);
    EXPECT_TRUE(r.ok());
}

TEST(BitReader, SkipReadConsistency) {
    const std::array<std::uint8_t, 1> buf{0xD6};
    BitReader r{std::span<const std::uint8_t>{buf}};

    r.skip(3);
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.read(5), 0b10110u);
    EXPECT_TRUE(r.ok());
}

TEST(BitReader, SkipAcrossByteBoundary) {
    const std::array<std::uint8_t, 3> buf{0xAA, 0x55, 0xAA};
    BitReader r{std::span<const std::uint8_t>{buf}};

    r.skip(10);
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(r.read(6), 0b010101u);
    EXPECT_TRUE(r.ok());
}

TEST(BitReader, BitPositionAligned) {
    const std::array<std::uint8_t, 4> buf{0, 0, 0, 0};
    BitReader r{std::span<const std::uint8_t>{buf}};

    EXPECT_EQ(r.bit_position(), 0u);
    (void)r.read(8);
    EXPECT_EQ(r.bit_position(), 8u);
    (void)r.read(8);
    EXPECT_EQ(r.bit_position(), 16u);
}

TEST(BitReader, BitPositionMidByte) {
    const std::array<std::uint8_t, 4> buf{0, 0, 0, 0};
    BitReader r{std::span<const std::uint8_t>{buf}};

    (void)r.read(3);
    EXPECT_EQ(r.bit_position(), 3u);
    (void)r.read(5);
    EXPECT_EQ(r.bit_position(), 8u);
    (void)r.read(1);
    EXPECT_EQ(r.bit_position(), 9u);
}

TEST(BitReader, PeekDoesNotAdvance) {
    const std::array<std::uint8_t, 2> buf{0xAB, 0xCD};
    BitReader r{std::span<const std::uint8_t>{buf}};

    EXPECT_EQ(r.peek(8), 0xABu);
    EXPECT_EQ(r.bit_position(), 0u);
    EXPECT_EQ(r.read(8), 0xABu);
    EXPECT_EQ(r.read(8), 0xCDu);
}

TEST(BitReader, Peek32DoesNotAdvance) {
    const std::array<std::uint8_t, 4> buf{0xDE, 0xAD, 0xBE, 0xEF};
    BitReader r{std::span<const std::uint8_t>{buf}};

    EXPECT_EQ(r.peek32(32), 0xDEADBEEFu);
    EXPECT_EQ(r.bit_position(), 0u);
}

TEST(BitReader, ReadPastEndReportsError) {
    const std::array<std::uint8_t, 1> buf{0xFF};
    BitReader r{std::span<const std::uint8_t>{buf}};

    (void)r.read(8);
    EXPECT_TRUE(r.ok());
    (void)r.read(8);
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.error(), HuffmanError::BitstreamTruncated);
}

TEST(BitReader, ReadExactly32AtEofReturnsZero) {
    // Regression: read(32) at EOF used `result << 32` — UB.
    const std::array<std::uint8_t, 0> empty{};
    BitReader r{std::span<const std::uint8_t>{empty}};
    EXPECT_EQ(r.read(32), 0u);
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.error(), HuffmanError::BitstreamTruncated);
}

TEST(BitReader, SkipPastEndReportsError) {
    // Regression: skip(16) on a 2-byte buffer at position 8 used to
    // advance byte_pos_ past data_.size() without setting error_.
    const std::array<std::uint8_t, 2> buf{0xFF, 0xFF};
    BitReader r{std::span<const std::uint8_t>{buf}};

    r.skip(8);
    EXPECT_TRUE(r.ok());
    r.skip(16);
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.error(), HuffmanError::BitstreamTruncated);
}

TEST(BitWriter, WriteReadRoundTrip) {
    std::array<std::uint8_t, 4> buf{};
    BitWriter w{std::span<std::uint8_t>{buf}};
    w.write(0b1010u, 4);
    w.write(0b110011u, 6);
    w.flush();
    EXPECT_TRUE(w.ok());

    BitReader r{std::span<const std::uint8_t>{buf}};
    EXPECT_EQ(r.read(4), 0b1010u);
    EXPECT_EQ(r.read(6), 0b110011u);
}

TEST(BitWriter, AlignPadsWithZeros) {
    std::array<std::uint8_t, 2> buf{0xFF, 0xFF};
    BitWriter w{std::span<std::uint8_t>{buf}};
    w.write(0b101u, 3);
    w.align_to_byte();
    EXPECT_EQ(buf[0] & 0x1Fu, 0u);
}

TEST(BitWriter, BytePositionTracksFlush) {
    std::array<std::uint8_t, 2> buf{};
    BitWriter w{std::span<std::uint8_t>{buf}};
    EXPECT_EQ(w.byte_position(), 0u);
    w.write(0xFFu, 8);
    EXPECT_EQ(w.byte_position(), 1u);
    w.write(0x01u, 1);
    EXPECT_EQ(w.byte_position(), 1u);
    w.flush();
    EXPECT_EQ(w.byte_position(), 2u);
}