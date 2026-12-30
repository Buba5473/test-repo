// ============================================================================
//  mp3packercpp — MP3 frame assembly and side-information handling
//  ---------------------------------------------------------------------------
//  This header defines the structures and algorithms for assembling a
//  complete MPEG-1/2 Layer III frame from its constituent parts:
//
//      ┌─────────────────────────────────────────────────────────────┐
//      │  Frame Header      (32 bits)   — sync, version, bitrate, … │
//      ├─────────────────────────────────────────────────────────────┤
//      │  CRC               (16 bits)   — optional                   │
//      ├─────────────────────────────────────────────────────────────┤
//      │  Side Information  (17 or 32 bytes, depending on mode)      │
//      │    - main_data_begin, private_bits, scfsi                   │
//      │    - per-granule: part2_3_length, big_values, global_gain,  │
//      │      scalefac_compress, window_switching, table_select,     │
//      │      subblock_gain, region0_count, region1_count,           │
//      │      preflag, scalefac_scale, count1table_select            │
//      ├─────────────────────────────────────────────────────────────┤
//      │  Main Data         (variable, may reference prior frames)   │
//      │    - scalefactors (part 2)                                  │
//      │    - Huffman-coded spectral data (part 3)                   │
//      └─────────────────────────────────────────────────────────────┘
//
//  The frame packer is the *final* stage of the lossless optimizer: it
//  takes the recompressed Huffman data, the scalefactors, and the frame
//  header/side-info parameters, and emits a valid MP3 frame that is
//  bit-exact equivalent to the original in terms of decoded audio.
//
//  Implementation split
//  --------------------
//  The following members are defined *inline* in this header because they
//  are trivial accessors or constructors:
//
//      FrameHeader::granules()              [constexpr]
//      FrameHeader::channels()              [constexpr]
//      FrameHeader::side_info_bytes()       [constexpr]
//      FrameHeader::is_structurally_valid() [constexpr]
//      FramePacker(FramePackerConfig)       [constructor]
//      FramePacker::config()                [accessor]
//      FramePacker::stats()                 [accessor]
//      FramePacker::reset_stats()           [accessor]
//      to_string(FrameError)                [error formatter]
//
//  The following members are declared here and defined in
//  `src/core/frame_packer.cpp`:
//
//      FrameHeader::bitrate_kbps()
//      FrameHeader::sample_rate_hz()
//      FrameHeader::frame_bytes()
//      FrameHeader::main_data_bytes()
//      FrameHeader::to_u32()
//      FrameHeader::from_u32()
//      FrameHeader::from_bytes()
//
//      FramePacker::pack_frame()
//      FramePacker::write_side_info()       [private]
//      FramePacker::write_granule_channel() [private]
//      FramePacker::write_main_data()       [private]
//      FramePacker::verify_packed_frame()   [private]
//
//      parse_frame_header()                 [free function]
//      find_next_sync()                     [free function]
//      main_data_offset()                   [free function]
//
//  This split keeps the header lightweight, reduces compile times, and
//  allows the implementation to be modified without forcing a full
//  rebuild of every translation unit that includes this header.
//
//  References
//  ----------
//    - ISO/IEC 11172-3:1993, §2.4.3 (Layer III bitstream syntax)
//    - ISO/IEC 13818-3:1998, §2.4.3 (MPEG-2 LSF)
//    - "mp3packer" by Reed Wilson — frame assembly logic
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_FRAME_PACKER_HPP
#define MP3PACKER_CORE_FRAME_PACKER_HPP

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <array>
#include <bit>
#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <limits>
#include <new>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
//  Project headers
// ---------------------------------------------------------------------------
#include "core/bit_reservoir.hpp"
#include "core/huffman.hpp"
#include "core/types.hpp"

namespace mp3packer::core {

// ============================================================================
//  Compile-time constants
// ============================================================================

/// Size of the MPEG audio frame header in bits.
inline constexpr MP3PACKER_API_EXTENSION std::uint32_t kFrameHeaderBits = 32;

/// Size of the optional CRC field in bits.
inline constexpr MP3PACKER_API_EXTENSION std::uint32_t kCrcBits = 16;

/// Number of granules per frame: 2 for MPEG-1, 1 for MPEG-2 LSF.
inline constexpr std::size_t kGranulesMpeg1 = 2;
inline constexpr std::size_t kGranulesMpeg2 = 1;

/// Number of channels: 1 (mono) or 2 (stereo/dual/joint).
inline constexpr std::size_t kChannelsMono   = 1;
inline constexpr std::size_t kChannelsStereo = 2;

/// Side information size in bytes.
inline constexpr std::size_t kSideInfoBytesMpeg1Mono   = 17;
inline constexpr std::size_t kSideInfoBytesMpeg1Stereo = 32;
inline constexpr std::size_t kSideInfoBytesMpeg2Mono   =  9;
inline constexpr std::size_t kSideInfoBytesMpeg2Stereo = 17;

// kMaxFrameBytes now lives in core/types.hpp (moved to break the
// circular dependency between frame_packer.hpp and bit_reservoir.hpp).

/// Maximum number of scalefactor bands per granule (long blocks).
inline constexpr std::size_t kMaxSfbLong = 22;

/// Maximum number of scalefactor bands per granule (short blocks).
inline constexpr std::size_t kMaxSfbShort = 13;

/// Maximum number of scalefactors per granule (short blocks, 3 windows).
inline constexpr std::size_t kMaxScalefactors = kMaxSfbShort * 3;  // 39

// ============================================================================
//  Error type
// ============================================================================

enum class FrameError : u8 {
    Ok = 0,
    InvalidSync,                 // header magic not found
    TruncatedHeader,             // fewer than 4 bytes for header
    InvalidVersion,              // reserved MPEG version
    InvalidLayer,                // not Layer III
    InvalidBitrate,              // reserved bitrate index
    InvalidSampleRate,           // reserved sample rate index
    InvalidEmphasis,             // reserved emphasis
    HeaderMismatch,              // consecutive frames disagree
    SideInfoTruncated,           // not enough bytes for side info
    MainDataTruncated,           // not enough bytes for main data
    OutputBufferTooSmall,        // caller-provided buffer is too small
    ReservoirViolation,          // main_data_begin exceeds available pool
    PaddingViolation,            // padding bit inconsistent with frame size
    CrcMismatch,                 // computed CRC differs from stored
    UnsupportedFeature,          // free-format bitrate, etc.
};

[[nodiscard]] constexpr std::string_view
to_string(FrameError e) noexcept
{
    switch (e) {
        case FrameError::Ok:                   return "ok";
        case FrameError::InvalidSync:          return "invalid sync word";
        case FrameError::TruncatedHeader:      return "truncated frame header";
        case FrameError::InvalidVersion:       return "reserved MPEG version";
        case FrameError::InvalidLayer:         return "not Layer III";
        case FrameError::InvalidBitrate:       return "reserved bitrate index";
        case FrameError::InvalidSampleRate:    return "reserved sample rate index";
        case FrameError::InvalidEmphasis:      return "reserved emphasis";
        case FrameError::HeaderMismatch:       return "header mismatch between frames";
        case FrameError::SideInfoTruncated:    return "side info truncated";
        case FrameError::MainDataTruncated:    return "main data truncated";
        case FrameError::OutputBufferTooSmall: return "output buffer too small";
        case FrameError::ReservoirViolation:   return "bit reservoir violation";
        case FrameError::PaddingViolation:     return "padding violation";
        case FrameError::CrcMismatch:          return "CRC mismatch";
        case FrameError::UnsupportedFeature:   return "unsupported feature";
    }
    return "unknown";
}

// ============================================================================
//  MPEG version / layer / mode enums
// ============================================================================


/// MPEG audio version, as encoded in the 2-bit `version` field of
/// the frame header (ISO/IEC 11172-3 §2.4.1.3).
enum class MpegVersion : u8 {
    Reserved = 0,   ///< 00 — invalid
    Mpeg2    = 2,   ///< 10 — MPEG-2 LSF
    Mpeg1    = 3,   ///< 11 — MPEG-1
};

enum class MpegLayer : u8 {
    Reserved = 0,   // 00 — invalid
    Layer3   = 1,   // 01 — Layer III (the only one we support)
    Layer2   = 2,   // 10
    Layer1   = 3,   // 11
};

enum class ChannelMode : u8 {
    Stereo      = 0,   // 00
    JointStereo = 1,   // 01
    DualChannel = 2,   // 10
    Mono        = 3,   // 11
};

[[nodiscard]] constexpr std::string_view
to_string(ChannelMode m) noexcept {
    switch (m) {
        case ChannelMode::Stereo:      return "stereo";
        case ChannelMode::JointStereo: return "joint-stereo";
        case ChannelMode::DualChannel: return "dual-channel";
        case ChannelMode::Mono:        return "mono";
    }
    return "?";
}

enum class Emphasis : u8 {
    None         = 0,   // 00
    Ms50_15      = 1,   // 01
    Reserved     = 2,   // 10 — invalid
    CcitJ17      = 3,   // 11
};

// ---- to_string overloads for the header enums ------------------------------
//  Consistent with `to_string(ChannelMode)`, `to_string(VbrCbrError)`, and
//  the dozen other formatters in the project. Used by main.cpp to avoid
//  hard-coded "MPEG-1" / "MPEG-2" literals at call sites.

[[nodiscard]] constexpr std::string_view
to_string(MpegVersion v) noexcept
{
    switch (v) {
        case MpegVersion::Mpeg1: return "MPEG-1";
        case MpegVersion::Mpeg2: return "MPEG-2";
        case MpegVersion::Reserved:
        default:                 return "reserved";
    }
    return "reserved";
}

// Used by CLI --analyze -vv (run_analyze) to report MPEG Layer
// and Emphasis. Both to_string overloads below are exercised by
// the diagnostic output path.
[[nodiscard]] constexpr std::string_view
to_string(MpegLayer l) noexcept
{
    switch (l) {
        case MpegLayer::Layer1: return "Layer I";
        case MpegLayer::Layer2: return "Layer II";
        case MpegLayer::Layer3: return "Layer III";
        case MpegLayer::Reserved:
        default:                return "reserved";
    }
    return "reserved";
}

[[nodiscard]] constexpr std::string_view
to_string(Emphasis e) noexcept
{
    switch (e) {
        case Emphasis::None:    return "none";
        case Emphasis::Ms50_15: return "50/15 ms";
        case Emphasis::CcitJ17: return "CCIT J.17";
        case Emphasis::Reserved:
        default:                return "reserved";
    }
    return "reserved";
}

// ============================================================================
//  main_data_begin: width and reservoir limit (version-dependent)
// ============================================================================
//
//  ISO/IEC 11172-3 §2.4.3.4: MPEG-1 uses a 9-bit main_data_begin (0..511).
//  ISO/IEC 13818-3 §2.4.3.2: MPEG-2 LSF uses an 8-bit field (0..255).
//  Reading/writing 9 bits for LSF steals one bit from private_bits and
//  shifts the entire side-info parse: every MPEG-2 frame then fails with
//  TruncatedSideInfo. The declared side-info sizes (9/17 bytes) only
//  balance with an 8-bit field.
//
[[nodiscard]] constexpr std::uint32_t
main_data_begin_bits(MpegVersion v) noexcept
{
    return v == MpegVersion::Mpeg1 ? 9u : 8u;
}

[[nodiscard]] constexpr std::uint16_t
max_main_data_begin(MpegVersion v) noexcept
{
    return v == MpegVersion::Mpeg1 ? 511u : 255u;
}

// ============================================================================
//  Frame header
// ============================================================================

/// A parsed MPEG-1/2 Layer III frame header (32 bits).
///
/// The bit-fields match the ISO/IEC 11172-3 §2.4.1.3 layout exactly, so
/// that the struct can be cast to/from a 32-bit word when needed. The
/// `to_u32()` and `from_u32()` functions provide explicit, portable
/// conversion.
///
struct FrameHeader {
    MpegVersion  version       : 2 = MpegVersion::Mpeg1;
    MpegLayer    layer         : 2 = MpegLayer::Layer3;
    bool         has_crc       : 1 = false;
    std::uint8_t bitrate_idx   : 4 = 0;      // 0..15 (0 = free, 15 = reserved)
    std::uint8_t samplerate_idx: 2 = 0;      // 0..3 (3 = reserved)
    bool         padding       : 1 = false;
    bool         is_private    : 1 = false;
    ChannelMode  mode          : 2 = ChannelMode::Stereo;
    std::uint8_t mode_ext      : 2 = 0;
    bool         copyright     : 1 = false;
    bool         original      : 1 = false;
    Emphasis     emphasis      : 2 = Emphasis::None;

    // -------------------------------------------------------------------
    //  Derived quantities — defined in frame_packer.cpp
    // -------------------------------------------------------------------

    /// Bitrate in kbps (0 for free-format or invalid indices).
    [[nodiscard]] std::uint32_t bitrate_kbps() const noexcept;

    /// Sample rate in Hz (0 for reserved indices).
    [[nodiscard]] std::uint32_t sample_rate_hz() const noexcept;

    /// Total frame size in bytes, including header and padding.
    /// Returns 0 for invalid (bitrate, samplerate) combinations.
    [[nodiscard]] std::size_t frame_bytes() const noexcept;

    /// Size of the main-data region within this frame in bytes.
    /// Returns 0 if the header is inconsistent.
    [[nodiscard]] std::size_t main_data_bytes() const noexcept;

    // -------------------------------------------------------------------
    //  Serialization — defined in frame_packer.cpp
    // -------------------------------------------------------------------

    /// Serialize the header to a 32-bit big-endian word.
    [[nodiscard]] std::uint32_t to_u32() const noexcept;

    /// Parse a header from a 32-bit big-endian word.
    [[nodiscard]] static std::expected<FrameHeader, FrameError>
    from_u32(std::uint32_t word) noexcept;

    /// Parse a header from 4 bytes (big-endian).
    [[nodiscard]] static std::expected<FrameHeader, FrameError>
    from_bytes(std::span<const std::uint8_t, 4> data) noexcept;

    // -------------------------------------------------------------------
    //  Trivial accessors — defined inline
    // -------------------------------------------------------------------

    /// Number of granules in this frame.
    [[nodiscard]] constexpr std::size_t granules() const noexcept {
        return version == MpegVersion::Mpeg1 ? kGranulesMpeg1 : kGranulesMpeg2;
    }

    /// Number of channels in this frame.
    [[nodiscard]] constexpr std::size_t channels() const noexcept {
        return mode == ChannelMode::Mono ? kChannelsMono : kChannelsStereo;
    }

    /// Side-info size in bytes for this (version, mode) combination.
    [[nodiscard]] constexpr std::size_t side_info_bytes() const noexcept {
        if (version == MpegVersion::Mpeg1) {
            return channels() == 1 ? kSideInfoBytesMpeg1Mono
                                   : kSideInfoBytesMpeg1Stereo;
        }
        return channels() == 1 ? kSideInfoBytesMpeg2Mono
                               : kSideInfoBytesMpeg2Stereo;
    }

    /// Cheap validity check that does not consult bitrate tables.
    /// Returns true if the header's fields are individually valid.
    ///
    /// Used by FramePacker::pack_frame() as the header pre-check;
    /// from_bytes() performs the same checks plus frame-size and
    /// sync validation. Also available to external consumers that
    /// build synthetic headers.
    [[nodiscard]] constexpr bool is_structurally_valid() const noexcept {
        if (version == MpegVersion::Reserved) return false;
        if (layer != MpegLayer::Layer3) return false;
        if (bitrate_idx == 0 || bitrate_idx == 15) return false;
        if (samplerate_idx == 3) return false;
        if (emphasis == Emphasis::Reserved) return false;
        return true;
    }

    [[nodiscard]] constexpr bool operator==(const FrameHeader&) const noexcept = default;
};

static_assert(sizeof(FrameHeader) <= 4,
    "FrameHeader must pack into a single 32-bit word");

// ============================================================================
//  Side information — per-granule/per-channel
// ============================================================================

/// Side information for one granule-channel pair.
struct GranuleChannelSideInfo {
    std::uint16_t part2_3_length    : 12 = 0;
    std::uint16_t big_values        :  9 = 0;
    std::uint16_t global_gain       :  8 = 0;
    std::uint16_t scalefac_compress :  9 = 0;

    bool          window_switching  :  1 = false;
    std::uint8_t  block_type        :  2 = 0;
    std::uint8_t  mixed_block_flag  :  1 = 0;
    std::uint8_t  table_select      :  5 = 0;
    std::uint8_t  table_select_b    :  5 = 0;   // region 1
    std::uint8_t  table_select_c    :  5 = 0;   // region 2
    std::uint16_t subblock_gain     :  9 = 0;

    std::uint8_t  region0_count     :  4 = 0;
    std::uint8_t  region1_count     :  3 = 0;

    bool          preflag           :  1 = false;
    std::uint8_t  scalefac_scale    :  1 = 0;
    bool          count1table_select:  1 = false;

    [[nodiscard]] constexpr bool
    operator==(const GranuleChannelSideInfo&) const noexcept = default;
};

/// Is this a block_type==2 (short block, short scalefactors)?
///
/// NOTE: this is NOT the same as "uses fixed 36/576 region
/// boundaries". Start (block_type=1) and stop (block_type=3)
/// blocks also use fixed regions (window_switching=true), but
/// their scalefactors are long-style. See
/// compute_big_values_regions() in huffman.cpp.
///
/// ISO 11172-3 §2.4.3.4: short blocks use window_switching_flag == 1
/// and block_type == 2. Centralised so parse.cpp / huffman.cpp /
/// optimizer.cpp can't drift.
[[nodiscard]] constexpr bool
has_short_blocks(const GranuleChannelSideInfo& gc) noexcept {
    return gc.window_switching && gc.block_type == 2;
}

/// Complete side information for a whole frame.
struct SideInfo {
    std::uint16_t main_data_begin :  9 = 0;
    std::uint8_t  private_bits    :  5 = 0;
    std::array<std::uint8_t, 2> scfsi{0, 0};

    /// Indexed [granule][channel].
    std::array<std::array<GranuleChannelSideInfo, 2>, 2> gr_ch{};

    [[nodiscard]] constexpr bool operator==(const SideInfo&) const noexcept = default;
};

// ============================================================================
//  Scalefactors
// ============================================================================

/// Scalefactors for one granule-channel pair.
/// Long blocks use 22 scalefactors; short blocks use 13×3 = 39.
struct Scalefactors {
    std::array<std::int8_t, kMaxScalefactors> values{};
    std::uint8_t count{0};

    [[nodiscard]] constexpr bool operator==(const Scalefactors&) const noexcept = default;
};

// ============================================================================
//  A fully-decoded frame
// ============================================================================

// ============================================================================
//  FrameArena / ArenaRef — арена-аллокатор для данных кадров 
// ============================================================================
//  Все кадры одного потока разделяют три монотонных буфера вместо 12
//  независимых векторов на кадр. Это устраняет ~138 пар
//  new/delete на каждый аудиокадр при парсинге.
//
//  ArenaRef хранит {индекс, длина}, а не указатель, поэтому остаётся
//  валидным при реаллокациях арены во время потокового парсинга и при
//  перемещении ParsedStream (арена живёт в куче через unique_ptr).
// ============================================================================
struct FrameArena;

/// Ссылка на непрерывный срез данных внутри арены.
struct ArenaRef {
    std::uint32_t offset{0};
    std::uint32_t count{0};
    [[nodiscard]] constexpr bool empty() const noexcept {
        return count == 0;
    }
};

/// Владеющий монотонный буфер для всех кадров потока.
struct FrameArena {
    std::vector<QuantPair>         big_values;
    std::vector<Count1Quad>        count1;
    std::vector<std::uint8_t>      scalefac_bits;

    /// Переместить временный вектор в арену; возвращает ссылку на срез.
    MP3PACKER_API_EXTENSION ArenaRef append_big_values(std::vector<QuantPair>&& v) {
        ArenaRef r{static_cast<std::uint32_t>(big_values.size()),
                   static_cast<std::uint32_t>(v.size())};
        big_values.insert(big_values.end(),
                          std::make_move_iterator(v.begin()),
                          std::make_move_iterator(v.end()));
        return r;
    }
    MP3PACKER_API_EXTENSION ArenaRef append_count1(std::vector<Count1Quad>&& v) {
        ArenaRef r{static_cast<std::uint32_t>(count1.size()),
                   static_cast<std::uint32_t>(v.size())};
        count1.insert(count1.end(),
                      std::make_move_iterator(v.begin()),
                      std::make_move_iterator(v.end()));
        return r;
    }
    MP3PACKER_API_EXTENSION ArenaRef append_scalefac_bits(std::vector<std::uint8_t>&& v) {
        ArenaRef r{static_cast<std::uint32_t>(scalefac_bits.size()),
                   static_cast<std::uint32_t>(v.size())};
        scalefac_bits.insert(scalefac_bits.end(),
                             std::make_move_iterator(v.begin()),
                             std::make_move_iterator(v.end()));
        return r;
    }

    [[nodiscard]] std::span<const QuantPair>
    big_values_view(ArenaRef r) const noexcept {
        if (r.count > big_values.size() ||
        r.offset > big_values.size() - r.count) return {};
        return {big_values.data() + r.offset, r.count};
    }
    [[nodiscard]] std::span<const Count1Quad>
    count1_view(ArenaRef r) const noexcept {
        if (r.count > count1.size() ||
        r.offset > count1.size() - r.count) return {};
        return {count1.data() + r.offset, r.count};
    }
    [[nodiscard]] std::span<const std::uint8_t>
    scalefac_bits_view(ArenaRef r) const noexcept {
        if (r.count > scalefac_bits.size() ||
        r.offset > scalefac_bits.size() - r.count) return {};
        return {scalefac_bits.data() + r.offset, r.count};
            }
        /// Предвыделить `count` элементов и вернуть {ссылка, записываемый
        /// span}. Бросает std::bad_alloc при нехватке памяти — вызывающий
        /// код обязан обернуть в try/catch (parse.cpp это делает).
        std::pair<ArenaRef, std::span<QuantPair>>
        reserve_big_values(std::size_t count) {
        // ArenaRef stores u32 offsets: refuse to wrap around.
        if (big_values.size() + count
            > std::numeric_limits<std::uint32_t>::max()) {
            throw std::bad_alloc{};
        }
            ArenaRef r{static_cast<std::uint32_t>(big_values.size()),
                       static_cast<std::uint32_t>(count)};
            big_values.resize(big_values.size() + count);
            return {r, {big_values.data() + r.offset, count}};
        }
        std::pair<ArenaRef, std::span<Count1Quad>>
        reserve_count1(std::size_t count) {
        // ArenaRef stores u32 offsets: refuse to wrap around.
        if (count1.size() + count
            > std::numeric_limits<std::uint32_t>::max()) {
            throw std::bad_alloc{};
        }
            ArenaRef r{static_cast<std::uint32_t>(count1.size()),
                       static_cast<std::uint32_t>(count)};
            count1.resize(count1.size() + count);
            return {r, {count1.data() + r.offset, count}};
        }
        std::pair<ArenaRef, std::span<std::uint8_t>>
        reserve_scalefac_bits(std::size_t count) {
        // ArenaRef stores u32 offsets: refuse to wrap around.
        if (scalefac_bits.size() + count
            > std::numeric_limits<std::uint32_t>::max()) {
            throw std::bad_alloc{};
        }
            ArenaRef r{static_cast<std::uint32_t>(scalefac_bits.size()),
                       static_cast<std::uint32_t>(count)};
            scalefac_bits.resize(scalefac_bits.size() + count);
            return {r, {scalefac_bits.data() + r.offset, count}};
        }
        /// Откатить арену к `new_size` при ошибке декодирования.
        /// Сжатие вектора не бросает исключений, поэтому метод `noexcept`.
        void truncate_big_values(std::size_t new_size) noexcept {
            if (new_size < big_values.size()) big_values.resize(new_size);
        }
        void truncate_count1(std::size_t new_size) noexcept {
            if (new_size < count1.size()) count1.resize(new_size);
        }
        void truncate_scalefac_bits(std::size_t new_size) noexcept {
            if (new_size < scalefac_bits.size()) scalefac_bits.resize(new_size);
        }
        };

struct DecodedFrame {
    /// Source offset in the original file (for diagnostics).
    std::uint64_t source_offset{0};

    /// Parsed header.
    FrameHeader header{};

    /// Side information.
    SideInfo side_info{};

    /// Scalefactors per granule/channel (integer values; diagnostic only).
    std::array<std::array<Scalefactors, 2>, 2> scalefactors{};

    /// Арена, владеющая данными. Не владеющий указатель; нулл для кадров,
    /// созданных вне парсера (синтетические тестовые фреймы).
    const FrameArena* arena{nullptr};

    /// Quantized spectral pairs (big_values region) — ссылки в арену.
    std::array<std::array<ArenaRef, 2>, 2> big_values{};

    /// Count1 quadruples — ссылки в арену.
    std::array<std::array<ArenaRef, 2>, 2> count1{};

    /// Raw scalefactor bits (part 2), preserved verbatim — ссылки в арену.
    std::array<std::array<ArenaRef, 2>, 2> scalefac_bits{};

    std::array<std::array<std::uint16_t, 2>, 2> scalefac_bit_count{};

    /// Original CRC (if present).
    std::optional<std::uint16_t> crc{};

    /// Trailing padding bits at the end of main data.
    /// API extension: ancillary-bit diagnostic populated by the parser;
    /// not compared by verify_round_trip (encoder padding may differ).
    std::uint8_t trailing_padding_bits{0};

    // ---- Доступ к данным через арену (совместимый интерфейс) ----
    [[nodiscard]] std::span<const QuantPair>
    big_values_view(std::size_t gr, std::size_t ch) const noexcept {
        if (arena == nullptr || big_values[gr][ch].empty()) return {};
        return arena->big_values_view(big_values[gr][ch]);
    }
    [[nodiscard]] std::span<const Count1Quad>
    count1_view(std::size_t gr, std::size_t ch) const noexcept {
        if (arena == nullptr || count1[gr][ch].empty()) return {};
        return arena->count1_view(count1[gr][ch]);
    }
    [[nodiscard]] std::span<const std::uint8_t>
    scalefac_bits_view(std::size_t gr, std::size_t ch) const noexcept {
        if (arena == nullptr || scalefac_bits[gr][ch].empty()) return {};
        return arena->scalefac_bits_view(scalefac_bits[gr][ch]);
    }
};


// ---------------------------------------------------------------------------
//  total_main_data_bits — суммарное число бит main data в кадре.
// ---------------------------------------------------------------------------
//  Складывает part2_3_length по всем (granule, channel). Живёт после
//  DecodedFrame, потому что обращается к его полям напрямую.
//
[[nodiscard]] inline std::uint32_t
total_main_data_bits(const DecodedFrame& df,
                     const FrameHeader&  h) noexcept
{
    std::uint32_t total = 0;
    for (std::size_t gr = 0; gr < h.granules(); ++gr) {
        for (std::size_t ch = 0; ch < h.channels(); ++ch) {
            total += df.side_info.gr_ch[gr][ch].part2_3_length;
        }
    }
    return total;
}

[[nodiscard]] inline std::uint32_t
total_main_data_bits(const DecodedFrame& df) noexcept
{
    return total_main_data_bits(df, df.header);
}

// ============================================================================
//  Frame packer configuration
// ============================================================================

struct FramePackerConfig {
    /// If true, recompute and rewrite the CRC for each frame.
    /// If false, preserve the original CRC value (which may be incorrect
    /// after recompression — only use when the target decoder ignores CRC).
    bool recompute_crc{false};

    /// If true, remove the CRC field entirely from the output. Saves
    /// two bytes per frame (the CRC field size). The MPEG-1 protection
    /// bit is cleared accordingly and the reserved 2 bytes become
    /// main-data capacity, so the reservoir solver automatically
    /// benefits from the reduced padding.
    ///
    /// Ignored when the frame has no CRC (`has_crc == false`) — such
    /// frames are already 2 bytes smaller.
    bool strip_crc{false};

    /// If true, force the padding bit to 0 (may change frame size).
    /// 
    bool force_no_padding{false};

    /// If true, allow the `main_data_begin` field to be rewritten.
    bool rewrite_main_data_begin{true};

    /// If true, verify each packed frame by re-parsing it.
    bool verify_round_trip{false};

    /// If true, force `main_data_begin = 0` on every frame so a decoder
    /// can start at any frame boundary without buffering the preceding
    /// reservoir. Makes the output self-synchronising at the cost of
    /// ~0.5-1% larger files (surplus can no longer be carried forward).
    ///
    /// Implies `ReservoirConfig::prefer_immediate_flush`; the optimizer
    /// honours this flag in `FramePacker::pack_frame`.
    bool streamable{false};
};

// ============================================================================
//  Frame packer statistics
// ============================================================================

struct FramePackerStats {
    /// IN-TREE: the self-test invariant "FramePacker one-shot vs streaming
/// APIs" reads frames_packed / bytes_written. The optimizer keeps its
/// own aggregates; embedders driving FramePacker directly use these.
    std::size_t frames_packed{0};
    std::size_t bytes_written{0};
    // IN-TREE: Mp3Optimizer::pack_all_frames() aggregates these into
    // OptimizeStats (crc_recomputed / crc_fallback_computed / mdb_rewritten /
    // padding_bits_removed), rendered by the CLI at -vv.
    std::size_t crc_recomputed{0};
    /// Frames where recompute_crc was OFF and the source CRC was
    /// missing — a fresh CRC was computed to keep the frame valid
    /// for strict decoders. Zero in the common case.
    std::size_t crc_fallback_computed{0};
    std::size_t main_data_begin_rewritten{0};
    /// Number of frames whose padding bit was cleared by
    /// cfg.force_no_padding (input had padding, output does not).
    std::size_t padding_removed{0};
};

// ============================================================================
//  The frame packer
// ============================================================================
//
//  Stateless with respect to frames: `pack_frame` takes one `DecodedFrame`
//  and its target output position, and writes a byte-exact MP3 frame into
//  a caller-provided buffer. The caller manages the bit reservoir across
//  frames (see `BitReservoirSolver`).
//
class FramePacker {
public:
    // -------------------------------------------------------------------
    //  Construction
    // -------------------------------------------------------------------
    explicit FramePacker(FramePackerConfig cfg = {}) noexcept
        : cfg_(cfg) {}

    FramePacker(const FramePacker&)            = delete;
    FramePacker& operator=(const FramePacker&) = delete;
    FramePacker(FramePacker&&) noexcept        = default;
    FramePacker& operator=(FramePacker&&) noexcept = default;
    ~FramePacker() = default;

    // -------------------------------------------------------------------
    //  Single-frame packing — defined in frame_packer.cpp
    // -------------------------------------------------------------------
    //
    //  Inputs:
    //    frame            — the frame to pack, in decoded form.
    //    main_data_begin  — bytes to borrow from the reservoir (9-bit field).
    //    output           — byte buffer large enough to hold the whole frame.
    //
    //  Output:
    //    Number of bytes actually written, or an error.
    //
    // header_override позволяет вызывающей стороне подменить
    // заголовок кадра без глубокого копирования всего
    // DecodedFrame (которое содержит большие векторы Huffman-
    // данных). Если nullptr — используется frame.header.
    /// If `preencoded_audio` is empty, the audio is encoded inline
    /// (single-pass mode, correct only when main_data_begin == 0).
    /// If non-empty, it MUST be at most main_data_bytes() long and is
    /// copied verbatim into the main-data region; the remainder is
    /// zero-filled. This is the path used by the two-pass reservoir
    /// packer in optimizer.cpp::pack_all_frames.
    [[nodiscard]] std::expected<std::size_t, FrameError>
    pack_frame(const DecodedFrame&           frame,
               std::uint16_t                 main_data_begin,
               std::span<std::uint8_t>       output,
               const FrameHeader*            header_override = nullptr,
               std::span<const std::uint8_t> preencoded_audio = {}) noexcept;

    /// Encode a frame's audio payload (scalefactors + Huffman) into a
    /// standalone byte buffer, byte-padded at the end. The returned
    /// buffer has at most main_data_bytes() bytes.
    ///
    /// Used by the two-pass bit-reservoir packer: the
    /// caller concatenates all per-frame audio buffers into one stream,
    /// then slices it per-frame according to the reservoir plan.
    [[nodiscard]] MP3PACKER_API_EXTENSION std::expected<ByteVector, FrameError>
    encode_frame_audio(const DecodedFrame& frame,
                       const FrameHeader&  h) noexcept;

    /// Append a frame's audio payload to `out`, byte-padded at the end.
    /// Returns the number of bytes appended. Avoids the per-frame
    /// temporary allocation of encode_frame_audio() when the caller is
    /// concatenating many frames into one buffer (pack_all_frames).
    [[nodiscard]] std::expected<std::size_t, FrameError>
    encode_frame_audio_into(const DecodedFrame& frame,
                            const FrameHeader&  h,
                            ByteVector&         out) noexcept;

    // -------------------------------------------------------------------
    //  Batch packing — defined in frame_packer.cpp
    // -------------------------------------------------------------------

    /// Pack a batch of frames.
    ///
    /// **Single-pass mode only.** The current implementation does
    /// not splice audio from prior frames, so every
    /// `main_data_begins[i]` must be zero. Non-zero values return
    /// `FrameError::ReservoirViolation` from `pack_frame()`.
    /// Reservoir-aware batch packing lives in
    /// `Mp3Optimizer::pack_all_frames()` (two-pass).
    ///
    /// Public API (external use only): not called by the in-tree pipeline, which
    /// uses the two-pass `Mp3Optimizer::pack_all_frames()`. Exposed
    /// for external consumers that only need single-pass, zero-mdb
    /// packing.
    [[nodiscard]] MP3PACKER_API_EXTENSION std::expected<std::size_t, FrameError>
    pack_stream(std::span<const DecodedFrame>     frames,
                std::span<const std::uint16_t>    main_data_begins,
                std::span<std::uint8_t>           output) noexcept;

    // -------------------------------------------------------------------
    //  Accessors — trivial, defined inline
    // -------------------------------------------------------------------
    [[nodiscard]] const FramePackerConfig& config() const noexcept {
        return cfg_;
    }
    [[nodiscard]] const FramePackerStats& stats() const noexcept {
        return stats_;
    }
    /// API extension (external use only): stats reuse for embedders.
    void reset_stats() noexcept { stats_ = {}; }

private:
    // -------------------------------------------------------------------
    //  Serialization helpers — defined in frame_packer.cpp
    // -------------------------------------------------------------------
    [[nodiscard]] std::expected<void, FrameError>
    write_side_info(BitWriterBuffered& w,
                    const SideInfo&    si,
                    const FrameHeader& h) const noexcept;

    [[nodiscard]] std::expected<void, FrameError>
    write_granule_channel(BitWriterBuffered&                    w,
                          const GranuleChannelSideInfo& gc,
                          const FrameHeader&            h) const noexcept;

    [[nodiscard]] std::expected<void, FrameError>
    write_main_data(BitWriter&          w,
                    const DecodedFrame& frame,
                    const FrameHeader&  h) const noexcept;

    // -------------------------------------------------------------------
    //  CRC — computed via crc16::frame_crc() in core/crc_table.hpp.
    //  No separate method; CRC is written in pack_frame() and
    //  verified in verify_packed_frame().
    // -------------------------------------------------------------------
    //  Verification — defined in frame_packer.cpp
    // -------------------------------------------------------------------
    [[nodiscard]] std::expected<void, FrameError>
    verify_packed_frame(std::span<const std::uint8_t> frame,
                        std::uint16_t                  expected_mdb) const noexcept;

    // -------------------------------------------------------------------
    //  Data members
    // -------------------------------------------------------------------
    FramePackerConfig cfg_;
    FramePackerStats  stats_{};
};

// ============================================================================
//  Free functions — declared here, defined in frame_packer.cpp
// ============================================================================

/// Parse a frame header from a raw byte buffer at the given offset.
[[nodiscard]] std::expected<FrameHeader, FrameError>
parse_frame_header(std::span<const std::uint8_t> data,
                   std::size_t                   offset = 0) noexcept;

/// Scan for the next MPEG-1/2 Layer III frame sync at or after
/// `start`. Returns `data.size()` if no valid sync is found.
///
/// Shared with parse.cpp (stream parse) so both callers use
/// one scanner with identical false-positive filtering.
[[nodiscard]] std::size_t
find_next_sync(std::span<const std::uint8_t> data,
               std::size_t                   start) noexcept;

/// Compute the byte offset where main_data begins for a given header.
[[nodiscard]] std::size_t
main_data_offset(const FrameHeader& h) noexcept;

// ============================================================================
//  Detail helpers
// ============================================================================

namespace detail {

/// Emit the 4-byte MPEG header and zero the side-info block for a
/// metadata (XING / VBRI) frame. Shared by
/// write_xing_into_first_frame(), write_vbri_into_first_frame(),
/// and write_vbri_into_first_frame_preserved().
///
/// Returns false if `frame_bytes` is too small to hold the header
/// and side-info block.
[[nodiscard]] bool
prepare_metadata_frame(std::span<std::uint8_t> frame_bytes,
                       const FrameHeader&      header) noexcept;
/// Zero [from, to) inside `buf`, clamped to the buffer. ONE implementation
/// for the metadata-frame tail fill and the 32-byte VBRI gap, which were
/// open-coded five times across lame_header.cpp.
void zero_fill_range(std::span<std::uint8_t> buf,
                     usize from, usize to) noexcept;

} // namespace detail

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(std::is_trivially_copyable_v<FrameHeader>);
static_assert(std::is_trivially_copyable_v<SideInfo>);
static_assert(std::is_trivially_copyable_v<GranuleChannelSideInfo>);
static_assert(std::is_trivially_copyable_v<Scalefactors>);
static_assert(std::is_trivially_copyable_v<FramePackerConfig>);

static_assert(kGranulesMpeg1 == 2);
static_assert(kGranulesMpeg2 == 1);
static_assert(kChannelsMono == 1);
static_assert(kChannelsStereo == 2);

static_assert(kSideInfoBytesMpeg1Mono   == 17);
static_assert(kSideInfoBytesMpeg1Stereo == 32);
static_assert(kSideInfoBytesMpeg2Mono   ==  9);
static_assert(kSideInfoBytesMpeg2Stereo == 17);

static_assert(kMaxFrameBytes == 1441,
    "Largest valid MP3 frame is 1440 bytes + 1 byte of padding");

static_assert(kMaxSfbShort * 3 == kMaxScalefactors,
    "Short blocks have 13 bands × 3 windows = 39 scalefactors");

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_FRAME_PACKER_HPP