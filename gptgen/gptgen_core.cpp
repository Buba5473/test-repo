// gptgen core — implementation. ISC license (see LICENSE).
#include "gptgen_core.hpp"
#include <ctime>
#include <iostream>

// ---------------------------------------------------------------------------
// Errors and output
// ---------------------------------------------------------------------------
Error err(std::string msg, std::errc c) { return Error{std::move(msg), c}; }
std::unexpected<Error> fail(std::string msg, std::errc c)
{
    return std::unexpected(err(std::move(msg), c));
}
[[noreturn]] void fatal(std::string msg, std::errc c) { throw Error{std::move(msg), c}; }
namespace {
bool g_quiet = false;
std::FILE* g_log = nullptr;
}

void set_quiet(bool q) noexcept { g_quiet = q; }
bool quiet() noexcept { return g_quiet; }

void log_msg(std::string_view msg)
{
    if (!g_log) return;
    // An audit trail without time is half an audit trail. UTC, ISO-8601.
    // std::gmtime is not reentrant; the core is documented single-threaded.
    std::array<char, 32> stamp{};
    const std::time_t now = std::time(nullptr);
    std::size_t n = 0;
    if (const std::tm* tm = std::gmtime(&now))
        n = std::strftime(stamp.data(), stamp.size(), "%Y-%m-%dT%H:%M:%SZ", tm);
    if (n) std::print(g_log, "{} ", std::string_view(stamp.data(), n));
    std::print(g_log, "{}\n", msg);
    std::fflush(g_log);
}
void close_log() noexcept
{
    if (g_log) { std::fclose(g_log); g_log = nullptr; }
}
// ---------------------------------------------------------------------------
// Path / file boundary. Everything that opens a file goes through open_file(),
// everything that turns a command-line string into a path goes through
// path_from_utf8(), so the Windows ANSI code page is never involved.
// ---------------------------------------------------------------------------
#if defined(GPTGEN_WINDOWS)
std::string utf8_from_wide(std::wstring_view w)
{
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n,
                        nullptr, nullptr);
    return s;
}
std::wstring wide_from_utf8(string_view s)
{
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
#endif
fs::path path_from_utf8(string_view s)
{
#if defined(GPTGEN_WINDOWS)
    if (s.empty()) return {};
    const std::wstring w = wide_from_utf8(s);
    // Invalid UTF-8: keep the bytes rather than dropping the argument.
    return w.empty() ? fs::path(std::string(s)) : fs::path(w);
#else
    return fs::path(std::string(s));
#endif
}

Result<std::FILE*> open_file(const fs::path& p, const char* mode)
{
#if defined(GPTGEN_WINDOWS)
    const std::wstring wmode(mode, mode + std::strlen(mode));
    std::FILE* f = ::_wfopen(p.c_str(), wmode.c_str());
#else
    std::FILE* f = std::fopen(p.string().c_str(), mode);
#endif
    if (!f) return fail(std::format("cannot open {}", p.string()));
    return f;
}

std::string target_key(const fs::path& p)
{
#if defined(GPTGEN_WINDOWS)
    // Normalise the NT namespace prefix on the RAW string, before any
    // filesystem query: absolute()/weakly_canonical() parse the verbatim
    // prefixes inconsistently (a \\?\ root can even look relative), which
    // keyed the two spellings of one device differently. Byte-identical
    // input in, byte-identical key out: the pipeline cannot disagree now.
    fs::path in = p;
    {
        const std::wstring raw = in.generic_wstring();
        constexpr std::wstring_view verbatim = L"//?/";
        if (raw.compare(0, verbatim.size(), verbatim) == 0)
            in = fs::path(std::wstring(L"\\\\.\\") + raw.substr(verbatim.size()));
    }
#else
    const fs::path& in = p;   // non-Windows: no prefix semantics to normalise
#endif
    // Absolutise FIRST: weakly_canonical() returns an absolute path for "./x.img"
    // but a relative one for "x.img", and reports no error in either case.
    std::error_code ec;
    fs::path c = fs::absolute(in, ec);
    if (ec || c.empty()) { ec.clear(); c = in; }
    std::error_code ec2;
    const auto canon = fs::weakly_canonical(c, ec2);
    if (!ec2 && !canon.empty()) c = canon;
    c = c.lexically_normal();
#if defined(GPTGEN_WINDOWS)
    // Fold with the OS, not with tolower() on bytes: the file system compares
    // UTF-16 case-insensitively, and a byte-wise fold cannot match non-ASCII
    // spellings of one file, which silently defeated the "same target" guards.
    std::wstring s = c.generic_wstring();
    // The \\?\ spelling was normalised to \\.\ at the top of this function;
    // keeping the prefix in the key is what stops a device path from
    // colliding with a plain file of the same leaf name.
    const int n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, s.data(),
                                static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr, 0);
    if (n > 0) {
        std::wstring up(static_cast<std::size_t>(n), L'\0');
        if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, s.data(),
                          static_cast<int>(s.size()), up.data(), n, nullptr, nullptr, 0) > 0)
            s.swap(up);
    }
    return utf8_from_wide(s);
#else
    #  if defined(GPTGEN_MACOS)
// APFS is case-insensitive by default: fold (ASCII) so the same-target
// guards cannot be defeated by case. Linux keeps the bytes as they are.
std::string s = c.generic_string();
for (auto& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
return s;
#  else
return c.generic_string();
#  endif
#endif
}
Result<bool> open_log(const fs::path& p)
{
    close_log();
    auto f = open_file(p, "a");
    if (!f) return fail(std::format("cannot open log file {}", p.string()));
    g_log = *f;
    log_msg("--- gptgen log opened ---");
    return true;
}
void warn(std::string_view msg)
{
    log_msg(std::format("WARNING: {}", msg));
    if (!g_quiet) std::print(stderr, "WARNING: {}\n", msg);
}
void note(std::string_view msg)
{
    log_msg(std::format("NOTE: {}", msg));
    if (!g_quiet) std::print(stderr, "NOTE: {}\n", msg);
}

Result<bool> require_bytes(std::span<const unsigned char> b, std::size_t need, string_view what)
{
    if (b.size() < need)
        return fail(std::format("{} buffer holds {} bytes, {} are required",
                                what, b.size(), need));
    return true;
}
Result<std::uint32_t> crc32_header(std::span<const unsigned char> h)
{
    if (auto r = require_bytes(h, header_size, "GPT header"); !r)
        return std::unexpected(r.error());
    const auto hdrlen = read_le<std::uint32_t>(h, 12);
    if (hdrlen < header_size || hdrlen > h.size())
        return fail("header declares an invalid size");
    constexpr std::array<unsigned char, 4> zero{};
    std::uint32_t c = ~0u;
    c = crc32_update(h.subspan(0, 16), c);
    c = crc32_update(zero, c);
    c = crc32_update(h.subspan(20, hdrlen - 20), c);
    return ~c;
}

// ---------------------------------------------------------------------------
// GUIDs
// ---------------------------------------------------------------------------
std::string guid_to_string(const Guid& g)
{
    return std::format("{:08X}-{:04X}-{:04X}-{:04X}-{:012X}",
                       read_le<std::uint32_t>(g, 0), read_le<std::uint16_t>(g, 4),
                       read_le<std::uint16_t>(g, 6),
                       static_cast<unsigned>(read_be<std::uint64_t>(g, 8) >> 48),
                       static_cast<unsigned long long>(read_be<std::uint64_t>(g, 8) & 0xFFFFFFFFFFFFULL));
}
bool guid_from_string(string_view s, Guid& out) noexcept
{
    constexpr std::size_t pos[5]{0, 9, 14, 19, 24};
    constexpr std::size_t len[5]{8, 4, 4, 4, 12};
    if (s.size() != 36) return false;
    for (int i = 1; i < 5; ++i) if (s[pos[i] - 1] != '-') return false;
    std::uint64_t v[5]{};
    for (int i = 0; i < 5; ++i)
        for (std::size_t k = 0; k < len[i]; ++k) {
            const int d = hex_digit(static_cast<unsigned char>(s[pos[i] + k]));
            if (d < 0) return false;
            v[i] = (v[i] << 4) | static_cast<std::uint64_t>(d);
        }
    out = make_guid(static_cast<std::uint32_t>(v[0]), static_cast<std::uint16_t>(v[1]),
                    static_cast<std::uint16_t>(v[2]), (v[3] << 48) | v[4]);
    return true;
}
Result<Guid> parse_disk_guid(string_view s)
{
    Guid g{};
    if (!guid_from_string(s, g))
        return fail("invalid GUID (expected XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX)",
                    std::errc::invalid_argument);
    if (guid_is_null(g))
        return fail("the all-zero GUID is not a valid disk GUID", std::errc::invalid_argument);
    return g;
}
std::string mbr_type_name(unsigned char t)
{
    if (t == 0x00) return "empty";
    if (is_extended_type(t)) return "extended";
    if (t == mbr_type_gpt) return "GPT protective";
    if (const auto* e = lookup_type(t, false)) return std::string(e->name);
    return std::format("MBR 0x{:02X}", static_cast<unsigned>(t));
}
std::string flags_name(std::uint64_t f)
{
    std::string s;
    if (f & flag_required) s += "required ";
    if (f & flag_legacy_boot) s += "legacy-boot ";
    if (f & flag_hidden) s += "hidden ";
    if (f & flag_no_automount) s += "no-automount ";
    if (s.empty()) s = "none"; else s.pop_back();
    return s;
}

// ---------------------------------------------------------------------------
// Protective MBR / GPT builders
// ---------------------------------------------------------------------------
void write_protective_mbr(std::span<unsigned char> sector, std::uint64_t disk_len)
{
if (sector.size() < mbr_min_size)
    fatal("write_protective_mbr needs a buffer of at least 512 bytes");
if (disk_len < 2) {
    // Degenerate medium: no protective entry can describe it. Emit an empty
    // table with a valid signature rather than a size-0 0xEE entry.
    std::ranges::fill(sector.subspan(mbr_table_offset, 4 * mbr_entry_size), 0u);
    sector[mbr_signature_offset] = mbr_sig0;
    sector[mbr_signature_offset + 1] = mbr_sig1;
    return;
}
    std::ranges::fill(sector.subspan(mbr_table_offset, 4 * mbr_entry_size), 0u);
    auto e = sector.subspan(mbr_table_offset, mbr_entry_size);
    const Chs b = chs_from_lba(1);
    const Chs en = chs_from_lba(disk_len ? disk_len - 1 : 0);
    const std::uint64_t size = disk_len > 1 ? disk_len - 1 : 0;
    e[1] = b.head; e[2] = b.sect; e[3] = b.cyl;
    e[4] = mbr_type_gpt;
    e[5] = en.head; e[6] = en.sect; e[7] = en.cyl;
    write_le<std::uint32_t>(e, 8, 1);
    write_le<std::uint32_t>(e, 12, static_cast<std::uint32_t>(
        size < 0xFFFFFFFFULL ? size : 0xFFFFFFFFULL));
    sector[mbr_signature_offset] = mbr_sig0;
    sector[mbr_signature_offset + 1] = mbr_sig1;
}
void make_protective_sector(std::span<unsigned char> out,
                            std::span<const unsigned char> original0,
                            std::uint64_t disk_len)
{
    if (auto r = require_bytes(out, 512, "protective MBR buffer"); !r) fatal(r.error().message);
    if (auto r = require_bytes(original0, mbr_table_offset, "the original boot code"); !r)
        fatal(r.error().message);
    std::ranges::fill(out, 0u);
    std::copy_n(original0.begin(), mbr_table_offset, out.begin());
    write_protective_mbr(out, disk_len);
}
void put_name(std::span<unsigned char> field, string_view ascii)
{
    // One implementation: the ASCII form widens to UTF-16 (Latin-1 bytes keep
    // their value) and delegates, so the 35-unit cap and the NUL rule exist once.
    std::u16string wide;
    wide.reserve(ascii.size());
    for (unsigned char c : ascii) wide.push_back(static_cast<char16_t>(c));
    put_name(field, std::u16string_view(wide));
}
void put_name(std::span<unsigned char> field, std::u16string_view name)
{
    std::ranges::fill(field, 0u);
    std::size_t i = 0;
    for (char16_t c : name) {
        if (i >= 35) break;
        write_le<std::uint16_t>(field, 2 * i, static_cast<std::uint16_t>(c));
        ++i;
    }
}
Entry make_entry(const Part& p, const Guid& type, const Guid& id, std::uint64_t flags, string_view name)
{
    Entry e{};
    fill_entry(e, p, type, id, flags, name);
    return e;
}
Header make_header(std::uint64_t this_lba, std::uint64_t other_lba, std::uint64_t first_entry,
                   std::uint64_t disk_len, std::uint32_t table_len, std::uint32_t count,
                   std::uint32_t table_crc, const Guid& disk_guid)
{
    Header h{};
    std::ranges::copy(gpt_magic, h.begin());
    std::ranges::copy(gpt_revision, h.begin() + 8);
    write_le<std::uint32_t>(h, 12, static_cast<std::uint32_t>(header_size));
    write_le<std::uint64_t>(h, 24, this_lba);
    write_le<std::uint64_t>(h, 32, other_lba);
    const std::uint64_t first_usable = first_usable_lba(table_len);
    // Precondition: check_geometry() accepted the layout. Never wrap: a zero
    // LastUsableLBA makes check_header() reject the header instead.
    const std::uint64_t last_usable = disk_len > first_usable ? disk_len - first_usable : 0;
    write_le<std::uint64_t>(h, 40, first_usable);
    write_le<std::uint64_t>(h, 48, last_usable);
    std::ranges::copy(disk_guid, h.begin() + 56);
    write_le<std::uint64_t>(h, 72, first_entry);
    write_le<std::uint32_t>(h, 80, count);
    write_le<std::uint32_t>(h, 84, static_cast<std::uint32_t>(entry_size));
    write_le<std::uint32_t>(h, 88, table_crc);
    // One CRC rule for the whole program: the builder uses the same streaming
    // function the verifier uses, so the two can never drift apart.
    if (auto c = crc32_header(h); c) write_le<std::uint32_t>(h, 16, *c);
    else fatal(c.error().message);
    return h;
}

// ---------------------------------------------------------------------------
// Validation. One sorted overlap scan serves both the MBR-side and the GPT-side
// validator, so the rule cannot drift between them.
// ---------------------------------------------------------------------------
namespace {
struct Row { std::uint64_t s{}, e{}; std::size_t i{}; };
Result<bool> scan_overlap(std::vector<Row> rows, string_view what)
{
    std::ranges::sort(rows, {}, &Row::s);
    // Inclusive bounds throughout: an exclusive end wraps for a range that ends
    // at UINT64_MAX, and a wrapped end silently hides a real overlap.
    std::uint64_t max_end = 0;
    std::size_t max_idx = 0;
    bool have = false;
    for (std::size_t k = 0; k < rows.size(); ++k) {
        if (have && rows[k].s <= max_end)
            return fail(std::format("{} {} overlaps the range covered by {} {} (corrupted table?)",
                                    what, rows[k].i + 1, what, max_idx + 1));
        if (!have || rows[k].e > max_end) { max_end = rows[k].e; max_idx = rows[k].i; have = true; }
    }
    return true;
}
} // namespace

Result<bool> check_entry_array(std::span<const unsigned char> flat, std::uint32_t count,
                                 std::uint32_t table_crc, std::uint64_t first_usable,
                                 std::uint64_t last_usable, string_view which)
{
    if (crc32(flat) != table_crc)
        return fail(std::format("{} CRC32 mismatch", which));
    return validate_entries(flat, count, first_usable, last_usable);
}


Result<bool> check_geometry(std::uint64_t disk_len, std::uint32_t table_len,
                            std::uint32_t count, unsigned bs)
{
    if (count == 0)
        return fail("the GPT entry count is zero", std::errc::invalid_argument);
    if (!valid_block_size(bs))
        return fail(std::format("block size {} is not a power of two in 512..65536", bs),
                    std::errc::invalid_argument);
    if (count > max_sane_entries)
        return fail(std::format("the on-disk GPT declares {} entries; the safety limit "
                                "for untrusted tables is {}", count, max_sane_entries));
    if (static_cast<std::uint64_t>(count) * entry_size > static_cast<std::uint64_t>(table_len) * bs)
        return fail("the entry array does not fit in the reserved blocks");
    if (!disk_big_enough(disk_len, table_len))
        return fail(medium_too_small(table_len));
    // disk_big_enough() above already guarantees a non-empty usable range
    // and non-overlapping primary/backup entry arrays.
    if (!lba_offset_ok(disk_len - 1, bs)) return fail("the medium exceeds the addressable range");
    return true;
}
Result<bool> validate_layout(std::span<const Part> p, std::uint64_t disk_len,
                             std::uint32_t table_len, std::uint32_t count)
{
    // Public API: callers may skip check_geometry(), and the subtraction below
    // would wrap LastUsableLBA around to a huge value.
    if (!disk_big_enough(disk_len, table_len))
        return fail(medium_too_small(table_len));
    const std::uint64_t first_usable = first_usable_lba(table_len);
    const std::uint64_t last_usable  = last_usable_lba(disk_len, table_len);
    if (p.size() > count)
        return fail(std::format("found {} partitions but the GPT holds only {} entries; use -c",
                                p.size(), count));
    std::vector<Row> rows;
    rows.reserve(p.size());
    for (std::size_t i = 0; i < p.size(); ++i) {
        const auto& q = p[i];
        if (q.len == 0)
            return fail(std::format("partition {} has zero length (corrupted MBR/EBR?)", i + 1));
        const std::uint64_t end = q.start + q.len;
        if (end < q.start)
            return fail(std::format("partition {} length overflows the LBA space", i + 1));
        if (q.start < first_usable || end > last_usable + 1)
            return fail(std::format(
                "partition {} (type 0x{:02X}, start {}, length {}) does not fit outside the GPT "
                "metadata: need {} free blocks before the first partition and {} after the last one",
                i + 1, static_cast<unsigned>(q.type), q.start, q.len, first_usable, table_len + 1ULL));
        rows.push_back(Row{q.start, end - 1, i});
    }
    return scan_overlap(std::move(rows), "partition");
}
Result<bool> validate_entries(std::span<const unsigned char> flat, std::uint32_t count,
                              std::uint64_t first_usable, std::uint64_t last_usable)
{
    if (flat.size() < static_cast<std::size_t>(count) * entry_size)
        return fail(std::format("entry array buffer holds {} bytes, {} entries need {}",
                                flat.size(), count, static_cast<std::size_t>(count) * entry_size));
    std::vector<Row> rows;
    rows.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto e = flat.subspan(i * entry_size, entry_size);
        Guid type{};
        std::ranges::copy(e.subspan(0, 16), type.begin());
        if (guid_is_null(type)) continue;
        Guid id{};
        std::ranges::copy(e.subspan(16, 16), id.begin());
        if (guid_is_null(id)) return fail(std::format("GPT entry {} has a NULL unique GUID", i + 1));
        const std::uint64_t s = read_le<std::uint64_t>(e, 32);
        const std::uint64_t en = read_le<std::uint64_t>(e, 40);
        // EndingLBA is inclusive: s == en describes exactly one sector, not an empty one.
        if (en < s) return fail(std::format("GPT entry {} ends before it starts", i + 1));
        if (s < first_usable || en > last_usable)
            return fail(std::format("GPT entry {} lies outside the usable LBA range", i + 1));
        rows.push_back(Row{s, en, i});
    }
    return scan_overlap(std::move(rows), "GPT entry");
}

// ---------------------------------------------------------------------------
// Deterministic seeding (values are hashed in little-endian form, so the GUIDs
// reproduce across hosts of different endianness).
// ---------------------------------------------------------------------------
std::uint64_t hash_geometry(std::uint64_t h, std::uint64_t disk_len, unsigned bs,
                            std::uint32_t count, std::span<const Part> p)
{
    const auto dl = to_le(disk_len);
    const auto b = to_le(static_cast<std::uint32_t>(bs));
    const auto c = to_le(count);
    h = guid::fnv1a64(h, &dl, sizeof dl);
    h = guid::fnv1a64(h, &b, sizeof b);
    h = guid::fnv1a64(h, &c, sizeof c);
    for (const auto& q : p) {
        const auto st = to_le(q.start);
        const auto ln = to_le(q.len);
        h = guid::fnv1a64(h, &q.type, 1);
        h = guid::fnv1a64(h, &st, sizeof st);
        h = guid::fnv1a64(h, &ln, sizeof ln);
        const unsigned char act = q.active ? 1u : 0u;
        h = guid::fnv1a64(h, &act, 1);
    }
    return h;
}
std::uint64_t hash_partition(std::uint64_t h, const Part& q, std::uint32_t idx)
{
    const auto st = to_le(q.start);
    const auto ln = to_le(q.len);
    const auto i = to_le(idx);
    h = guid::fnv1a64(h, &q.type, 1);
    h = guid::fnv1a64(h, &st, sizeof st);
    h = guid::fnv1a64(h, &ln, sizeof ln);
    h = guid::fnv1a64(h, &i, sizeof i);
    const unsigned char act = q.active ? 1u : 0u;
    h = guid::fnv1a64(h, &act, 1);
    return h;
}

// ---------------------------------------------------------------------------
// Block I/O helpers
// ---------------------------------------------------------------------------
bool is_plain_file(const fs::path& p)
{
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}
Result<Bytes> read_blocks(Disk& d, std::uint64_t lba, unsigned bs, std::size_t count)
{
    // Single choke point: no caller can turn an on-disk field into a huge
    // zero-filled allocation.
    if (bs == 0 || count > max_io_bytes / bs)
        return fail(std::format("refusing to read {} blocks of {} bytes: exceeds the {}-byte safety limit",
                                count, bs, max_io_bytes), std::errc::value_too_large);
    Bytes buf(bs * count);
    if (auto r = d.read(lba, bs, buf); !r) return std::unexpected(r.error());
    return buf;
}
Result<bool> write_file_durable(const fs::path& p, std::span<const unsigned char> data)
{
    fs::path tmp = p;
#if defined(GPTGEN_WINDOWS)
    tmp += std::format(".{}.tmp", static_cast<unsigned long>(GetCurrentProcessId()));
#else
    tmp += std::format(".{}.tmp", static_cast<long>(::getpid()));
#endif
    auto fr = open_file(tmp, "wb");
    if (!fr) return fail(std::format("cannot open temporary file {}", tmp.string()));
    std::FILE* f = *fr;
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    if (ok && std::fflush(f) != 0) ok = false;
#if defined(GPTGEN_WINDOWS)
#  if defined(GPTGEN_NATIVE_IO)
    if (ok && !FlushFileBuffers(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f))))) ok = false;
#  else
    if (ok && _commit(_fileno(f)) != 0) ok = false;
#  endif
#else
    if (ok && ::fsync(::fileno(f)) != 0) ok = false;
#endif
    if (std::fclose(f) != 0) ok = false;
    std::error_code ec;
    if (!ok) {
        fs::remove(tmp, ec);
        return fail(std::format("failed to write {}", p.string()));
    }
    // std::filesystem::rename has POSIX semantics: both libstdc++ and the MSVC
    // STL implement it with MoveFileExW(MOVEFILE_REPLACE_EXISTING), so an
    // existing destination is replaced on Windows as well.
    fs::rename(tmp, p, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return fail(std::format("cannot install {}: {}", p.string(), ec.message()));
    }
#if !defined(GPTGEN_WINDOWS)
    // The rename is atomic, but durable only once the directory entry is too.
    const fs::path dir = p.has_parent_path() ? p.parent_path() : fs::path(".");
    const int dfd = ::open(dir.string().c_str(), O_RDONLY);
    if (dfd >= 0) {
        if (::fsync(dfd) != 0)
            warn("the file was renamed but the directory entry was not flushed");
        ::close(dfd);
    }
#endif
    return true;
}
Result<bool> write_backup(const fs::path& p, std::span<const unsigned char> data)
{
    return write_file_durable(p, data);
}

bool stderr_is_tty() noexcept
{
#if defined(GPTGEN_WINDOWS)
#  if defined(GPTGEN_NATIVE_IO)
    DWORD mode = 0;
    return GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE), &mode) != 0;
#  else
    return _isatty(_fileno(stderr)) != 0;
#  endif
#else
    return ::isatty(::fileno(stderr)) != 0;
#endif
}

Progress::Progress(string_view label, std::uint64_t total, bool enabled, bool force)
    : label_(label), total_(total ? total : 1), enabled_(enabled && total > 0), force_(force)
{
    tty_ = stderr_is_tty();
    if (enabled_) log_msg(std::format("{}: 0/{}", label_, total_));
}
void Progress::render()
{
    if (!enabled_ || finished_) return;
    // One shared helper: exact, overflow-free, no precision lost to shifting.
    const int pct = static_cast<int>(percent_of(done_, total_));
    if (pct == last_pct_) return;
    last_pct_ = pct;
    if (tty_) {
        constexpr int width = 30;
        const int fill = pct * width / 100;
        std::string bar(static_cast<std::size_t>(fill), '#');
        bar.append(static_cast<std::size_t>(width - fill), '.');
        std::print(stderr, "\r{} [{}] {:3}%", label_, bar, pct);
    } else if (force_ && pct % 25 == 0) {
        std::print(stderr, "{}: {}%\n", label_, pct);
    }
    if (pct % 25 == 0) log_msg(std::format("{}: {}%", label_, pct));
}
void Progress::set(std::uint64_t done)
{
    if (!enabled_ || finished_) return;
    done_ = std::min(done, total_);
    render();
}
void Progress::add(std::uint64_t n) { set(n > total_ - done_ ? total_ : done_ + n); }
void Progress::step() { add(1); }
void Progress::finish()
{
    if (!enabled_ || finished_) return;
    set(total_);
    finished_ = true;
    if (tty_) std::print(stderr, "\n");
    else if (force_) std::print(stderr, "{}: done\n", label_);
    log_msg(std::format("{}: complete", label_));
}

// ---------------------------------------------------------------------------
// Boot records
// ---------------------------------------------------------------------------
Result<Bytes> read_boot_record(Disk& d, std::uint64_t lba, unsigned bs, string_view what)
{
    auto r = read_blocks(d, lba, bs, 1);
    if (!r) return std::unexpected(r.error());
    const auto& s = *r;
    if (bs < mbr_min_size || !has_boot_signature(s))
        return fail(std::format("missing 0x55AA boot signature in {}", what));
    return r;
}
Result<std::uint64_t> parse_tbl(std::span<const unsigned char> sector, std::uint64_t curr_lba,
                                std::uint64_t first_ebr, std::vector<Part>& out, Extent* ext)
{
    if (auto r = require_bytes(sector, 512, "MBR/EBR sector"); !r)
        return std::unexpected(r.error());
    const auto tbl = sector.subspan(mbr_table_offset, 4 * mbr_entry_size);
    std::uint64_t next = 0;
    for (int i = 0; i < 4; ++i) {
        const auto e = tbl.subspan(static_cast<std::size_t>(i) * mbr_entry_size, mbr_entry_size);
        const auto type = e[4];
        // An EBR carries one partition and one link; slots 2 and 3 must be empty.
        if (curr_lba != 0 && i >= 2 && type != 0x00)
            return fail(std::format("EBR at LBA {} has a non-empty entry {} (corrupted table?)",
                                    curr_lba, i + 1));
        const auto start = read_le<std::uint32_t>(e, 8);
        const auto len   = read_le<std::uint32_t>(e, 12);
        if (is_extended_type(type)) {
            if (next != 0)
                return fail(std::format("more than one extended entry in the table at LBA {}", curr_lba));
            if (len == 0)
                return fail(std::format("extended link at LBA {} has zero length (corrupted table?)", curr_lba));
            if (start > UINT64_MAX - first_ebr)
                return fail(std::format("extended link at LBA {} overflows the LBA space", curr_lba));
            const std::uint64_t target = first_ebr + start;
            if (target == 0)
                return fail(std::format("extended entry at LBA {} points at LBA 0 (the MBR itself)", curr_lba));
            next = target;
            if (ext && curr_lba == 0) *ext = Extent{target, len};
        } else if (type != 0x00) {
            if (curr_lba != 0 && i == 0 && (start == 0 || len == 0))
                return fail(std::format("EBR at LBA {} describes a logical partition with start {} and length {} "
                                        "(corrupted table?)", curr_lba, start, len));
            if (start > UINT64_MAX - curr_lba)
                return fail(std::format("partition at LBA {} overflows the LBA space", curr_lba));
            out.push_back(Part{type, e[0] == 0x80, curr_lba + start, len});
        }
    }
    return next;
}
Result<Bytes> read_mbr(Disk& d, std::uint64_t lba, unsigned bs)
{
    auto r = read_boot_record(d, lba, bs, "boot sector");
    if (!r) return std::unexpected(r.error());
    return Bytes(r->begin(), r->begin() + mbr_table_offset);
}

// ---------------------------------------------------------------------------
// Read-back verification
// ---------------------------------------------------------------------------
Result<bool> check_boot_sector(std::span<const unsigned char> s0,
                               std::span<const unsigned char> original0,
                               bool keepmbr, std::uint64_t disk_len)
{
    if (disk_len == 0) return fail("disk length is zero");
    if (auto r = require_bytes(s0, mbr_min_size, "sector 0"); !r) return std::unexpected(r.error());
    if (!has_boot_signature(s0))
        return fail("sector 0 has no 0x55AA boot signature");
    if (keepmbr) {
        if (!std::ranges::equal(s0, original0)) return fail("-m was requested but sector 0 changed");
        return true;
    }
    if (s0[mbr_protective_type_offset] != mbr_type_gpt)
        return fail("protective MBR is missing or invalid");
    // UEFI 2.10: StartingCHS of the protective entry is the CHS form
    // of LBA 1 (head 0, sector 2, cylinder 0).
    if (s0[mbr_table_offset + 1] != 0x00 ||
        s0[mbr_table_offset + 2] != 0x02 ||
        s0[mbr_table_offset + 3] != 0x00)
        return fail("protective MBR starting CHS is not 0x000200");
    if (auto r = require_bytes(original0, mbr_table_offset, "the original boot code"); !r)
        return std::unexpected(r.error());
    if (!std::equal(original0.begin(), original0.begin() + mbr_table_offset, s0.begin()))
        return fail("the original boot code was not preserved");
    if (disk_len - 1 < 1024ULL * 255ULL * 63ULL) {
        const Chs end_chs{s0[451], s0[452], s0[453]};
        // UEFI allows the saturated 0xFFFFFF whenever the CHS address is not
        // representable, and several third-party tools write it unconditionally.
        const bool saturated = end_chs.head == 0xFF && end_chs.sect == 0xFF && end_chs.cyl == 0xFF;
        if (!saturated && chs_to_lba(end_chs) != disk_len - 1)
            return fail("protective MBR ending CHS does not round-trip");
    }
    return true;
}
Result<bool> check_header(std::span<const unsigned char> h, std::uint64_t expect_this,
                          std::uint64_t expect_other, std::uint64_t expect_entries,
                          std::uint64_t disk_len, std::uint32_t table_len, std::uint32_t count,
                          std::uint32_t table_crc, string_view which)
{
    if (auto r = require_bytes(h, header_size, which); !r)
        return std::unexpected(r.error());
    if (disk_len < first_usable_lba(table_len))
        return fail(std::format("{} header describes a medium shorter than its own metadata", which));
    if (!std::ranges::equal(h.subspan(0, 8), gpt_magic))
        return fail(std::format("{} header has a bad signature", which));
    if (!std::ranges::equal(h.subspan(8, 4), gpt_revision))
        return fail(std::format("{} header has an unsupported revision", which));
    const auto hdrlen = read_le<std::uint32_t>(h, 12);
    if (hdrlen < header_size || hdrlen > h.size())
        return fail(std::format("{} header declares an invalid size", which));
    if (auto c = crc32_header(h); !c || *c != read_le<std::uint32_t>(h, 16))
        return fail(std::format("{} header CRC32 mismatch", which));
    if (read_le<std::uint32_t>(h, 20) != 0)
        return fail(std::format("{} header reserved field is not zero", which));
    // UEFI: bytes 92..HeaderSize-1 are reserved and must be zero; the
    // CRC covers them, but a correctly-CRC'd non-zero tail is still
    // spec-invalid.
    for (std::size_t i = header_size; i < hdrlen; ++i)
        if (h[i] != 0)
            return fail(std::format("{} header has non-zero reserved bytes beyond byte 92", which));
    Guid g{};
    std::ranges::copy(h.subspan(56, 16), g.begin());
    if (guid_is_null(g)) return fail(std::format("{} header carries a NULL disk GUID", which));
    if (read_le<std::uint64_t>(h, 40) > read_le<std::uint64_t>(h, 48))
        return fail(std::format("{} header has an empty usable range", which));
    if (read_le<std::uint64_t>(h, 24) != expect_this ||
        read_le<std::uint64_t>(h, 32) != expect_other ||
        read_le<std::uint64_t>(h, 72) != expect_entries ||
        read_le<std::uint64_t>(h, 40) != first_usable_lba(table_len) ||
        read_le<std::uint64_t>(h, 48) != last_usable_lba(disk_len, table_len) ||
        read_le<std::uint32_t>(h, 80) != count ||
        read_le<std::uint32_t>(h, 84) != entry_size ||
        read_le<std::uint32_t>(h, 88) != table_crc)
        return fail(std::format("{} header fields are inconsistent", which));
    return true;
}
string_view verify_stage_name(VerifyStage s) noexcept
{
    switch (s) {
    case VerifyStage::geometry:        return "geometry";
    case VerifyStage::primary_header:  return "primary header";
    case VerifyStage::backup_header:   return "backup header";
    case VerifyStage::disk_guid:       return "disk GUID";
    case VerifyStage::primary_entries: return "primary entries";
    case VerifyStage::backup_entries:  return "backup entries";
    case VerifyStage::boot_sector:     return "boot sector";
    }
    return "unknown stage";
}

namespace {
// One reporting path for disk and image verification: no duplicated logic.
bool stage_fail(const VerifySink& sink, VerifyReport& rep, VerifyStage st, std::string detail)
{
    rep.ok = false;
    rep.skipped = false;
    rep.stage = st;
    rep.detail = std::move(detail);
    log_msg(std::format("verify {}: FAILED - {}", verify_stage_name(st), rep.detail));
    if (sink) sink(st, false, rep.detail);
    return false;
}
bool stage_pass(const VerifySink& sink, VerifyReport& rep, VerifyStage st, const Result<bool>& r)
{
    if (!r) return stage_fail(sink, rep, st, r.error().message);
    rep.skipped = false;
    rep.stage = st;
    log_msg(std::format("verify {}: ok", verify_stage_name(st)));
    if (sink) sink(st, true, {});
    return true;
}
// A stage with nothing to compare is neither a pass nor a failure: report it
// as skipped so an audit never claims a check it did not perform.
bool stage_skip(const VerifySink& sink, VerifyReport& rep, VerifyStage st, std::string detail)
{
    rep.skipped = true;
    rep.detail = detail;
    rep.stage = st;
    log_msg(std::format("verify {}: skipped - {}", verify_stage_name(st), detail));
    if (sink) sink(st, true, detail);
    return true;
}
} // namespace

Result<bool> verify_result(const VerifyReport& rep)
{
    if (!rep.ok)
        return fail(std::format("verification failed at stage '{}': {}",
                                verify_stage_name(rep.stage), rep.detail));
    return true;
}

// ---------------------------------------------------------------------------
// One verification implementation. The two readers below only fetch blocks;
// every rule and every stage transition lives here, in the enum's order.
// ---------------------------------------------------------------------------
VerifyReport verify_gpt_staged(const VerifyInput& in, unsigned bs, std::uint64_t disk_len,
                               std::uint32_t table_len, std::uint32_t count,
                               std::uint32_t table_crc, const Guid& disk_guid,
                               bool keepmbr, std::span<const unsigned char> original0,
                               const VerifySink& sink)
{
    VerifyReport rep;
    if (!stage_pass(sink, rep, VerifyStage::geometry,
                    check_geometry(disk_len, table_len, count, bs)))
        return rep;
    if (!stage_pass(sink, rep, VerifyStage::primary_header,
                    check_header(in.primary_header, 1, disk_len - 1, 2, disk_len, table_len,
                                 count, table_crc, "primary")))
        return rep;
    if (!stage_pass(sink, rep, VerifyStage::backup_header,
                    check_header(in.backup_header, disk_len - 1, 1, backup_entries_lba(disk_len, table_len),
                                 disk_len, table_len, count, table_crc, "backup")))
        return rep;
    {
        Guid gp{}, gb{};
        std::ranges::copy(in.primary_header.subspan(56, 16), gp.begin());
        std::ranges::copy(in.backup_header.subspan(56, 16), gb.begin());
        Result<bool> gr = true;
        if (gp != disk_guid || gb != disk_guid) gr = fail("disk GUID mismatch on read-back");
        if (!stage_pass(sink, rep, VerifyStage::disk_guid, gr)) return rep;
    }
    const std::uint64_t first_usable = first_usable_lba(table_len);
    const std::uint64_t last_usable  = last_usable_lba(disk_len, table_len);
    if (!stage_pass(sink, rep, VerifyStage::primary_entries,
                    check_entry_array(in.primary_entries, count, table_crc, first_usable,
                                      last_usable, "primary entry array")))
        return rep;
    if (!stage_pass(sink, rep, VerifyStage::backup_entries,
                    check_entry_array(in.backup_entries, count, table_crc, first_usable,
                                      last_usable, "backup entry array")))
        return rep;
    // Image mode with -m writes no sector 0, and a kept MBR is its own reference
    // during --verify-only: both cases used to print a vacuous [ok].
    if (in.sector0.empty()) {
        stage_skip(sink, rep, VerifyStage::boot_sector, "image mode with -m: sector 0 was not written");
        return rep;
    }
    // No independent pre-write reference: either the caller passed none, or it
    // passed the very buffer being audited. The signature is still a real check,
    // so it is performed before the comparison is declared skipped.
    if (keepmbr && (original0.empty() ||
                    (in.sector0.data() == original0.data() &&
                     in.sector0.size() == original0.size()))) {
        if (!has_boot_signature(in.sector0)) {
            stage_fail(sink, rep, VerifyStage::boot_sector,
                       "sector 0 has no 0x55AA boot signature");
            return rep;
        }
        stage_skip(sink, rep, VerifyStage::boot_sector,
                   "kept MBR: signature checked, no independent pre-write reference");
        return rep;
    }
    if (!stage_pass(sink, rep, VerifyStage::boot_sector,
                    check_boot_sector(in.sector0, original0, keepmbr, disk_len)))
        return rep;
    return rep;
}

VerifyReport verify_disk_staged(Disk& d, unsigned bs, std::uint64_t disk_len,
                                std::uint32_t table_len, std::uint32_t count,
                                std::uint32_t table_crc, const Guid& disk_guid,
                                bool keepmbr, std::span<const unsigned char> original0,
                                const VerifySink& sink)
{
    VerifyReport rep;
    // Geometry is validated before any read, but reported once, by the shared
    // implementation below.
    if (auto g = check_geometry(disk_len, table_len, count, bs); !g) {
        stage_pass(sink, rep, VerifyStage::geometry, g);
        return rep;
    }
    const std::uint32_t eb = entry_blocks_for(count, bs);
    auto prim = read_blocks(d, 1, bs, 1);
    if (!prim) { stage_fail(sink, rep, VerifyStage::primary_header, prim.error().message); return rep; }
    auto back = read_blocks(d, disk_len - 1, bs, 1);
    if (!back) { stage_fail(sink, rep, VerifyStage::backup_header, back.error().message); return rep; }
    auto pe = read_blocks(d, 2, bs, eb);
    if (!pe) { stage_fail(sink, rep, VerifyStage::primary_entries, pe.error().message); return rep; }
    auto be = read_blocks(d, backup_entries_lba(disk_len, table_len), bs, eb);
    if (!be) { stage_fail(sink, rep, VerifyStage::backup_entries, be.error().message); return rep; }
    auto s0 = read_blocks(d, 0, bs, 1);
    if (!s0) { stage_fail(sink, rep, VerifyStage::boot_sector, s0.error().message); return rep; }
    const VerifyInput in{std::span(*prim), std::span(*back),
                         std::span(*pe).subspan(0, count * entry_size),
                         std::span(*be).subspan(0, count * entry_size),
                         std::span(*s0)};
    return verify_gpt_staged(in, bs, disk_len, table_len, count, table_crc, disk_guid,
                             keepmbr, original0, sink);
}

// Handle-based wrapper: --verify-only audits through the Disk it already owns.
Result<bool> verify_disk(Disk& d, unsigned bs, std::uint64_t disk_len, std::uint32_t table_len,
                         std::uint32_t count, std::uint32_t table_crc, const Guid& disk_guid,
                         bool keepmbr, std::span<const unsigned char> original0,
                         const VerifySink& sink)
{
    return verify_result(verify_disk_staged(d, bs, disk_len, table_len, count, table_crc,
                                            disk_guid, keepmbr, original0, sink));
}

VerifyReport verify_staged(const fs::path& path, unsigned bs, std::uint64_t disk_len,
                           std::uint32_t table_len, std::uint32_t count,
                           std::uint32_t table_crc, const Guid& disk_guid,
                           bool keepmbr, std::span<const unsigned char> original0,
                           const VerifySink& sink)
{
    Disk d(path, false);
    VerifyReport rep;
    if (!d.ok()) {
        stage_fail(sink, rep, VerifyStage::geometry,
                   std::format("cannot re-open {} for verification", d.path().string()));
        return rep;
    }
    return verify_disk_staged(d, bs, disk_len, table_len, count, table_crc, disk_guid,
                              keepmbr, original0, sink);
}

Result<bool> verify(const fs::path& path, unsigned bs, std::uint64_t disk_len,
                    std::uint32_t table_len, std::uint32_t count, std::uint32_t table_crc,
                    const Guid& disk_guid, bool keepmbr, std::span<const unsigned char> original0,
                    const VerifySink& sink)
{
    return verify_result(verify_staged(path, bs, disk_len, table_len, count, table_crc,
                                       disk_guid, keepmbr, original0, sink));
}

VerifyReport verify_images_staged(const fs::path& primary, const fs::path& secondary,
                                  unsigned bs, std::uint64_t disk_len, std::uint32_t table_len,
                                  std::uint32_t count, std::uint32_t table_crc,
                                  const Guid& disk_guid, bool keepmbr,
                                  std::span<const unsigned char> original0, const VerifySink& sink)
{
    VerifyReport rep;
    if (auto g = check_geometry(disk_len, table_len, count, bs); !g) {
        stage_pass(sink, rep, VerifyStage::geometry, g);
        return rep;
    }
    const std::uint64_t prim_blocks = table_len + 1ULL + (keepmbr ? 0ULL : 1ULL);
    const std::size_t off = keepmbr ? 0u : bs;
    Disk p(primary, false);
    if (!p.ok()) {
        stage_fail(sink, rep, VerifyStage::primary_header,
                   std::format("cannot re-open {} for verification", p.path().string()));
        return rep;
    }
    auto pr = read_blocks(p, 0, bs, prim_blocks);
    if (!pr) { stage_fail(sink, rep, VerifyStage::primary_header, pr.error().message); return rep; }
    Disk s(secondary, false);
    if (!s.ok()) {
        stage_fail(sink, rep, VerifyStage::backup_header,
                   std::format("cannot re-open {} for verification", s.path().string()));
        return rep;
    }
    auto sr = read_blocks(s, 0, bs, table_len + 1ULL);
    if (!sr) { stage_fail(sink, rep, VerifyStage::backup_header, sr.error().message); return rep; }
    std::span<const unsigned char> s0view;
    if (!keepmbr) s0view = std::span(*pr).subspan(0, bs);
    const VerifyInput in{std::span(*pr).subspan(off, bs),
                         std::span(*sr).subspan(static_cast<std::size_t>(table_len) * bs, bs),
                         std::span(*pr).subspan(off + bs, count * entry_size),
                         std::span(*sr).subspan(0, count * entry_size),
                         s0view};
    return verify_gpt_staged(in, bs, disk_len, table_len, count, table_crc, disk_guid,
                             keepmbr, original0, sink);
}

Result<bool> verify_images(unsigned bs, std::uint64_t disk_len, std::uint32_t table_len,
                           std::uint32_t count, std::uint32_t table_crc, const Guid& disk_guid,
                           bool keepmbr, std::span<const unsigned char> original0,
                           const fs::path& dir, const VerifySink& sink)
{
    return verify_result(verify_images_staged(output_image_path(dir, "primary.img"),
                                              output_image_path(dir, "secondary.img"),
                                              bs, disk_len, table_len, count, table_crc,
                                              disk_guid, keepmbr, original0, sink));
}

// ---------------------------------------------------------------------------
// Command line
// ---------------------------------------------------------------------------
bool parse_uint(string_view s, std::uint64_t lo, std::uint64_t hi, std::uint64_t& out)
{
    if (s.empty()) return false;
    std::uint64_t v{};
    const auto* first = s.data();
    const auto* last = s.data() + s.size();
    const auto r = std::from_chars(first, last, v, 10);
    if (r.ec != std::errc{} || r.ptr != last || v < lo || v > hi) return false;
    out = v;
    return true;
}
void usage(string_view prog)
{
    std::print("Usage: {} [<options>] <device_path>\n", prog);
    std::print("Options accept \"-c 128\", \"--count 128\" and \"--count=128\".\n");
    std::print("Combining short flags (\"-wm\") is not supported.\n");
    for (const auto& o : cli_options) {
        std::string left = "  ";
        const string_view ph = kind_placeholder(o.kind);
        if (!o.short_name.empty()) {
            left += o.short_name;
            if (!ph.empty()) { left += ' '; left += ph; }
            left += ", ";
        }
        left += o.long_name;
        if (!ph.empty()) { left += '='; left += ph; }
        std::string help{o.help};
        if (o.kind == Kind::number) help += std::format(" [{}..{}]", o.lo, o.hi);
        std::print("{:<38}{}\n", left, help);
    }
    std::print("\nThe backup path may never be the target itself nor primary.img/secondary.img.\n"
               "--capacity must agree with the size reported by the OS unless --force is given.\n"
               "Combining -D with --disk-guid fixes the disk GUID and derives partition GUIDs from it.\n"
               "--verify-only audits an existing GPT without writing anything.\n"
               "--output-dir moves the images; --log-file keeps an audit trail.\n"
               "--progress/--no-progress control the bar (auto on a terminal).\n");
}
bool is_option_name(string_view s)
{
    for (const auto& c : cli_options)
        if (s == c.long_name || (!c.short_name.empty() && s == c.short_name)) return true;
    return false;
}
Result<Options> parse_args(int argc, char** argv)
{
    Options o;
    bool positional = false;
// -h/--help/--usage/--version win over any other argument: "gptgen -h --oops"
// must print help, not an error. Returning (not exiting) keeps parse_args testable.
for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--") break;
    if (a == "-h" || a == "--help" || a == "--usage") {
        o.help = true; o.given |= opt_bit(Opt::help); return o;
    }
    if (a == "--version") { o.version = true; o.given |= opt_bit(Opt::version); return o; }
    // --quiet must already hold while the rest of the command line is parsed,
    // otherwise the duplicate-option warning below escapes the switch.
    if (a == "--quiet") set_quiet(true);
}
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (!positional && arg == "--") { positional = true; continue; }
        if (!positional && arg.size() > 1 && arg[0] == '-') {
            std::string name = arg, value;
            bool has_value = false;
            if (const auto eq = arg.find('='); eq != std::string::npos) {
                name = arg.substr(0, eq);
                value = arg.substr(eq + 1);
                has_value = true;
            }
            const CliOption* opt = nullptr;
            for (const auto& c : cli_options)
                if (name == c.long_name || (!c.short_name.empty() && name == c.short_name)) { opt = &c; break; }
            if (!opt) { usage(argv[0]); return fail("invalid argument: " + name, std::errc::invalid_argument); }
            if (opt->kind == Kind::flag) {
                if (has_value) return fail(std::string(opt->long_name) + " takes no value");
                if (o.given & opt_bit(opt->id))
                    warn(std::format("{} given more than once; repeated flags have no extra effect", name));
                switch (opt->id) {
                case Opt::write: o.write = true; break;
                case Opt::keepmbr: o.keepmbr = true; break;
                case Opt::deterministic: o.deterministic = true; break;
                case Opt::dryrun: o.dryrun = true; break;
                case Opt::keep_going: o.noninteractive = true; break;
                case Opt::force: o.force = true; break;
                case Opt::noverify: o.noverify = true; break;
                case Opt::norescan: o.norescan = true; break;
                case Opt::linuxguid: o.linuxguid = true; break;
                case Opt::verify_only: o.verify_only = true; break;
                case Opt::quiet: o.quiet = true; break;
                case Opt::progress: o.progress = true; break;
                case Opt::no_progress: o.no_progress = true; break;
                case Opt::help: o.help = true; break;
                case Opt::version: o.version = true; break;
                default: break;
                }
                o.given |= opt_bit(opt->id);
                continue;
            }
            if (o.given & opt_bit(opt->id))
                warn(std::format("{} given more than once; the last value wins", name));
            o.given |= opt_bit(opt->id);
            if (!has_value) {
                if (i + 1 >= argc) return fail("missing argument for " + name);
                value = argv[++i];
                if (value.size() > 1 && value[0] == '-' && is_option_name(value))
                    return fail("missing argument for " + name);
            }
            if (value.empty()) return fail("missing argument for " + name);
            // Kind::number drives one parser for every numeric option; the
            // bounds live in cli_options, not in three copies of this switch.
            if (opt->kind == Kind::number) {
                std::uint64_t v{};
                if (!parse_uint(value, opt->lo, opt->hi, v))
                    return fail(std::format("{} must be an integer in {}..{}", opt->long_name, opt->lo, opt->hi));
                switch (opt->id) {
                case Opt::count: o.count = static_cast<std::uint32_t>(v); break;
                case Opt::block_size:
                    if (!valid_block_size(static_cast<unsigned>(v)))
                        return fail("--block-size must be a power of two in 512..65536");
                    o.block_size = static_cast<unsigned>(v); break;
                case Opt::capacity: o.capacity = v; break;
                default: break;
                }
                continue;
            }
            switch (opt->id) {
            case Opt::backup: o.backup = value; break;
            case Opt::output_dir: o.output_dir = path_from_utf8(value); break;
            case Opt::log_file: o.log_file = path_from_utf8(value); break;
            case Opt::disk_guid: o.disk_guid = value; break;
            default: break;
            }
        } else {
            if (!o.drive.empty()) return fail("too many arguments (unexpected \"" + arg + "\")");
            o.drive = path_from_utf8(arg);
        }
    }
    return o;
}
bool read_line(std::string& out)
{
    if (!std::getline(std::cin, out)) return false;
    while (!out.empty() && (out.back() == '\r' || out.back() == ' ' || out.back() == '\t')) out.pop_back();
    const std::size_t b = out.find_first_not_of(" \t");
    out = (b == std::string::npos) ? "" : out.substr(b);
    return true;
}
bool confirm(string_view question)
{
    std::print("{} [Y/N] ", question);
    std::fflush(stdout);   // the prompt has no newline; make sure it is visible
    std::string answer;
    if (!read_line(answer)) { note("no input on stdin; treating the answer as 'no'"); return false; }
    for (auto& c : answer) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return answer == "y" || answer == "yes";
}
bool same_target(const fs::path& a, const fs::path& b)
{
    if (a.empty() || b.empty()) return false;
    std::error_code ec;
    if (fs::exists(a, ec) && fs::exists(b, ec) && fs::equivalent(a, b, ec)) return true;
    return target_key(a) == target_key(b);
}
fs::path output_image_path(const fs::path& dir, string_view name)
{
    const fs::path leaf{std::string(name)};
    return dir.empty() ? leaf : dir / leaf;
}
bool is_output_image(const fs::path& p, const fs::path& dir)
{
    const auto key = target_key(p);
    for (const char* n : {"primary.img", "secondary.img"})
        if (key == target_key(output_image_path(dir, n))) return true;
    return false;
}
Result<unsigned> checked_block_size(unsigned requested, unsigned reported, bool plain_file)
{
    const unsigned bs = requested ? requested : reported;
    if (!valid_block_size(bs))
        return fail("cannot determine a valid block size; pass --block-size", std::errc::invalid_argument);
    if (requested && reported) {
        // A block device is addressed in its own logical sectors: a larger
        // --block-size would put every LBA at the wrong byte offset and the
        // firmware would not find the GPT at all.
        if (!plain_file && requested != reported)
            return fail(std::format("--block-size {} does not match the {}-byte logical sector of the device; "
                                    "only regular files may use a different block size", requested, reported),
                        std::errc::invalid_argument);
        if (requested < reported || requested % reported != 0)
            return fail(std::format("--block-size {} is smaller than or not a multiple of the {}-byte logical sector",
                                    requested, reported), std::errc::invalid_argument);
    }
    return bs;
}

fs::path backup_path(const Options& o)
{
    return o.backup.empty() ? fs::path{} : path_from_utf8(o.backup);
}
Result<bool> check_plain_destination(const fs::path& p, string_view what)
{
    std::error_code ec;
    if (!fs::exists(p, ec)) return true;      // the writer creates it later
    if (fs::is_regular_file(p, ec)) return true;
    return fail(std::format("{} must be a regular file, not {}", what, p.string()));
}
Result<std::uint64_t> prompt_number(string_view question, std::uint64_t lo, std::uint64_t hi,
                                    bool noninteractive, string_view option_hint)
{
    if (noninteractive)
        return fail(std::format("{}: cannot ask in non-interactive mode; pass {}",
                                question, option_hint), std::errc::invalid_argument);
    std::print("{}\n> ", question);
    std::fflush(stdout);
    std::string tok;
    std::uint64_t v{};
    if (!read_line(tok) || !parse_uint(tok, lo, hi, v))
        return fail(std::format("invalid input for {}", question), std::errc::invalid_argument);
    return v;
}
Result<bool> validate_options(const Options& o)
{
    const auto has = [&o](Opt id) { return (o.given & opt_bit(id)) != 0; };
    const auto conflict = [](string_view a, string_view b) {
        return fail(std::format("{} cannot be combined with {}", a, b), std::errc::invalid_argument);
    };
    if (o.progress && o.no_progress) return conflict("--progress", "--no-progress");
    if (o.verify_only) {
        if (o.write) return conflict("--verify-only", "--write");
        if (o.dryrun) return conflict("--verify-only", "--dry-run");
        if (o.noverify) return conflict("--verify-only", "--no-verify");
        if (o.keepmbr) return conflict("--verify-only", "--keepmbr");
        if (o.deterministic) return conflict("--verify-only", "--deterministic");
        if (o.linuxguid) return conflict("--verify-only", "--linux-guid");
        if (has(Opt::output_dir)) return conflict("--verify-only", "--output-dir");
        if (has(Opt::backup)) return conflict("--verify-only", "--backup");
        if (has(Opt::count)) return conflict("--verify-only", "--count");
        if (has(Opt::disk_guid)) return conflict("--verify-only", "--disk-guid");
    }
    if (has(Opt::output_dir) && o.write) return conflict("--output-dir", "--write");
    if (!o.log_file.empty()) {
        if (same_target(o.log_file, o.drive)) return fail("the log file must not be the target itself");
        if (!o.backup.empty() && same_target(o.log_file, backup_path(o)))
            return fail("the log file must not be the MBR backup file");
        if (!o.write && is_output_image(o.log_file, o.output_dir))
            return fail("the log file must not be an output image");
        if (auto r = check_plain_destination(o.log_file, "the log file"); !r)
            return std::unexpected(r.error());
    }
    return true;
}
Result<bool> validate_backup(const Options& o)
{
    if (o.backup.empty()) return true;
    // Same UTF-8 boundary as the writer: an ANSI-decoded path here and a UTF-8
    // path there made every guard below compare two different files.
    const fs::path b = backup_path(o);
    if (same_target(b, o.drive)) return fail("the backup must not be the target device/image itself");
    if (!o.write && is_output_image(b, o.output_dir))
        return fail("the backup must not overwrite the output images");
    if (!o.log_file.empty() && same_target(b, o.log_file))
        return fail("the backup must not be the log file");
    if (auto r = check_plain_destination(b, "the MBR backup"); !r)
        return std::unexpected(r.error());
    std::error_code ec;
    if (fs::exists(b, ec) && !o.force)
        return fail(std::format("backup file {} already exists (use --force)", b.string()));
    return true;
}
