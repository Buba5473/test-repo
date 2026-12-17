// Flake++ — bitstream_msb.hpp
// MSB-first bit reader base. Single source of truth for the readers
// previously duplicated in alac_codec.cpp and shorten.cpp (the
// LSB-first counterpart lives in bitstream_lsb.hpp).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "flakepp/core.hpp"
#include <cstddef>
#include <span>
namespace flakepp::bitstream {
class MsbReaderBase {
protected:
    const u8*   data_    = nullptr;
    std::size_t size_    = 0;
    std::size_t bit_pos_ = 0;
public:
    MsbReaderBase() = default;
    MsbReaderBase(const u8* d, std::size_t n) noexcept
        : data_(d), size_(n) {}
    explicit MsbReaderBase(std::span<const u8> d) noexcept
        : data_(d.data()), size_(d.size()) {}
    [[nodiscard]] u32 read_bits(int n) {
        if (n < 0 || n > 32) {
            throw FormatError(
                "MsbReaderBase::read_bits: width out of range");
        }
        if (n == 0) return 0;
        if (bit_pos_ + static_cast<std::size_t>(n) > size_ * 8) {
            throw FormatError("MsbReaderBase: unexpected end of stream");
        }
        u32 v = 0;
        for (int i = 0; i < n; ++i) {
            const std::size_t byte = bit_pos_ >> 3;
            const int bit = 7 - static_cast<int>(bit_pos_ & 7u);
            v = (v << 1) | static_cast<u32>((data_[byte] >> bit) & 1u);
            ++bit_pos_;
        }
        return v;
    }
    [[nodiscard]] i32 read_signed(int n) {
        const u32 v = read_bits(n);
        if (n > 0 && n < 32 && (v & (1u << (n - 1)))) {
            return static_cast<i32>(v | ~((1u << n) - 1u));
        }
        return static_cast<i32>(v);
    }
    [[nodiscard]] bool eof() const noexcept {
        return bit_pos_ >= size_ * 8;
    }
    [[nodiscard]] std::size_t bit_position() const noexcept {
        return bit_pos_;
    }
    [[nodiscard]] std::size_t byte_position() const noexcept {
        return bit_pos_ >> 3;
    }
    void seek_bit(std::size_t p) noexcept { bit_pos_ = p; }
    void seek_byte(std::size_t p) noexcept { bit_pos_ = p * 8; }
};
} // namespace flakepp::bitstream
