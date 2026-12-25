// ============================================================================
//  mp3packercpp — Unicode-aware filesystem path handling
//  ---------------------------------------------------------------------------
//  This header defines portable, Unicode-correct helpers for working with
//  filesystem paths. It exists because MP3 collections in the wild
//  routinely contain non-ASCII characters — Cyrillic, CJK, accented Latin,
//  emoji — and the standard `<filesystem>` API is *not* sufficiently
//  portable for handling them.
//
//  Background
//  ----------
//  Filesystem path encoding is one of the most notoriously platform-
//  dependent areas of C++:
//
//    * Windows: paths are UTF-16 (`wchar_t` on MSVC). The `std::filesystem`
//      API accepts `std::string` (interpreted as the active code page —
//      typically Windows-1252 or a system locale) and `std::wstring`
//      (interpreted as UTF-16). Mixing them silently produces mojibake
//      or access-denied errors.
//
//    * Linux: paths are byte strings with no specified encoding. Most
//      modern distros use UTF-8, but there is no enforcement, and legacy
//      filesystems may contain arbitrary bytes.
//
//    * macOS: paths are UTF-8 at the API level, but the underlying HFS+
//      filesystem normalizes to NFD (decomposed form). APFS preserves
//      the form given, but is case-insensitive by default.
//
//  Our approach
//  ------------
//  We standardize on **UTF-8** as the canonical in-memory representation
//  on all platforms. All public APIs accept and return `fs::path`
//  constructed from UTF-8 `std::string` on POSIX, or from UTF-16
//  `std::wstring` on Windows (via utf8_to_wide()).
//
//  For cross-platform code, callers should:
//
//      auto p = upath::from_utf8("музыка/песня.mp3");
//      auto s = upath::to_utf8(p);
//
//  The `from_utf8` / `to_utf8` pair round-trips exactly on all
//  platforms that support UTF-8 filesystems (Linux, macOS, Windows
//  with the "Beta: Use UTF-8 for worldwide language support" option,
//  or via the `\\?\` long-path prefix).
//
//  Responsibilities
//  ----------------
//    1. UTF-8 ↔ native path conversion (`from_utf8`, `to_utf8`).
//    2. Path normalization (NFC on macOS, no-op elsewhere).
//    3. Windows long-path prefix management (`\\?\`).
//    4. Safe path joining with traversal-attack protection.
//    5. Case-insensitive comparison (Windows, macOS) vs. case-sensitive
//       (Linux, BSD).
//    6. Path sanitization: strip reserved characters on Windows, reject
//       NUL bytes, reject empty names.
//    7. Filename validation for output (reject `..`, absolute paths).
//
//  Non-responsibilities
//  --------------------
//  This module does **not**:
//    * Perform Unicode normalization beyond what the OS requires.
//    * Handle symbolic links specially (see `std::filesystem`).
//    * Implement a full ICU-style Unicode library.
//    * Manage encoding conversion beyond UTF-8 ↔ UTF-16.
//
//  For full ICU support, link against ICU directly. This header is a
//  "good enough for a music library" solution, not a complete one.
//
//  References
//  ----------
//    - Unicode Standard, Annex #15: Unicode Normalization Forms
//    - Microsoft Docs: "Naming Files, Paths, and Namespaces"
//    - POSIX.1-2017, §4.13: Pathname Resolution
//
//  Status
//  ------
//  Wired into the CLI (`main.cpp`) and DirProcessor
//  (`dir_processor.cpp`) for output-path sanitization, validation,
//  and Unicode-safe relative-path computation.
//
//  API extension surface
//  ---------------------
//  Most helpers below ARE consumed in-tree (CLI + DirProcessor):
//  normalize_for_storage/comparison, paths_equal, escape_for_display,
//  abbreviate_for_display, parent_dir, basename_utf8, replace_extension,
//  is_absolute, is_valid_utf8_path, from_extended_path, has_extended_prefix.
//  Only the u8 prefix views (kWindowsExtendedPrefix / kWindowsUncPrefix)
//  remain external-only; they carry the API-extension marker.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_PLATFORM_UNICODE_PATH_HPP
#define MP3PACKER_PLATFORM_UNICODE_PATH_HPP

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
//  Project headers
// ---------------------------------------------------------------------------
#include "core/types.hpp"

namespace mp3packer::platform::upath {

namespace fs = std::filesystem;

// ============================================================================
//  Platform detection
// ============================================================================

#if defined(_WIN32) || defined(_WIN64)
#  define MP3PACKER_PLATFORM_WINDOWS 1
#else
#  define MP3PACKER_PLATFORM_WINDOWS 0
#endif

#if defined(__APPLE__) && defined(__MACH__)
#  define MP3PACKER_PLATFORM_MACOS 1
#else
#  define MP3PACKER_PLATFORM_MACOS 0
#endif

#if defined(__linux__)
#  define MP3PACKER_PLATFORM_LINUX 1
#else
#  define MP3PACKER_PLATFORM_LINUX 0
#endif

/* API extension: separator macros are unused in-tree. */
#if MP3PACKER_PLATFORM_WINDOWS
#  define MP3PACKER_PLATFORM_SEP '\\'
#  define MP3PACKER_PLATFORM_ALT_SEP '/'
#else
#  define MP3PACKER_PLATFORM_SEP '/'
#  define MP3PACKER_PLATFORM_ALT_SEP '\0'
#endif

// ============================================================================
//  Compile-time properties
// ============================================================================

/// Is the filesystem case-insensitive by default?
///
/// * Windows: yes (NTFS is case-preserving but case-insensitive).
/// * macOS: yes (HFS+ and APFS are case-insensitive by default; the
///   user can opt for a case-sensitive variant at format time).
/// * Linux/BSD: no (ext4, XFS, btrfs are case-sensitive).
///
inline constexpr bool kCaseInsensitiveFilesystem =
#if MP3PACKER_PLATFORM_WINDOWS || MP3PACKER_PLATFORM_MACOS
    true;
#else
    false;
#endif

/// Does the platform require Unicode normalization?
///
/// * macOS HFS+ historically required NFD; APFS preserves the form
///   given. Full NFD/NFC normalization IS implemented, via
///   CoreFoundation (CFStringNormalize) — no ICU dependency.
/// * Other platforms: no normalization.
///
inline constexpr bool kRequiresNormalization = MP3PACKER_PLATFORM_MACOS;

/// Maximum path length the platform allows.
///
/// * Windows: 260 for legacy APIs, 32767 with the `\\?\` prefix.
/// * Linux: 4096 for the whole path; 255 per component.
/// * macOS: 1024 for the whole path; 255 per component.
///
inline constexpr std::size_t kMaxPathLength =
#if MP3PACKER_PLATFORM_WINDOWS
    32767;
#else
    4096;
#endif

/// Maximum length of a single path component (filename).
inline constexpr std::size_t kMaxComponentLength = 255;

/// Windows reserved filenames (case-insensitive, extension-independent).
/// These cannot be used as a filename on Windows, even with an extension.
inline constexpr std::array<std::u8string_view, 22> kWindowsReservedNames = {
    u8"CON",  u8"PRN",  u8"AUX",  u8"NUL",
    u8"COM1", u8"COM2", u8"COM3", u8"COM4", u8"COM5",
    u8"COM6", u8"COM7", u8"COM8", u8"COM9",
    u8"LPT1", u8"LPT2", u8"LPT3", u8"LPT4", u8"LPT5",
    u8"LPT6", u8"LPT7", u8"LPT8", u8"LPT9",
};

// ============================================================================
//  Error type
// ============================================================================

enum class PathError : u8 {
    Ok = 0,
    EmptyPath,
    ContainsNul,
    TooLong,
    ComponentTooLong,
    InvalidUtf8,
    InvalidUtf16,
    ReservedName,          // Windows reserved (CON, PRN, ...)
    InvalidCharacter,      // control chars, <, >, :, ", |, ?, *
    TrailingSpaceOrDot,    // Windows disallows trailing '.' or ' '
    AbsolutePathNotAllowed,
    ParentTraversal,       // contains ".."
    ConversionFailed,
};

[[nodiscard]] constexpr std::string_view
to_string(PathError e) noexcept
{
    switch (e) {
        case PathError::Ok:                    return "ok";
        case PathError::EmptyPath:             return "empty path";
        case PathError::ContainsNul:           return "path contains NUL";
        case PathError::TooLong:               return "path too long";
        case PathError::ComponentTooLong:      return "component too long";
        case PathError::InvalidUtf8:           return "invalid UTF-8 sequence";
        case PathError::InvalidUtf16:          return "invalid UTF-16 sequence";
        case PathError::ReservedName:          return "reserved filename (Windows)";
        case PathError::InvalidCharacter:      return "invalid character";
        case PathError::TrailingSpaceOrDot:    return "trailing space or dot";
        case PathError::AbsolutePathNotAllowed:return "absolute path not allowed";
        case PathError::ParentTraversal:       return "path contains '..'";
        case PathError::ConversionFailed:      return "encoding conversion failed";
    }
    return "unknown";
}

// ============================================================================
//  UTF conversion primitives
// ============================================================================

/// Result of a UTF-8 validation: `nullopt` on success, or the byte offset
/// of the first invalid sequence on failure.
using Utf8Validation = std::optional<std::size_t>;

/// Validate a UTF-8 string. Returns `std::nullopt` if valid, otherwise
/// the byte offset of the first invalid sequence.
[[nodiscard]] Utf8Validation validate_utf8(std::u8string_view s) noexcept;

/// Convert UTF-8 to UTF-16 (little-endian). Returns `InvalidUtf8` if the
/// input contains invalid sequences.
[[nodiscard]] std::expected<std::u16string, PathError>
utf8_to_utf16(std::u8string_view s) noexcept;

/// Convert UTF-16 to UTF-8. Returns `InvalidUtf16` if the input contains
/// unpaired surrogates.
[[nodiscard]] std::expected<std::u8string, PathError>
utf16_to_utf8(std::u16string_view s) noexcept;

/// Convert UTF-8 to the platform's native wide string (`wchar_t`).
/// On Windows this is UTF-16; on POSIX this is a no-op (returns the UTF-8).
[[nodiscard]] std::expected<std::wstring, PathError>
utf8_to_wide(std::u8string_view s) noexcept;

/// Convert the platform's native wide string to UTF-8.
[[nodiscard]] std::expected<std::u8string, PathError>
wide_to_utf8(std::wstring_view s) noexcept;

// ============================================================================
//  Path conversion
// ============================================================================

/// Construct a `std::filesystem::path` from a UTF-8 string.
///
/// On Windows this routes through utf8_to_wide(), which validates
/// the sequence and produces the correct UTF-16 representation.
/// On POSIX the UTF-8 bytes are used directly, matching the
/// filesystem's native encoding.
///
/// The input is *not* validated for UTF-8 correctness — use
/// `validate_utf8()` for that if the source is untrusted.
[[nodiscard]] fs::path
from_utf8(std::u8string_view utf8);

/// Construct a `std::filesystem::path` from a UTF-8 `std::string`.
/// Provided as a convenience overload; the string's bytes must be UTF-8.
[[nodiscard]] fs::path
from_utf8(std::string_view utf8);

/// Convert a `std::filesystem::path` to a UTF-8 string.
///
/// On Windows, this uses the path's native UTF-16 representation and
/// converts to UTF-8. On POSIX, the path's native bytes are assumed to
/// be UTF-8 and are returned unchanged.
[[nodiscard]] std::u8string
to_utf8(const fs::path& p);

/// Convert a `std::filesystem::path` to a UTF-8 `std::string`.
[[nodiscard]] std::string
to_utf8_string(const fs::path& p);

// ============================================================================
//  Normalization
// ============================================================================

/// Normalize a path for storage on the current platform.
///
/// * macOS: NFD via CoreFoundation (complete Unicode coverage).
/// * Windows: no-op (NTFS preserves the form given).
/// * Linux: no-op (filesystems are byte-transparent).
///
/// Call this before creating files if you want consistency with
/// pre-existing files on macOS.
[[nodiscard]] std::expected<fs::path, PathError>
normalize_for_storage(const fs::path& p) noexcept;

/// Normalize a path for comparison.
///
/// * macOS: NFC-compose via CoreFoundation, then full Unicode lowercase.
/// * Windows: full Unicode lowercase via LCMapStringEx.
/// * Linux: no-op.
///
/// Uses OS-native case folding (LCMapStringEx / CFStringLowercase)
/// for full Unicode coverage, including Cyrillic, CJK, accented
/// Latin, etc. Falls back to ASCII folding if the platform API
/// is unavailable.
///
/// Use with `paths_equal()` for consistent comparison.
[[nodiscard]] fs::path
normalize_for_comparison(const fs::path& p) noexcept;

/// Are two paths considered equal on the current filesystem?
///
/// * Windows / macOS: case-insensitive, normalized
///   (full Unicode case folding via normalize_for_comparison).
/// * Linux: byte-exact.
[[nodiscard]] bool
paths_equal(const fs::path& a, const fs::path& b) noexcept;

// ============================================================================
//  Windows long-path support
// ============================================================================

/// Extended-length path prefix, used on Windows to bypass the 260-char
/// limit and to allow reserved characters.
/// API extension (external use only): to_extended_path() builds the
/// prefix from wide literals; these u8 views are for external callers.
inline constexpr std::u8string_view kWindowsExtendedPrefix = u8R"(\\?\)";

/// UNC path prefix, used on Windows for network shares.
inline constexpr std::u8string_view kWindowsUncPrefix = u8R"(\\)";

/// Convert a path to its extended-length form on Windows.
///
/// The extended form (`\\?\C:\path\to\file`) bypasses MAX_PATH and
/// disables automatic path normalization (`.` and `..` are not resolved).
///
/// On non-Windows platforms, this is a no-op (returns the input).
///
/// Requirements:
///   * The path must be **absolute** — `\\?\` prefix on a relative path
///     is invalid.
///   * The path must use **backslashes**, not forward slashes.
[[nodiscard]] fs::path
to_extended_path(const fs::path& p) noexcept;

/// Remove the `\\?\` or `\\?\UNC\` prefix from a path, if present.
/// On non-Windows platforms, this is a no-op.
[[nodiscard]] fs::path
from_extended_path(const fs::path& p) noexcept;

/// Does the path start with the extended-length prefix?
[[nodiscard]] bool
has_extended_prefix(const fs::path& p) noexcept;

// ============================================================================
//  Path joining and sanitization
// ============================================================================

/// Join two paths safely. Unlike `operator/`, this function:
///   * Rejects absolute `child` (returns `AbsolutePathNotAllowed`).
///   * Rejects `child` containing `..` (returns `ParentTraversal`).
///   * Normalizes the result.
///
/// This is the recommended way to build output paths from user input,
/// as it prevents path-traversal attacks.
[[nodiscard]] std::expected<fs::path, PathError>
join_safe(const fs::path& parent, const fs::path& child) noexcept;

/// Sanitize a filename so that it is safe to create on the current
/// platform. Specifically:
///
///   * Strips/replaces reserved characters (`<`, `>`, `:`, `"`, `|`, `?`, `*`
///     on Windows; `/` and NUL on all platforms).
///   * Replaces control characters (0x00–0x1F) with `_`.
///   * Strips trailing spaces and dots (Windows).
///   * Rejects reserved names (CON, PRN, NUL, ...).
///   * Truncates to `kMaxComponentLength` bytes (at a valid UTF-8 boundary).
///   * Returns `EmptyPath` if the result is empty after sanitization.
///
/// The `replacement` character is used in place of stripped characters
/// (typically `_`).
[[nodiscard]] std::expected<fs::path, PathError>
sanitize_filename(const fs::path& p,
                  char            replacement = '_') noexcept;

/// Sanitize an entire path (each component individually).
///
/// This is more aggressive than `sanitize_filename` — it also strips
/// path separators from components (though they shouldn't appear there
/// anyway), and normalizes the overall path.
[[nodiscard]] std::expected<fs::path, PathError>
sanitize_path(const fs::path& p,
              char            replacement = '_') noexcept;

// ============================================================================
//  Validation
// ============================================================================

/// Check whether a path is valid for creation on the current platform.
///
/// This performs all the checks that `sanitize_path` would fix, but
/// returns an error instead of modifying the input. Use this to validate
/// user input before creating files.
[[nodiscard]] std::expected<void, PathError>
validate_for_creation(const fs::path& p) noexcept;

/// Is the given filename reserved on Windows?
/// (Always false on other platforms.)
[[nodiscard]] bool
is_reserved_name(std::u8string_view name) noexcept;

/// Is the given filename a valid component on the current platform?
/// Checks length, reserved names, invalid characters, and trailing dots.
[[nodiscard]] std::expected<void, PathError>
validate_component(std::u8string_view name) noexcept;

// ============================================================================
//  ASCII case folding (shared helpers)
// ============================================================================
/// ASCII case-insensitive equality. Non-ASCII bytes compare byte-exact.
/// Shared by the batch suffix filter and the CLI null-output probe, which
/// previously carried their own hand-rolled folding loops.
[[nodiscard]] bool
ascii_iequals(std::string_view a, std::string_view b) noexcept;

/// ASCII case-insensitive ends-with (used to skip the batch's own outputs).
[[nodiscard]] bool
ascii_iends_with(std::string_view s, std::string_view suffix) noexcept;

/// ASCII-only lowercase of one byte. Locale-INDEPENDENT, unlike
/// std::tolower: under tr_TR, std::tolower('I') is not 'i', which made
/// "--cbr 128KBIT" and ".MP3" comparisons fail. Single folding rule for
/// the language parser, extension matcher and bitrate-suffix parser.
[[nodiscard]] constexpr char
ascii_tolower_char(char c) noexcept
{
    return (c >= 'A' && c <= 'Z')
         ? static_cast<char>(c - 'A' + 'a') : c;
}

// ============================================================================
//  Utilities
// ============================================================================

/// Get the file extension in lowercase (e.g., ".mp3").
/// Returns an empty string if there is no extension.
[[nodiscard]] std::string
extension_lower(const fs::path& p) noexcept;

/// Does the path have the given extension (case-insensitive)?
[[nodiscard]] bool
has_extension(const fs::path& p, std::string_view ext) noexcept;

/// Replace the extension of a path with a new one (including the dot).
/// If the path has no extension, the new one is appended.
[[nodiscard]] fs::path
replace_extension(const fs::path& p, std::string_view new_ext);

/// Return the basename of a path as a UTF-8 string (without directory).
[[nodiscard]] std::u8string
basename_utf8(const fs::path& p);

/// Return the parent directory of a path, or an empty path if none.
[[nodiscard]] fs::path
parent_dir(const fs::path& p) noexcept;

/// Compute a path relative to `base`, using the given error code.
/// Unlike `std::filesystem::relative`, this does not throw.
[[nodiscard]] fs::path
relative_safe(const fs::path& p, const fs::path& base) noexcept;

/// Is the path absolute?
[[nodiscard]] bool
is_absolute(const fs::path& p) noexcept;

/// Is the path a valid UTF-8 string with no NUL bytes?
[[nodiscard]] bool
is_valid_utf8_path(const fs::path& p) noexcept;

// ============================================================================
//  Logging / diagnostic helpers
// ============================================================================

/// Escape a path for safe display in logs and error messages.
/// Used by DirProcessor progress reporting; also part of the
/// public API for external frontends.
///
/// Replaces non-printable characters (including NUL) with `\xNN`, and
/// backslashes with `\\`. The result is a UTF-8 string that can be
/// printed to any terminal without corrupting the display.
[[nodiscard]] std::u8string
escape_for_display(const fs::path& p);

/// Truncate a path for display (head + tail), keeping the file's
/// location and name readable. Used by DirProcessor progress output.
/// Example: "/home/user/very/long/path/to/file.mp3" → "/home/.../file.mp3".
///
/// The `max_bytes` parameter limits the output length. If the path is
/// shorter, it is returned unchanged.
[[nodiscard]] std::u8string
abbreviate_for_display(const fs::path& p, std::size_t max_bytes = 60);

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(kMaxComponentLength > 0);
static_assert(kMaxPathLength > kMaxComponentLength,
    "Max path length must exceed max component length");
static_assert(kWindowsReservedNames.size() == 22,
    "Windows reserves 22 filenames (CON, PRN, AUX, NUL, COM1-9, LPT1-9)");

} // namespace mp3packer::platform::upath

#endif // MP3PACKER_PLATFORM_UNICODE_PATH_HPP