// Flake++ — bitstream.cpp
// Реализация битового писателя и читателя FLAC.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/core.hpp"

#include <cassert>
#include <algorithm>
#include <array>

namespace flakepp {

// ===========================================================================
// BitWriter
// ===========================================================================

void BitWriter::write_bits(u32 value, int bits) {
    assert(bits >= 1 && bits <= 32);
    if (bits < 1 || bits > 32) {
        throw FlakeError(
            "BitWriter::write_bits: bits out of range "
            "(expected 1..32)",
            ErrorCode::Internal);
    }
    if (bits < 32) {
        value &= (1u << bits) - 1u;
    }
    bit_buf_ = (bit_buf_ << bits) | value;
    bit_cnt_ += bits;
    bit_pos_ += static_cast<std::size_t>(bits);

    while (bit_cnt_ >= 8) {
        bit_cnt_ -= 8;
        out_.push_back(static_cast<u8>((bit_buf_ >> bit_cnt_) & 0xFFu));
    }
    // Оставляем в буфере только младшие bit_cnt_ бит, чтобы избежать
    // накопления мусора выше.
    if (bit_cnt_ > 0) {
        bit_buf_ &= (u64{1} << bit_cnt_) - 1u;
    } else {
        bit_buf_ = 0;
    }
}

void BitWriter::write_signed(i32 value, int bits) {
    // Debug-time validation: the value must fit in `bits`
    // two's-complement bits. bit_width_signed() in core.hpp
    // is otherwise unused by the codec (marked );
    // this is its intended integration point. Both asserts
    // compile to nothing in release builds (NDEBUG).
    assert(bits >= 1 && bits <= 32);
    assert(bits == 32 || flakepp::bit_width_signed(value) <= bits);
    write_bits(static_cast<u32>(value), bits);
}

void BitWriter::write_unary(u32 value) {
    while (value >= 32) {
        write_bits(0u, 32);
        value -= 32;
    }
    if (value > 0) {
        write_bits(0u, static_cast<int>(value));
    }
    write_bits(1u, 1);
}

void BitWriter::write_rice_unsigned(u32 value, int param) {
    if (param < 0 || param > 30) {
        throw FlakeError(
            "BitWriter::write_rice_unsigned: param out of range "
            "(expected 0..30)",
            ErrorCode::Internal);
    }
    const u32 msbs = value >> param;
    const u32 lsbs = (param > 0) ? (value & ((1u << param) - 1u)) : 0u;
    write_unary(msbs);
    if (param > 0) {
        write_bits(lsbs, param);
    }
}

void BitWriter::write_rice_signed(i32 value, int param) {
    write_rice_unsigned(zigzag_encode(value), param);
}

void BitWriter::write_rice_signed_batch(
    std::span<const i32> values, int param) {
    if (param < 0 || param > 30) {
        throw FlakeError(
            "BitWriter::write_rice_signed_batch: param out of range "
            "(expected 0..30)",
            ErrorCode::Internal);
    }
    constexpr std::size_t kBatch = 64;
    const u32 suffix_mask = (param > 0)
        ? ((1u << param) - 1u) : 0u;
    // [1][param suffix bits]: folding the unary prefix and the
    // suffix into one write_bits() call needs this pre-computed
    // prefix, OR'd with the low param bits of each zigzag value.
    const u32 prefix_base = 1u << param;
    std::array<u32, kBatch> zig{};
    std::size_t i = 0;
    while (i < values.size()) {
        const std::size_t n = std::min(kBatch,
                                        values.size() - i);
        for (std::size_t k = 0; k < n; ++k) {
            zig[k] = zigzag_encode(values[i + k]);
        }
        for (std::size_t k = 0; k < n; ++k) {
            const u32 z = zig[k];
            const u32 msbs = z >> param;
            const u32 combined = prefix_base | (z & suffix_mask);
            // Fast path: fold the unary prefix, the terminating
            // one-bit, and the param-bit suffix into a single
            // write_bits() call. The emitted sequence is
            // [msbs zeros][1][param suffix bits], identical to
            // the slow path below.
            if (msbs <= 31u - static_cast<u32>(param)) {
                write_bits(combined,
                           static_cast<int>(msbs) + 1 + param);
            } else {
                write_unary(msbs);
                if (param > 0) write_bits(z & suffix_mask, param);
            }
        }
        i += n;
    }
}

void BitWriter::align_to_byte() {
    const int rem = bit_cnt_ & 7;
    if (rem != 0) {
        write_bits(0u, 8 - rem);
    }
}

void BitWriter::flush() {
    if (bit_cnt_ > 0) {
        const int pad = (8 - (bit_cnt_ & 7)) & 7;
        if (pad > 0) {
            write_bits(0u, pad);
        }
        // После write_bits(bits<=7) цикл гарантированно опустошает буфер.
    }
    bit_buf_ = 0;
    bit_cnt_ = 0;
}

// ===========================================================================
// BitReader
// ===========================================================================

void BitReader::refill() {
    // Загружаем байты, пока в буфере есть место (не более 56 бит, чтобы
    // гарантированно вместить ещё 8 без переполнения u64).
    while (bit_cnt_ <= 56 && byte_pos_ < size_) {
        bit_buf_ = (bit_buf_ << 8) | static_cast<u64>(data_[byte_pos_++]);
        bit_cnt_ += 8;
    }
    // Маскируем буфер, чтобы старшие биты не влияли на чтение.
    // При bit_cnt_ == 64 маска (1u64 << 64) - 1 невыразима, но все
    // 64 бита значащие — маскирование не требуется.
    if (bit_cnt_ < 64) {
        bit_buf_ &= (bit_cnt_ > 0) ? ((u64{1} << bit_cnt_) - 1u) : 0u;
    }
}

u32 BitReader::read_bits(int bits) {
assert(bits >= 1 && bits <= 32);
if (bits < 1 || bits > 32) {
throw FormatError(
"BitReader::read_bits: bits out of range (expected 1..32)");
}
if (bit_cnt_ < bits) {
        refill();
    }
    if (bit_cnt_ < bits) {
        throw FormatError("BitReader: unexpected end of stream");
    }
    bit_cnt_ -= bits;
    bit_pos_ += static_cast<std::size_t>(bits);
    const u32 mask = (bits == 32) ? 0xFFFFFFFFu : ((1u << bits) - 1u);
    return static_cast<u32>((bit_buf_ >> bit_cnt_) & mask);
}

i32 BitReader::read_signed(int bits) {
    u32 v = read_bits(bits);
    if (bits < 32 && (v & (1u << (bits - 1)))) {
        v |= ~((1u << bits) - 1u);
    }
    return static_cast<i32>(v);
}

u32 BitReader::read_unary() {
    u32 count = 0;
    for (;;) {
        if (bit_cnt_ == 0) {
            refill();
            if (bit_cnt_ == 0) {
                throw FormatError("BitReader: unexpected end of stream");
            }
        }
        --bit_cnt_;
        ++bit_pos_;
        const u32 bit = static_cast<u32>((bit_buf_ >> bit_cnt_) & 1u);
        if (bit != 0) break;
        ++count;
    }
    return count;
}

u32 BitReader::read_rice_unsigned(int param) {
if (param < 0 || param > 30) {
throw FormatError(
"BitReader::read_rice_unsigned: param out of range");
}
const u32 msbs = read_unary();
if (param > 0 && msbs > (0xFFFFFFFFu >> param)) {
throw FormatError(
"BitReader: Rice quotient overflows u32 (corrupt stream)");
}
const u32 lsbs = (param > 0) ? read_bits(param) : 0u;
return (msbs << param) | lsbs;
}


i32 BitReader::read_rice_signed(int param) {
    return zigzag_decode(read_rice_unsigned(param));
}

void BitReader::align_to_byte() {
    const int rem = static_cast<int>(bit_pos_ & 7u);
    if (rem == 0) return;
    const int skip = 8 - rem;
    if (bit_cnt_ < skip) {
        refill();
    }
    if (bit_cnt_ < skip) {
        throw FormatError("BitReader: unexpected end of stream during align");
    }
    bit_cnt_ -= skip;
    bit_pos_ += static_cast<std::size_t>(skip);
}

} // namespace flakepp