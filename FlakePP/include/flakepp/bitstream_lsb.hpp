// Flake++ — bitstream_lsb.hpp
// LSB-first bit reader base. Single source of truth for the
// LSB-first readers previously duplicated in tak_decode.cpp,
// wavpack.cpp and wma_lossless_common.hpp.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <cstddef>
#include <span>

namespace flakepp::bitstream {

class LsbReaderBase {
protected:
    const u8*   data_    = nullptr;
    std::size_t size_    = 0;
    std::size_t bit_pos_ = 0;

public:
    LsbReaderBase() = default;
    LsbReaderBase(const u8* data, std::size_t size) noexcept
        : data_(data), size_(size) {}
    explicit LsbReaderBase(std::span<const u8> data) noexcept
        : data_(data.data()), size_(data.size()) {}

    [[nodiscard]] bool eof() const noexcept {
        return bit_pos_ >= size_ * 8;
    }
    [[nodiscard]] std::size_t bit_position() const noexcept {
        return bit_pos_;
    }
    [[nodiscard]] std::size_t byte_position() const noexcept {
        return bit_pos_ >> 3;
    }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] const u8* data() const noexcept { return data_; }

    void seek_byte(std::size_t pos) noexcept { bit_pos_ = pos * 8; }
    void seek_bit(std::size_t pos) noexcept { bit_pos_ = pos; }
    void align_to_byte() noexcept {
        bit_pos_ = (bit_pos_ + 7) & ~static_cast<std::size_t>(7);
    }

    [[nodiscard]] u32 read_bits(int n) {
        if (n < 0 || n > 32) {
            throw FormatError(
                "LsbReaderBase::read_bits: width out of range");
        }
        if (n == 0) return 0;
        if (bit_pos_ + static_cast<std::size_t>(n) > size_ * 8) {
            throw FormatError("LsbReaderBase: unexpected end of stream");
        }
        u32 v = 0;
        for (int i = 0; i < n; ++i) {
            const std::size_t byte = bit_pos_ >> 3;
            const int         bit  = static_cast<int>(bit_pos_ & 7u);
            v |= static_cast<u32>((data_[byte] >> bit) & 1u)
                 << static_cast<unsigned>(i);
            ++bit_pos_;
        }
        return v;
    }

    [[nodiscard]] i32 read_signed(int n) {
        const u32 v = read_bits(n);
        if (n < 32 && (v & (1u << (n - 1)))) {
            return static_cast<i32>(v | ~((1u << n) - 1u));
        }
        return static_cast<i32>(v);
    }

    [[nodiscard]] u32 read_unary(u32 limit = 0xFFFFFFFFu) {
        u32 count = 0;
        while (read_bits(1) == 0) {
            ++count;
            if (count > limit) {
                throw FormatError(
                    "LsbReaderBase: unary run exceeds limit");
            }
        }
        return count;
    }
};

} // namespace flakepp::bitstream
