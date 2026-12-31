#pragma once
/******************************************************************************\
* gptgen 1.3.8 — MBR/MSDOS to GPT conversion, C++23                            *
*                                                                              *
* Copyright (c) 2009-2012, Gabor A. Stefanik <netrolller.3d@gmail.com>         *
* Copyright (c) 2015,2026, Karl Lenz <xorangekiller@gmail.com>                 *
* Copyright (c) 2026,      buba5473 port to C++23                              *
*                                                                              *
* Permission to use, copy, modify, and/or distribute this software for any     *
* purpose with or without fee is hereby granted, provided that the above       *
* copyright notice and this permission notice appear in all copies.            *
*                                                                              *
* THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES.    *
*                                                                              *
* Design: on-disk records are plain byte arrays with explicit little/big       *
* endian accessors. There are no packed structs, so unaligned scalar access    *
* (undefined behaviour on strict-alignment CPUs) is structurally impossible.   *
* Scalars are composed byte by byte: std::memcpy is not constexpr in C++23,    *
* so the byte-wise form is what makes the constexpr GUID constants and the     *
* constexpr accessors genuinely constant-expression safe.                      *
* Linkage: templates and constexpr helpers are defined here, everything else   *
* has external linkage and lives in gptgen_core.cpp. Nothing here is 'static': *
* that would give every including TU a private, undefined copy of the core.    *
\******************************************************************************/
#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <concepts>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>
#include "guid.hpp"

#if defined(_WIN32)
#  define GPTGEN_WINDOWS 1
#  include <windows.h>
#  include <winioctl.h>
#  include <shellapi.h>
#  include <io.h>
#elif defined(__APPLE__)
#  define GPTGEN_MACOS 1
#  include <sys/disk.h>
#  include <sys/mount.h>
#  include <sys/ioctl.h>
#  include <fcntl.h>
#  include <unistd.h>
#  include <sys/stat.h>
#else
#  define GPTGEN_LINUX 1
#  include <fcntl.h>
#  include <linux/fs.h>
#  include <sys/ioctl.h>
#  include <unistd.h>
#  include <sys/stat.h>
#endif

namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;
using std::string_view;

// Threading: the audit trail and the quiet flag are process-wide state, so one
// process drives one conversion at a time; everything else is re-entrant.
// Preconditions: validators return fail() when a caller-owned buffer is too
// short, builders that return void call fatal(). Both are checked, never assumed.

// ---------------------------------------------------------------------------
// Errors and output
// ---------------------------------------------------------------------------
// Derives from std::exception so embedders that only catch std::exception still
// get a message. The payload stays a std::string ('message'); what() is the
// standard accessor, not a second copy of the text.
struct Error : std::exception {
    std::string message;
    std::errc code{std::errc::io_error};
    Error() = default;
    Error(std::string msg, std::errc c = std::errc::io_error)
        : message(std::move(msg)), code(c) {}
    const char* what() const noexcept override { return message.c_str(); }
};
template <class T> using Result = std::expected<T, Error>;

[[nodiscard]] Error err(std::string msg, std::errc c = std::errc::io_error);
[[nodiscard]] std::unexpected<Error> fail(std::string msg, std::errc c = std::errc::io_error);
[[noreturn]] void fatal(std::string msg, std::errc c = std::errc::io_error);
void warn(std::string_view msg);
void note(std::string_view msg);
void set_quiet(bool q) noexcept;
// Used by the CLI to gate the progress bar and the verify stage lines.
[[nodiscard]] bool quiet() noexcept;

// Audit trail: warnings, notes, progress milestones and verify stages are
// mirrored here even under --quiet, so a silent run still leaves a trace.
[[nodiscard]] Result<bool> open_log(const fs::path& p);
void close_log() noexcept;
void log_msg(std::string_view msg);
// One Windows wide-char boundary for every file the program opens, so UTF-8
// arguments never round-trip through the process ANSI code page.
[[nodiscard]] Result<std::FILE*> open_file(const fs::path& p, const char* mode);
#if defined(GPTGEN_WINDOWS)
// One UTF-8 <-> UTF-16 boundary: argv, paths, volume names and comparison keys
// all go through these two, so no call site repeats the WinAPI dance.
[[nodiscard]] std::string utf8_from_wide(std::wstring_view w);
[[nodiscard]] std::wstring wide_from_utf8(string_view s);
#endif
[[nodiscard]] fs::path path_from_utf8(string_view s);
// Comparison key for "is this the same target": canonicalised, and on Windows
// case-folded with the NT device prefix normalised (//?/ -> //./), not stripped.
[[nodiscard]] std::string target_key(const fs::path& p);

// ---------------------------------------------------------------------------
// Endianness: compile-time, no function pointers, no runtime setup.
// ---------------------------------------------------------------------------
template <std::unsigned_integral T>
[[nodiscard]] constexpr T byte_swap(T v) noexcept
{
#if defined(__cpp_lib_byteswap)
    return std::byteswap(v);
#else
    T r{};
    for (std::size_t i = 0; i < sizeof(T); ++i)
        r |= static_cast<T>(static_cast<T>((v >> (i * 8)) & 0xFFu) << ((sizeof(T) - 1 - i) * 8));
    return r;
#endif
}
template <std::unsigned_integral T>
[[nodiscard]] constexpr T to_le(T v) noexcept
{
    if constexpr (std::endian::native == std::endian::big) return byte_swap(v);
    else return v;
}
template <std::unsigned_integral T>
[[nodiscard]] constexpr T to_be(T v) noexcept
{
    if constexpr (std::endian::native == std::endian::little) return byte_swap(v);
    else return v;
}
// @api-extension: host-order inverses, kept for embedders and unit-tested.
template <std::unsigned_integral T>
[[nodiscard]] constexpr T from_le(T v) noexcept { return to_le(v); }
template <std::unsigned_integral T>
[[nodiscard]] constexpr T from_be(T v) noexcept { return to_be(v); }

// Byte-wise accessors: constexpr-safe, alignment-safe, aliasing-safe.
template <std::unsigned_integral T>
[[nodiscard]] constexpr T read_le(std::span<const unsigned char> b, std::size_t off) noexcept
{
    T v{};
    for (std::size_t i = 0; i < sizeof(T); ++i)
        v |= static_cast<T>(static_cast<T>(b[off + i]) << (i * 8));
    return v;
}
template <std::unsigned_integral T>
[[nodiscard]] constexpr T read_be(std::span<const unsigned char> b, std::size_t off) noexcept
{
    T v{};
    for (std::size_t i = 0; i < sizeof(T); ++i)
        v |= static_cast<T>(static_cast<T>(b[off + i]) << ((sizeof(T) - 1 - i) * 8));
    return v;
}
template <std::unsigned_integral T>
constexpr void write_le(std::span<unsigned char> b, std::size_t off, T v) noexcept
{
    for (std::size_t i = 0; i < sizeof(T); ++i)
        b[off + i] = static_cast<unsigned char>((v >> (i * 8)) & 0xFFu);
}
template <std::unsigned_integral T>
constexpr void write_be(std::span<unsigned char> b, std::size_t off, T v) noexcept
{
    for (std::size_t i = 0; i < sizeof(T); ++i)
        b[off + i] = static_cast<unsigned char>((v >> ((sizeof(T) - 1 - i) * 8)) & 0xFFu);
}

// ---------------------------------------------------------------------------
// CRC32 (EFI flavour, reflected polynomial 0xEDB88320), generated at compile time
// ---------------------------------------------------------------------------
[[nodiscard]] constexpr std::array<std::uint32_t, 256> make_crc_table() noexcept
{
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1u) ? (c >> 1) ^ 0xEDB88320u : (c >> 1);
        t[i] = c;
    }
    return t;
}
inline constexpr auto crc_table = make_crc_table();
[[nodiscard]] constexpr std::uint32_t crc32_update(std::span<const unsigned char> b,
                                                          std::uint32_t state) noexcept
{
    std::uint32_t c = state;
    for (unsigned char x : b) c = crc_table[(c ^ x) & 0xFFu] ^ (c >> 8);
    return c;
}
[[nodiscard]] constexpr std::uint32_t crc32(std::span<const unsigned char> b) noexcept
{
    return ~crc32_update(b, ~0u);
}

// CRC of a header with its CRC32 field (bytes 16..19) treated as zero.
// Streams over the original buffer: no copy, no allocation.
// Shared size precondition for every public entry point that reads a record
// out of a caller-owned buffer: headers, boot sectors, MBR/EBR sectors.
[[nodiscard]] Result<bool> require_bytes(std::span<const unsigned char> b,
                                        std::size_t need, string_view what);
[[nodiscard]] Result<std::uint32_t> crc32_header(std::span<const unsigned char> h);

// ---------------------------------------------------------------------------
// GUIDs
// ---------------------------------------------------------------------------
using Guid = guid::Bytes;
inline constexpr Guid null_guid{};

[[nodiscard]] constexpr Guid make_guid(std::uint32_t d1, std::uint16_t d2,
                                       std::uint16_t d3, std::uint64_t d4) noexcept
{
    Guid g{};
    write_le<std::uint32_t>(g, 0, d1);
    write_le<std::uint16_t>(g, 4, d2);
    write_le<std::uint16_t>(g, 6, d3);
    write_be<std::uint64_t>(g, 8, d4);
    return g;
}
[[nodiscard]] constexpr bool guid_is_null(const Guid& g) noexcept
{
    return std::ranges::all_of(g, [](unsigned char c) { return c == 0; });
}
[[nodiscard]] std::string guid_to_string(const Guid& g);
[[nodiscard]] constexpr int hex_digit(unsigned char c) noexcept
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
// Strict 8-4-4-4-12 parser: separators must sit at fixed offsets, no whitespace.
[[nodiscard]] bool guid_from_string(string_view s, Guid& out) noexcept;
// Strict parse + all-zero rejection in one place (CLI and embedders share it).
[[nodiscard]] Result<Guid> parse_disk_guid(string_view s);

inline constexpr Guid efi_sys    = make_guid(0xC12A7328u, 0xF81F, 0x11D2, 0xBA4B00A0C93EC93BULL);
inline constexpr Guid ms_data    = make_guid(0xEBD0A0A2u, 0xB9E5, 0x4433, 0x87C068B6B72699C7ULL);
inline constexpr Guid ms_winre   = make_guid(0xDE94BBA4u, 0x06D1, 0x4D40, 0xA16ABFD50179D6ACULL);
inline constexpr Guid linux_swap = make_guid(0x0657FD6Du, 0xA4AB, 0x43C4, 0x84E50933C84B4F4FULL);
inline constexpr Guid linux_fs   = make_guid(0x0FC63DAFu, 0x8483, 0x4772, 0x8E793D69D8477DE4ULL);
inline constexpr Guid linux_raid = make_guid(0xA19D880Fu, 0x05FC, 0x4D3B, 0xA006743F0F84911EULL);
inline constexpr Guid linux_lvm  = make_guid(0xE6D6D379u, 0xF507, 0x44C2, 0xA23C238F2A3DF928ULL);
inline constexpr Guid apple_hfs  = make_guid(0x48465300u, 0x0000, 0x11AA, 0xAA1100306543ECACULL);
inline constexpr Guid apple_ufs  = make_guid(0x55465300u, 0x0000, 0x11AA, 0xAA1100306543ECACULL);
inline constexpr Guid apple_boot = make_guid(0x426F6F74u, 0x0000, 0x11AA, 0xAA1100306543ECACULL);
inline constexpr Guid sun_boot   = make_guid(0x6A82CB45u, 0x1DD2, 0x11B2, 0x99A6080020736631ULL);
inline constexpr Guid sun_root   = make_guid(0x6A85CF4Du, 0x1DD2, 0x11B2, 0x99A6080020736631ULL);

[[nodiscard]] constexpr Guid mbr_generic_guid(unsigned char t) noexcept
{
    return make_guid(0x1575DA16u, 0xF2E2, 0x40DE, 0xB715C6E376663B00ULL + t);
}

// ---------------------------------------------------------------------------
// Partition attribute flags
// ---------------------------------------------------------------------------
inline constexpr std::uint64_t flag_required     = 1ULL << 0;
inline constexpr std::uint64_t flag_legacy_boot  = 1ULL << 2;
inline constexpr std::uint64_t flag_hidden       = 1ULL << 62;
inline constexpr std::uint64_t flag_no_automount = 1ULL << 63;

// ---------------------------------------------------------------------------
// On-disk layout: plain byte arrays, no packed structs
// ---------------------------------------------------------------------------
inline constexpr std::size_t header_size = 92;
inline constexpr std::size_t entry_size  = 128;
inline constexpr std::size_t mbr_table_offset = 446;
inline constexpr std::size_t mbr_entry_size   = 16;
inline constexpr std::size_t mbr_min_size = 512;
inline constexpr std::size_t mbr_signature_offset = 510;
inline constexpr std::size_t mbr_protective_type_offset = 450;   // entry 0, byte 4
inline constexpr unsigned char mbr_sig0 = 0x55;
inline constexpr unsigned char mbr_sig1 = 0xAA;
inline constexpr unsigned char mbr_type_gpt = 0xEE;
// One boot-signature rule: the reader, the verifier and the builder used to
// carry three copies of the same two byte comparisons.
[[nodiscard]] constexpr bool has_boot_signature(std::span<const unsigned char> s) noexcept
{
    return s.size() >= mbr_min_size &&
           s[mbr_signature_offset] == mbr_sig0 &&
           s[mbr_signature_offset + 1] == mbr_sig1;
}
// The extended-container triple lived in parse_tbl() and in mbr_type_name().
[[nodiscard]] constexpr bool is_extended_type(unsigned char t) noexcept
{
    return t == 0x05 || t == 0x0F || t == 0x85;
}
// Audit safety limits: an on-disk header is untrusted input, so the entry count
// and the size of any single block read are bounded before anything is allocated.
inline constexpr std::uint32_t max_sane_entries = 65536;
inline constexpr std::size_t max_io_bytes = 64u << 20;
// Blocks actually occupied by the entry array; the rest of the reserved area is
// padding and is not covered by the array CRC. The writer and both verification
// readers share this, so the rounding rule exists exactly once.
[[nodiscard]] constexpr std::uint32_t entry_blocks_for(std::uint32_t count, unsigned bs) noexcept
{
    return static_cast<std::uint32_t>((static_cast<std::uint64_t>(count) * entry_size + bs - 1) / bs);
}
// The GPT layout rule, in one place. Builders, validators, verifiers and the
// plan printer all derive their LBAs from these, so the arithmetic cannot drift
// the way the entry-array rounding rule nearly did before entry_blocks_for().
[[nodiscard]] constexpr std::uint64_t first_usable_lba(std::uint32_t table_len) noexcept
{
    return table_len + 2ULL;
}
[[nodiscard]] constexpr std::uint64_t last_usable_lba(std::uint64_t disk_len,
                                                      std::uint32_t table_len) noexcept
{
    return disk_len - first_usable_lba(table_len);
}
[[nodiscard]] constexpr std::uint64_t backup_entries_lba(std::uint64_t disk_len,
                                                         std::uint32_t table_len) noexcept
{
    return disk_len - (table_len + 1ULL);
}
[[nodiscard]] constexpr std::uint64_t min_medium_blocks(std::uint32_t table_len) noexcept
{
    return 2ULL * (table_len + 2ULL);
}
// One wording for the one rule: check_geometry() and validate_layout() used to
// format the same sentence from two copies of the same expression.
[[nodiscard]] inline std::string medium_too_small(std::uint32_t table_len)
{
    return std::format("medium too small: need at least {} blocks", min_medium_blocks(table_len));
}
inline constexpr std::array<unsigned char, 8> gpt_magic{'E','F','I',' ','P','A','R','T'};
inline constexpr std::array<unsigned char, 4> gpt_revision{0, 0, 1, 0};

struct Part {
    unsigned char type{};
    bool active{};
    std::uint64_t start{};
    std::uint64_t len{};
    // len == 0 would wrap start+len-1; the validators reject empty
    // partitions before calling end(), and embedders get start
    // instead of a wrapped UINT64_MAX.
    [[nodiscard]] constexpr std::uint64_t end() const noexcept { return len ? start + len - 1 : start; }
};

// Extended container advertised by the MBR extended entry.
struct Extent { std::uint64_t start{}, len{}; };

struct TypeMap {
    unsigned char mbr;
    Guid type;
    string_view name;
    std::uint64_t flags;
};
inline constexpr std::array<TypeMap, 34> type_map{{
    {0x01, ms_data, "Basic data partition", 0},
    {0x04, ms_data, "Basic data partition", 0},
    {0x06, ms_data, "Basic data partition", 0},
    {0x07, ms_data, "Basic data partition", 0},
    {0x0B, ms_data, "Basic data partition", 0},
    {0x0C, ms_data, "Basic data partition", 0},
    {0x0E, ms_data, "Basic data partition", 0},
    {0x11, ms_data, "Basic data partition", flag_hidden},
    {0x12, ms_data, "Basic data partition", flag_hidden},
    {0x14, ms_data, "Basic data partition", flag_hidden},
    {0x16, ms_data, "Basic data partition", flag_hidden},
    {0x17, ms_data, "Basic data partition", flag_hidden},
    {0x1B, ms_data, "Basic data partition", flag_hidden},
    {0x1C, ms_data, "Basic data partition", flag_hidden},
    {0x1E, ms_data, "Basic data partition", flag_hidden},
    {0xBB, ms_data, "Basic data partition", flag_hidden},
    {0xBC, ms_data, "Basic data partition", flag_hidden},
    {0xFE, ms_data, "Basic data partition", flag_hidden},
    {0x27, ms_winre, "Windows Recovery Environment",
     flag_required | flag_hidden | flag_no_automount},
    {0x81, ms_data, "MINIX filesystem", 0},
    {0x82, linux_swap, "Linux swap", 0},
    {0x83, ms_data, "Linux filesystem", 0},
    {0x86, linux_raid, "Linux RAID", 0},
    {0x8E, linux_lvm, "Linux LVM", 0},
    {0x93, ms_data, "Linux filesystem", flag_hidden},
    {0xA8, apple_ufs, "Apple UFS", 0},
    {0xAB, apple_boot, "Apple boot", 0},
    {0xAF, apple_hfs, "Apple HFS/HFS+", 0},
    {0xBE, sun_boot, "Solaris boot", 0},
    {0xBF, sun_root, "Solaris root", 0},
    {0xC2, ms_data, "Linux filesystem", flag_hidden},
    {0xC3, linux_swap, "Linux swap", flag_hidden},
    {0xFD, linux_raid, "Linux RAID", 0},
    {0xEF, efi_sys, "EFI System Partition", 0},
}};
// Modern Linux mappings live at namespace scope: a constexpr function must not
// hand out addresses of function-local statics.
inline constexpr TypeMap linux_modern{0x83, linux_fs, "Linux filesystem", 0};
inline constexpr TypeMap linux_modern_hidden{0x93, linux_fs, "Linux filesystem", flag_hidden};

[[nodiscard]] constexpr const TypeMap* lookup_type(unsigned char t, bool linux_guid) noexcept
{
    for (const auto& e : type_map) {
        if (e.mbr != t) continue;
        if (linux_guid && (t == 0x81 || t == 0x83 || t == 0x93))
            return (t == 0x93) ? &linux_modern_hidden : &linux_modern;
        return &e;
    }
    return nullptr;
}
[[nodiscard]] std::string mbr_type_name(unsigned char t);
[[nodiscard]] std::string flags_name(std::uint64_t f);

// ---------------------------------------------------------------------------
// CHS translation (protective MBR only)
// ---------------------------------------------------------------------------
struct Chs { unsigned char head{}, sect{}, cyl{}; };

[[nodiscard]] constexpr Chs chs_from_lba(std::uint64_t lba) noexcept
{
    if (lba >= 1024ULL * 255ULL * 63ULL) return {0xFF, 0xFF, 0xFF};
    const std::uint64_t cyl = lba / (255ULL * 63ULL);
    const std::uint64_t tmp = lba % (255ULL * 63ULL);
    return {static_cast<unsigned char>(tmp / 63),
            static_cast<unsigned char>((tmp % 63) + 1 + ((cyl >> 2) & 0xC0)),
            static_cast<unsigned char>(cyl & 0xFF)};
}
// Inverse of chs_from_lba(); used to round-trip-check the protective MBR CHS.
[[nodiscard]] constexpr std::uint64_t chs_to_lba(Chs c) noexcept
{
    const unsigned cyl = c.cyl | ((static_cast<unsigned>(c.sect) & 0xC0u) << 2);
    const unsigned sect = static_cast<unsigned>(c.sect) & 0x3Fu;
    if (sect == 0) return 0;
    return (static_cast<std::uint64_t>(cyl) * 255 + c.head) * 63 + (sect - 1);
}
void write_protective_mbr(std::span<unsigned char> sector, std::uint64_t disk_len);
// One place that transcribes the original boot code into a protective MBR:
// the medium writer and the image writer used to carry two copies of it.
void make_protective_sector(std::span<unsigned char> out,
                            std::span<const unsigned char> original0,
                            std::uint64_t disk_len);

// ---------------------------------------------------------------------------
// GPT builders
// ---------------------------------------------------------------------------
using Header = std::array<unsigned char, header_size>;
using Entry  = std::array<unsigned char, entry_size>;

void put_name(std::span<unsigned char> field, string_view ascii);
// @api-extension: UTF-16 name writer; the ASCII overload delegates to it.
void put_name(std::span<unsigned char> field, std::u16string_view name);
inline void fill_entry(std::span<unsigned char> e, const Part& p, const Guid& type, const Guid& id,
                       std::uint64_t flags, string_view name)
{
    std::ranges::fill(e, 0u);
    std::ranges::copy(type, e.begin());
    std::ranges::copy(id, e.begin() + 16);
    write_le<std::uint64_t>(e, 32, p.start);
    write_le<std::uint64_t>(e, 40, p.end());
    write_le<std::uint64_t>(e, 48, flags);
    put_name(e.subspan(56, 72), name);
}
// @api-extension: value-returning convenience wrapper over fill_entry(); used by
// embedders and the unit tests, the hot path writes straight into the flat array.
[[nodiscard]] Entry make_entry(const Part& p, const Guid& type, const Guid& id,
                               std::uint64_t flags, string_view name);
[[nodiscard]] Header make_header(std::uint64_t this_lba, std::uint64_t other_lba,
                                 std::uint64_t first_entry, std::uint64_t disk_len,
                                 std::uint32_t table_len, std::uint32_t count,
                                 std::uint32_t table_crc, const Guid& disk_guid);

// ---------------------------------------------------------------------------
// Geometry validation
// ---------------------------------------------------------------------------
[[nodiscard]] constexpr bool valid_block_size(unsigned bs) noexcept
{
    return bs >= 512 && bs <= 65536 && (bs & (bs - 1)) == 0;
}
// Both copies must fit AND leave a non-empty usable range:
// FirstUsableLBA (table_len+2) <= LastUsableLBA (disk_len-table_len-2).
[[nodiscard]] constexpr bool disk_big_enough(std::uint64_t disk_len, std::uint32_t table_len) noexcept
{
    return disk_len >= min_medium_blocks(table_len);
}
[[nodiscard]] constexpr bool lba_offset_ok(std::uint64_t lba, unsigned bs) noexcept
{
    if (bs == 0) return false;
    constexpr std::uint64_t max_off = (1ULL << 62) - 1;
    return lba <= max_off / bs;
}
[[nodiscard]] Result<bool> check_geometry(std::uint64_t disk_len, std::uint32_t table_len,
                                          std::uint32_t count, unsigned bs);
                                          // Block-size policy shared by -w and --verify-only: a block device must be
                                          // addressed in its own logical sectors, an image may use a larger block.
                                          [[nodiscard]] Result<unsigned> checked_block_size(unsigned requested, unsigned reported, bool plain_file);
// Order-independent: the shared overlap scan sorts by start LBA itself.
[[nodiscard]] Result<bool> validate_layout(std::span<const Part> p, std::uint64_t disk_len,
                                           std::uint32_t table_len, std::uint32_t count);
[[nodiscard]] inline Result<bool> validate_logical(std::span<const Part> p,
                                                   std::size_t first_logical, Extent c)
{
    if (first_logical > p.size()) return fail("invalid logical partition index");
    if (c.len == 0) {
        if (first_logical < p.size())
            return fail("logical partitions are present but the MBR extended container is empty");
        return true;
    }
    if (c.len > UINT64_MAX - c.start)
        return fail("the extended container length overflows the LBA space");
    const std::uint64_t cend = c.start + c.len;
    for (std::size_t i = first_logical; i < p.size(); ++i) {
        const auto& q = p[i];
        if (q.len > UINT64_MAX - q.start)
            return fail(std::format("logical partition {} length overflows", i + 1));
        if (q.start < c.start || q.start + q.len > cend)
            return fail(std::format(
                "logical partition {} (start {}, length {}) lies outside the extended container {}..{}",
                i + 1, q.start, q.len, c.start, cend - 1));
    }
    return true;
}
[[nodiscard]] Result<bool> validate_entries(std::span<const unsigned char> flat,
                                            std::uint32_t count,
                                            std::uint64_t first_usable, std::uint64_t last_usable);
// @api-extension: typed-span convenience overload over the flat validator.
[[nodiscard]] inline Result<bool> validate_entries(std::span<const Entry> table,
                                                   std::uint64_t first_usable, std::uint64_t last_usable)
{
    return validate_entries(std::span<const unsigned char>(
                                reinterpret_cast<const unsigned char*>(table.data()),
                                table.size() * entry_size),
                            static_cast<std::uint32_t>(table.size()), first_usable, last_usable);
}

// ---------------------------------------------------------------------------
// Deterministic seeding
// ---------------------------------------------------------------------------
[[nodiscard]] std::uint64_t hash_geometry(std::uint64_t h, std::uint64_t disk_len,
                                          unsigned bs, std::uint32_t count, std::span<const Part> p);
[[nodiscard]] std::uint64_t hash_partition(std::uint64_t h, const Part& q, std::uint32_t idx);

// ---------------------------------------------------------------------------
// Block I/O: one RAII handle per operation sequence
// ---------------------------------------------------------------------------
[[nodiscard]] bool is_plain_file(const fs::path& p);

class Disk {
public:
    Disk(const fs::path& path, bool for_write) : path_(path)
    {
        writable_ = for_write;
#if defined(GPTGEN_WINDOWS)
        DWORD access = for_write ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ;
        DWORD flags = FILE_ATTRIBUTE_NORMAL | (for_write ? FILE_FLAG_WRITE_THROUGH : 0);
        h_ = CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_EXISTING, flags, nullptr);
        ok_ = h_ != INVALID_HANDLE_VALUE;
#else
        int flags = for_write ? O_RDWR : O_RDONLY;
        if (!is_plain_file(path) && for_write) {
#  ifdef O_SYNC
            flags |= O_SYNC;
#  endif
#  if defined(O_EXCL) && defined(GPTGEN_LINUX)
            flags |= O_EXCL;   // refuses mounted / claimed media; Linux-only: on macOS
// O_EXCL without O_CREAT is a no-op, so mounted() + WriteSession guard there
#  endif
        }
        fd_ = ::open(path.string().c_str(), flags);
        ok_ = fd_ >= 0;
#endif
    }
    ~Disk() { close(); }
    Disk(const Disk&) = delete;
    Disk& operator=(const Disk&) = delete;

    // Releases the handle early: the exclusive O_EXCL claim must be dropped
    // before the kernel is asked to re-read the partition table.
    void close() noexcept
    {
#if defined(GPTGEN_WINDOWS)
        if (ok_) { CloseHandle(h_); h_ = INVALID_HANDLE_VALUE; }
#else
        if (ok_) { ::close(fd_); fd_ = -1; }
#endif
        ok_ = false;
    }
    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] bool writable() const noexcept { return writable_; }
    [[nodiscard]] const fs::path& path() const noexcept { return path_; }

    [[nodiscard]] Result<std::size_t> read(std::uint64_t lba, unsigned bs, std::span<unsigned char> buf)
    {
        if (!ok_) return fail(std::format("cannot open {}", path_.string()));
        if (auto r = prepare(lba, bs); !r) return std::unexpected(r.error());
        std::size_t done = 0;
        while (done < buf.size()) {
#if defined(GPTGEN_WINDOWS)
            const auto chunk = static_cast<DWORD>(std::min<std::size_t>(buf.size() - done, 0x400000));
            DWORD got = 0;
            if (!ReadFile(h_, buf.data() + done, chunk, &got, nullptr) || got == 0)
                return fail(std::format("read failed on {}", path_.string()));
            done += got;
#else
            const ssize_t n = ::read(fd_, buf.data() + done, buf.size() - done);
            if (n < 0) { if (errno == EINTR) continue; return fail("read failed: " + std::string(std::strerror(errno))); }
            if (n == 0) return fail(std::format("short read on {}", path_.string()));
            done += static_cast<std::size_t>(n);
#endif
        }
        return done;
    }
    [[nodiscard]] Result<std::size_t> write(std::uint64_t lba, unsigned bs, std::span<const unsigned char> buf)
    {
        if (!ok_ || !writable_) return fail(std::format("cannot open {} for writing", path_.string()));
        if (auto r = prepare(lba, bs); !r) return std::unexpected(r.error());
        std::size_t done = 0;
        while (done < buf.size()) {
#if defined(GPTGEN_WINDOWS)
            const auto chunk = static_cast<DWORD>(std::min<std::size_t>(buf.size() - done, 0x400000));
            DWORD put = 0;
            if (!WriteFile(h_, buf.data() + done, chunk, &put, nullptr) || put == 0)
                return fail(std::format("write failed on {}", path_.string()));
            done += put;
#else
            const ssize_t n = ::write(fd_, buf.data() + done, buf.size() - done);
            if (n < 0) { if (errno == EINTR) continue; return fail("write failed: " + std::string(std::strerror(errno))); }
            if (n == 0) return fail("write made no progress");
            done += static_cast<std::size_t>(n);
#endif
        }
#if defined(GPTGEN_WINDOWS)
        if (!FlushFileBuffers(h_)) return fail("FlushFileBuffers failed");
#else
        if (::fsync(fd_) < 0) return fail("fsync failed");
#  ifdef BLKFLSBUF
        (void)::ioctl(fd_, BLKFLSBUF);   // fsync alone does not flush the device cache
#  endif
#endif
        return done;
    }
#if !defined(GPTGEN_WINDOWS)
    [[nodiscard]] int native() const noexcept { return fd_; }
#else
    [[nodiscard]] HANDLE native() const noexcept { return h_; }
#endif
private:
    [[nodiscard]] Result<bool> prepare(std::uint64_t lba, unsigned bs)
    {
        if (!lba_offset_ok(lba, bs)) return fail("LBA out of addressable range", std::errc::value_too_large);
        return seek(lba, bs);
    }
    [[nodiscard]] Result<bool> seek(std::uint64_t lba, unsigned bs)
    {
        const std::uint64_t off = lba * bs;
#if defined(GPTGEN_WINDOWS)
        LARGE_INTEGER li; li.QuadPart = static_cast<LONGLONG>(off);
        if (!SetFilePointerEx(h_, li, nullptr, FILE_BEGIN)) return fail("seek failed");
#else
        static_assert(sizeof(off_t) >= 8, "64-bit off_t required");
        if (::lseek(fd_, static_cast<off_t>(off), SEEK_SET) < 0)
            return fail("seek failed: " + std::string(std::strerror(errno)));
#endif
        return true;
    }
    fs::path path_;
    bool ok_{false};
    bool writable_{false};
#if defined(GPTGEN_WINDOWS)
    HANDLE h_{INVALID_HANDLE_VALUE};
#else
    int fd_{-1};
#endif
};

[[nodiscard]] Result<Bytes> read_blocks(Disk& d, std::uint64_t lba, unsigned bs, std::size_t count);
// Durable backup: temporary file -> fsync -> atomic rename.
// One durable writer: temporary file -> flush -> fsync -> atomic rename ->
// directory fsync. The MBR backup and both output images share it.
[[nodiscard]] Result<bool> write_file_durable(const fs::path& p, std::span<const unsigned char> data);
[[nodiscard]] Result<bool> write_backup(const fs::path& p, std::span<const unsigned char> data);

[[nodiscard]] bool stderr_is_tty() noexcept;

// floor(part*100/whole) exactly, on every target: two decimal digits are
// extracted by modular addition, so no intermediate ever reaches 'whole' and
// nothing can wrap. Shifting the operands (the old form) lost precision.
[[nodiscard]] constexpr unsigned percent_of(std::uint64_t part, std::uint64_t whole) noexcept
{
    if (whole == 0) return 0;
    if (part >= whole) return 100;
    std::uint64_t cur = part;
    unsigned pct = 0;
    for (int digit = 0; digit < 2; ++digit) {
        const std::uint64_t add = cur;
        std::uint64_t acc = 0;
        unsigned q = 0;
        for (int i = 0; i < 10; ++i) {
            if (acc >= whole - add) { acc -= whole - add; ++q; }
            else acc += add;
        }
        pct = pct * 10 + q;
        cur = acc;
    }
    return pct;
}
// Progress bar on stderr, so the plan on stdout stays machine-readable.
// set/add take absolute/incremental units, step() is one logical stage.
// Renders as a bar on a terminal; --progress forces percentage lines when
// stderr is redirected; milestones always go to the log file.
class Progress {
public:
    Progress(string_view label, std::uint64_t total, bool enabled, bool force = false);
    void set(std::uint64_t done);
    void add(std::uint64_t n);
    void step();
    void finish();
    // Used by the CLI stage sink so the bar and the stage lines cannot interleave.
    [[nodiscard]] bool active() const noexcept { return enabled_; }
private:
    void render();
    std::string label_;
    std::uint64_t total_{1}, done_{0};
    int last_pct_{-1};
    bool enabled_{false}, tty_{false}, force_{false}, finished_{false};
};

// ---------------------------------------------------------------------------
// Boot records
// ---------------------------------------------------------------------------
[[nodiscard]] Result<Bytes> read_boot_record(Disk& d, std::uint64_t lba, unsigned bs, string_view what);
// parse_tbl() parses ONE sector: callers that walk EBR chains must bound
// the chain themselves (the CLI caps it at 10000 links and detects cycles).
[[nodiscard]] Result<std::uint64_t> parse_tbl(std::span<const unsigned char> sector,
                                              std::uint64_t curr_lba, std::uint64_t first_ebr,
                                              std::vector<Part>& out, Extent* ext = nullptr);
// @api-extension: boot-code-only reader for embedders; shares the read path.
[[nodiscard]] Result<Bytes> read_mbr(Disk& d, std::uint64_t lba, unsigned bs);

// Structured verification: one implementation reports every stage through a
// sink AND returns which stage failed, so embedders need no callback to get
// structured failure information.
enum class VerifyStage : int {
    geometry, primary_header, backup_header, disk_guid,
    primary_entries, backup_entries, boot_sector
};
inline constexpr std::size_t verify_stage_count = 7;
[[nodiscard]] string_view verify_stage_name(VerifyStage s) noexcept;
struct VerifyReport {
    bool ok{true};
    bool skipped{false};   // last stage was [skip]: nothing was compared
    VerifyStage stage{VerifyStage::geometry};   // last completed, or the failing one
    std::string detail;   // empty on a compared pass; reason on [skip]
};
using VerifySink = std::function<void(VerifyStage, bool, string_view)>;
// ---------------------------------------------------------------------------
// Read-back verification
// ---------------------------------------------------------------------------
[[nodiscard]] Result<bool> check_boot_sector(std::span<const unsigned char> s0,
                                             std::span<const unsigned char> original0,
                                             bool keepmbr, std::uint64_t disk_len);
[[nodiscard]] Result<bool> check_header(std::span<const unsigned char> h,
                                        std::uint64_t expect_this, std::uint64_t expect_other,
                                        std::uint64_t expect_entries, std::uint64_t disk_len,
                                        std::uint32_t table_len, std::uint32_t count,
                                        std::uint32_t table_crc, string_view which);
// CRC + entry validation in one place: the four call sites (primary/backup,
// disk/images) share identical rules and identical wording.
[[nodiscard]] Result<bool> check_entry_array(std::span<const unsigned char> flat,
                                             std::uint32_t count, std::uint32_t table_crc,
                                             std::uint64_t first_usable, std::uint64_t last_usable,
                                             string_view which);
// Already-read buffers: headers and sector 0 are one block each, the entry spans
// are exactly count*entry_size bytes. sector0 may be empty (image mode with -m),
// in which case the boot-sector stage has nothing to compare.
struct VerifyInput {
    std::span<const unsigned char> primary_header;
    std::span<const unsigned char> backup_header;
    std::span<const unsigned char> primary_entries;
    std::span<const unsigned char> backup_entries;
    std::span<const unsigned char> sector0;
};
// The single verification implementation: the disk reader and the image reader
// both feed it, so the stage order and the rules cannot drift apart.
[[nodiscard]] VerifyReport verify_gpt_staged(const VerifyInput& in, unsigned bs,
                                            std::uint64_t disk_len, std::uint32_t table_len,
                                            std::uint32_t count, std::uint32_t table_crc,
                                            const Guid& disk_guid, bool keepmbr,
                                            std::span<const unsigned char> original0,
                                            const VerifySink& sink = {});
// Handle-based wrapper: --verify-only audits through the Disk it already owns.
[[nodiscard]] Result<bool> verify_disk(Disk& d, unsigned bs, std::uint64_t disk_len,
                                      std::uint32_t table_len, std::uint32_t count,
                                      std::uint32_t table_crc, const Guid& disk_guid,
                                      bool keepmbr, std::span<const unsigned char> original0,
                                      const VerifySink& sink = {});
[[nodiscard]] VerifyReport verify_disk_staged(Disk& d, unsigned bs, std::uint64_t disk_len,
                                              std::uint32_t table_len, std::uint32_t count,
                                              std::uint32_t table_crc, const Guid& disk_guid,
                                              bool keepmbr, std::span<const unsigned char> original0,
                                              const VerifySink& sink = {});
[[nodiscard]] VerifyReport verify_staged(const fs::path& path, unsigned bs, std::uint64_t disk_len,
                                         std::uint32_t table_len, std::uint32_t count,
                                         std::uint32_t table_crc, const Guid& disk_guid,
                                         bool keepmbr, std::span<const unsigned char> original0,
                                         const VerifySink& sink = {});
[[nodiscard]] VerifyReport verify_images_staged(const fs::path& primary, const fs::path& secondary,
                                                unsigned bs, std::uint64_t disk_len,
                                                std::uint32_t table_len, std::uint32_t count,
                                                std::uint32_t table_crc, const Guid& disk_guid,
                                                bool keepmbr,
                                                std::span<const unsigned char> original0,
                                                const VerifySink& sink = {});
// Shared formatter: the Result<bool> wrappers below all go through it.
[[nodiscard]] Result<bool> verify_result(const VerifyReport& rep);

// Compatibility wrappers: same parameter lists as before, Result<bool> shape.
// Re-opens the medium: used after the write handle is closed and the OS rescanned.
[[nodiscard]] Result<bool> verify(const fs::path& path, unsigned bs, std::uint64_t disk_len,
                                  std::uint32_t table_len, std::uint32_t count,
                                  std::uint32_t table_crc, const Guid& disk_guid,
                                  bool keepmbr, std::span<const unsigned char> original0,
                                  const VerifySink& sink = {});
[[nodiscard]] Result<bool> verify_images(unsigned bs, std::uint64_t disk_len,
                                         std::uint32_t table_len, std::uint32_t count,
                                         std::uint32_t table_crc, const Guid& disk_guid,
                                         bool keepmbr, std::span<const unsigned char> original0,
                                         const fs::path& dir = {}, const VerifySink& sink = {});

// ---------------------------------------------------------------------------
// Command line
// ---------------------------------------------------------------------------
struct Options {
    bool write{}, keepmbr{}, deterministic{}, dryrun{}, noninteractive{}, force{};
    bool noverify{}, norescan{}, linuxguid{}, verify_only{}, help{}, version{};
    bool quiet{};
    bool progress{}, no_progress{};
    fs::path output_dir, log_file;
    std::uint32_t count{128};
    unsigned block_size{};
    std::uint64_t capacity{};
    std::string backup, disk_guid;
    fs::path drive;
    std::uint64_t given{};   // bitmask of Opt values actually seen
};
enum class Opt : int {
    write, keepmbr, deterministic, dryrun, keep_going, force, noverify, norescan,
    linuxguid, verify_only, quiet, help, version, count, block_size, capacity, backup,
    disk_guid, output_dir, log_file, progress, no_progress
};
    // Bitmask of the options actually seen on the command line (Options::given).
    [[nodiscard]] constexpr std::uint64_t opt_bit(Opt id) noexcept
    {
        return 1ULL << static_cast<int>(id);
    }
    // Single place for option conflicts and the "must not be the target" rules.
    [[nodiscard]] Result<bool> validate_options(const Options& o);
enum class Kind { flag, number, text, path };
// Kind is not decorative: it selects the placeholder the help shows, and
// the parser branches on it. One mapping serves both halves of the help line.
[[nodiscard]] constexpr string_view kind_placeholder(Kind k) noexcept
{
    switch (k) {
    case Kind::flag:   return {};
    case Kind::number: return "<n>";
    case Kind::path:   return "<path>";
    case Kind::text:   return "<value>";
    }
    return "<value>";
}
struct CliOption {
    string_view short_name, long_name;
    Kind kind;
    Opt id;
    string_view help;
    std::uint64_t lo{0}, hi{0};   // Kind::number bounds (unused otherwise)
};
inline constexpr std::array<CliOption, 23> cli_options{{
    {"-w", "--write",        Kind::flag,   Opt::write,         "write directly to the medium"},
    {"-m", "--keepmbr",      Kind::flag,   Opt::keepmbr,       "keep the MBR, no protective MBR"},
    {"-D", "--deterministic",Kind::flag,   Opt::deterministic, "derive GUIDs from the disk content"},
    {"-n", "--dry-run",      Kind::flag,   Opt::dryrun,        "validate and print the plan, write nothing"},
    {"-k", "--keep-going",   Kind::flag,   Opt::keep_going,    "non-interactive: assume yes everywhere"},
    {"",   "--force",        Kind::flag,   Opt::force,         "allow overwriting an existing backup"},
    {"",   "--no-verify",    Kind::flag,   Opt::noverify,      "skip the read-back verification"},
    {"",   "--no-rescan",    Kind::flag,   Opt::norescan,      "skip asking the OS to re-read the table"},
    {"",   "--verify-only",  Kind::flag,   Opt::verify_only,   "audit an existing GPT, write nothing"},
    {"",   "--quiet",        Kind::flag,   Opt::quiet,         "suppress warnings and notes"},
    {"",   "--output-dir",    Kind::path,   Opt::output_dir,    "directory for primary.img/secondary.img"},
    {"",   "--log-file",      Kind::path,   Opt::log_file,      "append an audit trail to <file>"},
    {"",   "--progress",      Kind::flag,   Opt::progress,      "force the progress bar on"},
    {"",   "--no-progress",   Kind::flag,   Opt::no_progress,   "force the progress bar off"},
    {"",   "--linux-guid",   Kind::flag,   Opt::linuxguid,     "use the modern Linux filesystem GUID"},
    {"-h", "--help",         Kind::flag,   Opt::help,          "display this help"},
    {"",   "--usage",        Kind::flag,   Opt::help,          "alias for --help"},
    {"",   "--version",      Kind::flag,   Opt::version,       "print the version and exit"},
    {"-c", "--count",        Kind::number, Opt::count,         "GPT entries (default 128)", 1, 16384},
    {"",   "--block-size",   Kind::number, Opt::block_size,    "logical block size, a power of two", 512, 65536},
    {"",   "--capacity",     Kind::number, Opt::capacity,      "medium length in logical blocks", 1, UINT64_MAX},
    {"-b", "--backup",       Kind::path,   Opt::backup,        "back up the original MBR to <file>"},
    {"",   "--disk-guid",    Kind::text,   Opt::disk_guid,     "use this disk GUID"},
}};
[[nodiscard]] bool parse_uint(string_view s, std::uint64_t lo, std::uint64_t hi, std::uint64_t& out);
void usage(string_view prog);
[[nodiscard]] bool is_option_name(string_view s);
[[nodiscard]] Result<Options> parse_args(int argc, char** argv);
[[nodiscard]] bool read_line(std::string& out);
[[nodiscard]] bool confirm(string_view question);
// One place that turns the --backup argument into a path: the parser, the
// option validator and the writer must all name the same file.
[[nodiscard]] fs::path backup_path(const Options& o);
// A backup or a log may only be a regular file: a device node would be replaced
// by the rename, a directory cannot hold the data at all.
[[nodiscard]] Result<bool> check_plain_destination(const fs::path& p, string_view what);
// Interactive numeric prompt shared by the block-size and capacity fallbacks;
// a non-interactive run fails with a hint instead of reading a closed stdin.
[[nodiscard]] Result<std::uint64_t> prompt_number(string_view question, std::uint64_t lo,
                                                 std::uint64_t hi, bool noninteractive,
                                                 string_view option_hint);
[[nodiscard]] bool same_target(const fs::path& a, const fs::path& b);
// Output images live in --output-dir, or the working directory when it is empty.
[[nodiscard]] fs::path output_image_path(const fs::path& dir, string_view name);
[[nodiscard]] bool is_output_image(const fs::path& p, const fs::path& dir = {});
[[nodiscard]] Result<bool> validate_backup(const Options& o);
