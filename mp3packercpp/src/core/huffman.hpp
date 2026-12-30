// ============================================================================
//  mp3packercpp — Huffman recompression engine for MPEG-1/2 Layer III
//  ---------------------------------------------------------------------------
//  This header defines the complete Huffman coding / decoding / recompression
//  pipeline used by the lossless MP3 optimizer.
//
//  Background
//  ----------
//  MPEG-1/2 Layer III encodes quantized spectral coefficients using one of
//  34 predefined Huffman code tables. Each granule-channel's
//  big_values area is split into up to THREE regions (region0/1/2),
//  each coded with its own table (table_select / _b / _c); the
//  count1 tail uses one of two special quad tables (A or B).
//
//  References
//  ----------
//    - ISO/IEC 11172-3:1993, §2.4.2.7 (Huffman coding), Tables B.7
//    - ISO/IEC 13818-3:1998, §2.4.2.7 (MPEG-2 LSF extension)
//    - "mp3packer" by Reed Wilson — Huffman recompression heuristics
//
//  License: MIT
// ============================================================================
#ifndef MP3PACKER_CORE_HUFFMAN_HPP
#define MP3PACKER_CORE_HUFFMAN_HPP

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
//  Project headers
// ---------------------------------------------------------------------------
#include "core/bit_reservoir.hpp"
#include "core/types.hpp"

namespace mp3packer::core {

// ============================================================================
//  Compile-time constants
// ============================================================================

inline constexpr std::size_t kNumHuffmanTables = 34;
inline constexpr std::uint32_t kFastLookupBits = 10;
inline constexpr std::size_t kFastLookupSize =
    std::size_t{1} << kFastLookupBits;

/// Huffman decode-table entry: 3 bytes (length, |x|, |y|).
/// The canonical data source is `mp3packer_mp3_huff_*` from
/// `core/huffman_tables.h`; the constexpr adapter in
/// `core/huffman_tables.cpp` expands it into the fast lookup table.
/// `length == 0` marks an unused entry, `length == 0xFF` marks a
/// codeword longer than kFastLookupBits.

inline constexpr std::uint8_t kCount1TableA = 32;
inline constexpr std::uint8_t kCount1TableB = 33;

/// Upper bound of any decodable |x|/|y| (15 + 2^13 - 1). Enforced
/// by decode_pair() after linbits extension; also usable by
/// external callers validating whole streams.
inline constexpr std::int32_t kMaxHuffmanValue = 15 + (1 << 13) - 1;

inline constexpr std::size_t kMaxBigValues = 288;
inline constexpr std::size_t kMaxCount1Quads = 144;
inline constexpr std::uint8_t kInvalidTable = 0xFF;

/// Sentinel returned by every cost kernel when a pair cannot
/// be represented by the table. Single source of the value;
/// simd::kImpossibleCost is pinned to it by static_assert.
inline constexpr std::size_t kImpossibleCost =
    std::numeric_limits<std::size_t>::max();

/// Maximum escape extension of a linbits table: (1 << linbits) - 1, or 0.
/// Single source for bit_cost(), encode_pair(), encode_big_values_batched()
/// and candidate_tables_for() — the four scalar sites previously open-coded
/// this expression and could drift apart.
[[nodiscard]] constexpr std::uint32_t
huffman_ext_max(std::uint8_t linbits) noexcept
{
    return linbits > 0 ? ((1u << linbits) - 1u) : 0u;
}

// ============================================================================
//  Error type
// ============================================================================

enum class HuffmanError : std::uint8_t {
    Ok = 0,
    InvalidTableIndex,
    BitstreamTruncated,
    InvalidCode,
    ValueOutOfRange,
    Count1Overflow,
    OutputBufferTooSmall,
    RoundTripMismatch,
};

[[nodiscard]] constexpr std::string_view to_string(HuffmanError e) noexcept {
    switch (e) {
        case HuffmanError::Ok:                   return "ok";
        case HuffmanError::InvalidTableIndex:    return "invalid Huffman table index";
        case HuffmanError::BitstreamTruncated:   return "bitstream truncated";
        case HuffmanError::InvalidCode:          return "invalid Huffman code";
        case HuffmanError::ValueOutOfRange:      return "value out of table range";
        case HuffmanError::Count1Overflow:       return "count1 region overflow";
        case HuffmanError::OutputBufferTooSmall: return "output buffer too small";
        case HuffmanError::RoundTripMismatch:    return "round-trip verification mismatch";
    }
    return "unknown";
}

// ============================================================================
//  Quantized coefficient pair
// ============================================================================

struct QuantPair {
    std::int16_t x{0};
    std::int16_t y{0};

    [[nodiscard]] constexpr bool operator==(const QuantPair&) const noexcept = default;

    [[nodiscard]] constexpr std::uint32_t abs_x() const noexcept {
        return x < 0 ? static_cast<std::uint32_t>(-x) : static_cast<std::uint32_t>(x);
    }
    [[nodiscard]] constexpr std::uint32_t abs_y() const noexcept {
        return y < 0 ? static_cast<std::uint32_t>(-y) : static_cast<std::uint32_t>(y);
    }
    [[nodiscard]] constexpr bool is_zero() const noexcept { return x == 0 && y == 0; }
};

struct Count1Quad {
    std::int8_t v{0}, w{0}, x{0}, y{0};
    /// ISO 11172-3 Table B.7 magnitude index: bit3=v, bit2=w, bit1=x, bit0=y.
    /// Single source for encode_count1() and recompress_count1()'s cost
    /// model, which previously open-coded the same four-way select.
    [[nodiscard]] constexpr std::uint32_t magnitude() const noexcept {
        return ((v != 0) ? 8u : 0u)
             | ((w != 0) ? 4u : 0u)
             | ((x != 0) ? 2u : 0u)
             | ((y != 0) ? 1u : 0u);
    }
    [[nodiscard]] constexpr bool operator==(const Count1Quad&) const noexcept = default;
};

// ============================================================================
//  Scalefactor band boundaries (ISO/IEC 11172-3, Table B.8)
// ============================================================================

// ISO/IEC 11172-3 Table B.8 — long-block scalefactor band boundaries.
// 44.1, 48 and 32 kHz have three distinct layouts. Region0/region1 counts
// index this table, so using the 44.1 kHz layout for every rate misplaces
// the region boundaries and corrupts the Huffman decode of 48/32 kHz.
// MPEG-2 LSF region boundaries reuse the MPEG-1 layout at double the rate
// (the LSF-specific scalefactor bands are used only for requantisation).
inline constexpr std::array<std::uint16_t, 23> kSfbLong44 = {
0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 52, 62, 74,
90, 110, 134, 162, 196, 238, 288, 342, 418, 576
};
inline constexpr std::array<std::uint16_t, 23> kSfbLong48 = {
0, 4, 8, 12, 16, 20, 24, 30, 36, 42, 50, 60, 72,
88, 106, 128, 156, 190, 230, 276, 330, 384, 576
};
inline constexpr std::array<std::uint16_t, 23> kSfbLong32 = {
0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 54, 66, 82,
102, 126, 156, 194, 240, 296, 364, 448, 550, 576
};
/// Short-block boundaries (Table B.8, 44.1 kHz reference layout).
/// API extension (external use only): reference boundaries, Table B.8.
/// The codec uses fixed 36/576 regions for window_switching, so this
/// table is not consulted at runtime; it is compile-time-checked.
inline constexpr std::array<std::uint16_t, 14> kSfbShort = {
    0, 4, 8, 12, 16, 22, 30, 40, 52, 66, 84, 106, 136, 192
};
// 13 short-block bands plus the end sentinel. 13 lives in
// frame_packer.hpp, which includes THIS header - not the reverse.
static_assert(kSfbShort.size() == 14,
              "short-block boundaries: 13 bands plus the end");
static_assert(kSfbShort.front() == 0 && kSfbShort.back() == 192);
/// Rate-selecting accessor — the single entry point used by the codec.
[[nodiscard]] constexpr const std::array<std::uint16_t, 23>&
sfb_long_table(std::uint32_t sample_rate_hz) noexcept
{
switch (sample_rate_hz) {
case 48000: case 24000: return kSfbLong48;
case 32000: case 16000: return kSfbLong32;
default:                return kSfbLong44;
}
}
/// 44.1 kHz alias (pinned by the self-test sfb invariant). In-tree
/// code must call sfb_long_table(sample_rate_hz).
[[nodiscard]] constexpr const std::array<std::uint16_t, 23>&
sfb_long_44k() noexcept { return kSfbLong44; }
inline constexpr const auto& kSfbLong = kSfbLong44;

struct BigValuesRegions {
    std::array<std::uint8_t, 3>  table{};
    std::array<std::size_t,  3>  count{};
    std::size_t                  total_pairs{0};
};

// ============================================================================
//  Bit reader / writer
// ============================================================================
//
//  MSB-first bit IO, matching MPEG-1/2 Layer III bitstream order.
//  Both classes are zero-overhead: no virtual dispatch, no allocation.
//
// 64-bit buffered reader: loads 8 bytes at once, shifts out bits.
// Used in-tree by parse_side_info(); equivalence with BitReader is
// pinned by the self-test invariant "Buffered bit IO vs unbuffered".
class BitReaderBuffered {
public:
    constexpr BitReaderBuffered() noexcept = default;
    explicit BitReaderBuffered(std::span<const u8> data) noexcept
        : data_(data) { refill(); }
    // read() at EOF CONSUMES available bits and zero-pads.
    [[nodiscard]] constexpr u32 read(u32 n) noexcept {
        if (n == 0) return 0;
        if (n > 32) n = 32;
        if (buffer_bits_ < n) refill();
        if (buffer_bits_ < n) {
            error_ = HuffmanError::BitstreamTruncated;
            const u32 have = buffer_bits_;
            const u32 top  = have ? static_cast<u32>(buffer_ >> (64u - have)) : 0u;
            buffer_ = 0; buffer_bits_ = 0;
            const u32 missing = n - have;
            return (missing >= 32u) ? 0u : (top << missing);
        }
        const u32 result = static_cast<u32>(buffer_ >> (64 - n));
        buffer_ <<= n; buffer_bits_ -= n;
        return result;
    }
    [[nodiscard]] constexpr u32 peek(u32 n) noexcept {
        if (n == 0) return 0;
        if (n > 32) n = 32;
        if (buffer_bits_ < n) refill();
        return static_cast<u32>(buffer_ >> (64 - n));
    }
    /// Single-bit read (mirrors BitReader::read_bit).
    [[nodiscard]] constexpr u32 read_bit() noexcept { return read(1); }

    // skip() terminates at EOF (no zero-take spin) and guards <<64.
    constexpr void skip(u32 n) noexcept {
        while (n > 0) {
            if (buffer_bits_ == 0) refill();
            if (buffer_bits_ == 0) { error_ = HuffmanError::BitstreamTruncated; return; }
            const u32 take = (n < buffer_bits_) ? n : buffer_bits_;
            buffer_ = (take >= 64u) ? 0ull : (buffer_ << take);
            buffer_bits_ -= take; n -= take;
        }
    }
    [[nodiscard]] constexpr std::size_t bit_position() const noexcept {
        return (byte_pos_ * 8u) - buffer_bits_;
    }
    [[nodiscard]] constexpr std::size_t bits_remaining() const noexcept {
        const std::size_t pos = bit_position();
        const std::size_t total = data_.size() * 8u;
        return (total > pos) ? (total - pos) : 0u;
    }
    [[nodiscard]] constexpr bool ok() const noexcept { return error_ == HuffmanError::Ok; }
    [[nodiscard]] constexpr HuffmanError error() const noexcept { return error_; }
    MP3PACKER_API_EXTENSION constexpr void clear_error() noexcept { error_ = HuffmanError::Ok; }
private:
    constexpr void refill() noexcept {
        while (buffer_bits_ <= 56 && byte_pos_ < data_.size()) {
            buffer_ |= (static_cast<u64>(data_[byte_pos_]) << (56 - buffer_bits_));
            buffer_bits_ += 8; ++byte_pos_;
        }
    }
    std::span<const u8> data_{};
    std::size_t byte_pos_{0};
    u64 buffer_{0};
    u32 buffer_bits_{0};
    HuffmanError error_{HuffmanError::Ok};
};

class BitReader {
public:
    constexpr BitReader() noexcept = default;
    constexpr BitReader(std::span<const std::uint8_t> data) noexcept
        : data_(data) {}

    /// Read `n` bits (n <= 32) as an unsigned integer, MSB-first.
     [[nodiscard]] constexpr std::uint32_t read(std::uint32_t n) noexcept {
         assert(n <= 32);
        if (n > 32) n = 32;   // release-safe clamp (mirrors buffered reader)
         std::uint32_t result = 0;
         while (n > 0) {
             if (bit_pos_ == 0) {
                 if (byte_pos_ >= data_.size()) {
                     error_ = HuffmanError::BitstreamTruncated;
                     return (n >= 32u) ? 0u : (result << n);
                 }
                 current_byte_ = data_[byte_pos_++];
             }
             const std::uint32_t avail = 8u - bit_pos_;
             const std::uint32_t take  = std::min(avail, n);
             const std::uint32_t mask  = (1u << take) - 1u;
             const std::uint32_t shift = avail - take;
             result = (result << take) | ((current_byte_ >> shift) & mask);
             bit_pos_ += take;
             if (bit_pos_ == 8) bit_pos_ = 0;
             n -= take;
         }
         return result;
     }

     [[nodiscard]] constexpr std::uint32_t read_bit() noexcept {
         return read(1);
     }

     [[nodiscard]] constexpr std::uint32_t peek(std::uint32_t n) noexcept {
         if (n == 0) return 0;
     // Delegated to peek32: a single implementation that uses an
     // aligned 32-bit load on the fast path, shared by every
     // peek() user (decode_pair, count1, batched decoders).
     return peek32(n);
    }

    /// Aligned 32-bit peek. peek(n) delegates here, so this is
    /// the single implementation used by every caller
    /// (decode_pair, count1, batched).
     [[nodiscard]] constexpr std::uint32_t
     peek32(std::uint32_t n) noexcept {
         if (n == 0) return 0;
         if (n > 32) n = 32;

         // fast path — aligned 32-bit load yields top n bits.
         if (MP3PACKER_LIKELY(bit_pos_ == 0 && byte_pos_ + 4 <= data_.size())) {
             const std::uint32_t w =
                   (static_cast<std::uint32_t>(data_[byte_pos_    ]) << 24)
                 | (static_cast<std::uint32_t>(data_[byte_pos_ + 1]) << 16)
                 | (static_cast<std::uint32_t>(data_[byte_pos_ + 2]) <<  8)
                 |  static_cast<std::uint32_t>(data_[byte_pos_ + 3]);
             return w >> (32u - n);
         }

        // Unaligned slow path: assemble a 64-bit window straight from
        // the buffer. No state mutation, no sticky-error side effects,
        // no per-byte read() loop.
        const std::size_t first =
            (bit_pos_ == 0) ? byte_pos_ : byte_pos_ - 1;
        std::uint64_t w = 0;
        std::size_t got = 0;
        for (std::size_t k = 0; k < 8 && first + k < data_.size(); ++k) {
            w = (w << 8) | data_[first + k];
            ++got;
        }
        if (got == 0) return 0;
        w <<= (8 - got) * 8;
        // Extract the next n bits starting at bit_pos_ (MSB-first).
        return static_cast<std::uint32_t>((w << bit_pos_) >> (64u - n));
     }

     // -----------------------------------------------------------------------
     //  skip (state-machine correctness + bounds)
     // -----------------------------------------------------------------------
     constexpr void skip(std::uint32_t n) noexcept {
         if (n == 0) return;

         if (bit_pos_ == 0) {
             if (byte_pos_ >= data_.size()) {
                 error_ = HuffmanError::BitstreamTruncated;
                 return;
             }
             current_byte_ = data_[byte_pos_++];
         }

         const std::uint32_t bits_in_cur = 8u - bit_pos_;
         if (n < bits_in_cur) {
             bit_pos_ += n;
             return;
         }

         n -= bits_in_cur;
         bit_pos_ = 0;

         const std::uint32_t whole = n >> 3u;
         if (byte_pos_ + whole > data_.size()) {
             error_ = HuffmanError::BitstreamTruncated;
             byte_pos_ = data_.size();
             return;
         }
         byte_pos_ += whole;

         const std::uint32_t rem = n & 7u;
         if (rem) {
             if (byte_pos_ >= data_.size()) {
                 error_ = HuffmanError::BitstreamTruncated;
                 return;
             }
             current_byte_ = data_[byte_pos_++];
             bit_pos_ = rem;
         }
     }

     // -----------------------------------------------------------------------
     //  bit_position (avoids off-by-8 when bit_pos_ != 0)
     // -----------------------------------------------------------------------
     [[nodiscard]] constexpr std::size_t bit_position() const noexcept {
         return (bit_pos_ == 0) ? (byte_pos_ * 8u)
                                : ((byte_pos_ - 1u) * 8u + bit_pos_);
     }

     /// Number of unread bits left in the underlying buffer.
     /// `peek()` restores `error_`, so `ok()` after a peek does
     /// not reflect truncation. This accessor is the correct
     /// precondition check for batched multi-symbol decoders.
     [[nodiscard]] constexpr std::size_t bits_remaining() const noexcept {
         const std::size_t pos = bit_position();
         const std::size_t total = data_.size() * 8u;
         return (total > pos) ? (total - pos) : 0;
     }

     [[nodiscard]] constexpr bool ok() const noexcept {
         return error_ == HuffmanError::Ok;
     }
     [[nodiscard]] constexpr HuffmanError error() const noexcept { return error_; }

     /// Public API (external use only): reset the sticky error flag. Not used by the
     /// pipeline (peek() already restores state) — exposed so external
     /// callers can recover a reader after a deliberate truncated read.
     MP3PACKER_API_EXTENSION constexpr void clear_error() noexcept { error_ = HuffmanError::Ok; }

private:
    std::span<const std::uint8_t> data_{};
    std::size_t                   byte_pos_{0};
    std::uint32_t                 bit_pos_{0};       // 0..7
    std::uint32_t                 current_byte_{0};
    HuffmanError                  error_{HuffmanError::Ok};
};

// 64-bit buffered writer: accumulates bits, flushes whole bytes.
// Used by FramePacker::write_side_info (many small field writes);
// bit-parity with BitWriter is pinned by the self-test invariant
// "Buffered bit IO vs unbuffered".
class BitWriterBuffered {
public:
    explicit BitWriterBuffered(std::span<u8> data) noexcept
        : data_(data), byte_pos_(0), buffer_(0), buffer_bits_(0) {}

    constexpr void write(u32 value, u32 n) noexcept {
        if (n == 0) return;
        if (n > 32) n = 32;
        if (error_ != HuffmanError::Ok) return;
        if (n < 32) value &= ((1u << n) - 1u);
        buffer_ |= (static_cast<u64>(value) << (64 - buffer_bits_ - n));
        buffer_bits_ += n;
        while (buffer_bits_ >= 8) flush_byte();
    }

    [[nodiscard]] constexpr std::span<const u8> data() const noexcept { return data_; }
    constexpr void write_bit(u32 b) noexcept { write(b, 1); }
    constexpr void flush() noexcept {
        while (buffer_bits_ > 0) flush_byte();
    }

    constexpr void align_to_byte() noexcept {
        if (buffer_bits_ > 0) {
            const u32 pad = 8 - (buffer_bits_ % 8);
            if (pad < 8) write(0, pad);
        }
    }

    [[nodiscard]] constexpr std::size_t bit_position() const noexcept {
        return (byte_pos_ * 8) + buffer_bits_;
    }

    [[nodiscard]] constexpr std::size_t byte_position() const noexcept {
        return byte_pos_;
    }

    [[nodiscard]] constexpr bool ok() const noexcept {
        return error_ == HuffmanError::Ok;
    }

    [[nodiscard]] constexpr HuffmanError error() const noexcept {
        return error_;
    }

private:
    constexpr void flush_byte() noexcept {
        if (byte_pos_ >= data_.size()) {
            error_ = HuffmanError::OutputBufferTooSmall;
                // Guarantees write()/flush() terminate instead of
                // spinning forever on an exhausted buffer.
                buffer_      = 0;
                buffer_bits_ = 0;
            return;
        }
        data_[byte_pos_++] = static_cast<u8>(buffer_ >> 56);
        buffer_ <<= 8;
        buffer_bits_ = (buffer_bits_ >= 8) ? (buffer_bits_ - 8) : 0;
    }

    std::span<u8> data_{};
    std::size_t byte_pos_{0};
    u64 buffer_{0};
    u32 buffer_bits_{0};
    HuffmanError error_{HuffmanError::Ok};
};

class BitWriter {
public:
    explicit BitWriter(std::span<std::uint8_t> data) noexcept
        : data_(data) {}

    [[nodiscard]] constexpr std::span<const std::uint8_t>
    data() const noexcept { return data_; }

    constexpr void write(std::uint32_t value, std::uint32_t n) noexcept {
        assert(n <= 32);
        if (n > 32) n = 32;   // release-safe clamp (mirrors buffered writer)
        if (n < 32) {
            value &= (1u << n) - 1u;
        }
        while (n > 0) {
            if (error_ != HuffmanError::Ok) {
                return;   // Buffer exhausted; no progress possible.
            }
            const std::uint32_t avail = 8u - bit_pos_;
            const std::uint32_t take  = std::min(avail, n);
            const std::uint32_t shift = n - take;
            const std::uint32_t bits  = (value >> shift) & ((1u << take) - 1u);

            current_byte_ = static_cast<std::uint8_t>(
                current_byte_ | (bits << (avail - take)));
            bit_pos_ += take;
            n -= take;

            if (bit_pos_ == 8) {
                flush_byte();
            }
        }
    }

    constexpr void write_bit(std::uint32_t b) noexcept { write(b, 1); }

    constexpr void align_to_byte() noexcept {
        if (bit_pos_ != 0) {
            flush_byte();
        }
    }

    constexpr void flush() noexcept {
        if (bit_pos_ != 0) {
            flush_byte();
        }
    }

    [[nodiscard]] constexpr std::size_t bit_position() const noexcept {
        return byte_pos_ * 8u + bit_pos_;
    }

    [[nodiscard]] constexpr std::size_t byte_position() const noexcept {
        return byte_pos_;
    }

    [[nodiscard]] constexpr bool ok() const noexcept {
        return error_ == HuffmanError::Ok;
    }
    [[nodiscard]] constexpr HuffmanError error() const noexcept { return error_; }

private:
    constexpr void flush_byte() noexcept {
        if (byte_pos_ >= data_.size()) {
            error_ = HuffmanError::OutputBufferTooSmall;
            return;
        }
        data_[byte_pos_++] = current_byte_;
        current_byte_ = 0;
        bit_pos_      = 0;
    }

    std::span<std::uint8_t> data_{};
    std::size_t             byte_pos_{0};
    std::uint32_t           bit_pos_{0};
    std::uint8_t            current_byte_{0};
    HuffmanError            error_{HuffmanError::Ok};
};

// ============================================================================
//  Huffman table entry
// ============================================================================

struct HuffmanEntry {
    std::uint8_t  length;   ///< Code length in bits (0 = invalid).
    std::int8_t   x;        ///< Decoded x value.
    std::int8_t   y;        ///< Decoded y value.
};

struct HuffmanEncodeEntry {
    std::uint32_t code;     ///< Huffman code bits (right-aligned).
    std::uint8_t  length;   ///< Code length in bits.
    /// Pre-computed linbits cost for this specific (|x|, |y|) entry:
    ///   (|x| == table.max_x ? table.linbits : 0) +
    ///   (|y| == table.max_y ? table.linbits : 0)
    /// 0 when the table has no linbits, or the entry is not an escape.
    /// Consulted by `bit_cost()` (scalar) and by the AVX2 / AVX-512
    /// batch kernels (extracted from the raw gathered value), so
    /// cost estimation agrees across all ISA paths.
    std::uint8_t  linbits;
};

// ============================================================================
//  Huffman table descriptor
// ============================================================================

struct HuffmanTable {
    std::uint8_t                        max_x{0};
    std::uint8_t                        max_y{0};
    std::uint8_t                        linbits{0};
    std::span<const HuffmanEntry>       decode{};
    std::span<const HuffmanEncodeEntry> encode{};
};

[[nodiscard]] const HuffmanTable& get_huffman_table(std::uint8_t index) noexcept;
/// Compile-time per-pair cost LUT for tables 0..31, indexed by
/// (min(|x|,max_x) << 4) | min(|y|,max_y). Value = code length +
/// linbits escape width + sign bits (exactly bit_cost()); 0 means
/// the pair is not representable. nullptr for count1 tables and
/// for HuffmanTable objects not owned by get_huffman_table().
[[nodiscard]] const std::array<std::uint8_t, 256>*
huffman_cost_lut(const HuffmanTable& table) noexcept;

/// Flat encode-grid index for a magnitude pair, clamped to (max_x, max_y).
/// Single source for bit_cost(), encode_pair() and
/// encode_big_values_batched() — the three scalar sites previously
/// open-coded the same clamp + multiply + add and could drift apart.
[[nodiscard]] constexpr std::size_t
huffman_flat_index(const HuffmanTable& table,
                   std::uint32_t ax, std::uint32_t ay) noexcept
{
    const std::uint32_t cx = ax < table.max_x ? ax : table.max_x;
    const std::uint32_t cy = ay < table.max_y ? ay : table.max_y;
    return static_cast<std::size_t>(cx) * (table.max_y + 1u) + cy;
}

// ============================================================================
//  Decoding
// ============================================================================

[[nodiscard]] inline std::expected<QuantPair, HuffmanError>
decode_pair(BitReader& reader, const HuffmanTable& table) noexcept
{
    if (table.decode.empty()) {
        return std::unexpected(HuffmanError::InvalidTableIndex);  // Descriptive error
    }

    const std::uint32_t peeked = reader.peek(kFastLookupBits);
     const HuffmanEntry& e = table.decode[peeked];

     // ---- Fallback: код длиннее 10 бит -------------------------------
     if (MP3PACKER_UNLIKELY(e.length == 0xFF)) {
         // Codewords longer than kFastLookupBits exist only in
         // tables 13 and 15. Scan encode[], indexed by (|x|, |y|).
         const std::uint32_t bits19 = reader.peek(19);
         const std::uint32_t stride =
             static_cast<std::uint32_t>(table.max_y) + 1u;

         std::int32_t xf = 0, yf = 0;
         std::uint8_t clen = 0;
         bool found = false;

         for (std::size_t i = 0; i < table.encode.size(); ++i) {
             const HuffmanEncodeEntry& en = table.encode[i];
             // Codes <= kFastLookupBits are handled by the fast table.
             // Prefix-freeness guarantees none of them can match a window
             // whose fast slot was marked 0xFF, so skipping them is exact.
            // Codes <= kFastLookupBits are handled by the fast table.
            // Prefix-freeness guarantees none of them can match a window
            // whose fast slot was marked 0xFF, so skipping them is exact.
            // Optimisation only: the escape-parity failure it was once
            // blamed for was a missing BitWriter flush in the invariant.
            if (en.length == 0 || en.length > 19u
                || en.length <= kFastLookupBits) continue;
             if ((bits19 >> (19u - en.length)) == en.code) {
                 clen  = en.length;
                 xf    = static_cast<std::int32_t>(i / stride);
                 yf    = static_cast<std::int32_t>(i % stride);
                 found = true;
                 break;
             }
         }
         if (!found) {
             return std::unexpected(HuffmanError::InvalidCode);  // Descriptive error
         }
         reader.skip(clen);

         if (table.linbits > 0 && static_cast<std::uint32_t>(xf) == table.max_x) {
             xf += static_cast<std::int32_t>(reader.read(table.linbits));
         }
         if (xf != 0) { if (reader.read_bit()) xf = -xf; }

         if (table.linbits > 0 && static_cast<std::uint32_t>(yf) == table.max_y) {
             yf += static_cast<std::int32_t>(reader.read(table.linbits));
         }
         if (yf != 0) { if (reader.read_bit()) yf = -yf; }

         if (!reader.ok()) return std::unexpected(reader.error());
         // Upper bound of any decodable magnitude (15 + 2^13 - 1).
         if (xf > kMaxHuffmanValue || yf > kMaxHuffmanValue) {
             return std::unexpected(HuffmanError::ValueOutOfRange);
         }
         return QuantPair{static_cast<std::int16_t>(xf),
                          static_cast<std::int16_t>(yf)};
     }

     if (e.length == 0) {
         return std::unexpected(HuffmanError::InvalidCode);  // Descriptive error
     }

     reader.skip(e.length);

     std::int32_t x = e.x;
     std::int32_t y = e.y;

     if (table.linbits > 0
         && static_cast<std::uint32_t>(e.x) == table.max_x)
     {
         const std::uint32_t lin = reader.read(table.linbits);
         x += static_cast<std::int32_t>(lin);
     }
     if (x != 0) {
         const std::uint32_t sign = reader.read_bit();
         x = sign ? -x : x;
     }

     if (table.linbits > 0
         && static_cast<std::uint32_t>(e.y) == table.max_y)
     {
         const std::uint32_t lin = reader.read(table.linbits);
         y += static_cast<std::int32_t>(lin);
     }
     if (y != 0) {
         const std::uint32_t sign = reader.read_bit();
         y = sign ? -y : y;
     }

     if (!reader.ok()) {
         return std::unexpected(reader.error());
     }
     if (x > kMaxHuffmanValue || y > kMaxHuffmanValue) {
         return std::unexpected(HuffmanError::ValueOutOfRange);
     }
     return QuantPair{static_cast<std::int16_t>(x), static_cast<std::int16_t>(y)};
}

[[nodiscard]] std::expected<std::vector<QuantPair>, HuffmanError>
decode_big_values(BitReader& reader,
                  std::uint8_t table_index,
                  std::size_t  num_pairs) noexcept;

/// Per-symbol count1 decoder without a bit budget. Used by
/// verify_granule_recompression() as the independent reference;
/// the production parser uses decode_count1_batched(), which
/// honours the frame's part2_3_length budget.
[[nodiscard]] std::expected<std::vector<Count1Quad>, HuffmanError>
decode_count1(BitReader& reader,
              bool         use_table_b,
              std::size_t  max_quads) noexcept;

[[nodiscard]] BigValuesRegions
compute_big_values_regions(std::uint16_t  big_values,
                           bool           window_switching,
                           std::uint8_t   block_type,
                           std::uint8_t   table_select,
                           std::uint8_t   table_select_b,
                           std::uint8_t   table_select_c,
                           std::uint8_t region0_count, std::uint8_t region1_count,
                           std::uint32_t sample_rate_hz = 44100) noexcept;

[[nodiscard]] MP3PACKER_API_EXTENSION std::expected<std::vector<QuantPair>, HuffmanError>
decode_big_values_regions(BitReader&              reader,
                          const BigValuesRegions& regs) noexcept;
/// Нулевая аллокация: декодирует все три региона прямо в
/// предоставленный span. `out` должен вмещать >= regs.total_pairs
/// элементов. Используется арена-парсером для записи без временных
/// векторов. Побитово идентичен `decode_big_values_regions`.
[[nodiscard]] std::expected<void, HuffmanError>
decode_big_values_regions_into(BitReader&              reader,
                               const BigValuesRegions& regs,
                               std::span<QuantPair>    out) noexcept;



[[nodiscard]] std::expected<std::size_t, HuffmanError>
encode_big_values_regions(BitWriter&                 writer,
                          const BigValuesRegions&    regs,
                          std::span<const QuantPair> pairs) noexcept;

struct RecompressionResult;
struct RecompressionConfig;

/// Recompress a big_values region across all three sub-regions.
///
/// Consumed in-tree by Mp3Optimizer::recompress_granule_channel,
/// which reads `regions[r].best_table`. The aggregate fields
/// (best_table / best_bits / region_count) are external
/// diagnostics; see MP3PACKER_API_EXTENSION on the struct.
///
[[nodiscard]] RecompressionResult
recompress_big_values_regions(std::span<const QuantPair> pairs,
                              const BigValuesRegions&    regs,
                              const RecompressionConfig& cfg) noexcept;

// ============================================================================
//  Encoding
// ============================================================================

// ---------------------------------------------------------------------------
//  bit_cost: linbits extension support
// ---------------------------------------------------------------------------
//
//  For linbits tables, the encodable range is `[0, max_x + ((1<<linbits)-1)]`
//  (and similarly for y). Values at or beyond `max_x` are encoded with the
//  `max_x` entry plus `linbits` extra bits carrying `value - max_x`.
//
[[nodiscard]] inline std::size_t bit_cost(const HuffmanTable& table,
                                            QuantPair pair) noexcept
{
    if (table.encode.empty()) {
        return kImpossibleCost;
    }

    const std::uint32_t ax = pair.abs_x();
    const std::uint32_t ay = pair.abs_y();

    // Linbits extend the encodable range beyond max_x / max_y.
     const std::uint32_t ext_max = huffman_ext_max(table.linbits);

     if (ax > static_cast<std::uint32_t>(table.max_x) + ext_max ||
         ay > static_cast<std::uint32_t>(table.max_y) + ext_max) {
         return kImpossibleCost;
     }

     if (table.linbits == 0
         && (ax > table.max_x || ay > table.max_y)) {
         return kImpossibleCost;
     }

     const auto idx = huffman_flat_index(table, ax, ay);
     if (idx >= table.encode.size()) {
         return kImpossibleCost;
     }

     const HuffmanEncodeEntry& e = table.encode[idx];
     if (e.length == 0) {
         return kImpossibleCost;
     }

     // HuffmanEncodeEntry::linbits already encodes the per-entry
     // escape cost: (cx == max_x ? table.linbits : 0) +
     // (cy == max_y ? table.linbits : 0), where cx = min(ax, max_x)
     // and cy = min(ay, max_y). This is the same quantity the
     // AVX2 / AVX-512 cost kernels extract from the gathered entry.
     // Using it here unifies the scalar and SIMD cost paths and
     // eliminates the per-component recomputation.
     std::size_t bits = e.length;
     bits += e.linbits;
     if (ax != 0) bits += 1;
     if (ay != 0) bits += 1;
     return bits;
}

// ---------------------------------------------------------------------------
//  ONE symbol bit-assembly implementation (code | linbits | sign bits).
// ---------------------------------------------------------------------------
//  encode_pair() and encode_big_values_batched() used to open-code the same
//  field order / escape widths / sign emission. Both now share this helper
//  and differ ONLY in buffering, so the two paths cannot drift apart.
//  Max width = 19 + 13 + 1 + 13 + 1 = 47 bits, so u64 suffices.
namespace detail {
struct HuffmanSymbolBits {
    std::uint64_t bits{0};
    std::uint32_t width{0};
    bool          ok{false};
    HuffmanError  error{HuffmanError::Ok};
};
[[nodiscard]] inline HuffmanSymbolBits
huffman_symbol_bits(const HuffmanTable& table, QuantPair pair) noexcept
{
    HuffmanSymbolBits s{};
    const std::uint32_t ax = pair.abs_x();
    const std::uint32_t ay = pair.abs_y();
    const std::uint32_t ext = huffman_ext_max(table.linbits);
    if (ax > static_cast<std::uint32_t>(table.max_x) + ext
        || ay > static_cast<std::uint32_t>(table.max_y) + ext) {
        s.error = HuffmanError::ValueOutOfRange;
        return s;
    }
    const auto idx = huffman_flat_index(table, ax, ay);
    if (idx >= table.encode.size()) {
        s.error = HuffmanError::ValueOutOfRange;
        return s;
    }
    const HuffmanEncodeEntry& e = table.encode[idx];
    if (e.length == 0) {
        s.error = HuffmanError::InvalidCode;
        return s;
    }
    std::uint64_t w = e.code;
    std::uint32_t n = e.length;
    if (table.linbits > 0 && ax >= table.max_x) {
        w = (w << table.linbits) | (ax - table.max_x);
        n += table.linbits;
    }
    if (ax != 0) {
        w = (w << 1) | (pair.x < 0 ? 1u : 0u);
        n += 1u;
    }
    if (table.linbits > 0 && ay >= table.max_y) {
        w = (w << table.linbits) | (ay - table.max_y);
        n += table.linbits;
    }
    if (ay != 0) {
        w = (w << 1) | (pair.y < 0 ? 1u : 0u);
        n += 1u;
    }
    s.bits  = w;
    s.width = n;
    s.ok    = true;
    return s;
}
} // namespace detail

// ---------------------------------------------------------------------------
//  encode_pair: linbits extension support
// ---------------------------------------------------------------------------
[[nodiscard]] inline std::expected<void, HuffmanError>
encode_pair(BitWriter& writer, const HuffmanTable& table, QuantPair pair) noexcept
{
    const auto sym = detail::huffman_symbol_bits(table, pair);
    if (!sym.ok) return std::unexpected(sym.error);
    if (sym.width > 32u) {
        writer.write(static_cast<std::uint32_t>(sym.bits >> 32),
                     sym.width - 32u);
        writer.write(static_cast<std::uint32_t>(sym.bits), 32u);
    } else {
        writer.write(static_cast<std::uint32_t>(sym.bits), sym.width);
    }
    if (!writer.ok()) return std::unexpected(writer.error());
    return {};
}

[[nodiscard]] std::expected<std::size_t, HuffmanError>
encode_big_values(BitWriter& writer,
                  std::uint8_t table_index,
                  std::span<const QuantPair> pairs) noexcept;

[[nodiscard]] std::expected<std::size_t, HuffmanError>
encode_count1(BitWriter& writer,
              bool         use_table_b,
              std::span<const Count1Quad> quads) noexcept;

[[nodiscard]] std::expected<std::size_t, HuffmanError>
decode_big_values_batched(BitReader& reader,
                          std::uint8_t table_index,
                          std::size_t  num_pairs,
                          std::span<QuantPair> out) noexcept;

/// Multi-symbol peek-based count1 decoder.
///
/// parse.cpp calls this with the frame's part3_bits budget, so the
/// production pipeline DOES use the batched path. The per-symbol
/// decode_count1() above is the API-extension variant without a budget.
[[nodiscard]] std::expected<std::size_t, HuffmanError>
decode_count1_batched(BitReader& reader,
                      bool         use_table_b,
                      std::size_t  num_quads,
                      std::span<Count1Quad> out,
                      std::size_t  max_bits =
                          std::numeric_limits<std::size_t>::max()) noexcept;

[[nodiscard]] std::expected<std::size_t, HuffmanError>
encode_big_values_batched(BitWriter& writer,
                          std::uint8_t table_index,
                          std::span<const QuantPair> pairs) noexcept;

// ============================================================================
//  Table selection / recompression
// ============================================================================

struct RecompressionResult {
    std::uint8_t  best_table{kInvalidTable};
    std::size_t   best_bits{std::numeric_limits<std::size_t>::max()};
    std::size_t   original_bits{0};
    std::uint8_t  original_table{kInvalidTable};

    /// Per-region aggregates when the result sums 3 big_values
     /// regions (recompress_big_values_regions). Empty for count1
     /// results. Callers that apply tables per region read
     /// `regions[r].best_table`.
     struct Region {
         std::uint8_t  best_table{kInvalidTable};
         std::uint8_t  original_table{kInvalidTable};
         std::size_t   original_bits{0};
         std::size_t   best_bits{std::numeric_limits<std::size_t>::max()};

         [[nodiscard]] constexpr std::int64_t bits_saved() const noexcept {
             return static_cast<std::int64_t>(original_bits)
                  - static_cast<std::int64_t>(best_bits);
         }
     };
     std::array<Region, 3> regions{};
     std::size_t           region_count{0};

     [[nodiscard]] constexpr bool improved() const noexcept {
         return best_table != kInvalidTable && best_bits < original_bits;
     }
     [[nodiscard]] constexpr std::int64_t bits_saved() const noexcept {
         return static_cast<std::int64_t>(original_bits)
              - static_cast<std::int64_t>(best_bits);
     }
};

struct RecompressionConfig {
    bool brute_force{true};
    /// If true, keep the original table for every region and
    /// only recompute part2_3_length from the actual encoded
    /// stream. Used by --layout-only.
    bool keep_original_table{false};
    /// If true, route cost estimation through simd::dispatch::* (runtime
    /// ISA selection; may fall back to scalar on non-x86). If false, force
    /// the scalar kernel.
    bool use_simd{true};
    /// Cap on the number of candidate tables evaluated per region
    /// when `brute_force == false`. 0 means "try every candidate
    /// returned by candidate_tables_for()". Ignored when
    /// `brute_force == true` (the caller explicitly requested an
    /// exhaustive scan).
    ///
    /// Typical values: 4–8 for a ~3× speed-up with negligible size
    /// loss (tables 13 / 15 / 16 dominate in practice).
    std::uint32_t max_candidates{0};
    std::size_t min_savings{1};
    bool verify_round_trip{false};
    /// Allow switching the count1 quadruple table (A <-> B). Default true.
    /// Isolation knob: on the synthetic linbits corpus a reference decoder
    /// (minimp3) disagrees with our own decode after an A->B switch even though
    /// big_values bits, scalefactors and part2_3_length are provably identical.
    /// Set false to keep the source count1 table while still re-deriving
    /// part2_3_length; used by the self-test isolation probes.
    bool switch_count1_table{true};
    /// Allow switching the big_values region tables. Default true.
    /// Isolation knob, complement of switch_count1_table: keep_original_table
    /// pins BOTH switches, so a 2x2 factorial needs this one separately.
    bool switch_big_values_table{true};
};

class HuffmanRecompressor {
public:
    explicit HuffmanRecompressor(RecompressionConfig cfg = {}) noexcept
        : cfg_(cfg) {}

    [[nodiscard]] RecompressionResult
    recompress_region(std::span<const QuantPair> pairs,
                      std::uint8_t original_table) const noexcept;

    [[nodiscard]] RecompressionResult
    recompress_count1(std::span<const Count1Quad> quads,
                      bool original_uses_table_b) const noexcept;

    /// API extension (external use only): introspection for embedders.
    [[nodiscard]] const RecompressionConfig& config() const noexcept {
        return cfg_;
    }

private:
    RecompressionConfig cfg_;
};

// ============================================================================
//  Free functions
// ============================================================================

/// High-level driver: decode → recompress → encode.
///
/// Retained for external callers and test harnesses; the
/// production pipeline drives HuffmanRecompressor per-region via
/// recompress_big_values_regions() and recompress_count1().
[[nodiscard]] MP3PACKER_API_EXTENSION std::expected<RecompressionResult, HuffmanError>
recompress_frame_huffman(BitReader&                  reader,
                         BitWriter&                  writer,
                         std::uint8_t                original_table,
                         std::size_t                 num_big_values,
                         const RecompressionConfig&  cfg = {}) noexcept;

[[nodiscard]] std::size_t
compute_region_cost(std::span<const QuantPair> pairs,
                    const HuffmanTable&        table) noexcept;

[[nodiscard]] std::size_t
compute_region_cost_scalar(std::span<const QuantPair> pairs,
                           const HuffmanTable&        table) noexcept;

/// Per-symbol scalar decode — the independent reference used by
/// verify_granule_recompression() and by external callers. The
/// production dispatch uses the batched multi-symbol path.
[[nodiscard]] inline std::expected<std::size_t, HuffmanError>
decode_big_values_scalar_into(BitReader& reader,
                              std::uint8_t table_index,
                              std::size_t num_pairs,
                              std::span<QuantPair> out) noexcept
{
    if (table_index >= kCount1TableA) {
        return std::unexpected(HuffmanError::InvalidTableIndex);  // Descriptive error
    }
    if (out.size() < num_pairs) {
        return std::unexpected(HuffmanError::OutputBufferTooSmall);  // Descriptive error
    }
    const HuffmanTable& table = get_huffman_table(table_index);
    for (std::size_t i = 0; i < num_pairs; ++i) {
        auto rc = decode_pair(reader, table);
        if (!rc.has_value()) return std::unexpected(rc.error());
        out[i] = *rc;
    }
    return num_pairs;
}

/// Per-symbol scalar encode — the independent reference used by
/// verify_granule_recompression() and by external callers. The
/// production dispatch uses the batched multi-symbol path.
[[nodiscard]] inline std::expected<std::size_t, HuffmanError>
encode_big_values_scalar_from(BitWriter& writer,
                              std::uint8_t table_index,
                              std::span<const QuantPair> pairs) noexcept
{
    if (table_index >= kCount1TableA) {
        return std::unexpected(HuffmanError::InvalidTableIndex);  // Descriptive error
    }
    const HuffmanTable& table = get_huffman_table(table_index);
    const std::size_t start = writer.bit_position();
    for (const QuantPair& p : pairs) {
        auto rc = encode_pair(writer, table, p);
        if (!rc.has_value()) return std::unexpected(rc.error());
    }
    return writer.bit_position() - start;
}

namespace detail {
/// Mark null / empty-encode tables impossible, the rest zero.
/// ONE initialisation for the scalar batch kernel and every ISA kernel.
inline void
init_batch_costs(std::span<const HuffmanTable*> tables,
                 std::span<std::size_t>         out_costs) noexcept
{
    const std::size_t n = std::min(tables.size(), out_costs.size());
    for (std::size_t i = 0; i < n; ++i) {
        out_costs[i] = (tables[i] != nullptr && !tables[i]->encode.empty())
            ? 0 : kImpossibleCost;
    }
}

/// First index whose cost is strictly below every earlier one.
/// ONE tie-breaking rule (earliest table wins) for all batch kernels.
[[nodiscard]] inline std::uint8_t
select_best_batch(std::span<const std::size_t> costs) noexcept
{
    std::uint8_t best = kInvalidTable;
    std::size_t best_cost = kImpossibleCost;
    for (std::size_t i = 0; i < costs.size(); ++i) {
        if (costs[i] < best_cost) {
            best_cost = costs[i];
            best = static_cast<std::uint8_t>(i);
        }
    }
    return best;
}

/// Pack length|linbits into a u16 cost table for the register-resident
/// permute fast path. ONE layout for the single and batch ISA kernels.
inline void
pack_cost_table(const HuffmanTable& t, std::uint16_t* dst,
                std::size_t grid) noexcept
{
    for (std::size_t k = 0; k < grid; ++k) {
        dst[k] = static_cast<std::uint16_t>(
            t.encode[k].length |
            (static_cast<std::uint16_t>(t.encode[k].linbits) << 8));
    }
}
} // namespace detail

[[nodiscard]] inline std::uint8_t
compute_region_cost_batch_scalar(
    std::span<const QuantPair> pairs,
    std::span<const HuffmanTable*> tables,
    std::span<std::size_t> out_costs) noexcept
{
    const std::size_t n = std::min(tables.size(), out_costs.size());
    detail::init_batch_costs(tables.first(n), out_costs.first(n));
    for (std::size_t i = 0; i < n; ++i) {
        if (out_costs[i] == kImpossibleCost) continue;
        out_costs[i] = compute_region_cost_scalar(pairs, *tables[i]);
    }
    return detail::select_best_batch(out_costs.first(n));
}

/// Returned BY VALUE (35 bytes): no thread_local buffer, so a second
/// call cannot invalidate a previously returned list.
struct CandidateList {
    std::array<std::uint8_t, kNumHuffmanTables> ids{};
    std::uint8_t count{0};
};
[[nodiscard]] CandidateList
candidate_tables_for(std::span<const QuantPair> pairs) noexcept;

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(sizeof(HuffmanEntry) == 3,
              "HuffmanEntry must be exactly 3 bytes (uint8 + int8 + int8)");
static_assert(sizeof(HuffmanEncodeEntry) == 8,
              "HuffmanEncodeEntry must be exactly 8 bytes");
static_assert(std::is_trivially_copyable_v<HuffmanEntry>);
static_assert(std::is_trivially_copyable_v<HuffmanEncodeEntry>);
static_assert(std::is_trivially_copyable_v<QuantPair>);
static_assert(std::is_trivially_copyable_v<Count1Quad>);

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_HUFFMAN_HPP