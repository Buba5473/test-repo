// ============================================================================
//  mp3packercpp — Unicode-aware filesystem path handling (implementation)
//  ---------------------------------------------------------------------------
//  This translation unit implements the API declared in `unicode_path.hpp`.
//
//  Structure
//  ---------
//    1. UTF-8 validation and iteration primitives.
//    2. UTF-8 ↔ UTF-16 conversion (RFC 3629 / Unicode 15.0).
//    3. UTF-8 ↔ platform wide string conversion.
//    4. Path ↔ UTF-8 bridge (from_utf8 / to_utf8).
//    5. Normalization for storage / comparison.
//    6. Windows extended-path prefix management.
//    7. Safe joining and sanitization.
//    8. Validation (for creation, component-level, reserved names).
//    9. Path utilities (extension, basename, parent, relative).
//   10. Display helpers (escape, abbreviate).
//
//  Design notes
//  ------------
//  * All conversions are manual — we do not depend on ICU or `iconv`. This
//    keeps the build dependency-free and lets us guarantee exact behavior
//    across platforms.
//
//  * UTF-8 decoding uses a well-tested state machine matching the "Table 3-7"
//    from the Unicode Standard, Chapter 3. It rejects:
//      - overlong encodings (e.g., 0xC0 0x80 for U+0000),
//      - surrogate code points (U+D800..U+DFFF),
//      - code points above U+10FFFF,
//      - truncated sequences.
//
//  * UTF-16 decoding handles surrogate pairs correctly, and rejects:
//      - lone high surrogates at end of input,
//      - lone low surrogates without a preceding high,
//      - high surrogate followed by non-low surrogate.
//
//  * macOS normalization delegates to CoreFoundation (NFD for
//    storage, NFC for comparison) when the build defines
//    MP3PACKER_HAVE_COREFOUNDATION. On other platforms it is a
//    no-op, which is correct for their filesystems.
//
//  * Windows extended-path handling is intentionally simplified:
//    we produce/consume the `\\?\` and `\\?\UNC\` prefixes but do not
//    attempt to normalize drives or UNC paths beyond that.
//
//  License: MIT
// ============================================================================

#include "platform/unicode_path.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

#if !defined(MP3PACKER_HAVE_COREFOUNDATION)
#  define MP3PACKER_HAVE_COREFOUNDATION 0
#endif
#if MP3PACKER_HAVE_COREFOUNDATION
#  include <CoreFoundation/CoreFoundation.h>
#endif

#if MP3PACKER_PLATFORM_WINDOWS
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace mp3packer::platform::upath {

namespace fs = std::filesystem;

// ============================================================================
//  Anonymous namespace: internal helpers
// ============================================================================

namespace {

// ---------------------------------------------------------------------------
//  UTF-8 decoding primitives
// ---------------------------------------------------------------------------

/// Decode a single UTF-8 sequence starting at `p` within `[p, end)`.
///
/// On success, returns the code point (0..0x10FFFF, excluding surrogates)
/// and stores the number of bytes consumed in `out_len`.
///
/// On failure, returns `std::nullopt`.
///
/// The decoder enforces all the constraints of RFC 3629:
///   * No overlong encodings.
///   * No surrogate code points (U+D800..U+DFFF).
///   * No code points above U+10FFFF.
///   * Properly terminated multi-byte sequences.
///
[[nodiscard]] std::optional<std::uint32_t>
utf8_decode_one(const char8_t* p, const char8_t* end,
                std::size_t& out_len) noexcept
{
    if (p >= end) return std::nullopt;

    const auto b0 = static_cast<std::uint8_t>(p[0]);

    // ---- ASCII fast path -------------------------------------------------
    if (b0 < 0x80u) {
        out_len = 1;
        return static_cast<std::uint32_t>(b0);
    }

    // ---- Lead byte classification ---------------------------------------
    //   0x80..0xBF : continuation byte (invalid as lead)
    //   0xC0..0xC1 : invalid (overlong for ASCII)
    //   0xC2..0xDF : 2-byte lead
    //   0xE0..0xEF : 3-byte lead
    //   0xF0..0xF4 : 4-byte lead
    //   0xF5..0xFF : invalid
    //

    std::uint32_t cp = 0;
    std::size_t expected = 0;

    if (b0 < 0xC2u) {
        return std::nullopt;   // continuation or overlong
    } else if (b0 < 0xE0u) {
        expected = 2;
        cp = b0 & 0x1Fu;
    } else if (b0 < 0xF0u) {
        expected = 3;
        cp = b0 & 0x0Fu;
    } else if (b0 < 0xF5u) {
        expected = 4;
        cp = b0 & 0x07u;
    } else {
        return std::nullopt;   // 0xF5..0xFF are invalid
    }

    if (static_cast<std::size_t>(end - p) < expected) {
        return std::nullopt;   // truncated
    }

    // ---- Consume continuation bytes -------------------------------------
    for (std::size_t i = 1; i < expected; ++i) {
        const auto bi = static_cast<std::uint8_t>(p[i]);
        if ((bi & 0xC0u) != 0x80u) {
            return std::nullopt;
        }
        cp = (cp << 6) | (bi & 0x3Fu);
    }

    // ---- Overlong / range checks ----------------------------------------
    // Minimum code point for each length:
    //   2 bytes: 0x80
    //   3 bytes: 0x800
    //   4 bytes: 0x10000
    //
    static constexpr std::uint32_t kMinForLen[5] = {0, 0, 0x80, 0x800, 0x10000};
    if (cp < kMinForLen[expected]) {
        return std::nullopt;
    }

    // Surrogate range is invalid in UTF-8.
    if (cp >= 0xD800u && cp <= 0xDFFFu) {
        return std::nullopt;
    }

    // Beyond U+10FFFF is invalid.
    if (cp > 0x10FFFFu) {
        return std::nullopt;
    }

    out_len = expected;
    return cp;
}

/// Encode a single code point as UTF-8. Returns the number of bytes written
/// (1..4), or 0 if the code point is not encodable (surrogate or > U+10FFFF).
[[nodiscard]] std::size_t
utf8_encode_one(std::uint32_t cp, char8_t* out) noexcept
{
    if (cp > 0x10FFFFu) return 0;
    if (cp >= 0xD800u && cp <= 0xDFFFu) return 0;

    if (cp < 0x80u) {
        out[0] = static_cast<char8_t>(cp);
        return 1;
    }
    if (cp < 0x800u) {
        out[0] = static_cast<char8_t>(0xC0u | (cp >> 6));
        out[1] = static_cast<char8_t>(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        out[0] = static_cast<char8_t>(0xE0u | (cp >> 12));
        out[1] = static_cast<char8_t>(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = static_cast<char8_t>(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = static_cast<char8_t>(0xF0u | (cp >> 18));
    out[1] = static_cast<char8_t>(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = static_cast<char8_t>(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = static_cast<char8_t>(0x80u | (cp & 0x3Fu));
    return 4;
}

// ---------------------------------------------------------------------------
//  UTF-16 decoding/encoding
// ---------------------------------------------------------------------------

/// Decode a single UTF-16 code unit sequence. Handles surrogate pairs.
/// Returns `std::nullopt` for lone surrogates.
[[nodiscard]] std::optional<std::uint32_t>
utf16_decode_one(const char16_t* p, const char16_t* end,
                 std::size_t& out_len) noexcept
{
    if (p >= end) return std::nullopt;

    const auto c0 = static_cast<std::uint16_t>(p[0]);

    // ---- BMP code point (not a surrogate) --------------------------------
    if (c0 < 0xD800u || c0 > 0xDFFFu) {
        out_len = 1;
        return static_cast<std::uint32_t>(c0);
    }

    // ---- High surrogate: must be followed by low -------------------------
    if (c0 >= 0xD800u && c0 <= 0xDBFFu) {
        if (p + 1 >= end) return std::nullopt;   // truncated
        const auto c1 = static_cast<std::uint16_t>(p[1]);
        if (c1 < 0xDC00u || c1 > 0xDFFFu) {
            return std::nullopt;   // not a low surrogate
        }
        // Комбинируем в дополнительный code point.
        // `c0 - 0xD800u` уже даёт unsigned int (uint32-совместимое),
        // поэтому static_cast был useless-cast.
        const std::uint32_t hi = c0 - 0xD800u;
        const std::uint32_t lo = c1 - 0xDC00u;
        const std::uint32_t cp = 0x10000u + (hi << 10) + lo;
        out_len = 2;
        return cp;
    }

    // ---- Low surrogate without a preceding high --------------------------
    return std::nullopt;
}

/// Encode a code point as UTF-16. Returns the number of code units written
/// (1 or 2), or 0 if the code point is invalid.
[[nodiscard]] std::size_t
utf16_encode_one(std::uint32_t cp, char16_t* out) noexcept
{
    if (cp > 0x10FFFFu) return 0;
    if (cp >= 0xD800u && cp <= 0xDFFFu) return 0;

    if (cp < 0x10000u) {
        out[0] = static_cast<char16_t>(cp);
        return 1;
    }

    const std::uint32_t v = cp - 0x10000u;
    out[0] = static_cast<char16_t>(0xD800u | (v >> 10));
    out[1] = static_cast<char16_t>(0xDC00u | (v & 0x3FFu));
    return 2;
}

// ---------------------------------------------------------------------------
//  Character classification
// ---------------------------------------------------------------------------

/// Is the given ASCII byte an invalid Windows filename character?
[[nodiscard]] constexpr bool
is_invalid_windows_char(std::uint8_t b) noexcept
{
    // Windows forbids: < > : " / \ | ? *
    // We also forbid NUL (0x00) and control chars (0x00..0x1F).
    //
    return b < 0x20u
        || b == '<'  || b == '>'  || b == ':'  || b == '"'
        || b == '/'  || b == '\\' || b == '|'  || b == '?'
        || b == '*';
}

/// ONE classification shared by sanitize_filename() (replaces the char)
/// and validate_component() (rejects the name): control characters, the
/// path separator, and — on Windows — the reserved punctuation set.
[[nodiscard]] constexpr bool
invalid_component_cp(std::uint32_t cp) noexcept
{
    if (cp < 0x20u) return true;
    if (cp == static_cast<std::uint32_t>(u8'/')) return true;
#if MP3PACKER_PLATFORM_WINDOWS
    if (cp < 0x80u
        && is_invalid_windows_char(static_cast<std::uint8_t>(cp))) return true;
#endif
    return false;
}
/// Lowercase an ASCII byte. Non-ASCII bytes are returned unchanged.
[[nodiscard]] constexpr char8_t
ascii_tolower(char8_t c) noexcept
{
    const auto b = static_cast<std::uint8_t>(c);
    if (b >= 'A' && b <= 'Z') {
        return static_cast<char8_t>(b - 'A' + 'a');
    }
    return c;
}

/// Case-insensitive ASCII comparison. Non-ASCII bytes compare
/// byte-exact. Used ONLY for Windows reserved-name matching
/// (CON, PRN, etc.), which are always ASCII. For full Unicode
/// case-insensitive comparison, use normalize_for_comparison().
[[nodiscard]] bool
ascii_iequals(std::u8string_view a, std::u8string_view b) noexcept
{
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (ascii_tolower(a[i]) != ascii_tolower(b[i])) {
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
//  Unicode normalization (macOS: CoreFoundation; elsewhere: no-op)
// ---------------------------------------------------------------------------
//
//  HFS+ stores filenames in NFD; APFS preserves the given form but
//  compares normalization-insensitively. We delegate to the platform's
//  own complete implementation instead of shipping a partial UCD.
//
//  On Linux/BSD/Windows no normalization is applied — that is the
//  correct behaviour for those filesystems, not a missing feature.
//
#if MP3PACKER_HAVE_COREFOUNDATION
// ---------------------------------------------------------------------------
//  Shared CoreFoundation plumbing
// ---------------------------------------------------------------------------
//  UTF-8 -> CFString -> mutable copy -> transform -> UTF-8. One plumbing
//  helper serves cf_normalize() and unicode_to_lower(); only the
//  transform differs.
//
//  keep_original_on_failure selects the fallback: normalization returns
//  an empty string (caller keeps the original path), case folding returns
//  the input text. The fallback is built inside a try block so a
//  bad_alloc cannot escape this noexcept helper.
template <typename Transform>
[[nodiscard]] std::u8string
cf_transform(std::u8string_view s, Transform&& transform,
             bool keep_original_on_failure) noexcept
{
    auto fail = [s, keep_original_on_failure]() -> std::u8string {
        if (!keep_original_on_failure) return {};
        try { return std::u8string{s}; } catch (...) { return {}; }
    };
    if (s.empty()) return {};
    ::CFStringRef cf = ::CFStringCreateWithBytes(
        kCFAllocatorDefault,
        reinterpret_cast<const UInt8*>(s.data()),
        static_cast<::CFIndex>(s.size()),
        kCFStringEncodingUTF8, false);
    if (cf == nullptr) return fail();
    ::CFMutableStringRef mut =
        ::CFStringCreateMutableCopy(kCFAllocatorDefault, 0, cf);
    ::CFRelease(cf);
    if (mut == nullptr) return fail();
    transform(mut);
    const ::CFIndex n = ::CFStringGetLength(mut);
    std::u8string out;
    try {
        // 4 UTF-8 bytes per UTF-16 unit is a safe upper bound.
        out.resize(static_cast<std::size_t>(n) * 4u);
    } catch (...) {
        ::CFRelease(mut);
        return fail();
    }
    ::CFIndex used = 0;
    ::CFStringGetBytes(mut, ::CFRangeMake(0, n), kCFStringEncodingUTF8,
                       0, false,
                       reinterpret_cast<UInt8*>(out.data()),
                       static_cast<::CFIndex>(out.size()), &used);
    ::CFRelease(mut);
    out.resize(static_cast<std::size_t>(used));
    return out;
}

[[nodiscard]] std::u8string
cf_normalize(std::u8string_view s, bool decompose) noexcept
{
    return cf_transform(s, [decompose](::CFMutableStringRef m) {
        ::CFStringNormalize(m, decompose
            ? ::kCFStringNormalizationFormD
            : ::kCFStringNormalizationFormC);
    }, /*keep_original_on_failure=*/false);
}
#endif

// ---------------------------------------------------------------------------
//  Full Unicode case folding (platform-specific)
// ---------------------------------------------------------------------------
//
//  ASCII-only case folding is insufficient for case-insensitive
//  filesystems (NTFS, HFS+, APFS): "Песня.mp3" and
//  "ПЕСНЯ.mp3" are aliases on those platforms.
//  We use the OS-native case folding API for full Unicode coverage.
//
//  On Linux (case-sensitive), no folding is needed.
//
#if MP3PACKER_PLATFORM_WINDOWS
[[nodiscard]] std::u8string
unicode_to_lower(std::u8string_view s) noexcept
{
    if (s.empty()) return {};
    auto w = utf8_to_wide(s);
    if (!w.has_value()) return std::u8string{s};
    const int len = ::LCMapStringEx(
        LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
        w->c_str(), static_cast<int>(w->size()),
        nullptr, 0, nullptr, nullptr, 0);
    if (len <= 0) return std::u8string{s};
    std::wstring lower;
    try { lower.resize(static_cast<std::size_t>(len)); }
    catch (...) { return std::u8string{s}; }
    const int written = ::LCMapStringEx(
        LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
        w->c_str(), static_cast<int>(w->size()),
        lower.data(), len, nullptr, nullptr, 0);
    if (written <= 0) return std::u8string{s};
    lower.resize(static_cast<std::size_t>(written));
    auto result = wide_to_utf8(lower);
    return result.has_value() ? std::move(*result) : std::u8string{s};
}
#elif MP3PACKER_HAVE_COREFOUNDATION
[[nodiscard]] std::u8string
unicode_to_lower(std::u8string_view s) noexcept
{
    return cf_transform(s, [](::CFMutableStringRef m) {
        ::CFStringLowercase(m, nullptr);
    }, /*keep_original_on_failure=*/true);
}
#endif

// ---------------------------------------------------------------------------
//  Windows reserved-name check
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
//  UTF-8 boundary helpers (shared by sanitize / abbreviate)
// ---------------------------------------------------------------------------
//  Truncating a UTF-8 string must never split a multi-byte sequence.
/// Last lead-byte boundary at or before `pos`. Returns s.size() when
/// pos is already at (or past) the end — nothing to truncate.
[[nodiscard]] constexpr std::size_t
utf8_backoff(std::u8string_view s, std::size_t pos) noexcept
{
    if (pos >= s.size()) return s.size();
    while (pos > 0
           && (static_cast<std::uint8_t>(s[pos]) & 0xC0u) == 0x80u)
    {
        --pos;
    }
    return pos;
}
/// First lead-byte boundary at or after `pos`.
[[nodiscard]] constexpr std::size_t
utf8_advance(std::u8string_view s, std::size_t pos) noexcept
{
    while (pos < s.size()
           && (static_cast<std::uint8_t>(s[pos]) & 0xC0u) == 0x80u)
    {
        ++pos;
    }
    return pos;
}
#if MP3PACKER_PLATFORM_WINDOWS
/// Windows silently drops trailing spaces and dots when creating a
/// file; strip them up front so the on-disk name matches the request.
/// Guarded: both call sites are Windows-only, and an unguarded
/// definition would trip -Wunused-function elsewhere.
inline void strip_trailing_space_dot(std::u8string& s) noexcept
{
    while (!s.empty()) {
        const char8_t c = s.back();
        if (c == u8' ' || c == u8'.') { s.pop_back(); }
        else { break; }
    }
}
#endif

/// Extract the stem (name without extension) of a filename.
/// The extension is anything after the last '.'.
[[nodiscard]] std::u8string_view
strip_extension(std::u8string_view name) noexcept
{
    const auto dot = name.rfind(u8'.');
    if (dot == std::u8string_view::npos) return name;
    return name.substr(0, dot);
}

} // anonymous namespace

// ============================================================================
//  UTF-8 validation
// ============================================================================

Utf8Validation
validate_utf8(std::u8string_view s) noexcept
{
    const char8_t* p   = s.data();
    const char8_t* end = p + s.size();

    while (p < end) {
        std::size_t consumed = 0;
        const auto cp = utf8_decode_one(p, end, consumed);
        if (!cp.has_value()) {
            return static_cast<std::size_t>(p - s.data());
        }
        p += consumed;
    }
    return std::nullopt;
}

// ============================================================================
//  UTF-8 ↔ UTF-16 conversion
// ============================================================================

std::expected<std::u16string, PathError>
utf8_to_utf16(std::u8string_view s) noexcept
{
    std::u16string out;
    try {
        out.reserve(s.size());
    } catch (...) {
        return std::unexpected(PathError::ConversionFailed);  // Descriptive error
    }

    const char8_t* p   = s.data();
    const char8_t* end = p + s.size();

    while (p < end) {
        std::size_t consumed = 0;
        const auto cp = utf8_decode_one(p, end, consumed);
        if (!cp.has_value()) {
            return std::unexpected(PathError::InvalidUtf8);  // Descriptive error
        }
        p += consumed;

        char16_t buf[2];
        const std::size_t n = utf16_encode_one(*cp, buf);
        if (n == 0) {
            return std::unexpected(PathError::InvalidUtf8);  // Descriptive error
        }

        try {
            out.append(buf, n);
        } catch (...) {
            return std::unexpected(PathError::ConversionFailed);  // Descriptive error
        }
    }

    return out;
}

std::expected<std::u8string, PathError>
utf16_to_utf8(std::u16string_view s) noexcept
{
    std::u8string out;
    try {
        out.reserve(s.size() * 3 / 2);   // rough estimate
    } catch (...) {
        return std::unexpected(PathError::ConversionFailed);  // Descriptive error
    }

    const char16_t* p   = s.data();
    const char16_t* end = p + s.size();

    while (p < end) {
        std::size_t consumed = 0;
        const auto cp = utf16_decode_one(p, end, consumed);
        if (!cp.has_value()) {
            return std::unexpected(PathError::InvalidUtf16);  // Descriptive error
        }
        p += consumed;

        char8_t buf[4];
        const std::size_t n = utf8_encode_one(*cp, buf);
        if (n == 0) {
            return std::unexpected(PathError::InvalidUtf16);  // Descriptive error
        }

        try {
            out.append(buf, n);
        } catch (...) {
            return std::unexpected(PathError::ConversionFailed);  // Descriptive error
        }
    }

    return out;
}

// ============================================================================
//  UTF-8 ↔ wide string conversion
// ============================================================================
//
//  On Windows `wchar_t` is 16 bits (UTF-16). On POSIX it is 32 bits
//  (UTF-32, in practice). We branch at compile time.
//

#if MP3PACKER_PLATFORM_WINDOWS

std::expected<std::wstring, PathError>
utf8_to_wide(std::u8string_view s) noexcept
{
    auto u16 = utf8_to_utf16(s);
    if (!u16.has_value()) {
        return std::unexpected(u16.error());
    }

    // On Windows, wchar_t is 16-bit and can be memcpy'd from char16_t.
    static_assert(sizeof(wchar_t) == sizeof(char16_t),
                  "Windows wchar_t must be 16-bit");
    std::wstring out;
    try {
        out.resize(u16->size());
        std::memcpy(out.data(), u16->data(), u16->size() * sizeof(wchar_t));
    } catch (...) {
        return std::unexpected(PathError::ConversionFailed);  // Descriptive error
    }
    return out;
}

std::expected<std::u8string, PathError>
wide_to_utf8(std::wstring_view s) noexcept
{
    static_assert(sizeof(wchar_t) == sizeof(char16_t),
                  "Windows wchar_t must be 16-bit");
    std::u16string u16;
    try {
        u16.resize(s.size());
        std::memcpy(u16.data(), s.data(), s.size() * sizeof(char16_t));
    } catch (...) {
        return std::unexpected(PathError::ConversionFailed);  // Descriptive error
    }
    return utf16_to_utf8(u16);
}

#else  // POSIX: wchar_t is 32-bit UTF-32

std::expected<std::wstring, PathError>
utf8_to_wide(std::u8string_view s) noexcept
{
    std::wstring out;
    try {
        out.reserve(s.size());
    } catch (...) {
        return std::unexpected(PathError::ConversionFailed);  // Descriptive error
    }

    const char8_t* p   = s.data();
    const char8_t* end = p + s.size();

    while (p < end) {
        std::size_t consumed = 0;
        const auto cp = utf8_decode_one(p, end, consumed);
        if (!cp.has_value()) {
            return std::unexpected(PathError::InvalidUtf8);  // Descriptive error
        }
        p += consumed;

        try {
            out.push_back(static_cast<wchar_t>(*cp));
        } catch (...) {
            return std::unexpected(PathError::ConversionFailed);  // Descriptive error
        }
    }
    return out;
}

std::expected<std::u8string, PathError>
wide_to_utf8(std::wstring_view s) noexcept
{
    std::u8string out;
    try {
        out.reserve(s.size() * 2);
    } catch (...) {
        return std::unexpected(PathError::ConversionFailed);  // Descriptive error
    }

    for (wchar_t wc : s) {
        const std::uint32_t cp = static_cast<std::uint32_t>(wc);

        char8_t buf[4];
        const std::size_t n = utf8_encode_one(cp, buf);
        if (n == 0) {
            return std::unexpected(PathError::InvalidUtf16);  // Descriptive error
        }

        try {
            out.append(buf, n);
        } catch (...) {
            return std::unexpected(PathError::ConversionFailed);  // Descriptive error
        }
    }
    return out;
}

#endif  // MP3PACKER_PLATFORM_WINDOWS

// ============================================================================
//  Path ↔ UTF-8 bridge
// ============================================================================

fs::path
from_utf8(std::u8string_view utf8)
{
    // We do not validate here — that would cost an extra pass. Callers
    // that care about correctness should validate first.
    //
#if MP3PACKER_PLATFORM_WINDOWS
    // Windows paths are UTF-16. Reuse the shared, validating converter
    // instead of a second hand-rolled decode loop.
    if (auto w = utf8_to_wide(utf8); w.has_value()) {
        return fs::path{*w};
    }
    // Malformed UTF-8: fall back to byte reinterpretation, which matches
    // what most Windows tools do.
    return fs::path{std::string{
        reinterpret_cast<const char*>(utf8.data()), utf8.size()}};
#else
    // POSIX: path stores bytes directly. We pass the UTF-8 bytes as-is;
    // they are assumed to be the filesystem's encoding (UTF-8 on modern
    // systems).
    //
    const char* bytes = reinterpret_cast<const char*>(utf8.data());
    return fs::path{std::string{bytes, utf8.size()}};
#endif
}

fs::path
from_utf8(std::string_view utf8)
{
    const auto* u8p = reinterpret_cast<const char8_t*>(utf8.data());
    return from_utf8(std::u8string_view{u8p, utf8.size()});
}

std::u8string
to_utf8(const fs::path& p)
{
#if MP3PACKER_PLATFORM_WINDOWS
    // p.native() is UTF-16 on Windows; wide_to_utf8() owns the
    // surrogate-pair handling.
    if (auto s = wide_to_utf8(p.native()); s.has_value()) {
        return *s;
    }
    return std::u8string{};
#else
    // POSIX: native() is a byte string. We assume it is UTF-8.
    const std::string& s = p.native();
    return std::u8string{
        reinterpret_cast<const char8_t*>(s.data()), s.size()};
#endif
}

std::string
to_utf8_string(const fs::path& p)
{
    const std::u8string u8 = to_utf8(p);
    return std::string{
        reinterpret_cast<const char*>(u8.data()), u8.size()};
}

// ============================================================================
//  Normalization
// ============================================================================

std::expected<fs::path, PathError>
normalize_for_storage(const fs::path& p) noexcept
{
    try {
    // NUL is illegal on every platform.
    for (const auto& c : p.native()) {
        if (c == static_cast<decltype(c)>(0)) {
            return std::unexpected(PathError::ContainsNul);
        }
    }
#if MP3PACKER_PLATFORM_WINDOWS
    // NTFS preserves the form given; only separator style matters.
    try {
        fs::path out = p;
        out.make_preferred();
        return out;
    } catch (...) {
        return p;
    }
#elif MP3PACKER_HAVE_COREFOUNDATION
    // kRequiresNormalization is true exactly on macOS: store NFD so
    // that HFS+ lookups and APFS comparisons behave predictably.
    if constexpr (kRequiresNormalization) {
        try {
            const std::u8string nfd = cf_normalize(to_utf8(p), true);
            if (!nfd.empty()) return from_utf8(nfd);
        } catch (...) {
            return p;
        }
    }
    return p;
#else
    return p;
#endif
    } catch (...) {  // mp3packer-patch:upath-normalize-for-storage
        return std::unexpected(PathError::ConversionFailed);
    }
}

fs::path
normalize_for_comparison(const fs::path& p) noexcept
{
#if MP3PACKER_PLATFORM_WINDOWS || MP3PACKER_PLATFORM_MACOS
    try {
        std::u8string u8 = to_utf8(p);
#if MP3PACKER_HAVE_COREFOUNDATION
        // Compose first: NFD and NFC spellings of the same name must
        // compare equal on macOS.
        if constexpr (kRequiresNormalization) {
            const std::u8string nfc = cf_normalize(u8, false);
            if (!nfc.empty()) u8 = nfc;
        }
#endif
#if MP3PACKER_PLATFORM_WINDOWS || MP3PACKER_HAVE_COREFOUNDATION
        u8 = unicode_to_lower(u8);
#else
        for (auto& c : u8) {
            c = ascii_tolower(c);
        }
#endif
        return from_utf8(u8);
    } catch (...) {
        return p;
    }
#else
    return p;
#endif
}

bool
paths_equal(const fs::path& a, const fs::path& b) noexcept
{
    if constexpr (kCaseInsensitiveFilesystem) {
        const fs::path na = normalize_for_comparison(a);
        const fs::path nb = normalize_for_comparison(b);
        return na == nb;
    } else {
        return a == b;
    }
}

// ============================================================================
//  Windows extended-path support
// ============================================================================

bool
has_extended_prefix(const fs::path& p) noexcept
{
#if MP3PACKER_PLATFORM_WINDOWS
    const std::wstring& w = p.native();
    // "\\?\" is 4 characters: '\', '\', '?', '\'
    if (w.size() < 4) return false;
    return w[0] == L'\\' && w[1] == L'\\'
        && w[2] == L'?'  && w[3] == L'\\';
#else
    (void)p;
    return false;
#endif
}

fs::path
to_extended_path(const fs::path& p) noexcept
{
    try {
#if MP3PACKER_PLATFORM_WINDOWS
    if (has_extended_prefix(p)) return p;
    if (!p.is_absolute()) return p;

    std::wstring w = p.native();

    // Check for UNC: "\\server\share\path"
    const bool is_unc = w.size() >= 2 && w[0] == L'\\' && w[1] == L'\\';

    std::wstring extended;
    if (is_unc) {
        // "\\?\UNC\server\share\path"
        extended = L"\\\\?\\UNC\\";
        extended.append(w, 2, std::wstring::npos);   // skip leading "\\"
    } else {
        // "\\?\C:\path"
        extended = L"\\\\?\\";
        extended += w;
    }

    // Convert forward slashes to backslashes in the body.
    for (std::size_t i = 4; i < extended.size(); ++i) {
        if (extended[i] == L'/') extended[i] = L'\\';
    }

    return fs::path{extended};
#else
    return p;
#endif
    } catch (...) {  // mp3packer-patch:upath-to-extended-path
        return {};
    }
}

fs::path
from_extended_path(const fs::path& p) noexcept
{
#if MP3PACKER_PLATFORM_WINDOWS
    if (!has_extended_prefix(p)) return p;

    const std::wstring& w = p.native();

    // Case 1: "\\?\UNC\server\share" → "\\server\share"
    const bool is_unc = w.size() >= 8
        && w[4] == L'U' && w[5] == L'N' && w[6] == L'C' && w[7] == L'\\';

    std::wstring body;
    if (is_unc) {
        body = L"\\\\";
        body.append(w, 8, std::wstring::npos);
    } else {
        body = w.substr(4);
    }
    return fs::path{body};
#else
    return p;
#endif
}

// ============================================================================
//  Safe path joining
// ============================================================================

std::expected<fs::path, PathError>
join_safe(const fs::path& parent, const fs::path& child) noexcept
{
    try {
    // ---- Reject absolute child -------------------------------------------
    if (is_absolute(child)) {
        return std::unexpected(PathError::AbsolutePathNotAllowed);  // Descriptive error
    }
    // ---- Reject drive-relative child --------------------------
    //  On Windows, \"C:foo\" is drive-relative, not absolute, but
    //  `parent / \"C:foo\"` still swaps the drive. Reject it
    //  explicitly; same for UNC paths (has_root_name()).
    if (child.has_root_name()) {
        return std::unexpected(PathError::AbsolutePathNotAllowed);  // Descriptive error
    }

    // ---- Reject any component equal to ".." ------------------------------
    //  This is stricter than `std::filesystem::path::lexically_normal()`,
    //  which would silently collapse "..".
    //
    for (const auto& part : child) {
        // Compare path components directly — portable across
        // platforms regardless of `path::native()`'s underlying type.
        if (part == fs::path{".."}) {
            return std::unexpected(PathError::ParentTraversal);  // Descriptive error
        }
    }

    // ---- Sanity: no NUL bytes --------------------------------------------
    const auto& child_native = child.native();  // portable: std::wstring on Windows, std::string on POSIX
    for (auto c : child_native) {
        if (c == static_cast<decltype(c)>(0)) {
            return std::unexpected(PathError::ContainsNul);  // Descriptive error
        }
    }

    // ---- Concatenate -----------------------------------------------------
    fs::path result = parent / child;
    return result;
    } catch (...) {  // mp3packer-patch:upath-join-safe
        return std::unexpected(PathError::ConversionFailed);
    }
}

// ============================================================================
//  Sanitization
// ============================================================================

std::expected<fs::path, PathError>
sanitize_filename(const fs::path& p,
                  char            replacement) noexcept
{
    try {
    std::u8string u8 = to_utf8(p);

    if (u8.empty()) {
        return std::unexpected(PathError::EmptyPath);  // Descriptive error
    }

    const char8_t repl = static_cast<char8_t>(replacement);

    std::u8string out;
    try {
        out.reserve(u8.size());
    } catch (...) {
        return std::unexpected(PathError::ConversionFailed);  // Descriptive error
    }

    // ---- Copy, replacing invalid characters ------------------------------
    for (std::size_t i = 0; i < u8.size(); ) {
        std::size_t consumed = 0;
        const auto cp = utf8_decode_one(
            u8.data() + i, u8.data() + u8.size(), consumed);

        if (!cp.has_value()) {
            // Invalid UTF-8: replace with the replacement char (1 byte).
            out.push_back(repl);
            i += 1;
            continue;
        }

        const bool replace = invalid_component_cp(*cp);
        if (replace) {
            out.push_back(repl);
        } else {
            try {
                out.append(u8.data() + i, consumed);
            } catch (...) {
                return std::unexpected(PathError::ConversionFailed);  // Descriptive error
            }
        }
        i += consumed;
    }

    // ---- Strip trailing spaces and dots (Windows-only) ------------------
#if MP3PACKER_PLATFORM_WINDOWS
    strip_trailing_space_dot(out);
#endif

    if (out.empty()) {
        return std::unexpected(PathError::EmptyPath);  // Descriptive error
    }

    // ---- Windows: check reserved names -----------------------------------
#if MP3PACKER_PLATFORM_WINDOWS
    const std::u8string_view stem = strip_extension(
        std::u8string_view{out.data(), out.size()});

    if (is_reserved_name(stem)) {
        // Prepend an underscore to make it non-reserved.
        try {
            out.insert(out.begin(), u8'_');
        } catch (...) {
            return std::unexpected(PathError::ConversionFailed);  // Descriptive error
        }
    }
#endif

    // ---- Truncate to max component length --------------------------------
    if (out.size() > kMaxComponentLength) {
        // Find a UTF-8 safe cut point at or before kMaxComponentLength.
        const std::size_t cut = utf8_backoff(
            std::u8string_view{out.data(), out.size()}, kMaxComponentLength);
        out.resize(cut);

#if MP3PACKER_PLATFORM_WINDOWS
        // After truncation, re-strip trailing spaces/dots.
        strip_trailing_space_dot(out);
#endif
    }

    if (out.empty()) {
        return std::unexpected(PathError::EmptyPath);  // Descriptive error
    }

    return from_utf8(std::u8string_view{out.data(), out.size()});
    } catch (...) {  // mp3packer-patch:upath-sanitize-filename
        return std::unexpected(PathError::ConversionFailed);
    }
}

std::expected<fs::path, PathError>
sanitize_path(const fs::path& p,
              char            replacement) noexcept
{
    try {
    // ---- Sanitize each component -----------------------------------------
    fs::path out;
    for (const auto& part : p) {
        if (part.empty()) continue;  // trailing separator

        // Skip the root name and root directory components — they are
        // platform-specific and must be preserved verbatim.
        //
        // Heuristic: if the component has no filename (i.e., it's a
        // root or drive), copy as-is.
        //
        if (part == p.root_name() || part == p.root_directory()) {
            out /= part;
            continue;
        }

        // Handle ".." specially: reject it explicitly.
        if (part == fs::path{".."}) {
            return std::unexpected(PathError::ParentTraversal);  // Descriptive error
        }

        // Handle "." by keeping it (normalization is separate).
        if (part == fs::path{"."}) {
            out /= part;
            continue;
        }

        // Sanitize the component's filename.
        auto sanitized = sanitize_filename(part, replacement);
        if (!sanitized.has_value()) {
            return std::unexpected(sanitized.error());
        }
        out /= *sanitized;
    }

    return out;
    } catch (...) {  // mp3packer-patch:upath-sanitize-path
        return std::unexpected(PathError::ConversionFailed);
    }
}

// ============================================================================
//  Validation
// ============================================================================

bool
is_reserved_name(std::u8string_view name) noexcept
{
#if MP3PACKER_PLATFORM_WINDOWS
    for (const auto& reserved : kWindowsReservedNames) {
        if (ascii_iequals(name, reserved)) {
            return true;
        }
    }
    return false;
#else
    (void)name;
    return false;
#endif
}

std::expected<void, PathError>
validate_component(std::u8string_view name) noexcept
{
    if (name.empty()) {
        return std::unexpected(PathError::EmptyPath);  // Descriptive error
    }

    // ---- Length ----------------------------------------------------------
    if (name.size() > kMaxComponentLength) {
        return std::unexpected(PathError::ComponentTooLong);  // Descriptive error
    }

    // ---- NUL bytes -------------------------------------------------------
    for (char8_t c : name) {
        if (c == u8'\0') {
            return std::unexpected(PathError::ContainsNul);  // Descriptive error
        }
    }

    // ---- Reserved names --------------------------------------------------
    const auto stem = strip_extension(name);
    if (is_reserved_name(stem)) {
        return std::unexpected(PathError::ReservedName);  // Descriptive error
    }

    // ---- Character-by-character scan -------------------------------------
    for (std::size_t i = 0; i < name.size(); ) {
        std::size_t consumed = 0;
        const auto cp = utf8_decode_one(
            name.data() + i, name.data() + name.size(), consumed);

        if (!cp.has_value()) {
            return std::unexpected(PathError::InvalidUtf8);  // Descriptive error
        }

        if (invalid_component_cp(*cp)) {
            return std::unexpected(PathError::InvalidCharacter);
        }
        i += consumed;
    }

    // ---- Trailing dot or space (Windows-only) ---------------------------
#if MP3PACKER_PLATFORM_WINDOWS
    const char8_t last = name.back();
    if (last == u8'.' || last == u8' ') {
        return std::unexpected(PathError::TrailingSpaceOrDot);  // Descriptive error
    }
#endif

    return {};
}

std::expected<void, PathError>
validate_for_creation(const fs::path& p) noexcept
{
    try {
    // ---- Length ----------------------------------------------------------
    if (p.native().size() > kMaxPathLength) {
        return std::unexpected(PathError::TooLong);  // Descriptive error
    }

    // ---- Empty -----------------------------------------------------------
    if (p.empty()) {
        return std::unexpected(PathError::EmptyPath);  // Descriptive error
    }

    // ---- Each component --------------------------------------------------
    for (const auto& part : p) {
        if (part == p.root_name() || part == p.root_directory()) {
            continue;
        }
        if (part.empty()) continue;  // trailing separator
        if (part == fs::path{"."} || part == fs::path{".."}) {
            continue;   // allowed within a path (but not as a full name)
        }

        const std::u8string u8 = to_utf8(part);
        auto rc = validate_component(std::u8string_view{u8.data(), u8.size()});
        if (!rc.has_value()) {
            return rc;
        }
    }

    return {};
    } catch (...) {  // mp3packer-patch:upath-validate-for-creation
        return std::unexpected(PathError::ConversionFailed);
    }
}

// ============================================================================
//  Utilities
// ============================================================================

std::string
extension_lower(const fs::path& p) noexcept
{
    try {
    const auto ext = to_utf8(p.extension());
    std::string out;
    try {
        out.reserve(ext.size());
    } catch (...) {
        return {};
    }
    for (char8_t c : ext) {
        out.push_back(static_cast<char>(ascii_tolower(c)));
    }
    return out;
    } catch (...) {  // mp3packer-patch:upath-extension-lower
        return {};
    }
}

bool
has_extension(const fs::path& p, std::string_view ext) noexcept
{
    try {
    const std::string have = extension_lower(p);

    // Compare case-insensitively. Caller passes ".mp3" or "mp3".
    std::string want;
    try {
        want.reserve(ext.size());
    } catch (...) {
        return false;
    }
    for (char c : ext) {
        want.push_back(ascii_tolower_char(c));
    }

    // If caller passed without dot, prepend one for comparison.
    if (!want.empty() && want[0] != '.') {
        want.insert(want.begin(), '.');
    }

    return have == want;
    } catch (...) {  // mp3packer-patch:upath-has-extension
        return false;
    }
}

bool
ascii_iequals(std::string_view a, std::string_view b) noexcept
{
    // Delegate to the existing u8 implementation: one folding rule.
    return ascii_iequals(
        std::u8string_view{reinterpret_cast<const char8_t*>(a.data()), a.size()},
        std::u8string_view{reinterpret_cast<const char8_t*>(b.data()), b.size()});
}

bool
ascii_iends_with(std::string_view s, std::string_view suffix) noexcept
{
    if (s.size() < suffix.size()) return false;
    return ascii_iequals(s.substr(s.size() - suffix.size()), suffix);
}

fs::path
replace_extension(const fs::path& p, std::string_view new_ext)
{
    fs::path out = p;
    out.replace_extension();
    if (!new_ext.empty() && new_ext[0] == '.') {
        new_ext.remove_prefix(1);
    }
    out += ".";
    out += new_ext;
    return out;
}

std::u8string
basename_utf8(const fs::path& p)
{
    return to_utf8(p.filename());
}

fs::path
parent_dir(const fs::path& p) noexcept
{
    try {
        fs::path parent = p.parent_path();
    if (parent.empty()) {
        return {};
    }
    return parent;
    } catch (...) {  // mp3packer-patch:upath-parent-dir
        return {};
    }
}

fs::path
relative_safe(const fs::path& p, const fs::path& base) noexcept
{
    try {
    std::error_code ec;
    fs::path rel = fs::relative(p, base, ec);
    if (ec || rel.empty()) {
        return p.filename();
    }
    for (const auto& part : rel) {
        if (part == fs::path{".."}) return p.filename();
    }
    return rel;
    } catch (...) {  // mp3packer-patch:upath-relative-safe
        return {};
    }
}

bool
is_absolute(const fs::path& p) noexcept
{
    return p.is_absolute();
}

bool
is_valid_utf8_path(const fs::path& p) noexcept
{
    try {
    #if MP3PACKER_PLATFORM_WINDOWS
        // to_utf8() collapses an invalid surrogate sequence to an empty
        // string, which would pass the UTF-8 check below. Validate the
        // native UTF-16 first.
        const std::wstring& w = p.native();
        for (std::size_t i = 0; i < w.size(); ++i) {
            const auto c = static_cast<std::uint16_t>(w[i]);
            if (c == 0) return false;
            if (c >= 0xD800u && c <= 0xDBFFu) {
                if (i + 1 >= w.size()) return false;
                const auto d = static_cast<std::uint16_t>(w[i + 1]);
                if (d < 0xDC00u || d > 0xDFFFu) return false;
                ++i;
            } else if (c >= 0xDC00u && c <= 0xDFFFu) {
                return false;
            }
        }
    #endif
    const std::u8string u8 = to_utf8(p);
    if (validate_utf8(u8).has_value()) {
        return false;
    }
    for (char8_t c : u8) {
        if (c == u8'\0') return false;
    }
    return true;
    } catch (...) {  // mp3packer-patch:upath-is-valid-utf8-path
        return false;   // fail closed on allocation failure
    }
}

// ============================================================================
//  Display helpers
// ============================================================================

std::u8string
escape_for_display(const fs::path& p)
{
    const std::u8string u8 = to_utf8(from_extended_path(p));

    std::u8string out;
    try {
        out.reserve(u8.size());
    } catch (...) {
        return {};
    }

    static constexpr char8_t kHex[] = u8"0123456789abcdef";

    for (std::size_t i = 0; i < u8.size(); ) {
        std::size_t consumed = 0;
        const auto cp = utf8_decode_one(
            u8.data() + i, u8.data() + u8.size(), consumed);

        if (!cp.has_value()) {
            // Invalid byte: escape it as \xNN.
            const auto b = static_cast<std::uint8_t>(u8[i]);
            out.push_back(u8'\\');
            out.push_back(u8'x');
            out.push_back(kHex[(b >> 4) & 0xFu]);
            out.push_back(kHex[b & 0xFu]);
            i += 1;
            continue;
        }

        const std::uint32_t v = *cp;

        // Printable ASCII (0x20..0x7E): emit verbatim, except backslash.
        if (v >= 0x20u && v < 0x7Fu) {
            if (v == '\\') {
                out.push_back(u8'\\');
                out.push_back(u8'\\');
            } else {
                out.push_back(static_cast<char8_t>(v));
            }
            i += consumed;
            continue;
        }

        // NUL and control chars: escape as \xNN.
        if (v < 0x20u || (v >= 0x80u && v <= 0x9Fu) || v == 0x7Fu) {
            out.push_back(u8'\\');
            out.push_back(u8'x');
            out.push_back(kHex[(v >> 4) & 0xFu]);
            out.push_back(kHex[v & 0xFu]);
            i += consumed;
            continue;
        }

        // Everything else (non-ASCII): copy the UTF-8 bytes verbatim.
        try {
            out.append(u8.data() + i, consumed);
        } catch (...) {
            return {};
        }
        i += consumed;
    }

    return out;
}

std::u8string
abbreviate_for_display(const fs::path& p, std::size_t max_bytes)
{
    std::u8string u8 = to_utf8(from_extended_path(p));

    if (u8.size() <= max_bytes) {
        return u8;
    }

    // We keep the first 40% and the last 40% of the budget, with "..." in
    // the middle. This preserves both the file's location and its name.
    //
    const std::size_t reserve = 3;   // for "..."
    if (max_bytes <= reserve + 4) {
        //  Back off to a valid UTF-8 lead byte.
        const std::size_t cut = utf8_backoff(
            std::u8string_view{u8.data(), u8.size()}, max_bytes);
        u8.resize(cut);
        return u8;
    }

    const std::size_t budget = max_bytes - reserve;
    const std::size_t head_len = budget / 2;
    const std::size_t tail_len = budget - head_len;

    // Adjust head to a valid UTF-8 boundary (back off from a continuation byte).
    const std::size_t head_cut = utf8_backoff(
        std::u8string_view{u8.data(), u8.size()}, head_len);

    // Adjust tail to a valid UTF-8 boundary (advance past continuation bytes).
    const std::size_t tail_start = utf8_advance(
        std::u8string_view{u8.data(), u8.size()}, u8.size() - tail_len);

    std::u8string out;
    try {
        out.reserve(max_bytes);
        out.append(u8.data(), head_cut);
        out.append(u8"...");
        out.append(u8.data() + tail_start, u8.size() - tail_start);
    } catch (...) {
        return {};
    }
    return out;
}

// ============================================================================
//  Compile-time sanity checks
// ============================================================================

static_assert(kMaxComponentLength == 255,
    "POSIX NAME_MAX and Windows NTFS component limit both allow 255");

static_assert(kWindowsReservedNames.size() == 22,
    "CON, PRN, AUX, NUL, COM1-9, LPT1-9 = 22 reserved names");

} // namespace mp3packer::platform::upath