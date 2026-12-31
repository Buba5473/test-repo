// Unit tests for the gptgen core. ISC license (see LICENSE).
// Copyright (c) 2026, buba5473
#include "gptgen_core.hpp"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <type_traits>
#include <cstdlib>

// EXPECT() aborts without naming the failing line in CI logs; EXPECT prints
// file, line and the expression text before aborting. Always active: the
// test target is built with -UNDEBUG anyway.
#define EXPECT(expr) \
    do { if (!(expr)) { \
        std::fprintf(stderr, "EXPECT failed at %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        std::abort(); } } while (0)

namespace {
// One place that puts bytes on disk for the tests: nine copies of the
// ofstream/write/close boilerplate differed in whether they checked the
// stream state at all, and one of them deleted the file with the handle open.
void write_file(const char* path, const Bytes& data)
{
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    f.close();
    EXPECT(f);
}
}
int main()
{
    // Endianness is compile-time now: no setup call, converters are constexpr.
    static_assert(to_le<std::uint32_t>(0x12345678u) ==
(std::endian::native == std::endian::big ? 0x78563412u : 0x12345678u));
    static_assert(crc32(std::array<unsigned char, 0>{}) == 0u);
    EXPECT(crc32(std::span(reinterpret_cast<const unsigned char*>("123456789"), 9)) == 0xCBF43926u);

    std::array<unsigned char, 4> b{};
    write_le<std::uint32_t>(b, 0, 0x12345678u);
    EXPECT(b[0] == 0x78 && b[1] == 0x56 && b[2] == 0x34 && b[3] == 0x12);
    EXPECT(read_le<std::uint32_t>(b, 0) == 0x12345678u);
    std::array<unsigned char, 8> c{};
    write_be<std::uint64_t>(c, 0, 0x0123456789ABCDEFULL);
    EXPECT(c[0] == 0x01 && c[7] == 0xEF);

    // GUID round trip and strict parsing.
    const Guid gg = ms_data;
    EXPECT(guid_to_string(gg) == "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7");
    Guid back{};
    EXPECT(guid_from_string(guid_to_string(gg), back) && back == gg);
    EXPECT(!guid_from_string("not-a-guid", back));
    EXPECT(!guid_from_string("EBD0A0A2-B9E5-4433-87C0-68B6B72699C7X", back));
    EXPECT(!guid_from_string(" EBD0A0A2-B9E5-4433-87C0-68B6B72699C", back));
    EXPECT(!guid_from_string("EBD0A0A2- B9E5-4433-87C0-68B6B72699C", back));
    EXPECT(!guid_from_string("EBD0A0A2xB9E5-4433-87C0-68B6B72699C7", back));
    EXPECT(guid_from_string("ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", back) && back == gg);
    EXPECT(guid_from_string("00000000-0000-0000-0000-000000000000", back) && guid_is_null(back));
    EXPECT(guid_is_null(null_guid) && !guid_is_null(gg));

    std::uint64_t st = 42;
    const auto g = guid::random_bytes(st);
    EXPECT((g[7] & 0xF0) == 0x40 && (g[8] & 0xC0) == 0x80);
    static_assert(guid::hashed_bytes(0xDEADBEEFCAFEBABEULL) == guid::hashed_bytes(0xDEADBEEFCAFEBABEULL));
    static_assert(guid::hashed_bytes(0xDEADBEEFCAFEBABEULL) != guid::hashed_bytes(0xDEADBEEFCAFEBABFULL));

    // Geometry: 68 blocks for 512-byte sectors, 12 for 4Kn.
    EXPECT(valid_block_size(512) && valid_block_size(4096) && valid_block_size(65536));
    EXPECT(!valid_block_size(0) && !valid_block_size(513) && !valid_block_size(131072));
    EXPECT(disk_big_enough(68, 32) && !disk_big_enough(67, 32));
    EXPECT(disk_big_enough(12, 4) && !disk_big_enough(11, 4));
    EXPECT(check_geometry(68, 32, 128, 512).has_value());
    EXPECT(!check_geometry(67, 32, 128, 512).has_value());
    EXPECT(!check_geometry(0, 32, 128, 512).has_value());
    EXPECT(!check_geometry(131072, 32, 128, 513).has_value());
    EXPECT(lba_offset_ok(10, 512) && !lba_offset_ok(1ULL << 55, 512) && !lba_offset_ok(0, 0));

    // CHS and the protective MBR.
    EXPECT(chs_from_lba(1).head == 0 && chs_from_lba(1).sect == 2 && chs_from_lba(1).cyl == 0);
    EXPECT(chs_to_lba(chs_from_lba(1)) == 1);
    EXPECT(chs_to_lba(chs_from_lba(131071)) == 131071);
    EXPECT(chs_to_lba(chs_from_lba(1024ULL * 255 * 63 - 1)) == 1024ULL * 255 * 63 - 1);
    const auto sat = chs_from_lba(1ULL << 40);
    EXPECT(sat.head == 0xFF && sat.sect == 0xFF && sat.cyl == 0xFF);
    Bytes sector(512, 0);
    write_protective_mbr(sector, 131072);
    EXPECT(sector[450] == 0xEE && sector[510] == 0x55 && sector[511] == 0xAA);
    EXPECT(read_le<std::uint32_t>(sector, 446 + 8) == 1);
    EXPECT(read_le<std::uint32_t>(sector, 446 + 12) == 131071);
    write_protective_mbr(sector, 0x200000000ULL);
    EXPECT(read_le<std::uint32_t>(sector, 446 + 12) == 0xFFFFFFFFu);
    write_protective_mbr(sector, 1);
    EXPECT(read_le<std::uint32_t>(sector, 446 + 12) == 0);
    write_protective_mbr(sector, 0);
    EXPECT(read_le<std::uint32_t>(sector, 446 + 12) == 0);

    // Headers: primary and backup, CRC over the declared size.
    const auto h1 = make_header(1, 131071, 2, 131072, 32, 128, 0xDEADBEEFu, gg);
    EXPECT(read_le<std::uint64_t>(h1, 24) == 1 && read_le<std::uint64_t>(h1, 32) == 131071);
    EXPECT(read_le<std::uint64_t>(h1, 40) == 34 && read_le<std::uint64_t>(h1, 48) == 131038);
    EXPECT(check_header(h1, 1, 131071, 2, 131072, 32, 128, 0xDEADBEEFu, "t").has_value());
    const auto h2 = make_header(131071, 1, 131039, 131072, 32, 128, 0xDEADBEEFu, gg);
    EXPECT(check_header(h2, 131071, 1, 131039, 131072, 32, 128, 0xDEADBEEFu, "t").has_value());
    auto broken = h1; write_le<std::uint32_t>(broken, 16, 0);
    EXPECT(!check_header(broken, 1, 131071, 2, 131072, 32, 128, 0xDEADBEEFu, "t").has_value());
    auto noguid = h1; std::fill_n(noguid.begin() + 56, 16, 0u);
    write_le<std::uint32_t>(noguid, 16, 0);
    write_le<std::uint32_t>(noguid, 16, crc32(noguid));
    EXPECT(!check_header(noguid, 1, 131071, 2, 131072, 32, 128, 0xDEADBEEFu, "t").has_value());
    // Regression: the big-endian GUID tail must be read with read_be.
    std::array<unsigned char, 8> be{};
    write_be<std::uint64_t>(be, 0, 0x0123456789ABCDEFULL);
    EXPECT(read_be<std::uint64_t>(be, 0) == 0x0123456789ABCDEFULL);
    EXPECT(read_le<std::uint64_t>(be, 0) == 0xEFCDAB8967452301ULL);
    // Regression: HeaderSize > 92 must be CRC'd over the declared size.
    Bytes big(512, 0);
    std::copy_n(h1.begin(), header_size, big.begin());
    write_le<std::uint32_t>(big, 12, 512);
    write_le<std::uint32_t>(big, 16, 0);
    write_le<std::uint32_t>(big, 16, crc32(big));
    EXPECT(check_header(big, 1, 131071, 2, 131072, 32, 128, 0xDEADBEEFu, "t").has_value());
    big[200] = 0xFF;
    EXPECT(!check_header(big, 1, 131071, 2, 131072, 32, 128, 0xDEADBEEFu, "t").has_value());

    // Layout validation, including a non-adjacent overlap.
    std::vector<Part> pl{{0x83, false, 2048, 38912}};
    EXPECT(validate_layout(pl, 131072, 32, 128).has_value());
    pl[0].len = 0;    EXPECT(!validate_layout(pl, 131072, 32, 128).has_value());
    pl[0].len = 38912; pl[0].start = 8; EXPECT(!validate_layout(pl, 131072, 32, 128).has_value());
    pl[0].start = 2048; pl[0].len = 131072 - 2048;
    EXPECT(!validate_layout(pl, 131072, 32, 128).has_value());
    pl[0].len = 38912;
    pl.push_back(Part{0x83, false, 4096, 16});
    EXPECT(!validate_layout(pl, 131072, 32, 128).has_value());
    pl.clear();
    pl.push_back(Part{0x83, false, 2048, 100000});
    pl.push_back(Part{0x83, false, 4096, 16});
    pl.push_back(Part{0x83, false, 50000, 16});
    EXPECT(!validate_layout(pl, 131072, 32, 128).has_value());
    EXPECT(!validate_layout(std::vector<Part>{{0x83, false, 2048, 38912}}, 131072, 32, 0).has_value());

    // Entry array validation shares its rules with the read-back check.
    std::vector<Entry> gt(2);
    gt[0] = make_entry(Part{0x83, false, 2048, 2048}, gg, gg, 0, "test");
    EXPECT(validate_entries(gt, 34, 131038).has_value());
    gt[1] = make_entry(Part{0x83, false, 4095, 4097}, gg, gg, 0, "test");
    EXPECT(!validate_entries(gt, 34, 131038).has_value());
    gt[1] = Entry{};
    gt[0] = make_entry(Part{0x83, false, 2048, 2048}, gg, null_guid, 0, "test");
    EXPECT(!validate_entries(gt, 34, 131038).has_value());
    // Order-independent overlap detection.
    gt[0] = make_entry(Part{0x83, false, 50000, 16}, gg, gg, 0, "a");
    gt[1] = make_entry(Part{0x83, false, 2048, 16}, gg, gg, 0, "b");
    EXPECT(validate_entries(gt, 34, 131038).has_value());
    gt[1] = make_entry(Part{0x83, false, 50008, 16}, gg, gg, 0, "b");
    EXPECT(!validate_entries(gt, 34, 131038).has_value());
    // Names stay NUL-terminated inside 36 UTF-16 code units.
    const auto named = make_entry(Part{0x83, false, 2048, 2048}, gg, gg, 0,
                                  "0123456789012345678901234567890123456789");
    EXPECT(named[126] == 0 && named[127] == 0);

    // Type mapping: one constexpr table, real names.
    EXPECT(lookup_type(0x83, false)->type == ms_data);
    EXPECT(lookup_type(0x83, true)->type == linux_fs);
    EXPECT(lookup_type(0x27, false)->flags == (flag_required | flag_hidden | flag_no_automount));
    EXPECT(lookup_type(0xEF, false)->flags == 0);
    EXPECT(lookup_type(0x99, false) == nullptr);
    EXPECT(mbr_type_name(0x83) == "Linux filesystem");
    EXPECT(mbr_type_name(0x27) == "Windows Recovery Environment");
    EXPECT(mbr_type_name(0xA8) == "Apple UFS");
    EXPECT(mbr_type_name(0x99) == "MBR 0x99");
    EXPECT(mbr_type_name(0x0F) == "extended");
    EXPECT(flags_name(flag_legacy_boot) == "legacy-boot");

    // Deterministic GUIDs differ for different layouts and geometry.
    const Bytes sec(512, 0);
    const std::vector<Part> pa{{0x83, false, 2048, 38912}};
    const std::vector<Part> pb{{0x83, false, 8192, 38912}};
    const auto seed = [&](std::uint64_t s, const std::vector<Part>& p, unsigned bs, std::uint32_t n) {
        return hash_geometry(guid::fnv1a64(s, sec.data(), sec.size()), 131072, bs, n, p);
    };
    EXPECT(seed(guid::fnv_seed, pa, 512, 128) != seed(guid::fnv_seed, pb, 512, 128));
    EXPECT(seed(guid::fnv_seed, pa, 512, 128) != seed(guid::fnv_seed, pa, 4096, 128));
    EXPECT(seed(guid::fnv_seed, pa, 512, 128) != seed(guid::fnv_seed, pa, 512, 64));
    const auto g1 = guid::hashed_bytes128(seed(guid::fnv_seed, pa, 512, 128),
                                          seed(guid::fnv_seed2, pa, 512, 128));
    const auto g2 = guid::hashed_bytes128(seed(guid::fnv_seed, pb, 512, 128),
                                          seed(guid::fnv_seed2, pb, 512, 128));
    EXPECT(g1 != g2 && (g1[7] & 0xF0) == 0x40 && (g1[8] & 0xC0) == 0x80);
    EXPECT(hash_partition(guid::fnv_seed, pa[0], 0) != hash_partition(guid::fnv_seed, pa[0], 1));

    // Numeric parsing, including the upper boundary.
    std::uint64_t num = 0;
    EXPECT(parse_uint("512", 512, 65536, num) && num == 512);
    EXPECT(!parse_uint("0", 1, 16384, num));
    EXPECT(!parse_uint("12x", 1, 16384, num));
    EXPECT(!parse_uint("-5", 1, 16384, num));
    EXPECT(!parse_uint("512abc", 512, 65536, num));
    EXPECT(parse_uint("18446744073709551615", 1, UINT64_MAX, num) && num == UINT64_MAX);
    EXPECT(!parse_uint("18446744073709551616", 1, UINT64_MAX, num));

    // EBR semantics: all links are relative to the FIRST EBR.
    Bytes t(512, 0);
    t[510] = 0x55; t[511] = 0xAA;
    auto put_entry = [&](int i, unsigned char type, std::uint32_t start, std::uint32_t len) {
        auto e = std::span(t).subspan(mbr_table_offset + i * mbr_entry_size, mbr_entry_size);
        std::ranges::fill(e, 0u);
        e[4] = type;
        write_le<std::uint32_t>(e, 8, start);
        write_le<std::uint32_t>(e, 12, len);
    };
    for (unsigned char link : {0x05, 0x0F, 0x85}) {
        std::vector<Part> out;
        put_entry(0, 0x83, 63, 1000);
        put_entry(1, link, 20480, 20480);
        auto r = parse_tbl(t, 40960, 40960, out);
        EXPECT(r && *r == 40960 + 20480);
        EXPECT(out.size() == 1 && out[0].start == 40960 + 63 && out[0].len == 1000);
        put_entry(1, 0, 0, 0);
    }
    {   // two extended links -> hard error
        std::vector<Part> out;
        put_entry(0, 0x05, 2048, 100);
        put_entry(1, 0x0F, 4096, 100);
        EXPECT(!parse_tbl(t, 0, 0, out).has_value());
        put_entry(1, 0, 0, 0);
    }
    {   // link to LBA 0 from the MBR -> hard error
        std::vector<Part> out;
        put_entry(0, 0x0F, 0, 100);
        EXPECT(!parse_tbl(t, 0, 0, out).has_value());
    }
    {   // overflow of first_ebr + start -> hard error
        std::vector<Part> out;
        put_entry(0, 0x05, 1, 100);
        EXPECT(!parse_tbl(t, 0, UINT64_MAX, out).has_value());
    }
    {   // a self-referencing link is legal input; the caller detects the cycle
        std::vector<Part> out;
        put_entry(0, 0x05, 0, 100);
        auto r = parse_tbl(t, 2048, 2048, out);
        EXPECT(r && *r == 2048);
    }

    // CLI: one table, "--opt=value" and "--opt value".
    {
        const char* av[] = {"gptgen", "--count=33", "--block-size", "4096",
                            "--capacity=16384", "-D", "-k", "-b", "-weird.img", "disk.img"};
        auto o = parse_args(static_cast<int>(std::size(av)), const_cast<char**>(av));
        EXPECT(o && o->count == 33 && o->block_size == 4096 && o->capacity == 16384);
        EXPECT(o->deterministic && o->noninteractive && !o->write);
        EXPECT(o->backup == "-weird.img" && o->drive == "disk.img");
        const char* bad[] = {"gptgen", "--write=yes"};
        EXPECT(!parse_args(2, const_cast<char**>(bad)).has_value());
        const char* bad2[] = {"gptgen", "--count"};
        EXPECT(!parse_args(2, const_cast<char**>(bad2)).has_value());
        const char* ok2[] = {"gptgen", "--usage"};
        auto o2 = parse_args(2, const_cast<char**>(ok2));
        EXPECT(o2 && o2->help);
    }
    EXPECT(is_output_image("./primary.img") && is_output_image("secondary.img"));
    EXPECT(!is_output_image("mbr.img"));
    EXPECT(same_target("./primary.img", "primary.img"));
    EXPECT(same_target("sub/../primary.img", "primary.img"));

    // read_mbr (@api-extension): boot-code-only reader.
    {
        std::ofstream f("gptgen_unit_tmp.img", std::ios::binary);
        Bytes s0(512, 0xAB); s0[510] = 0x55; s0[511] = 0xAA;
        f.write(reinterpret_cast<const char*>(s0.data()), 512); f.close();
        Disk d("gptgen_unit_tmp.img", false);
        auto mb = read_mbr(d, 0, 512);
        EXPECT(mb && mb->size() == mbr_table_offset && (*mb)[0] == 0xAB);
        s0[510] = 0;
        d.close();   // one handle per test file on Windows
        write_file("gptgen_unit_tmp.img", s0);
        Disk d2("gptgen_unit_tmp.img", false);
        EXPECT(!read_mbr(d2, 0, 512).has_value());
        d.close();
        d2.close();   // Windows refuses to delete a file with an open handle
                std::remove("gptgen_unit_tmp.img");
    }
    // Core-only: fill_entry == make_entry, flat validator, extended containment.
    {
        Entry e{};
        const Part q{0x83, true, 2048, 4096};
        fill_entry(e, q, ms_data, ms_data, flag_legacy_boot, "x");
        EXPECT(e == make_entry(q, ms_data, ms_data, flag_legacy_boot, "x"));
        Bytes fl(2 * entry_size, 0);
        fill_entry(std::span(fl).subspan(0, entry_size), Part{0x83,false,50000,16}, gg, gg, 0, "a");
        fill_entry(std::span(fl).subspan(entry_size, entry_size), Part{0x83,false,2048,16}, gg, gg, 0, "b");
        EXPECT(validate_entries(fl, 2, 34, 131038).has_value());
        fill_entry(std::span(fl).subspan(entry_size, entry_size), Part{0x83,false,50008,16}, gg, gg, 0, "b");
        EXPECT(!validate_entries(fl, 2, 34, 131038).has_value());
        Extent c{2048, 40000};
        std::vector<Part> lp{{0x83,false,100,64},{0x83,false,2111,1000},{0x83,false,41000,100}};
        EXPECT(validate_logical(lp, 1, c).has_value());
        // lp[2] lies INSIDE c, so a rejection needs a container that ends earlier;
    // the previous constant made this assert and the one above mutually exclusive.
    EXPECT(!validate_logical(lp, 2, Extent{2048, 20000}).has_value());
        EXPECT(!validate_logical(lp, 1, Extent{}).has_value());
EXPECT(validate_logical(lp, 3, Extent{}).has_value());
        Bytes s(512, 0); s[510] = 0x55; s[511] = 0xAA;
        auto pe = std::span(s).subspan(mbr_table_offset, mbr_entry_size);
        pe[4] = 0x0F; write_le<std::uint32_t>(pe, 8, 2048); write_le<std::uint32_t>(pe, 12, 40000);
        std::vector<Part> out; Extent got{};
        EXPECT(parse_tbl(s, 0, 0, out, &got).has_value());
        EXPECT(got.start == 2048 && got.len == 40000);
    }
    // Restored coverage: constexpr byte accessors, host-order inverses,
// order-independent layout validation, EBR garbage slots, writable()/close(),
// durable backups and the --verify-only switch.
constexpr std::array<unsigned char, 4> le_bytes{0x78, 0x56, 0x34, 0x12};
static_assert(read_le<std::uint32_t>(le_bytes, 0) == 0x12345678u);
static_assert(from_le<std::uint32_t>(to_le<std::uint32_t>(0x12345678u)) == 0x12345678u);
static_assert(from_be<std::uint64_t>(to_be<std::uint64_t>(0x0123456789ABCDEFULL)) == 0x0123456789ABCDEFULL);
{
    std::vector<Part> unsorted{{0x83, false, 50000, 16}, {0x83, false, 2048, 16}};
    EXPECT(validate_layout(unsorted, 131072, 32, 128).has_value());
    unsorted[0].start = 2056;   // overlaps 2048..2063 even though it sorts last
    EXPECT(!validate_layout(unsorted, 131072, 32, 128).has_value());
}
{
    Bytes e(512, 0); e[510] = 0x55; e[511] = 0xAA;
    auto sl = std::span(e).subspan(mbr_table_offset + 2 * mbr_entry_size, mbr_entry_size);
    sl[4] = 0x83; write_le<std::uint32_t>(sl, 8, 63); write_le<std::uint32_t>(sl, 12, 100);
    std::vector<Part> out;
    EXPECT(!parse_tbl(e, 2048, 2048, out).has_value());   // EBR: slots 2/3 must be empty
    std::vector<Part> out2;
    EXPECT(parse_tbl(e, 0, 0, out2).has_value());         // MBR: four slots are legal
}
{
    Bytes s(512, 0);
    write_file("gptgen_unit_tmp.img", s);
    Disk ro("gptgen_unit_tmp.img", false);
    EXPECT(ro.ok() && !ro.writable());
    EXPECT(!ro.write(0, 512, s).has_value());             // read-only handle refuses to write
    ro.close();
    EXPECT(!ro.ok());
    std::remove("gptgen_unit_tmp.img");
}
{
    Bytes s0(512, 0xCD);
    EXPECT(write_backup("gptgen_unit_bak.img", s0).has_value());
    Disk b("gptgen_unit_bak.img", false);
    auto rb = read_blocks(b, 0, 512, 1);
    EXPECT(rb && *rb == s0);
    b.close();
    std::remove("gptgen_unit_bak.img");
}
{
    const char* av[] = {"gptgen", "--verify-only", "disk.img"};
    auto o = parse_args(static_cast<int>(std::size(av)), const_cast<char**>(av));
    EXPECT(o && o->verify_only && !o->write && o->drive == "disk.img");
}
// Streaming CRC, header CRC and entry-validation regressions.
EXPECT(crc32_update(std::span(reinterpret_cast<const unsigned char*>("123456789"), 9), ~0u) == ~0xCBF43926u);
{
    auto c = crc32_header(h1);
    EXPECT(c && *c == read_le<std::uint32_t>(h1, 16));
}
{   // EndingLBA is inclusive: start == end is ONE sector and must be accepted.
    // Only end < start is a degenerate (zero-length) entry.
    Bytes zg(entry_size, 0);
    std::ranges::copy(ms_data, zg.begin());
    std::ranges::copy(ms_data, zg.begin() + 16);
    write_le<std::uint64_t>(zg, 32, 2048);
    write_le<std::uint64_t>(zg, 40, 2048);
    EXPECT(validate_entries(zg, 1, 34, 131038).has_value());
    write_le<std::uint64_t>(zg, 40, 2047);
    EXPECT(!validate_entries(zg, 1, 34, 131038).has_value());
    EXPECT(!validate_entries(std::span(zg).subspan(0, 64), 1, 34, 131038).has_value());
}
EXPECT(parse_disk_guid("EBD0A0A2-B9E5-4433-87C0-68B6B72699C7").has_value());
EXPECT(!parse_disk_guid("00000000-0000-0000-0000-000000000000").has_value());
EXPECT(!parse_disk_guid("bogus").has_value());
EXPECT(check_geometry(131072, 9, 33, 512).has_value());        // padding case: -c 33
EXPECT(lba_offset_ok(((1ULL << 62) - 1) / 512, 512));
EXPECT(!lba_offset_ok(((1ULL << 62) - 1) / 512 + 1, 512));
{   // --disk-guid=-X through '=' is a value, not a missing argument
    const char* av[] = {"gptgen", "--disk-guid=-X", "d.img"};
    auto o = parse_args(static_cast<int>(std::size(av)), const_cast<char**>(av));
    EXPECT(o && o->disk_guid == "-X");
}
{
    const char* av[] = {"gptgen", "--quiet", "d.img"};
    auto o = parse_args(static_cast<int>(std::size(av)), const_cast<char**>(av));
    EXPECT(o && o->quiet);
}
EXPECT(!is_output_image("sub/primary.img"));      // different directory, not our output
EXPECT(is_output_image("sub/../primary.img"));    // normalises back to the CWD
{   // multi-level EBR chain: MBR -> EBR1 -> EBR2, links relative to the FIRST EBR
    Bytes m(512, 0); m[510] = 0x55; m[511] = 0xAA;
    auto me = std::span(m).subspan(mbr_table_offset, mbr_entry_size);
    me[4] = 0x0F; write_le<std::uint32_t>(me, 8, 2048); write_le<std::uint32_t>(me, 12, 40000);
    std::vector<Part> parts; Extent cont{};
    auto r1 = parse_tbl(m, 0, 0, parts, &cont);
    EXPECT(r1 && *r1 == 2048 && cont.start == 2048 && cont.len == 40000);
    Bytes e1(512, 0); e1[510] = 0x55; e1[511] = 0xAA;
    auto p1 = std::span(e1).subspan(mbr_table_offset, mbr_entry_size);
    p1[4] = 0x83; write_le<std::uint32_t>(p1, 8, 63); write_le<std::uint32_t>(p1, 12, 1000);
    auto l1 = std::span(e1).subspan(mbr_table_offset + mbr_entry_size, mbr_entry_size);
    l1[4] = 0x05; write_le<std::uint32_t>(l1, 8, 20480); write_le<std::uint32_t>(l1, 12, 100);
    auto r2 = parse_tbl(e1, 2048, 2048, parts, &cont);
    EXPECT(r2 && *r2 == 2048 + 20480);
    EXPECT(cont.len == 40000);                    // an EBR link must not shrink the container
    EXPECT(parts.back().start == 2048 + 63);
    Bytes e2(512, 0); e2[510] = 0x55; e2[511] = 0xAA;
    auto p2 = std::span(e2).subspan(mbr_table_offset, mbr_entry_size);
    p2[4] = 0x83; write_le<std::uint32_t>(p2, 8, 63); write_le<std::uint32_t>(p2, 12, 1000);
    auto r3 = parse_tbl(e2, 22528, 2048, parts);
    EXPECT(r3 && *r3 == 0 && parts.back().start == 22528 + 63);
    EXPECT(validate_logical(parts, 0, cont).has_value());
}
// Output directory, log file, progress and structured verify stages.
EXPECT(verify_stage_count == 7);
EXPECT(verify_stage_name(VerifyStage::geometry) == "geometry");
EXPECT(verify_stage_name(VerifyStage::primary_entries) == "primary entries");
EXPECT(verify_stage_name(VerifyStage::boot_sector) == "boot sector");
{   // CLI: the four new switches
    const char* av[] = {"gptgen", "--output-dir", "out", "--log-file", "run.log",
                        "--progress", "--no-progress", "d.img"};
    auto o = parse_args(static_cast<int>(std::size(av)), const_cast<char**>(av));
    EXPECT(o && o->output_dir == fs::path("out") && o->log_file == fs::path("run.log"));
    EXPECT(o->progress && o->no_progress && o->drive == "d.img");
}
EXPECT(output_image_path(fs::path(), "primary.img") == fs::path("primary.img"));
EXPECT(output_image_path(fs::path("out"), "primary.img") == fs::path("out") / "primary.img");
EXPECT(is_output_image("out/primary.img", fs::path("out")));
EXPECT(!is_output_image("primary.img", fs::path("out")));
EXPECT(is_output_image("primary.img"));            // default directory still works
{   // Progress: disabled is a no-op, enabled tracks units
    Progress off("t", 3, false);
    off.step(); off.finish();
    EXPECT(!off.active());
    Progress on("t", 100, true);
    EXPECT(on.active());
    on.add(50); on.step(); on.set(100); on.finish();
}
{   // log reaches the file even when --quiet silences stderr
    set_quiet(true);
    EXPECT(open_log("gptgen_unit_audit.log").has_value());
    log_msg("hello-log");
    warn("unit warning");
    close_log();
    set_quiet(false);
    std::ifstream in("gptgen_unit_audit.log");
    std::string line, all;
    while (std::getline(in, line)) all += line + "\n";
    in.close();
    EXPECT(all.find("hello-log") != std::string::npos);
    EXPECT(all.find("WARNING: unit warning") != std::string::npos);
    std::remove("gptgen_unit_audit.log");
}
{   // end-to-end staged verification of a 68-block disk, then a named failure
    Bytes disk(68 * 512, 0);
    Bytes flat(128 * entry_size, 0);
    const auto tc = crc32(flat);
    write_protective_mbr(std::span(disk).subspan(0, 512), 68);
    const auto hh1 = make_header(1, 67, 2, 68, 32, 128, tc, gg);
    const auto hh2 = make_header(67, 1, 68 - 33, 68, 32, 128, tc, gg);
    std::ranges::copy(hh1, disk.begin() + 512);
    std::ranges::copy(flat, disk.begin() + 2 * 512);
    std::ranges::copy(flat, disk.begin() + (68 - 33) * 512);
    std::ranges::copy(hh2, disk.begin() + 67 * 512);
    {
        write_file("gptgen_unit_verify.img", disk);
    }
    Disk d("gptgen_unit_verify.img", false);
    std::size_t stages = 0;
    auto rep = verify_disk_staged(d, 512, 68, 32, 128, tc, gg, false,
                                  std::span(disk).subspan(0, 512),
                                  [&](VerifyStage, bool ok, string_view) { if (ok) ++stages; });
    EXPECT(rep.ok && stages == verify_stage_count);
    std::size_t wrapped = 0;
    auto vr = verify_disk(d, 512, 68, 32, 128, tc, gg, false,
                          std::span(disk).subspan(0, 512),
                          [&](VerifyStage, bool ok, string_view) { if (ok) ++wrapped; });
    EXPECT(vr.has_value() && wrapped == verify_stage_count);
    EXPECT(verify_result(rep).has_value());
    d.close();
    disk[67 * 512 + 16] ^= 0xFF;      // break the backup header CRC field
    {
        write_file("gptgen_unit_verify.img", disk);
    }
    Disk d2("gptgen_unit_verify.img", false);
    auto bad = verify_disk_staged(d2, 512, 68, 32, 128, tc, gg, false,
                                  std::span(disk).subspan(0, 512));
    EXPECT(!bad.ok && bad.stage == VerifyStage::backup_header && !bad.detail.empty());
    auto as_result = verify_result(bad);
    EXPECT(!as_result.has_value());
    EXPECT(as_result.error().message.find("backup header") != std::string::npos);
    d2.close();
    std::remove("gptgen_unit_verify.img");
}
// UTF-16 names, boot-sector check and image-path verification.
{
    Entry e{};
    const std::u16string_view nm = u"EFI\u00A0SYS";
    put_name(std::span(e).subspan(56, 72), nm);
    EXPECT(read_le<std::uint16_t>(e, 56) == u'E');
    EXPECT(read_le<std::uint16_t>(e, 56 + 2 * 3) == 0x00A0);
    EXPECT(e[56 + 2 * 7] == 0 && e[56 + 2 * 7 + 1] == 0);   // NUL inside 36 units
}
{
    Bytes pm(512, 0);
    write_protective_mbr(pm, 131072);
    EXPECT(check_boot_sector(pm, pm, false, 131072).has_value());
    Bytes tampered = pm; tampered[100] = 0xFF;
    EXPECT(!check_boot_sector(tampered, pm, false, 131072).has_value());
    Bytes notpm = pm; notpm[450] = 0x83;
    EXPECT(!check_boot_sector(notpm, pm, false, 131072).has_value());
    EXPECT(check_boot_sector(pm, pm, true, 131072).has_value());
    Bytes changed = pm; changed[0] = 0xEE;
    EXPECT(!check_boot_sector(changed, pm, true, 131072).has_value());
}
{   // image path verifies end to end; a corrupted backup header names its stage
    const std::uint64_t dl = 131072; const std::uint32_t tl = 32;
    Bytes flat(128 * entry_size, 0);
    const auto tc = crc32(flat);
    const auto h1 = make_header(1, dl - 1, 2, dl, tl, 128, tc, gg);
    const auto h2 = make_header(dl - 1, 1, dl - (tl + 1), dl, tl, 128, tc, gg);
    Bytes pmbr(512, 0); write_protective_mbr(pmbr, dl);
    Bytes prim(512 + 512 + tl * 512, 0);
    std::ranges::copy(pmbr, prim.begin());
    std::ranges::copy(h1, prim.begin() + 512);
    std::ranges::copy(flat, prim.begin() + 1024);
    Bytes sec(tl * 512 + 512, 0);
    std::ranges::copy(flat, sec.begin());
    std::ranges::copy(h2, sec.begin() + tl * 512);
    { write_file("gptgen_unit_image_p.img", prim); }
    { write_file("gptgen_unit_image_s.img", sec); }
    auto rep = verify_images_staged("gptgen_unit_image_p.img", "gptgen_unit_image_s.img",
                                    512, dl, tl, 128, tc, gg, false, pmbr);
    EXPECT(rep.ok);
    sec[tl * 512 + 16] ^= 0xFF;
    { write_file("gptgen_unit_image_s.img", sec); }
    auto bad = verify_images_staged("gptgen_unit_image_p.img", "gptgen_unit_image_s.img",
                                    512, dl, tl, 128, tc, gg, false, pmbr);
    EXPECT(!bad.ok && bad.stage == VerifyStage::backup_header);
    std::remove("gptgen_unit_image_p.img");
    std::remove("gptgen_unit_image_s.img");
}
// Consolidation: option conflicts, the shared block-size policy, bounded
// reads, the revived verify_disk() wrapper and the shared target key.
{
    const char* av[] = {"gptgen", "--progress", "--no-progress", "d.img"};
    auto o = parse_args(static_cast<int>(std::size(av)), const_cast<char**>(av));
    EXPECT(o && !validate_options(*o).has_value());
}
{
    const char* av[] = {"gptgen", "--verify-only", "-b", "mbr.img", "d.img"};
    auto o = parse_args(static_cast<int>(std::size(av)), const_cast<char**>(av));
    EXPECT(o && !validate_options(*o).has_value());
}
{
    const char* av[] = {"gptgen", "--verify-only", "--capacity", "131072", "d.img"};
    auto o = parse_args(static_cast<int>(std::size(av)), const_cast<char**>(av));
    EXPECT(o && validate_options(*o).has_value());
}
{
    const char* av[] = {"gptgen", "-c", "33", "--block-size", "4096", "d.img"};
    auto o = parse_args(static_cast<int>(std::size(av)), const_cast<char**>(av));
    EXPECT(o && (o->given & opt_bit(Opt::count)) && (o->given & opt_bit(Opt::block_size)));
    EXPECT(!(o->given & opt_bit(Opt::write)));
}
EXPECT(entry_blocks_for(128, 512) == 32 && entry_blocks_for(128, 4096) == 4);
EXPECT(entry_blocks_for(33, 512) == 9 && entry_blocks_for(1, 512) == 1);
EXPECT(checked_block_size(0, 512, false).has_value());
EXPECT(*checked_block_size(0, 4096, false) == 4096);
EXPECT(!checked_block_size(4096, 512, false).has_value());   // device: must match
EXPECT(checked_block_size(4096, 512, true).has_value());     // image: may differ
EXPECT(!checked_block_size(256, 512, true).has_value());
EXPECT(!checked_block_size(0, 0, false).has_value());
EXPECT(!check_geometry(1ULL << 40, 32, max_sane_entries + 1, 512).has_value());
{
    Bytes z(512, 0);
    write_file("gptgen_unit_bound.img", z);
    Disk d("gptgen_unit_bound.img", false);
    EXPECT(!read_blocks(d, 0, 512, max_io_bytes / 512 + 1).has_value());
    d.close();
    std::remove("gptgen_unit_bound.img");
}
EXPECT(target_key("./primary.img") == target_key("primary.img"));
EXPECT(path_from_utf8("disk.img") == fs::path("disk.img"));
EXPECT(path_from_utf8("").empty());
// 1.3.8: underflow guards, inclusive EndingLBA, degenerate builders, API misuse.
EXPECT(!validate_layout(std::vector<Part>{}, 4, 32, 128).has_value());
EXPECT(!validate_entries(Bytes(64, 0), 1, 34, 131038).has_value());
{
    std::vector<Part> one{{0x83, false, 2048, 1}};
    EXPECT(validate_layout(one, 131072, 32, 128).has_value());
    Entry e{};
    fill_entry(e, one[0], gg, gg, 0, "one sector");
    EXPECT(read_le<std::uint64_t>(e, 32) == read_le<std::uint64_t>(e, 40));
    EXPECT(validate_entries(std::span<const Entry>(&e, 1), 34, 131038).has_value());
}
{
    const auto tiny = make_header(1, 0, 2, 1, 32, 128, 0, gg);
    EXPECT(read_le<std::uint64_t>(tiny, 48) == 0);
    EXPECT(!check_header(tiny, 1, 0, 2, 1, 32, 128, 0, "t").has_value());
}
{
    Bytes s(512, 0);
    write_protective_mbr(s, 1);
    EXPECT(s[450] == 0 && s[510] == 0x55 && s[511] == 0xAA);
    EXPECT(!check_boot_sector(s, s, false, 0).has_value());
}
{
    Bytes pm(512, 0);
    write_protective_mbr(pm, 131072);
    pm[451] = pm[452] = pm[453] = 0xFF;      // third-party saturated ending CHS
    EXPECT(check_boot_sector(pm, pm, false, 131072).has_value());
}
{
    Progress huge("huge", UINT64_MAX, true);
    huge.set(UINT64_MAX / 2);
    huge.finish();
}
{
    const Error e{"boom", std::errc::invalid_argument};
    const std::exception& base = e;
    EXPECT(std::string(base.what()) == "boom" && e.message == "boom");
}
static_assert(std::is_same_v<guid::RawGuid, guid::Bytes>);
static_assert(sizeof(guid::RawGuid) == 16);
// Shared preconditions: a short caller-owned buffer is an error, never a read
// past the end. Every public record reader goes through require_bytes().
EXPECT(!require_bytes(Bytes(8, 0), 16, "tiny").has_value());
EXPECT(require_bytes(Bytes(16, 0), 16, "exact").has_value());
EXPECT(!crc32_header(Bytes(8, 0)).has_value());
EXPECT(!check_header(Bytes(8, 0), 1, 1, 2, 2, 0, 1, 0, "t").has_value());
{
    std::vector<Part> tmp;
    EXPECT(!parse_tbl(Bytes(64, 0), 0, 0, tmp).has_value());
    Bytes pm(512, 0);
    write_protective_mbr(pm, 131072);
    EXPECT(!check_boot_sector(pm, Bytes(100, 0), false, 131072).has_value());
}
// Exact percentages: no overflow, no precision lost, no premature 100%.
static_assert(percent_of(1, 3) == 33);
EXPECT(percent_of(0, 0) == 0 && percent_of(5, 0) == 0);
EXPECT(percent_of(50, 100) == 50 && percent_of(1, 3) == 33);
EXPECT(percent_of(UINT64_MAX, UINT64_MAX) == 100);
EXPECT(percent_of(UINT64_MAX - 1, UINT64_MAX) == 99);
EXPECT(percent_of(UINT64_MAX / 2, UINT64_MAX) == 49);
{
    Progress p("overflow", 10, true);
    p.add(UINT64_MAX);          // must saturate, not wrap
    p.finish();
}
// An overlap at the very top of the LBA space used to hide behind e+1 wrapping.
{
    Bytes top(2 * entry_size, 0);
    fill_entry(std::span(top).subspan(0, entry_size),
               Part{0x83, false, UINT64_MAX - 10, 11}, gg, gg, 0, "a");
    fill_entry(std::span(top).subspan(entry_size, entry_size),
               Part{0x83, false, UINT64_MAX, 1}, gg, gg, 0, "b");
    EXPECT(!validate_entries(top, 2, 34, UINT64_MAX).has_value());
}
// One protective-MBR builder for both write paths.
{
    Bytes orig(512, 0xAB); orig[510] = 0x55; orig[511] = 0xAA;
    Bytes out(512, 0);
    make_protective_sector(out, orig, 131072);
    EXPECT(out[0] == 0xAB && out[445] == 0xAB);
    EXPECT(out[446] == 0 && out[450] == 0xEE && out[510] == 0x55);
    EXPECT(check_boot_sector(out, orig, false, 131072).has_value());
}
// The ASCII name writer delegates to the UTF-16 one (Latin-1 keeps its value).
{
    Entry e{};
    put_name(std::span(e).subspan(56, 72), std::string_view("A\351Z"));
    EXPECT(read_le<std::uint16_t>(e, 56) == u'A');
    EXPECT(read_le<std::uint16_t>(e, 58) == 0xE9);
    EXPECT(read_le<std::uint16_t>(e, 60) == u'Z' && read_le<std::uint16_t>(e, 62) == 0);
}
// One backup path boundary, plain-file destinations, no prompts under -k.
{
    Options o;
    o.backup = "gptgen_unit_bak.img";
    EXPECT(backup_path(o) == path_from_utf8(o.backup));
    EXPECT(backup_path(Options{}).empty());
    EXPECT(check_plain_destination("gptgen_unit_absent.img", "backup").has_value());
    EXPECT(!check_plain_destination(".", "backup").has_value());
    EXPECT(!prompt_number("q", 1, 10, true, "--count").has_value());
    Options d;
    d.backup = ".";
    d.drive = path_from_utf8("gptgen_unit_absent.img");
    EXPECT(!validate_backup(d).has_value());
}
// A stage with nothing to compare is skipped, not reported as passed.
{
    const std::uint64_t dl = 131072; const std::uint32_t tl = 32;
    Bytes flat(128 * entry_size, 0);
    const auto tc = crc32(flat);
    const auto a1 = make_header(1, dl - 1, 2, dl, tl, 128, tc, gg);
    const auto a2 = make_header(dl - 1, 1, dl - (tl + 1ULL), dl, tl, 128, tc, gg);
    Bytes prim(512 + tl * 512, 0);
    std::ranges::copy(a1, prim.begin());
    std::ranges::copy(flat, prim.begin() + 512);
    Bytes sec(tl * 512 + 512, 0);
    std::ranges::copy(flat, sec.begin());
    std::ranges::copy(a2, sec.begin() + tl * 512);
    { write_file("gptgen_unit_image_p.img", prim); }
    { write_file("gptgen_unit_image_s.img", sec); }
    bool skipped = false;
    auto rep = verify_images_staged("gptgen_unit_image_p.img", "gptgen_unit_image_s.img",
                                    512, dl, tl, 128, tc, gg, true, {},
                                    [&](VerifyStage st, bool ok, string_view d) {
                                        if (st == VerifyStage::boot_sector && ok && !d.empty())
                                            skipped = true;
                                    });
    EXPECT(rep.ok && skipped);
    std::remove("gptgen_unit_image_p.img");
    std::remove("gptgen_unit_image_s.img");
}
#if defined(GPTGEN_WINDOWS)
{   // one UTF-8 boundary and an OS case fold, not a byte-wise tolower
    const std::string u8 = "\xD0\xB4\xD0\xB8\xD1\x81\xD0\xBA.img";
    const std::wstring w = wide_from_utf8(u8);
    EXPECT(!w.empty() && utf8_from_wide(w) == u8);
    std::wstring up = w;
    up[0] = static_cast<wchar_t>(0x0414);
    EXPECT(target_key(fs::path(up)) == target_key(fs::path(w)));
    // The NT device prefix is normalised, not stripped: a device path must
    // not collide with a plain file of the same leaf name.
    EXPECT(target_key(fs::path(L"\\\\?\\PhysicalDrive0")) ==
           target_key(fs::path(L"\\\\.\\PhysicalDrive0")));
    EXPECT(target_key(fs::path(L"\\\\.\\PhysicalDrive0")) !=
           target_key(fs::path(L"physicaldrive0")));
    // Verbatim drive spellings key identically after the raw normalisation.
    assert(target_key(fs::path(L"\\\\?\\C:\\x.img")) ==
           target_key(fs::path(L"\\\\.\\C:\\x.img")));

}
#endif
// Durable writer, zero-length extended links and log stamps.
{
    Bytes payload(512, 0x5A);
    EXPECT(write_file_durable("gptgen_unit_bak.img", payload).has_value());
    payload[0] = 0xA5;
    EXPECT(write_file_durable("gptgen_unit_bak.img", payload).has_value());
    Disk b("gptgen_unit_bak.img", false);
    auto rb = read_blocks(b, 0, 512, 1);
    EXPECT(rb && *rb == payload);      // the destination was replaced, not appended
    b.close();
    std::remove("gptgen_unit_bak.img");
}
{
    Bytes s(512, 0); s[510] = 0x55; s[511] = 0xAA;
    auto e = std::span(s).subspan(mbr_table_offset, mbr_entry_size);
    e[4] = 0x0F; write_le<std::uint32_t>(e, 8, 2048); write_le<std::uint32_t>(e, 12, 0);
    std::vector<Part> out;
    EXPECT(!parse_tbl(s, 0, 0, out).has_value());
}
{
    EXPECT(open_log("gptgen_unit_audit.log").has_value());
    log_msg("stamp-probe");
    close_log();
    std::ifstream in("gptgen_unit_audit.log");
    std::string line, all;
    while (std::getline(in, line)) all += line;
    in.close();
    EXPECT(all.find("stamp-probe") != std::string::npos);
    EXPECT(all.find("T") != std::string::npos && all.find("Z ") != std::string::npos);
    std::remove("gptgen_unit_audit.log");
}
// The layout rule and the boot signature exist exactly once.
static_assert(first_usable_lba(32) == 34 && first_usable_lba(4) == 6);
static_assert(min_medium_blocks(32) == 68 && min_medium_blocks(4) == 12);
static_assert(last_usable_lba(131072, 32) == 131038);
static_assert(backup_entries_lba(131072, 32) == 131039);
EXPECT(medium_too_small(32) == "medium too small: need at least 68 blocks");
EXPECT(disk_big_enough(min_medium_blocks(32), 32));
EXPECT(!disk_big_enough(min_medium_blocks(32) - 1, 32));
{
    Bytes s(512, 0);
    EXPECT(!has_boot_signature(s));
    EXPECT(!has_boot_signature(std::span(s).subspan(0, 100)));
    s[mbr_signature_offset] = mbr_sig0;
    s[mbr_signature_offset + 1] = mbr_sig1;
    EXPECT(has_boot_signature(s));
    EXPECT(!has_boot_signature(Bytes(8, 0)));
}
EXPECT(is_extended_type(0x05) && is_extended_type(0x0F) && is_extended_type(0x85));
EXPECT(!is_extended_type(0x83) && !is_extended_type(0xEE));
{   // the accessors agree with the header the builder actually produces
    const auto hh = make_header(1, 131071, 2, 131072, 32, 128, 0, gg);
    EXPECT(read_le<std::uint64_t>(hh, 40) == first_usable_lba(32));
    EXPECT(read_le<std::uint64_t>(hh, 48) == last_usable_lba(131072, 32));
    EXPECT(backup_entries_lba(131072, 32) == 131072 - 33);
}
{   // write_file() is the one test writer, and it closes before removal
    Bytes payload(512, 0x3C);
    payload[mbr_signature_offset] = mbr_sig0;
    payload[mbr_signature_offset + 1] = mbr_sig1;
    write_file("gptgen_unit_tmp.img", payload);
    Disk d("gptgen_unit_tmp.img", false);
    auto rb = read_blocks(d, 0, 512, 1);
    EXPECT(rb && *rb == payload && has_boot_signature(*rb));
    d.close();
    std::remove("gptgen_unit_tmp.img");
}
// A kept MBR without an independent reference is [skip], not [ok];
// the signature is still validated, and a real reference still compares.
{
    Bytes disk(68 * 512, 0);
    disk[0] = 0xFA;                              // boot code, no protective entry
    disk[mbr_signature_offset] = mbr_sig0;
    disk[mbr_signature_offset + 1] = mbr_sig1;
    Bytes flat(128 * entry_size, 0);
    const auto tc = crc32(flat);
    const auto a1 = make_header(1, 67, 2, 68, 32, 128, tc, gg);
    const auto a2 = make_header(67, 1, backup_entries_lba(68, 32), 68, 32, 128, tc, gg);
    std::ranges::copy(a1, disk.begin() + 512);
    std::ranges::copy(flat, disk.begin() + 2 * 512);
    std::ranges::copy(flat, disk.begin() + 35 * 512);
    std::ranges::copy(a2, disk.begin() + 67 * 512);
    write_file("gptgen_unit_keep.img", disk);
    bool skipped = false, compared = false;
    {
        Disk d("gptgen_unit_keep.img", false);
        auto rep = verify_disk_staged(d, 512, 68, 32, 128, tc, gg, true, {},
                                      [&](VerifyStage st, bool ok, string_view det) {
                                          if (st == VerifyStage::boot_sector && ok && !det.empty())
                                              skipped = true;
                                      });
        EXPECT(rep.ok && skipped);
    EXPECT(rep.skipped && rep.stage == VerifyStage::boot_sector && !rep.detail.empty());
        auto rep2 = verify_disk_staged(d, 512, 68, 32, 128, tc, gg, true,
                                       std::span(disk).subspan(0, 512),
                                       [&](VerifyStage st, bool ok, string_view det) {
                                           if (st == VerifyStage::boot_sector && ok && det.empty())
                                               compared = true;
                                       });
        EXPECT(rep2.ok && compared);
    EXPECT(!rep2.skipped);
        d.close();
    }
    disk[mbr_signature_offset] = 0;              // the signature check must survive the skip
    write_file("gptgen_unit_keep.img", disk);
    {
        Disk d("gptgen_unit_keep.img", false);
        auto bad = verify_disk_staged(d, 512, 68, 32, 128, tc, gg, true, {});
        EXPECT(!bad.ok && bad.stage == VerifyStage::boot_sector);
        d.close();
    }
    std::remove("gptgen_unit_keep.img");
}
// Part::end() never wraps for a zero length: the validators reject len == 0
// before calling it, and embedders get start instead of a wrapped UINT64_MAX.
{
    const Part z{0x83, false, 2048, 0};
    EXPECT(z.end() == 2048);
    const Part one{0x83, false, 2048, 1};
    EXPECT(one.end() == 2048);
}
// UEFI reserved tail: bytes 92..HeaderSize-1 must be zero even when the CRC
// covering them is correct.
{
    Bytes tail(512, 0);
    std::copy_n(h1.begin(), header_size, tail.begin());
    write_le<std::uint32_t>(tail, 12, 512);
    tail[100] = 1;
    write_le<std::uint32_t>(tail, 16, 0);
    write_le<std::uint32_t>(tail, 16, crc32(tail));
    EXPECT(!check_header(tail, 1, 131071, 2, 131072, 32, 128, 0xDEADBEEFu, "t").has_value());
}
// The protective MBR StartingCHS is the CHS form of LBA 1 (0x000200).
{
    Bytes pm(512, 0);
    write_protective_mbr(pm, 131072);
    EXPECT(check_boot_sector(pm, pm, false, 131072).has_value());
    pm[mbr_table_offset + 2] = 1;
    EXPECT(!check_boot_sector(pm, pm, false, 131072).has_value());
}
// Repeated flags warn through the same audit channel as repeated values.
{
    EXPECT(open_log("gptgen_unit_audit.log").has_value());
    const char* av[] = {"gptgen", "-k", "-k", "d.img"};
    auto o = parse_args(4, const_cast<char**>(av));
    EXPECT(o && o->noninteractive);
    close_log();
    std::ifstream in("gptgen_unit_audit.log");
    std::string line, all;
    while (std::getline(in, line)) all += line;
    in.close();
    EXPECT(all.find("given more than once") != std::string::npos);
    std::remove("gptgen_unit_audit.log");
}
// Degenerate geometry: a zero table_len cannot fit even one entry.
EXPECT(!check_geometry(1, 0, 1, 512).has_value());
EXPECT(!check_geometry(68, 32, 0, 512).has_value());
#if defined(__APPLE__)
EXPECT(target_key(fs::path("X.IMG")) == target_key(fs::path("x.img")));
#endif
std::puts("unit_tests: all assertions passed");
    return 0;
}
