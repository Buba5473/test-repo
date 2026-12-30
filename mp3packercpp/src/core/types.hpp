// ============================================================================
//  Макрос-обозначатель для расширений API (API extension)
// ============================================================================
//
//  MP3PACKER_API_EXTENSION помечает функции/типы, которые НЕ используются во внутреннем конвейере,
//  но предоставлены для внешних потребителей. Это делает поверхность публичного API
//  поддающейся аудиту: поиск по макросу выдаёт все расширения в одном месте.
//
//  Макрос намеренно ничего не делает на уровне языка — он существует исключительно как документация.
//  Если будущий инструмент захочет удалить неиспользуемые расширения,
//  он может опираться на этот маркер.
//
// MP3PACKER_SIMD_SEAM marks a per-ISA entry point that deliberately
// forwards to the portable multi-symbol core implementation. Huffman
// bit emission/decoding is inherently sequential (each code's length
// determines where the next begins), so no SIMD kernel exists for it.
// The seam is kept so a future multi-symbol kernel can be plugged in
// without touching parse.cpp / frame_packer.cpp. Audit: grep the macro.
#ifndef MP3PACKER_SIMD_SEAM
#  define MP3PACKER_SIMD_SEAM  /* sequential-by-nature ISA forwarder */
#endif

#ifndef MP3PACKER_API_EXTENSION
#  define MP3PACKER_API_EXTENSION  /* расширение API (только для внешнего использования) */
#endif

// ============================================================================
//  mp3packercpp — Common types, aliases, and low-level utilities
//  ---------------------------------------------------------------------------
//  This header is included by every translation unit in the project. It
//  provides:
//
//    1. Fixed-width integer aliases (u8/u16/u32/u64, i8..i64).
//    2. Byte-span aliases (ByteView, MutableByteView, ByteVector).
//    3. A shorthand for `std::expected<T, E>` — `Result<T, E>`.
//    4. A small `CommonError` enum for utilities that do not have a
//       module-specific error type.
//    5. Endian helpers (read/write big-endian integers, byteswap).
//    6. Bit-manipulation wrappers (popcount, countl_zero, …) that work on
//       both GCC/Clang builtins and portable fallbacks.
//    7. Alignment utilities (align_up, align_down, is_aligned).
//    8. Saturating / checked integer arithmetic.
//    9. Project version constants.
//   10. Compile-time feature detection macros (MP3PACKER_*).
//
//  Design principles
//  -----------------
//  * No allocation. No exceptions. No RTTI. No virtual functions.
//  * Everything is `constexpr` where possible, `noexcept` everywhere.
//  * Header-only; no companion .cpp.
//  * All symbols live in `namespace mp3packer` (or a nested namespace).
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_TYPES_HPP
#define MP3PACKER_CORE_TYPES_HPP

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <array>
#include <bit>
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

// ============================================================================
//  Compiler / platform detection
// ============================================================================

// ---- Architecture ---------------------------------------------------------
#if defined(__x86_64__) || defined(_M_X64) || defined(__amd64__)
#  define MP3PACKER_ARCH_X86_64 1
#elif defined(__aarch64__) || defined(_M_ARM64)
#  define MP3PACKER_ARCH_ARM64 1
#else
#  define MP3PACKER_ARCH_UNKNOWN 1
#endif

// ---- Compiler -------------------------------------------------------------
#if defined(__clang__)
#  define MP3PACKER_COMPILER_CLANG 1
#elif defined(__GNUC__)
#  define MP3PACKER_COMPILER_GCC 1
#elif defined(_MSC_VER)
#  define MP3PACKER_COMPILER_MSVC 1
#else
#  define MP3PACKER_COMPILER_UNKNOWN 1
#endif

// ---- Builtin availability -------------------------------------------------
// MP3PACKER_HAS_BUILTIN is an API-extension utility: no in-tree caller;
// provided so embedders can probe builtins with the same spelling.
#if defined(MP3PACKER_COMPILER_CLANG) || defined(MP3PACKER_COMPILER_GCC)
#  define MP3PACKER_HAS_BUILTIN(x) __has_builtin(x)
/* API extension: LIKELY unused in-tree; for embedders. */
#  define MP3PACKER_LIKELY(x)      __builtin_expect(!!(x), 1)
#  define MP3PACKER_UNLIKELY(x)    __builtin_expect(!!(x), 0)
/* IN-TREE: FORCE_INLINE (crc16::update), NOINLINE (cold error paths),
   LIKELY/UNLIKELY (bit-reader / cost kernels). RESTRICT and ASSUME_ALIGNED
   remain API extensions for embedders. */
#  define MP3PACKER_FORCE_INLINE   inline __attribute__((always_inline))
#  define MP3PACKER_NOINLINE       __attribute__((noinline))
#  define MP3PACKER_RESTRICT       __restrict__
#  if MP3PACKER_HAS_BUILTIN(__builtin_assume_aligned)
#    define MP3PACKER_ASSUME_ALIGNED(p, a) __builtin_assume_aligned((p), (a))
#  else
#    define MP3PACKER_ASSUME_ALIGNED(p, a) (p)
#  endif
#else
#  define MP3PACKER_HAS_BUILTIN(x) 0
#  define MP3PACKER_LIKELY(x)      (x)
#  define MP3PACKER_UNLIKELY(x)    (x)
#  define MP3PACKER_FORCE_INLINE   inline
#  define MP3PACKER_NOINLINE
#  define MP3PACKER_RESTRICT
#  define MP3PACKER_ASSUME_ALIGNED(p, a) (p)
#endif

// ---- Warning-suppression macros (single source) ---------------------------
//  Несколько TU'ов глушат -Wconversion / -Wsign-conversion из-за
//  присваиваний в битовые поля структур (FrameHeader, SideInfo,
//  GranuleChannelSideInfo). Значения маскируются через mask_to<>, но
//  GCC всё равно ругается на сужение. Чтобы не дублировать #pragma
//  в шапке каждого TU — определяем макрос здесь.
//
//  Использование в .cpp:
//      MP3PACKER_WARN_CONVERSION_PUSH   // в начале TU
//      MP3PACKER_WARN_CONVERSION_POP    // в конце TU
//
#if defined(MP3PACKER_COMPILER_GCC) || defined(MP3PACKER_COMPILER_CLANG)
// Push diagnostic state and silence conversion warnings for the
// following region. Must be paired with MP3PACKER_WARN_CONVERSION_POP
// (typically at end of the .cpp translation unit).
#  define MP3PACKER_WARN_CONVERSION_PUSH \
      _Pragma("GCC diagnostic push") \
      _Pragma("GCC diagnostic ignored \"-Wconversion\"") \
      _Pragma("GCC diagnostic ignored \"-Wsign-conversion\"")
#  define MP3PACKER_WARN_CONVERSION_POP \
      _Pragma("GCC diagnostic pop")
#else
#  define MP3PACKER_WARN_CONVERSION_PUSH
#  define MP3PACKER_WARN_CONVERSION_POP
#endif

// ---- C++23 features we rely on --------------------------------------------
// GCC 13 reports `__cplusplus == 202100L` for -std=c++23 and
// lacks terminal support in std::print; GCC 14+ / Clang 18+
// report the official 202302L. The static_assert below requires
// that official value, matching the README's toolchain matrix.
#if defined(_MSC_VER) && !defined(__clang__)
// MSVC reports __cplusplus == 199711L unless /Zc:__cplusplus
// is set. _MSVC_LANG is always accurate for MSVC.
static_assert(_MSVC_LANG >= 202302L,
    "mp3packercpp requires /std:c++latest or /std:c++23");
#else
// The codebase uses std::print and std::format from GCC 14+ /
// Clang 18+ / MSVC 19.36+. GCC 13 reports __cplusplus == 202100L
// but its std::print lacks terminal support and requires manual
// libstdc++exp wiring. Require the official 202302L value.
static_assert(__cplusplus >= 202302L,
    "mp3packercpp requires C++23 (GCC 14+ / Clang 18+ / MSVC 19.36+)");
#endif

// ============================================================================
//  Version constants
// ============================================================================

namespace mp3packer {

/// Semantic version of the project. When CMake defines
/// `MP3PACKER_VERSION` (it sets it to `${PROJECT_VERSION}`), we
/// use that to guarantee a single source of truth; otherwise the
/// literal below is a build-from-source fallback.
inline constexpr std::string_view kProjectName = "mp3packercpp";
#if defined(MP3PACKER_VERSION)
inline constexpr std::string_view kProjectVersion = MP3PACKER_VERSION;
#else
inline constexpr std::string_view kProjectVersion = "2.0.0";
#endif
inline constexpr std::string_view kProjectLicense = "MIT";
inline constexpr std::string_view kProjectHomepage =
    "https://github.com/buba5473/mp3packercpp";


// ============================================================================
//  Fixed-width integer aliases
// ============================================================================
//
//  These aliases exist to (a) shorten declarations and (b) make it obvious
//  at a glance that a variable's width is significant. We do NOT redefine
//  the standard types — `std::uint32_t` and `mp3packer::u32` are the same
//  type, just spelled differently.
//
using u8  = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

using i8  = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

using f32 = float;
using f64 = double;

using usize = std::size_t;
using isize = std::ptrdiff_t;

static_assert(sizeof(u8)  == 1);
static_assert(sizeof(u16) == 2);
static_assert(sizeof(u32) == 4);
static_assert(sizeof(u64) == 8);
static_assert(sizeof(i8)  == 1);
static_assert(sizeof(i16) == 2);
static_assert(sizeof(i32) == 4);
static_assert(sizeof(i64) == 8);

// ============================================================================
//  Byte-view aliases
// ============================================================================

/// Immutable view into a byte buffer.
using ByteView = std::span<const u8>;

/// Mutable view into a byte buffer.
using MutableByteView = std::span<u8>;

/// Owning byte buffer.
using ByteVector = std::vector<u8>;

/// Fixed-size byte array (for headers, magic numbers, etc.).
/// Consumed in-tree by crc_table.hpp::frame_crc; also public.
template <usize N>
using ByteArray = std::array<u8, N>;

// ============================================================================
//  Result<T, E> shorthand
// ============================================================================
//
//  `std::expected` is verbose; `Result` is not. This alias does not change
//  semantics — it is exactly `std::expected`.
//

/// API extension (external use only): convenience alias.
template <typename T, typename E>
using Result = std::expected<T, E>;

/// An "unexpected" error value, for brevity.
template <typename E>
using MP3PACKER_API_EXTENSION Unexpected = std::unexpected<E>;

// ============================================================================
//  CommonError — a fallback error enum
// ============================================================================
//
//  Modules with a specific error type (ReservoirError, HuffmanError,
//  FrameError, VbrCbrError) should use their own enum. `CommonError`
//  exists for utility functions (endian parsing, alignment, version
//  comparison) that do not belong to any one module.
//

enum class CommonError : u8 {
    Ok = 0,
    InvalidArgument,
    OutOfRange,
    OutOfMemory,
    Unsupported,
    Internal,
};

[[nodiscard]] constexpr std::string_view
to_string(CommonError e) noexcept
{
    switch (e) {
        case CommonError::Ok:             return "ok";
        case CommonError::InvalidArgument:return "invalid argument";
        case CommonError::OutOfRange:     return "out of range";
        case CommonError::OutOfMemory:    return "out of memory";
        case CommonError::Unsupported:    return "unsupported";
        case CommonError::Internal:       return "internal error";
    }
    return "unknown";
}

/// Result with the fallback error type. Modules with their own
/// error enums should use those; this alias is for downstream
/// utilities that do not belong to any one module.
template <typename T>
using CommonResult = Result<T, CommonError>;

// ============================================================================
//  Endian helpers
// ============================================================================
//
//  MP3's bitstream and file format are big-endian at the byte level
//  (though bits within a byte are written MSB-first, which is orthogonal).
//  All multi-byte fields — frame headers, side info, XING headers — are
//  stored big-endian.
//
//  On modern x86_64 hosts, `std::byteswap` compiles to a single `bswap`
//  instruction (or `movbe`), so these helpers are effectively free.
//

/// Byte-swap an integer (C++23 standard).
using std::byteswap;

/// Read a big-endian 16-bit value from 2 bytes.
[[nodiscard]] constexpr u16 read_be16(const u8* p) noexcept
{
    return static_cast<u16>(
          (static_cast<u16>(p[0]) << 8)
        |  static_cast<u16>(p[1]));
}

/// Read a big-endian 24-bit value from 3 bytes.
/// Used by the LAME tag reader (packed encoder delay/padding).
[[nodiscard]] constexpr u32 read_be24(const u8* p) noexcept
{
    return (static_cast<u32>(p[0]) << 16)
         | (static_cast<u32>(p[1]) <<  8)
         |  static_cast<u32>(p[2]);
}

/// Read a big-endian 32-bit value from 4 bytes.
[[nodiscard]] constexpr u32 read_be32(const u8* p) noexcept
{
    return (static_cast<u32>(p[0]) << 24)
         | (static_cast<u32>(p[1]) << 16)
         | (static_cast<u32>(p[2]) <<  8)
         |  static_cast<u32>(p[3]);
}

/// Read a big-endian 64-bit value from 8 bytes.
[[nodiscard]] MP3PACKER_API_EXTENSION constexpr u64 read_be64(const u8* p) noexcept
{
    return (static_cast<u64>(read_be32(p)) << 32)
         |  static_cast<u64>(read_be32(p + 4));
}

/// Write a big-endian 16-bit value to 2 bytes.
constexpr void write_be16(u8* p, u16 v) noexcept
{
    p[0] = static_cast<u8>(v >> 8);
    p[1] = static_cast<u8>(v);
}

/// Write a big-endian 24-bit value to 3 bytes.
constexpr void write_be24(u8* p, u32 v) noexcept
{
    p[0] = static_cast<u8>(v >> 16);
    p[1] = static_cast<u8>(v >>  8);
    p[2] = static_cast<u8>(v);
}

/// Write a big-endian 32-bit value to 4 bytes.
constexpr void write_be32(u8* p, u32 v) noexcept
{
    p[0] = static_cast<u8>(v >> 24);
    p[1] = static_cast<u8>(v >> 16);
    p[2] = static_cast<u8>(v >>  8);
    p[3] = static_cast<u8>(v);
}

/// Write a big-endian 64-bit value to 8 bytes.
MP3PACKER_API_EXTENSION constexpr void write_be64(u8* p, u64 v) noexcept
{
    write_be32(p,     static_cast<u32>(v >> 32));
    write_be32(p + 4, static_cast<u32>(v));
}

// Public API (external use only): convenience overloads; in-tree callers use
// the raw read_beNN(ptr) form directly.
/// Read a big-endian 16-bit value from a byte view at the given offset.
/// Returns `CommonError::OutOfRange` if fewer than 2 bytes remain.
[[nodiscard]] constexpr CommonResult<u16>
read_be16_at(ByteView data, usize offset) noexcept
{
    if (offset > data.size() || data.size() - offset < 2u) {
        return Unexpected{CommonError::OutOfRange};
    }
    return read_be16(data.data() + offset);
}

/// Read a big-endian 32-bit value from a byte view at the given offset.
[[nodiscard]] constexpr CommonResult<u32>
read_be32_at(ByteView data, usize offset) noexcept
{
    if (offset > data.size() || data.size() - offset < 4u) {
        return Unexpected{CommonError::OutOfRange};
    }
    return read_be32(data.data() + offset);
}

/// Read a big-endian 64-bit value from a byte view at the given offset.
[[nodiscard]] MP3PACKER_API_EXTENSION constexpr CommonResult<u64>
read_be64_at(ByteView data, usize offset) noexcept
{
    if (offset > data.size() || data.size() - offset < 8u) {
        return Unexpected{CommonError::OutOfRange};
    }
    return read_be64(data.data() + offset);
}

// ============================================================================
//  Alignment utilities
// ============================================================================

// align_up/align_down are used in-tree (byte_aligned_bits,
// reservoir_step); the pointer overload remains an API extension.
/// Round `value` up to the next multiple of `alignment`.
/// `alignment` must be a non-zero power of two.
[[nodiscard]] constexpr usize
align_up(usize value, usize alignment) noexcept
{
    // Called with power-of-two alignments only; assert in debug.
    // (We can't use `assert` in a `constexpr` context without <cassert>,
    // and we want to keep this header dependency-light.)
    return (value + alignment - 1u) & ~(alignment - 1u);
}

/// Round `value` down to the previous multiple of `alignment`.
[[nodiscard]] constexpr usize
align_down(usize value, usize alignment) noexcept
{
    return value & ~(alignment - 1u);
}
/// Round bits up to whole bytes (still in bits).
[[nodiscard]] constexpr u32 byte_aligned_bits(u32 bits) noexcept {
return static_cast<u32>(align_up(static_cast<usize>(bits), 8u));
}

/// Is `value` aligned to `alignment`?
[[nodiscard]] constexpr bool
is_aligned(usize value, usize alignment) noexcept
{
    return (value & (alignment - 1u)) == 0u;
}

/// Is the given pointer aligned to `alignment` bytes?
/// API extension (external use only): pointer alignment probe.
template <typename T>
[[nodiscard]] constexpr bool
is_aligned(const T* ptr, usize alignment) noexcept
{
    return is_aligned(reinterpret_cast<usize>(ptr), alignment);
}

// ============================================================================
//  Bit-manipulation wrappers
// ============================================================================
//
//  C++20 already provides `std::popcount`, `std::countl_zero`, etc. We
//  re-export them under shorter names and add a few MP3-specific helpers.
//

using std::popcount;
using std::countl_zero;
using std::countr_zero;
using std::countl_one;
using std::countr_one;
using std::has_single_bit;
using std::bit_ceil;
using std::bit_floor;
using std::bit_width;
using std::rotl;
using std::rotr;

// Public API (external use only): not called by the in-tree pipeline;
// exposed for downstream consumers needing bit utilities.
/// Return the lowest set bit of `x` (or 0 if `x == 0`).
[[nodiscard]] MP3PACKER_API_EXTENSION constexpr u32 lowest_set_bit(u32 x) noexcept
{
    return x & (~x + 1u);
}

/// Return `x` with its lowest set bit cleared.
/// Used by candidate_tables_for() to iterate the pruning mask.
[[nodiscard]] constexpr u32 clear_lowest_set_bit(u32 x) noexcept
{
    return x & (x - 1u);
}

// Public API (external use only): not called by the in-tree pipeline;
// exposed for bit-field tooling.
/// Sign-extend the low `bits` bits of `value` to a full `i32`.
///
///  Behaviour is fully defined for all values of `bits`:
///     bits == 0   → 0
///     bits >= 32  → reinterpret value as i32 (no sign extension needed)
/// API extension (external use only): sign-extension utility.
[[nodiscard]] MP3PACKER_API_EXTENSION constexpr i32 sign_extend(u32 value, u32 bits) noexcept
{
    if (bits == 0u)    return 0;
    if (bits >= 32u)   return static_cast<i32>(value);
    const u32 shift = 32u - bits;
    return static_cast<i32>(value << shift) >> shift;
}

// ============================================================================
//  Bitfield-narrowing helper
// ============================================================================
//  Явное сужающее приведение с маской. Подавляет -Wconversion
//  при записи в битовые поля (например, `part2_3_length : 12`)
//  и гарантирует, что лишние старшие биты не просачиваются.
//
template <typename T, unsigned Bits>
[[nodiscard]] constexpr T
mask_to(std::uint32_t v) noexcept
{
    static_assert(std::is_unsigned_v<T>);
    static_assert(Bits >= 1u && Bits <= std::numeric_limits<T>::digits,
                  "Bits должен умещаться в T");
    // (1u << 32) — UB. Для Bits == 32 маска совпадает со всеми
    // битами uint32_t, поэтому выделяем этот случай явно.
    const std::uint32_t mask = (Bits == 32u)
        ? std::numeric_limits<std::uint32_t>::max()
        : ((std::uint32_t{1} << Bits) - 1u);
    return static_cast<T>(v & mask);
}

// ============================================================================
//  Saturating / checked arithmetic
// ============================================================================

// Saturating helpers ARE used by the reservoir prefix sums; the
// checked_* variants below are exercised by the static_asserts at
// the bottom of this header and remain available to embedders.
/// Saturating addition for unsigned integers.
// Forward declaration: checked_add_u32 определён ниже, но используется saturating_add_u32.
[[nodiscard]] constexpr std::pair<u32, bool>
checked_add_u32(u32 a, u32 b) noexcept;

[[nodiscard]] constexpr u32 saturating_add_u32(u32 a, u32 b) noexcept
{
    const auto [v, ok] = checked_add_u32(a, b);
    return ok ? v : std::numeric_limits<u32>::max();
}

/// Saturating subtraction for unsigned integers (returns 0 on underflow).
[[nodiscard]] constexpr u32 saturating_sub_u32(u32 a, u32 b) noexcept
{
    return (a < b) ? 0u : (a - b);
}

/// Checked addition: returns `{value, true}` on success,
/// `{0, false}` on overflow.
///
/// IN-TREE: saturating_add_u32() delegates here, and the reservoir
/// prefix sums (scalar, AVX2 and threaded) rely on that saturation.
[[nodiscard]] constexpr std::pair<u32, bool>
checked_add_u32(u32 a, u32 b) noexcept
{
    const u64 sum = static_cast<u64>(a) + static_cast<u64>(b);
    if (sum > std::numeric_limits<u32>::max()) {
        return {0u, false};
    }
    return {static_cast<u32>(sum), true};
}

/// Checked multiplication: returns `std::nullopt` on overflow.
/// IN-TREE: ByteCount::to_bits() uses this to saturate instead of
/// wrapping when a byte count would overflow the bit domain.
[[nodiscard]] constexpr std::pair<u32, bool>
checked_mul_u32(u32 a, u32 b) noexcept
{
    const u64 prod = static_cast<u64>(a) * static_cast<u64>(b);
    if (prod > std::numeric_limits<u32>::max()) {
        return {0u, false};
    }
    return {static_cast<u32>(prod), true};
}

// ============================================================================
//  Bit-level constants (MP3-specific)
// ============================================================================

/// MPEG-1/2 Layer III sync word: 11 bits, all ones.
inline constexpr u32 kMpegSyncWord     = 0x7FFu;

/// Mask for the top 11 bits of a 32-bit header word.
/// IN-TREE: FrameHeader::from_u32() validates the sync with this mask;
/// kMaskSync (core/bit_mask.hpp) is the field-writing counterpart.
inline constexpr u32 kMpegSyncMask     = 0xFFE00000u;

/// Full 16-bit sync prefix (11-bit sync + 5 bits of version/layer).
inline constexpr u32 kMpegSyncPrefix16 = 0xFFE0u;

/// Mask for the top 16 bits of a 32-bit header word.
inline constexpr MP3PACKER_API_EXTENSION u32 kMpegSyncPrefix16Mask = 0xFFFF0000u;

/// Maximum size of a single MPEG-1/2 Layer III frame in bytes,
/// including the 4-byte header. The largest valid value occurs at
/// 320 kbps / 32 kHz: 144 * 320000 / 32000 = 1440, +1 padding = 1441.
///
/// Lives here (not in frame_packer.hpp) because bit_reservoir.hpp
/// uses it in a static_assert but cannot include frame_packer.hpp
/// (circular dependency: frame_packer.hpp includes bit_reservoir.hpp).
inline constexpr usize kMaxFrameBytes = 1441u;

// ============================================================================
//  Formatting support (C++23 std::print / std::format)
// ============================================================================
//
//  We provide formatters only for the types defined in this header.
//  Types defined elsewhere (BitCount, ByteCount, FrameHeader, …) have
//  their own formatters in their respective headers.
//

} // namespace mp3packer

// ---------------------------------------------------------------------------
//  std::formatter specializations
// ---------------------------------------------------------------------------
//
//  `CommonError` gets a formatter so that `std::print("{}", err)` works.
//  Integer aliases are already formattable as their underlying types.
//

#include <format>

// API extension: CommonError formatter for embedders; the in-tree
// pipeline prints module-specific error enums instead.
template <>
struct std::formatter<mp3packer::CommonError, char> {
    constexpr auto parse(std::format_parse_context& ctx) {
        return ctx.begin();
    }

    auto format(mp3packer::CommonError e,
                std::format_context& ctx) const
    {
        return std::format_to(ctx.out(), "{}", mp3packer::to_string(e));
    }
};

// ============================================================================
//  Re-open namespace for closing
// ============================================================================

namespace mp3packer {

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(std::is_trivially_copyable_v<CommonError>);
static_assert(std::is_same_v<u32, std::uint32_t>);
static_assert(std::is_same_v<i32, std::int32_t>);

// Alignment helpers must be constexpr-correct.
static_assert(align_up(0, 8)   == 0);
static_assert(align_up(1, 8)   == 8);
static_assert(align_up(8, 8)   == 8);
static_assert(align_up(9, 8)   == 16);
static_assert(align_up(15, 16) == 16);
static_assert(align_down(15, 8) == 8);
static_assert(align_down(16, 8) == 16);
static_assert(is_aligned(0, 4));
static_assert(is_aligned(16, 4));
static_assert(!is_aligned(17, 4));

// Endian helpers must round-trip.
static_assert([] {
    u8 buf[4];
    write_be32(buf, 0xDEADBEEFu);
    return read_be32(buf) == 0xDEADBEEFu;
}());

static_assert([] {
    u8 buf[2];
    write_be16(buf, 0xBEEFu);
    return read_be16(buf) == 0xBEEFu;
}());

static_assert([] {
    u8 buf[8];
    write_be64(buf, 0x0123456789ABCDEFull);
    return read_be64(buf) == 0x0123456789ABCDEFull;
}());

// Sign-extension must be correct at the boundaries.
static_assert(sign_extend(0b0111u, 4) ==  7);
static_assert(sign_extend(0b1000u, 4) == -8);
static_assert(sign_extend(0b1111u, 4) == -1);
static_assert(sign_extend(0x7FFFFFFFu, 31) == -1);
static_assert(sign_extend(0x3FFFFFFFu, 31) == 0x3FFFFFFF);
static_assert(sign_extend(0x3FFFFFFFu, 30) == -1);

// Bit-iteration helpers must be correct at the boundaries.
static_assert(lowest_set_bit(0u) == 0u);
static_assert(lowest_set_bit(0b1010u) == 0b0010u);
static_assert(clear_lowest_set_bit(0b1010u) == 0b1000u);
static_assert(clear_lowest_set_bit(0u) == 0u);
// Saturating arithmetic must clamp correctly.
static_assert(saturating_add_u32(0xFFFFFFFFu, 1u) == 0xFFFFFFFFu);
static_assert(saturating_sub_u32(0u, 1u)            == 0u);
static_assert(saturating_sub_u32(5u, 3u)            == 2u);

// Checked arithmetic must detect overflow.
static_assert(checked_add_u32(0xFFFFFFFFu, 1u).second == false);
static_assert(checked_add_u32(1u, 2u).first == 3u);
static_assert(checked_mul_u32(0x10000u, 0x10000u).second == false);
static_assert(checked_mul_u32(2u, 3u).first == 6u);

} // namespace mp3packer

#endif // MP3PACKER_CORE_TYPES_HPP