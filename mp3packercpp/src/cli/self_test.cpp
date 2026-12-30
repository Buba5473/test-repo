// ============================================================================
//  mp3packercpp — built-in regression self-test (implementation)
//  ---------------------------------------------------------------------------
//  Tier 0  invariant checks (always available, no external dependencies)
//  Tier 1  synthetic corpus: parse / verify / idempotency / determinism
//  Tier 2  PCM identity via core/decoder.hpp (skipped without minimp3)
//  fuzz-lite  deterministic garbage through the parser (crash-safety smoke)
//
//  License: MIT
// ============================================================================
#include "cli/self_test.hpp"
#include "cli/args.hpp"
#include "cli/self_test_corpus.hpp"

#include "core/bit_reservoir.hpp"
#include "core/crc_table.hpp"
#include "core/decoder.hpp"
#include "core/file_io.hpp"
#include "core/frame_packer.hpp"
#include "core/huffman.hpp"
#include "core/lame_header.hpp"
#include "core/optimizer.hpp"
#include "core/parse.hpp"
#include "platform/unicode_path.hpp"
#include "simd/dispatch.hpp"
#include "simd/huffman_dispatch.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <thread>

#include "core/verify_report.hpp"
#include <fstream>
#include <cstdlib>
namespace mp3packer::cli::selftest {

using namespace mp3packer::core;

// The CLI default and the engine default must not drift: a mismatch
// would produce different corpora for the same --seed.
static_assert(kDefaultSeed == args::kDefaultSelfTestSeed,
              "self-test default seed must match the CLI default");
namespace fs = std::filesystem;

namespace {
// ---------------------------------------------------------------------------
//  Crash-localisation trace — compile-time resource of the binary
// ---------------------------------------------------------------------------
//  The gate is baked in at compile time (MP3PACKER_SELFTEST_TRACE=1,
//  CMake: -DMP3PACKER_SELFTEST_TRACE=ON). There is deliberately NO
//  environment lookup: a production build pays zero runtime cost and
//  a diagnostic build cannot be silenced by a missing variable.
#if defined(MP3PACKER_SELFTEST_TRACE) && MP3PACKER_SELFTEST_TRACE
inline constexpr bool kTraceEnabled = true;
#else
inline constexpr bool kTraceEnabled = false;
#endif
void trace(const char* prefix, const char* arg) {
    if constexpr (!kTraceEnabled) {
        (void)prefix;
        (void)arg;
        return;
    }
    // fputs/fputc instead of fprintf(fmt, ...): the format string is a
    // runtime parameter, which -Wformat=2 (part of the project warning
    // set) rejects via -Wformat-nonliteral. No formatting is needed —
    // only prefix + argument + newline.
    std::fputs(prefix, stderr);
    if (arg != nullptr) std::fputs(arg, stderr);
    std::fputc(0x0A, stderr);
    std::fflush(stderr);
}


Check ok_check(std::string name) {
    return Check{std::move(name), Check::Status::Ok, {}};
}
Check fail_check(std::string name, std::string detail) {
    return Check{std::move(name), Check::Status::Failed, std::move(detail)};
}
[[maybe_unused]] Check skip_check(std::string name, std::string detail) {
    return Check{std::move(name), Check::Status::Skipped, std::move(detail)};
}

// ---------------------------------------------------------------------------
//  Tier 0.1 — Huffman tables: Kraft equality, prefix-freeness, known answers
// ---------------------------------------------------------------------------
Check check_huffman_tables()
{
    const char* kName = "Huffman tables (Kraft / prefix-free / ISO)";
    for (u8 t = 0; t < kNumHuffmanTables; ++t) {
        const auto& tbl = get_huffman_table(t);
        if (tbl.encode.empty()) continue;
        u32 max_len = 0;
        for (const auto& e : tbl.encode) {
            if (e.length > max_len) max_len = e.length;
        }
        if (max_len == 0 || max_len > 32) {
            return fail_check(kName, "bad max code length");
        }
        u64 used = 0;
        for (const auto& e : tbl.encode) {
            if (e.length) used += (1ull << (max_len - e.length));
        }
        if (used != (1ull << max_len)) {
            return fail_check(kName, "Kraft != 1.0 for table " + std::to_string(t));
        }
        std::vector<std::pair<u32, u32>> codes;
        for (const auto& e : tbl.encode) {
            if (e.length) codes.emplace_back(e.code, e.length);
        }
        std::sort(codes.begin(), codes.end(),
                  [](const auto& a, const auto& b) { return a.second < b.second; });
        for (usize i = 0; i < codes.size(); ++i) {
            for (usize j = i + 1; j < codes.size(); ++j) {
                const auto [ci, li] = codes[i];
                const auto [cj, lj] = codes[j];
                if (lj < li) continue;
                if ((cj >> (lj - li)) == ci) {
                    return fail_check(kName, "prefix collision in table "
                                             + std::to_string(t));
                }
            }
        }
    }
    // ISO known answers, independent of the generator's data source.
    const auto& t1 = get_huffman_table(1);
    if (t1.encode.size() != 4 || t1.encode[0].code != 0 || t1.encode[0].length != 1
        || t1.encode[3].code != 6 || t1.encode[3].length != 3) {
        return fail_check(kName, "table 1 does not match ISO B.7");
    }
    if (!get_huffman_table(4).encode.empty()
        || !get_huffman_table(14).encode.empty()) {
        return fail_check(kName, "tables 4 / 14 must be absent");
    }
    if (get_huffman_table(16).linbits != 1 || get_huffman_table(23).linbits != 13
        || get_huffman_table(31).linbits != 13) {
        return fail_check(kName, "linbits metadata mismatch");
    }
    const auto& a = get_huffman_table(kCount1TableA);
    const auto& b = get_huffman_table(kCount1TableB);
    if (a.encode[15].code != 0x0001 || a.encode[15].length != 6
        || a.encode[0].code != 0x0001 || a.encode[0].length != 1
        || b.encode[0].code != 0x000F || b.encode[0].length != 4) {
        return fail_check(kName, "count1 tables do not match ISO B.7");
    }
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.2 — Huffman escape parity: scalar vs batched, encode AND decode.
//
// Покрывает пересечение, которое не упражнял ни один инвариант: символ
// шириной > 32 бит (code + 2*linbits + 2 при linbits=13 -> до 47). Только
// таблицы 23/31 попадают в прямую эмиссию энкодера и в скалярный fallback
// декодера одновременно.
// ---------------------------------------------------------------------------
Check check_huffman_escape_parity()
{
    const char* kName = "Huffman escape parity (scalar vs batched)";
    // Every linbits table (16..31), not a hand-picked subset: an escape
    // bug in table 26 must not slip through.
    constexpr std::uint8_t kTables[] = {13, 15, 16, 17, 18, 19, 20, 21,
                                        22, 23, 24, 25, 26, 27, 28, 29,
                                        30, 31};

    std::uint32_t seed = 0x12345678u;
    auto next = [&]() noexcept {
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed;
    };

    for (std::uint8_t t : kTables) {
        const auto& tbl = get_huffman_table(t);
        if (tbl.encode.empty()) continue;

        const std::uint32_t ext = tbl.linbits ? ((1u << tbl.linbits) - 1u) : 0u;
        const std::uint32_t lx = static_cast<std::uint32_t>(tbl.max_x) + ext;
        const std::uint32_t ly = static_cast<std::uint32_t>(tbl.max_y) + ext;
        const auto tag = std::to_string(static_cast<unsigned>(t));

        std::vector<QuantPair> probe;
        probe.push_back(QuantPair{static_cast<std::int16_t>(tbl.max_x),
                                  static_cast<std::int16_t>(tbl.max_y)});
        probe.push_back(QuantPair{static_cast<std::int16_t>(lx),
                                  static_cast<std::int16_t>(ly)});
        probe.push_back(QuantPair{static_cast<std::int16_t>(-std::int32_t(lx)),
                                  static_cast<std::int16_t>(ly)});
        probe.push_back(QuantPair{static_cast<std::int16_t>(lx), 0});
        probe.push_back(QuantPair{0, static_cast<std::int16_t>(-std::int32_t(ly))});
        for (int i = 0; i < 59; ++i) {
            const std::uint32_t ax = next() % (lx + 1u);
            const std::uint32_t ay = next() % (ly + 1u);
            const bool sx = (next() & 1u) != 0u;
            const bool sy = (next() & 1u) != 0u;
            probe.push_back(QuantPair{
                static_cast<std::int16_t>(sx ? -std::int32_t(ax) : std::int32_t(ax)),
                static_cast<std::int16_t>(sy ? -std::int32_t(ay) : std::int32_t(ay))});
        }

        std::vector<QuantPair> pairs;
        for (const auto& p : probe) {
            if (bit_cost(tbl, p) != kImpossibleCost) pairs.push_back(p);
        }
        if (pairs.empty()) continue;

        std::vector<std::uint8_t> ba(8192, 0), bb(8192, 0);
        BitWriter wa{std::span<std::uint8_t>{ba}};
        BitWriter wb{std::span<std::uint8_t>{bb}};
        auto ea = encode_big_values(wa, t, pairs);
        // INDEPENDENT reference: encode_big_values() dispatches to the batched
        // encoder, so comparing it against encode_big_values_batched() was a
        // tautology. Pin the dispatched bytes against the scalar encoder.
        auto eb = encode_big_values_scalar_from(wb, t, pairs);
        if (!ea.has_value() || !eb.has_value())
            return fail_check(kName, "encode failed, table " + tag);
        // mp3packer-fix11: flush the tail byte.
        // BitWriter keeps the final partial byte in current_byte_ and only
        // writes it on flush()/align_to_byte(). ba/bb are zero-initialized,
        // so without this the last 1..7 bits of the stream read as ZERO:
        // memcmp() passed (both tails equally zero) and the decoder then
        // lost the LAST pair's sign bit. Production paths do flush
        // (pack_frame / encode_frame_audio_into call align_to_byte()), so
        // this was a missing flush in the invariant, not an encoder bug.
        wa.flush();
        wb.flush();
        if (*ea != *eb)
            return fail_check(kName, "bit count differs, table " + tag);
        const std::size_t nbytes = (*ea + 7u) / 8u;
        if (std::memcmp(ba.data(), bb.data(), nbytes) != 0)
            return fail_check(kName, "encoded bytes differ, table " + tag);

        std::vector<QuantPair> da(pairs.size()), db(pairs.size());
        BitReader ra{std::span<const std::uint8_t>{ba.data(), nbytes}};
        BitReader rb{std::span<const std::uint8_t>{bb.data(), nbytes}};
        auto sa = decode_big_values_scalar_into(ra, t, pairs.size(), da);
        auto sb = decode_big_values_batched(rb, t, pairs.size(), db);
        if (!sa.has_value() || !sb.has_value())
            return fail_check(kName, "decode failed, table " + tag);
        // Forensics: exact bit cursor vs expected (sum of bit_cost over the
        // preceding pairs), the raw 24-bit window, and whether the
        // INDEPENDENT scalar encoder produced the same bytes as the batched
        // one. enc_scalar_same=0 => emission side; =1 with the sign bit
        // visible in peek24 => decode-side cursor accounting.
                auto forensic = [&](std::size_t i) -> std::string {
                    std::vector<std::uint8_t> sc(8192, 0);
                    BitWriter ws{std::span<std::uint8_t>{sc}};
                    std::size_t sbits = 0;
                    bool sok = false;
                    if (auto rc = encode_big_values_scalar_from(ws, t, pairs);
                        rc.has_value()) {
                        sok = true;
                        sbits = *rc;
                        ws.flush();
                    }
                    // First differing BIT between the independent scalar encoder
                    // and the dispatched (batched) one. Equal bit counts + a diff
                    // at the sign position => emission bug; differing counts =>
                    // width-formula bug.
                    std::size_t firstbit = static_cast<std::size_t>(-1);
                    if (sok) {
                        const std::size_t nb = std::min(nbytes, ws.byte_position());
                        for (std::size_t k = 0; k < nb; ++k) {
                            const unsigned d = static_cast<unsigned>(sc[k])
                                             ^ static_cast<unsigned>(ba[k]);
                            if (d == 0) continue;
                            for (unsigned b = 0; b < 8; ++b) {
                                if ((d & (0x80u >> b)) != 0) {
                                    firstbit = k * 8u + static_cast<std::size_t>(b);
                                    break;
                                }
                            }
                            break;
                        }
                    }
                    std::size_t expect = 0;
                    for (std::size_t k = 0; k < i; ++k) expect += bit_cost(tbl, pairs[k]);
                    BitReader rf{std::span<const std::uint8_t>{ba.data(), nbytes}};
                    std::vector<QuantPair> pre(i);
                    bool cursor_ok = true;
                    if (i != 0) {
                        auto rc = decode_big_values_scalar_into(
                            rf, t, i, std::span<QuantPair>{pre});
                        cursor_ok = rc.has_value();
                    }
                    char buf[224];
                    std::snprintf(buf, sizeof buf,
                        " | cursor=%zu expect=%zu ok=%d peek24=0x%06X "
                        "enc_bits=%zu/%zu first_diff_bit=%zu",
                        cursor_ok ? rf.bit_position() : static_cast<std::size_t>(-1),
                        expect, cursor_ok ? 1 : 0,
                        static_cast<unsigned>(rf.peek(24)),
                        sok ? sbits : static_cast<std::size_t>(-1), *ea, firstbit);
                    return buf;
                };
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        if (da[i].x != pairs[i].x || da[i].y != pairs[i].y)
            return fail_check(kName, "scalar decode mismatch, table " + tag
                + " at pair " + std::to_string(i)
                + ": got (" + std::to_string(da[i].x) + ","
                + std::to_string(da[i].y) + ") want ("
                + std::to_string(pairs[i].x) + ","
                + std::to_string(pairs[i].y) + ")"
                + forensic(i));
        if (db[i].x != pairs[i].x || db[i].y != pairs[i].y)
            return fail_check(kName, "batched decode mismatch, table " + tag
                + " at pair " + std::to_string(i)
                + ": got (" + std::to_string(db[i].x) + ","
                + std::to_string(db[i].y) + ") want ("
                + std::to_string(pairs[i].x) + ","
                + std::to_string(pairs[i].y) + ")");
    }
    }
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.3 — CRC-16: table-driven vs ISO bit-by-bit reference
// ---------------------------------------------------------------------------
Check check_crc()
{
    const char* kName = "CRC-16 vs ISO reference loop";
    const u8 zero = 0;
    if (crc16_reference(0xFFFFu, &zero, 1) != 0xFD02u) {
        return fail_check(kName, "reference self-check failed");
    }
    if (crc16::update(0xFFFFu, &zero, 1) != 0xFD02u) {
        return fail_check(kName, "pinned vector CRC16(0x00) != 0xFD02");
    }
    Rng rng{0xC0FFEEu};
    std::array<u8, 128> buf{};
    for (int round = 0; round < 64; ++round) {
        for (auto& v : buf) v = static_cast<u8>(rng.next() & 0xFFu);
        const usize n = 1 + rng.below(128);
        if (crc16::update(0xFFFFu, buf.data(), n)
            != crc16_reference(0xFFFFu, buf.data(), n)) {
            return fail_check(kName, "frame CRC diverges from reference");
        }
        if (compute_music_crc(ByteView{buf.data(), n})
            != crc16_reference(0x0000u, buf.data(), n)) {
            return fail_check(kName, "MusicCRC init must be 0x0000");
        }
    }
    // Coverage: sync/version/layer/protection are NOT protected.
    const std::array<u8, 4> h1{0xFF, 0xFB, 0x90, 0x00};
    const std::array<u8, 4> h2{0xFF, 0xFA, 0x90, 0x00};
    const std::array<u8, 32> si{};
    if (crc16::frame_crc(h1.data(), si.data(), si.size())
        != crc16::frame_crc(h2.data(), si.data(), si.size())) {
        return fail_check(kName, "protection bit must not affect CRC");
    }
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.3 — bit reader / writer state machine
// ---------------------------------------------------------------------------
Check check_bit_io()
{
    const char* kName = "Bit reader / writer state machine";
    const std::array<u8, 3> buf{0xAA, 0x55, 0xAA};
    BitReader r{std::span<const u8>{buf}};
    r.skip(10);
    if (!r.ok() || r.read(6) != 0b010101u || r.bit_position() != 16) {
        return fail_check(kName, "skip across byte boundary");
    }
    BitReader p{std::span<const u8>{buf}};
    const auto peeked = p.peek32(16);
    if (p.bit_position() != 0 || peeked != 0xAA55u) {
        return fail_check(kName, "peek must not advance");
    }
    const std::array<u8, 0> empty{};
    BitReader e{std::span<const u8>{empty}};
    if (e.read(32) != 0 || e.ok()) {
        return fail_check(kName, "read(32) at EOF must fail cleanly");
    }
    BitReader s{std::span<const u8>{buf}};
    s.skip(8);
    s.skip(64);
    if (s.ok()) return fail_check(kName, "skip past end must set error");
    // Revives BitReader::clear_error(): the sticky error must be recoverable.
    s.clear_error();
    if (!s.ok()) return fail_check(kName, "clear_error must reset the flag");

    std::array<u8, 4> wbuf{};
    BitWriter w{std::span<u8>{wbuf}};
    w.write(0b1010u, 4);
    w.write(0b110011u, 6);
    w.flush();
    BitReader rr{std::span<const u8>{wbuf}};
    if (!w.ok() || rr.read(4) != 0b1010u || rr.read(6) != 0b110011u) {
        return fail_check(kName, "write/read round-trip");
    }
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.4 — scalefactor band tables
// ---------------------------------------------------------------------------
Check check_sfb()
{
    const char* kName = "Scalefactor band tables (B.8)";
    for (const auto* t : {&kSfbLong44, &kSfbLong48, &kSfbLong32}) {
        if (t->front() != 0 || t->back() != 576) {
            return fail_check(kName, "endpoints must be 0 / 576");
        }
        for (usize i = 1; i < t->size(); ++i) {
            if ((*t)[i - 1] >= (*t)[i]) {
                return fail_check(kName, "bands must be strictly increasing");
            }
        }
    }
    if (sfb_long_table(48000).data() != kSfbLong48.data()
        || sfb_long_table(32000).data() != kSfbLong32.data()
        || sfb_long_table(24000).data() != kSfbLong48.data()
        || sfb_long_table(16000).data() != kSfbLong32.data()) {
        return fail_check(kName, "rate selector mismatch");
    }
    if (kSfbLong44[16] == kSfbLong48[16]) {
        return fail_check(kName, "44.1 and 48 kHz layouts must differ");
    }
    if (sfb_long_44k().data() != kSfbLong44.data()
        || kSfbLong.data() != kSfbLong44.data()) {
        return fail_check(kName, "legacy 44.1k aliases must alias kSfbLong44");
    }
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.5 — reservoir solver invariants (covers borrow arithmetic that a
//  self-contained synthetic corpus cannot produce)
// ---------------------------------------------------------------------------
Check check_reservoir()
{
    const char* kName = "Bit reservoir invariants";
    ReservoirConfig rc;
    rc.verify_round_trip = true;
    std::vector<FrameInput> in(3);
    in[0].main_data_bits = BitCount{100};
    in[0].slot_bits      = BitCount{1200};
    in[1].main_data_bits = BitCount{500};
    in[1].slot_bits      = BitCount{1200};
    in[2].main_data_bits = BitCount{900};
    in[2].slot_bits      = BitCount{400};
    BitReservoirSolver solver{rc};
    if (!solver.can_satisfy(std::span<const FrameInput>{in})) {
        return fail_check(kName, "feasible plan rejected by pre-check");
    }
    auto out = solver.solve(std::span<const FrameInput>{in});
    if (!out.has_value()) return fail_check(kName, "solve failed");
    // Revive the generic range overload (FrameInputRange concept).
    auto ranged = solve_reservoir_range(in, rc);
    if (!ranged.has_value() || ranged->size() != out->size()) {
        return fail_check(kName, "solve_reservoir_range divergence");
    }
    // Generic preallocated-output overload (solve_reservoir_into).
    std::vector<FrameOutput> into_out(in.size());
    auto into_rc = solve_reservoir_into(in, into_out, rc);
    if (!into_rc.has_value()
        || !std::equal(into_out.begin(), into_out.end(), out->begin())) {
        return fail_check(kName, "solve_reservoir_into divergence");
    }
    const auto& o2 = (*out)[2];
    if (o2.borrowed_bits.value == 0 || (o2.borrowed_bits.value & 7u) != 0
        || o2.borrowed_bits.value > kMaxReservoirBits) {
        return fail_check(kName, "borrow must be nonzero, byte-aligned, bounded");
    }
    in[0].forces_flush = true;
    BitReservoirSolver s2{rc};
    auto o = s2.solve(std::span<const FrameInput>{in});
    if (!o.has_value() || (*o)[0].reservoir_after_bits.value != 0) {
        return fail_check(kName, "forces_flush must drain the pool");
    }
    std::vector<FrameInput> bad(1);
    bad[0].main_data_bits = BitCount{9000};
    bad[0].slot_bits      = BitCount{100};
    if (BitReservoirSolver{}.can_satisfy(std::span<const FrameInput>{bad})) {
        return fail_check(kName, "infeasible plan accepted");
    }
    // Flush policies (-r / -z / --streamable) drain the pool after every
    // frame: a plan feasible under maximal carryover can be infeasible
    // under flush. can_satisfy() must model the SAME policy as solve().
    {
        std::vector<FrameInput> fl(2);
        fl[0].main_data_bits = BitCount{100};
        fl[0].slot_bits      = BitCount{1200};
        fl[1].main_data_bits = BitCount{1600};
        fl[1].slot_bits      = BitCount{1200};
        ReservoirConfig fc;
        fc.maximize_carryover     = false;
        fc.prefer_immediate_flush = true;
        if (BitReservoirSolver{fc}.can_satisfy(
                std::span<const FrameInput>{fl})) {
            return fail_check(kName, "flush preflight must reject the borrow");
        }
        if (!BitReservoirSolver{ReservoirConfig{}}.can_satisfy(
                std::span<const FrameInput>{fl})) {
            return fail_check(kName, "maximizing preflight must accept it");
        }
    }
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.6 — threaded vs scalar prefix sums (works in Release too)
// ---------------------------------------------------------------------------
Check check_prefix_sums()
{
    const char* kName = "Prefix sums: threaded vs scalar";
    // Must be >= the effective threaded threshold
    // (kThreadedPrefixSumMinFrames = 32768, scaled per thread),
    // otherwise both solvers take the scalar path (vacuous check).
    // On a single-core host the threaded path can never fire, so the
    // comparison would silently degenerate to scalar-vs-scalar.
    // Report Skipped instead of a vacuous Ok.
    if (std::thread::hardware_concurrency() < 2) {
        return skip_check(kName, "single-core host: threaded path cannot fire");
    }
    const usize nthr = std::min<usize>(std::thread::hardware_concurrency(), 8);
    const usize n = threaded_prefix_sum_threshold(nthr ? nthr : 1);
    if (n > kMaxWindowFrames) {
        return skip_check(kName, "threshold exceeds the prefix-sum window");
    }
    std::vector<FrameInput> in(n);
    for (auto& f : in) {
        f.main_data_bits = BitCount{100};
        f.slot_bits      = BitCount{300};
    }
    ReservoirConfig a; a.use_threads = false; a.use_simd = false;
    ReservoirConfig b; b.use_threads = true;  b.use_simd = false;
    BitReservoirSolver s1{a}, s2{b};
    s1.compute_prefix_sums(in);
    s2.compute_prefix_sums(in);
    const auto pa = s1.last_prefix_sums();
    const auto pb = s2.last_prefix_sums();
    if (!s1.prefix_sums_available() || !s2.prefix_sums_available()
        || s1.last_stats().prefix_sum_failures != 0
        || s2.last_stats().prefix_sum_failures != 0) {
        return fail_check(kName, "prefix sums unavailable / failed");
    }
    if (pa.surplus.size() != n || pb.surplus.size() != n) {
        return fail_check(kName, "buffer size mismatch");
    }
    for (usize i = 0; i < n; ++i) {
        if (pa.surplus[i] != pb.surplus[i] || pa.need[i] != pb.need[i]) {
            return fail_check(kName, "divergence at index " + std::to_string(i));
        }
    }
    // Threaded + SIMD: phase 1 runs the AVX2 local scan, phase 3 a
    // vectorised saturating offset add. Pin both against the scalar walk.
    ReservoirConfig c; c.use_threads = true; c.use_simd = true;
    BitReservoirSolver s3{c};
    s3.compute_prefix_sums(in);
    const auto pc = s3.last_prefix_sums();
    if (!s3.prefix_sums_available()
        || s3.last_stats().prefix_sum_failures != 0) {
        return fail_check(kName, "threaded+SIMD prefix sums unavailable");
    }
    for (usize i = 0; i < n; ++i) {
        if (pa.surplus[i] != pc.surplus[i] || pa.need[i] != pc.need[i]) {
            return fail_check(kName,
                "threaded+SIMD divergence at " + std::to_string(i));
        }
    }
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.7 — frame geometry: independent ISO formula vs FrameHeader
// ---------------------------------------------------------------------------
Check check_geometry()
{
    const char* kName = "Frame geometry vs independent ISO formula";
    for (auto v : {MpegVersion::Mpeg1, MpegVersion::Mpeg2}) {
        for (u8 sr = 0; sr < 3; ++sr) {
            for (u8 br = 1; br <= 14; ++br) {
                for (auto m : {ChannelMode::Stereo, ChannelMode::Mono}) {
                    for (bool pad : {false, true}) {
                        FrameSpec s;
                        s.version = v; s.mode = m;
                        s.bitrate_idx = br; s.samplerate_idx = sr;
                        s.padding = pad;
                        FrameHeader h{};
                        h.version = v; h.layer = MpegLayer::Layer3;
                        MP3PACKER_WARN_CONVERSION_PUSH
                        h.bitrate_idx = mask_to<u8, 4>(br); h.samplerate_idx = mask_to<u8, 2>(sr);
                        MP3PACKER_WARN_CONVERSION_POP
                        h.mode = m; h.padding = pad;
                        if (frame_bytes_of(s) != h.frame_bytes()
                            || side_info_bytes_of(s) != h.side_info_bytes()) {
                            return fail_check(kName, "geometry divergence");
                        }
                        const auto rt = FrameHeader::from_u32(h.to_u32());
                        if (!rt.has_value() || !(*rt == h)) {
                            return fail_check(kName, "header round-trip failed");
                        }
                    }
                }
            }
        }
    }
    FrameHeader bad{};
    bad.bitrate_idx = 0;
    if (FrameHeader::from_u32(bad.to_u32()).has_value()) {
        return fail_check(kName, "free-format must be rejected");
    }
    bad.bitrate_idx = 15;
    if (FrameHeader::from_u32(bad.to_u32()).has_value()) {
        return fail_check(kName, "reserved bitrate must be rejected");
    }
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.7b — audio-critical header bits: emitter -> parser -> header word
// ---------------------------------------------------------------------------
Check check_header_bits()
{
    const char* kName = "Header bits (mode_ext / emphasis / flags) round-trip";
    for (u8 ext = 0; ext < 4; ++ext) {
        for (u8 em : {u8(0), u8(1), u8(3)}) {
            for (u8 flags = 0; flags < 8; ++flags) {
                FrameSpec s;
                s.mode       = ChannelMode::JointStereo;
                s.mode_ext   = ext;
                s.emphasis   = em;
                s.copyright  = (flags & 1u) != 0u;
                s.original   = (flags & 2u) != 0u;
                s.is_private = (flags & 4u) != 0u;
                s.seed       = 0x5150u + ext * 31u + em * 7u + flags;
                const auto bytes = make_frame(s);
                if (bytes.empty()) return fail_check(kName, "corpus frame empty");
                Mp3Parser parser{};
                auto parsed = parser.parse(ByteView{bytes});
                if (!parsed.has_value() || parsed->frames.empty()) {
                    return fail_check(kName, "parse failed");
                }
                const FrameHeader& h = parsed->frames[0].header;
                if (h.mode_ext != ext
                    || static_cast<u8>(h.emphasis) != em
                    || h.copyright  != s.copyright
                    || h.original   != s.original
                    || h.is_private != s.is_private) {
                    return fail_check(kName, "header bits lost in parse");
                }
                const auto rt = FrameHeader::from_u32(h.to_u32());
                if (!rt.has_value() || !(*rt == h)) {
                    return fail_check(kName, "header word round-trip failed");
                }
            }
        }
    }
    FrameSpec bad;
    bad.emphasis = 2;   // reserved
    if (!make_frame(bad).empty()) {
        return fail_check(kName, "emitter accepted reserved emphasis");
    }
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.8 / 0.9 — SIMD cost parity
// ---------------------------------------------------------------------------
// Forward declaration: the checks below are inserted before the
// definition of parity_pairs (Tier 0.8/0.9).
std::vector<QuantPair> parity_pairs(u8 table, u32 seed);
// ---------------------------------------------------------------------------
//  Prefix sums across the 2^31 bias boundary (adds_epu32 signed-compare trick)
// ---------------------------------------------------------------------------
Check check_prefix_sums_boundary()
{
    const char* kName = "Prefix sums: cumulative crosses 2^31 (bias boundary)";
    if (std::thread::hardware_concurrency() < 2)
        return skip_check(kName, "single-core host");
    const usize n = kMaxWindowFrames;   // 262144 * 11528 ~ 3.02e9 > 2^31
    std::vector<FrameInput> in(n);
    for (auto& f : in) {
        f.main_data_bits = BitCount{0};
        f.slot_bits      = BitCount{kMaxFrameBytes * 8u};
    }
    ReservoirConfig a; a.use_threads = false; a.use_simd = false;
    ReservoirConfig b; b.use_threads = true;  b.use_simd = true;
    BitReservoirSolver s1{a}, s2{b};
    s1.compute_prefix_sums(in);
    s2.compute_prefix_sums(in);
    if (!s1.prefix_sums_available() || !s2.prefix_sums_available())
        return fail_check(kName, "prefix sums unavailable");
    const auto pa = s1.last_prefix_sums();
    const auto pb = s2.last_prefix_sums();
    if (pa.surplus.back() <= 0x80000000u)
        return fail_check(kName, "dataset does not cross 2^31");
    for (usize i = 0; i < n; ++i)
        if (pa.surplus[i] != pb.surplus[i] || pa.need[i] != pb.need[i])
            return fail_check(kName, "divergence at " + std::to_string(i));
    return ok_check(kName);
}
// ---------------------------------------------------------------------------
//  Forced-Scalar override (emulates XSAVE-disabled dispatch path)
// ---------------------------------------------------------------------------
Check check_simd_override()
{
    const char* kName = "SIMD override: forced Scalar matches scalar kernel";
#ifdef NDEBUG
    return skip_check(kName, "Release: override is a no-op by contract");
#else
    const auto pairs = parity_pairs(23, 991);
    (void)simd::testing::force_isa(simd::Isa::Scalar);
    const auto got = simd::dispatch::compute_region_cost(
        pairs, get_huffman_table(23));
    simd::testing::clear_force();
    const auto ref = compute_region_cost_scalar(pairs, get_huffman_table(23));
    if (got != ref) return fail_check(kName, "forced-scalar dispatch diverged");
    return ok_check(kName);
#endif
}
std::vector<QuantPair> parity_pairs(u8 table, u32 seed)
{
    const auto& t = get_huffman_table(table);
    const u32 ext = t.linbits ? ((1u << t.linbits) - 1u) : 0u;
    Rng rng{seed};
    std::vector<QuantPair> v;
    v.reserve(96);
    for (int i = 0; i < 96; ++i) {
        const u32 ax = t.max_x + (ext ? rng.below(ext + 1) : 0u);
        const u32 ay = t.max_y + (ext ? rng.below(ext + 1) : 0u);
        v.push_back(QuantPair{static_cast<std::int16_t>(ax),
                              static_cast<std::int16_t>(ay)});
    }
    return v;
}

Check check_simd_active()
{
    const std::string name = "SIMD cost parity (active ISA: "
        + std::string(simd::isa_name(simd::detect_isa())) + ")";
    for (u8 t = 0; t < 32; ++t) {
        const auto& tbl = get_huffman_table(t);
        if (tbl.encode.empty()) continue;
        const auto pairs = parity_pairs(t, 7000u + t);
        const auto fast = simd::dispatch::compute_region_cost(pairs, tbl);
        const auto slow = compute_region_cost_scalar(pairs, tbl);
        if (fast != slow) {
            return fail_check(name, "table " + std::to_string(t));
        }
        // Batch oracle: pins the permute fast-path AND the masked tail
        // (np = 10 exercises the partial 16-lane block). Previously the
        // batch path had no oracle at all.
        const std::size_t nb = std::min<std::size_t>(
            8, simd::max_tables_per_batch(simd::detect_isa()));
        const HuffmanTable* ptrs[8] = {};
        for (std::size_t k = 0; k < nb; ++k)
            ptrs[k] = &get_huffman_table(static_cast<u8>((t + k) % 32));
        for (std::size_t np : {pairs.size(), std::size_t{10}}) {
            const auto probe = std::span<const QuantPair>{pairs.data(), np};
            std::size_t got[8] = {}, ref[8] = {};
            const auto ts = std::span<const HuffmanTable*>{ptrs, nb};
            const auto gi = simd::dispatch::compute_region_cost_batch(
                probe, ts, std::span<std::size_t>{got, nb});
            const auto wi = compute_region_cost_batch_scalar(
                probe, ts, std::span<std::size_t>{ref, nb});
            for (std::size_t k = 0; k < nb; ++k) {
                if (got[k] != ref[k]) {
                    return fail_check(name, "batch cost table "
                        + std::to_string(t) + " slot " + std::to_string(k));
                }
            }
            if (gi != wi) return fail_check(name, "batch best index");
        }
    }
    return ok_check(name);
}

Check check_simd_cross()
{
    const char* kName = "SIMD cross-ISA parity";
    // Use the raw CPU capability, independent of the testing override:
    // force_isa() is a no-op under NDEBUG, but the kernels can be called
    // directly, so this comparison also runs in Release.
    const simd::Isa cpu = simd::detect_cpu_isa();
    const auto pairs = parity_pairs(23, 4242);
    std::vector<std::pair<u8, usize>> ref;
    for (u8 t = 0; t < 32; ++t) {
        const auto& tbl = get_huffman_table(t);
        if (tbl.encode.empty()) continue;
        ref.emplace_back(t, compute_region_cost_scalar(pairs, tbl));
    }
    const auto probe = std::span<const QuantPair>{pairs.data(), 10};
    bool any = false;
#if MP3PACKER_HAS_SSE41_KERNELS
    if (cpu >= simd::Isa::Sse41) {
        any = true;
        for (const auto& [t, expect] : ref) {
            if (simd::compute_region_cost_sse41(pairs, get_huffman_table(t)) != expect)
                return fail_check(kName, "sse4.1 table " + std::to_string(t));
        }
        if (simd::compute_region_cost_sse41(probe, get_huffman_table(23))
            != compute_region_cost_scalar(probe, get_huffman_table(23)))
            return fail_check(kName, "sse4.1 partial block");
    }
#endif
#if MP3PACKER_HAS_AVX2_KERNELS
    if (cpu >= simd::Isa::Avx2) {
        any = true;
        for (const auto& [t, expect] : ref) {
            if (simd::compute_region_cost_avx2(pairs, get_huffman_table(t)) != expect)
                return fail_check(kName, "avx2 table " + std::to_string(t));
        }
        if (simd::compute_region_cost_avx2(probe, get_huffman_table(23))
            != compute_region_cost_scalar(probe, get_huffman_table(23)))
            return fail_check(kName, "avx2 partial block");
    }
#endif
#if MP3PACKER_HAS_AVX512_KERNELS
    if (cpu >= simd::Isa::Avx512) {
        any = true;
        for (const auto& [t, expect] : ref) {
            if (simd::compute_region_cost_avx512(pairs, get_huffman_table(t)) != expect)
                return fail_check(kName, "avx-512 table " + std::to_string(t));
        }
        if (simd::compute_region_cost_avx512(probe, get_huffman_table(23))
            != compute_region_cost_scalar(probe, get_huffman_table(23)))
            return fail_check(kName, "avx-512 partial block");
    }
#endif
    if (!any) return skip_check(kName, "no SIMD kernel available on this host");
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 1 — corpus definition
// ---------------------------------------------------------------------------
struct Case {
    std::string name;
    std::vector<u8> input;
    OutputMode mode{OutputMode::Preserve};
    bool abr{false};
    u32  target_kbps{0};
    bool shrink{true};
    bool streamable{false};
    bool no_padding{false};
    bool strip_crc{false};
    bool fill{false};
    PlacementPolicy placement{PlacementPolicy::Balanced};
    u32  chunk_frames{0};
    u32  min_kbps{0};
};

std::vector<FrameSpec> uniform(std::size_t n, FrameSpec base, u32 seed)
{
    std::vector<FrameSpec> v;
    v.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        base.seed = seed + static_cast<u32>(i) * 7919u;
        v.push_back(base);
    }
    return v;
}

std::vector<Case> build_cases(Depth depth, u64 seed)
{
    std::vector<Case> cases;
    const u32 s0 = static_cast<u32>(seed ? seed : 1u);
    auto add = [&](std::string name, std::vector<FrameSpec> specs) {
        Case c;
        c.name = std::move(name);
        c.input = make_stream(specs);
        cases.push_back(std::move(c));
    };

    FrameSpec base;
    base.big_values = 48; base.table = 7; base.table_b = 7;
    base.count1_quads = 8;

    add("mpeg1-stereo-128-44k-long", uniform(10, base, s0));
    { auto b = base; b.mode = ChannelMode::Mono; b.bitrate_idx = 6;
      add("mpeg1-mono-80-44k", uniform(10, b, s0 + 1)); }
    { auto b = base; b.mode = ChannelMode::JointStereo; b.samplerate_idx = 1;
      add("mpeg1-joint-128-48k", uniform(10, b, s0 + 2)); }
    { auto b = base; b.samplerate_idx = 2; b.bitrate_idx = 14;
      add("mpeg1-stereo-320-32k", uniform(8, b, s0 + 3)); }
    { auto b = base; b.has_crc = true;
      add("mpeg1-crc-on", uniform(10, b, s0 + 4)); }
    { auto b = base; b.padding = true;
      add("mpeg1-padding-on", uniform(10, b, s0 + 5)); }
    { auto b = base; b.block_kind = 1; b.big_values = 60;
      add("mpeg1-short-blocks-two-regions", uniform(8, b, s0 + 6)); }
    { auto b = base; b.block_kind = 2; b.big_values = 60;
      add("mpeg1-mixed-blocks", uniform(8, b, s0 + 7)); }
    { auto b = base; b.table = 16; b.table_b = 16; b.big_values = 20;
      b.count1_quads = 4;
      add("mpeg1-linbits-table16", uniform(8, b, s0 + 8)); }
    { auto b = base; b.table = 23; b.table_b = 23; b.big_values = 10;
      b.bitrate_idx = 14; b.count1_quads = 4;
      // Realistic global_gain. At 100 the requantised spectrum is
      // is^(4/3) * 2^-27.5, i.e. the whole PCM sits on the int16
      // rounding floor (1..5 LSB), where minimp3's output depends on
      // its internal last-nonzero-line bound -- which legitimately
      // shifts when the count1 table changes the bit layout, even
      // though the decoded spectrum is provably identical. At 210
      // the comparison measures SIGNAL: a real spectral divergence
      // would grow ~1000x instead of hiding in the noise floor.
      // Working point: 100 sits on the int16 noise floor (1..5 LSB,
      // real divergence hides in rounding); 210 drives minimp3 into
      // int16 overflow (peak_in=32768, max|d|=65535 == opposite rails).
      // 150 yields ~1e3..1e4: SNR far above 1 LSB, no clipping.
      b.global_gain = 150;
      add("mpeg1-linbits-table23-escape", uniform(8, b, s0 + 9)); }
    { auto b = base; b.count1_b = true; b.count1_quads = 40; b.big_values = 24;
      add("mpeg1-count1-tableB", uniform(8, b, s0 + 10)); }
    { auto b = base; b.scalefac_compress = 0;
      add("mpeg1-zero-scalefactors", uniform(8, b, s0 + 11)); }
    { auto b = base; b.version = MpegVersion::Mpeg2; b.samplerate_idx = 0;
      b.bitrate_idx = 11; b.scalefac_compress = 5; b.big_values = 40;
      add("mpeg2-lsf-22k-long", uniform(10, b, s0 + 12)); }
    { auto b = base; b.version = MpegVersion::Mpeg2; b.samplerate_idx = 2;
      b.bitrate_idx = 11; b.block_kind = 1; b.big_values = 40;
      add("mpeg2-lsf-16k-short", uniform(10, b, s0 + 13)); }

    if (depth == Depth::Full) {
        { auto b = base; b.version = MpegVersion::Mpeg2; b.samplerate_idx = 1;
          b.bitrate_idx = 14; b.block_kind = 2; b.big_values = 40;
          add("mpeg2-lsf-24k-mixed-160k", uniform(10, b, s0 + 20)); }
        { auto b = base; b.mode = ChannelMode::Mono;
          b.version = MpegVersion::Mpeg2; b.bitrate_idx = 8;
          add("mpeg2-lsf-mono", uniform(10, b, s0 + 21)); }
        { auto b = base; b.mode = ChannelMode::JointStereo;
          b.mode_ext = 3; b.emphasis = 1; b.copyright = true;
          b.original = false; b.is_private = true;
          add("mpeg1-joint-msext-emphasis-flags", uniform(8, b, s0 + 22)); }
        for (u8 t : {u8(13), u8(15), u8(19), u8(24), u8(31)}) {
            auto b = base; b.table = t; b.table_b = t;
            b.big_values = 10; b.bitrate_idx = 14; b.count1_quads = 4;
            b.global_gain = 150;   // see the table23 case: signal, no clipping
            add("mpeg1-linbits-table" + std::to_string(t),
                uniform(8, b, s0 + 30 + t));
        }
        for (u8 sr = 0; sr < 3; ++sr) {
            for (u8 br : {u8(1), u8(4), u8(9), u8(14)}) {
                auto b = base; b.samplerate_idx = sr; b.bitrate_idx = br;
                b.big_values = (br <= 4) ? 12u : 48u;
                b.count1_quads = (br <= 4) ? 2u : 8u;
                add("matrix-sr" + std::to_string(sr) + "-br" + std::to_string(br),
                    uniform(8, b, s0 + 100 + sr * 20 + br));
            }
        }
        // Mode switching between the three 2-channel layouts (legal MP3).
        {
            std::vector<FrameSpec> specs;
            for (int i = 0; i < 12; ++i) {
                auto b = base;
                b.mode = (i % 3 == 0) ? ChannelMode::Stereo
                       : (i % 3 == 1) ? ChannelMode::JointStereo
                                      : ChannelMode::DualChannel;
                b.seed = s0 + 200 + static_cast<u32>(i);
                specs.push_back(b);
            }
            add("mode-switching-2ch", specs);
        }
        // Alternating tiny / large payloads: maximum shrink pressure.
        {
            std::vector<FrameSpec> specs;
            for (int i = 0; i < 16; ++i) {
                auto b = base;
                b.bitrate_idx = 14;
                b.big_values = (i % 2) ? 60u : 4u;
                b.count1_quads = (i % 2) ? 8u : 0u;
                b.seed = s0 + 300 + static_cast<u32>(i);
                specs.push_back(b);
            }
            add("shrink-pressure-alternating", specs);
        }
    }

    // Config variations over a common stream (both depths).
    const auto common = uniform(12, base, s0 + 400);
    auto variant = [&](std::string name, auto tweak) {
        Case c;
        c.name = std::move(name);
        c.input = make_stream(common);
        tweak(c);
        cases.push_back(std::move(c));
    };
    variant("no-shrink", [](Case& c) { c.shrink = false; });
    variant("streamable", [](Case& c) { c.streamable = true; });
    variant("no-padding", [](Case& c) { c.no_padding = true; });
    variant("push-forward", [](Case& c) {
        c.placement = PlacementPolicy::PushForward; });
    variant("push-backward", [](Case& c) {
        c.placement = PlacementPolicy::PushBackward; });
    variant("fill-reservoir", [](Case& c) {
        c.placement = PlacementPolicy::PushForward; c.fill = true; });
    variant("chunked-3", [](Case& c) { c.chunk_frames = 3; });
    variant("chunked-1000", [](Case& c) { c.chunk_frames = 1000; });
    variant("force-vbr", [](Case& c) { c.mode = OutputMode::ForceVbr; });
    variant("abr-128", [](Case& c) {
        c.mode = OutputMode::ForceCbr; c.abr = true; c.target_kbps = 128; });
    variant("cbr-192", [](Case& c) {
        c.mode = OutputMode::ForceCbr; c.target_kbps = 192; });
    variant("min-bitrate-160", [](Case& c) { c.min_kbps = 160; });

    if (depth == Depth::Full) {
        variant("no-crc-strip", [](Case& c) { c.strip_crc = true; });
        variant("chunked-3-push-forward", [](Case& c) {
            c.chunk_frames = 3; c.placement = PlacementPolicy::PushForward; });
        variant("abr-96-streamable", [](Case& c) {
            c.mode = OutputMode::ForceCbr; c.abr = true;
            c.target_kbps = 96; c.streamable = true; });
    }

    // Tag preservation.
    {
        Case c;
        c.name = "tags-id3v2-id3v1-ape";
        auto stream = make_stream(uniform(8, base, s0 + 500));
        const auto pre = id3v2_prefix(64);
        const auto v1 = id3v1_trailer();
        const auto ape = apev2_trailer();
        c.input.insert(c.input.end(), pre.begin(), pre.end());
        c.input.insert(c.input.end(), stream.begin(), stream.end());
        c.input.insert(c.input.end(), ape.begin(), ape.end());
        c.input.insert(c.input.end(), v1.begin(), v1.end());
        cases.push_back(std::move(c));
    }

    cases.erase(std::remove_if(cases.begin(), cases.end(),
                                [](const Case& c) { return c.input.empty(); }),
                cases.end());
    return cases;
}

OptimizerConfig config_for(const Case& c, const Config& cfg, u32 threads,
                           bool verify)
{
    OptimizerConfig o;
    o.output_mode = c.mode;
    o.enable_frame_shrinking = c.shrink;
    o.huffman.brute_force = true;
    o.huffman.use_simd = true;
    o.packer.streamable = c.streamable;
    o.packer.force_no_padding = c.no_padding;
    o.packer.recompute_crc = !c.strip_crc;
    o.packer.strip_crc = c.strip_crc;
    o.bitrate_ctrl.placement = c.placement;
    o.enable_fill_reservoir = c.fill;
    o.chunk_frames = c.chunk_frames;
    o.verify_round_trip = verify;
    o.verify_reservoir_invariants = verify;
    o.threads = threads;
    o.xing.write_for_cbr = false;
    o.cancel_flag = cfg.cancel_flag;
    o.parse.cancel_flag = cfg.cancel_flag;
    if (c.min_kbps) {
        o.bitrate_ctrl.enforce_min_bitrate = true;
        o.bitrate_ctrl.min_bitrate_kbps = c.min_kbps;
        o.bitrate_ctrl.apply_floor_to_first_frame = true;
    }
    if (c.mode == OutputMode::ForceCbr) {
        o.vbr_to_cbr.target_mode = c.abr
            ? VbrToCbrConfig::TargetMode::Abr
            : VbrToCbrConfig::TargetMode::Explicit;
        o.vbr_to_cbr.explicit_target_kbps = c.target_kbps;
        o.regenerate_xing_header = c.abr;
    }
    return o;
}

bool cancelled(const Config& cfg) noexcept
{
    return cfg.cancel_flag
        && cfg.cancel_flag->load(std::memory_order_relaxed);
}

void run_case(const Case& c, const Config& cfg, Report& rep)
{
    trace("[self-test] case: ", c.name.c_str());
    ++rep.cases_total;
    auto fail = [&](const std::string& why) {
        ++rep.cases_failed;
        rep.failures.push_back(::mp3packer::core::consume_verify_detail(c.name + ": " + why));
    };

    Mp3Parser parser{};
    auto parsed = parser.parse(ByteView{c.input});
    trace("[self-test] stage: parse", nullptr);
    if (!parsed.has_value()) {
        fail(std::string("parse: ") + std::string(to_string(parsed.error())));
        return;
    }
    if (parsed->stats.frames_parsed != parsed->frames.size()) {
        fail("frames_parsed != frames.size()");
        return;
    }

    Mp3Optimizer opt{config_for(c, cfg, 1, true)};
    trace("[self-test] stage: optimize-serial", nullptr);
    auto r1 = opt.optimize(ByteView{c.input});
    if (!r1.has_value()) {
        fail(std::string("optimize: ") + std::string(to_string(r1.error())));
        return;
    }
    if (r1->output.empty()) { fail("empty output"); return; }

    // Idempotency: a second pass must not grow the stream.
    trace("[self-test] stage: idempotency", nullptr);
    Mp3Optimizer opt2{config_for(c, cfg, 1, true)};
    auto r2 = opt2.optimize(ByteView{r1->output});
    if (!r2.has_value()) {
        fail(std::string("repack: ") + std::string(to_string(r2.error())));
        return;
    }
    if (r2->output != r1->output) {
fail("non-idempotent bytes: " + std::to_string(r1->output.size())
+ " -> " + std::to_string(r2->output.size()));
return;
}

    // Determinism: serial vs parallel must be byte-identical.
    trace("[self-test] stage: optimize-threads4", nullptr);
    Mp3Optimizer opt4{config_for(c, cfg, 4, true)};
    auto r4 = opt4.optimize(ByteView{c.input});
    if (!r4.has_value() || r4->output.size() != r1->output.size()
        || !std::equal(r1->output.begin(), r1->output.end(),
                       r4->output.begin())) {
        fail("non-deterministic across thread counts");
        return;
    }

    // Streaming path (verify_round_trip forces the non-streamed pipeline,
    // so exercise chunking explicitly with verification disabled).
    if (c.chunk_frames != 0) {
    trace("[self-test] stage: streamed", nullptr);
        Mp3Optimizer opts{config_for(c, cfg, 1, false)};
        auto rs = opts.optimize(ByteView{c.input});
        if (!rs.has_value()) {
            fail(std::string("streamed: ") + std::string(to_string(rs.error())));
            return;
        }
        Mp3Parser sp{};
if (!sp.parse(ByteView{rs->output}).has_value()) {
fail("streamed output does not re-parse");
return;
}
// Re-parse alone is not enough: a chunk-boundary reservoir flush could
// silently change the layout on a second pass.
Mp3Optimizer opt_s2{config_for(c, cfg, 1, false)};
auto rs2 = opt_s2.optimize(ByteView{rs->output});
if (!rs2.has_value() || rs2->output != rs->output) {
if (rs2.has_value()) {
    usize fd = 0;
    const usize mn = std::min(rs->output.size(), rs2->output.size());
    while (fd < mn && rs->output[fd] == rs2->output[fd]) ++fd;
    std::fprintf(stderr,
        "[chunk-diag] %s pass1=%zu pass2=%zu first_diff=%zu "
        "fallback1=%d fallback2=%d frames1=%zu frames2=%zu "
        "xing1=%d xing2=%d\n",
        c.name.c_str(), rs->output.size(), rs2->output.size(), fd,
        static_cast<int>(rs->stats.chunked_fallback),
        static_cast<int>(rs2->stats.chunked_fallback),
        rs->stats.output_frames, rs2->stats.output_frames,
        static_cast<int>(rs->written_xing.has_value()),
        static_cast<int>(rs2->written_xing.has_value()));
}
fail("streamed output is not idempotent");
return;
}
// Chunk boundaries flush the reservoir; verify the streamed
// output against the decoder too, not just structurally.
if (rep.pcm_ran) {
auto sa = decode_mp3_to_pcm16(ByteView{c.input});
auto sb = decode_mp3_to_pcm16(ByteView{rs->output});
if (sa.has_value() && sb.has_value()
&& !sa->samples.empty() && !sb->samples.empty()) {
++rep.pcm_checked;
std::vector<std::int16_t> ta = sa->samples;
std::vector<std::int16_t> tb = sb->samples;
drop_metadata_silence(ta, tb, sa->sample_rate, sa->channels);
if (ta != tb) {
++rep.pcm_failed;
fail("streamed PCM mismatch");
return;
}
}
}
    }

    if (rep.pcm_ran) {
    trace("[self-test] stage: pcm", nullptr);
        auto a = decode_mp3_to_pcm16(ByteView{c.input});
        auto b = decode_mp3_to_pcm16(ByteView{r1->output});
        if (a.has_value() && b.has_value()
            && !a->samples.empty() && !b->samples.empty()) {
            ++rep.pcm_checked;
            std::vector<std::int16_t> ta = a->samples;
            std::vector<std::int16_t> tb = b->samples;
            drop_metadata_silence(ta, tb, a->sample_rate, a->channels);
            if (ta != tb) {
                ++rep.pcm_failed;
                {
                char pbuf[384];
                const auto pd = ::mp3packer::core::pcm_diff(
                    ta.data(), ta.size(), tb.data(), tb.size());
                const unsigned spf =
                    (a->sample_rate > 0 && a->sample_rate <= 24000) ? 576u : 1152u;
                const std::size_t pn = ::mp3packer::core::format_pcm_diff(
                    pd, ::mp3packer::core::pcm_channels_of(*a), spf,
                    pbuf, sizeof pbuf);
                if (const char* dmp = std::getenv("MP3PACKER_SELFTEST_DUMP_PCM");
                    dmp != nullptr && dmp[0] == '1') {
                    namespace fs = std::filesystem;
                    std::error_code ec;
                    fs::create_directories("selftest_pcm_fail", ec);
                    auto dump_bytes = [&](const char* suffix, const auto& bytes) {
                        const std::string path = "selftest_pcm_fail/" + c.name + suffix;
                        std::ofstream f(path, std::ios::binary);
                        if (f) {
                            f.write(reinterpret_cast<const char*>(bytes.data()),
                                    static_cast<std::streamsize>(bytes.size()));
                        }
                    };
                    dump_bytes(".in.mp3", c.input);
                    dump_bytes(".out.mp3", r1->output);
                    // Structural verification PASSED, so the coefficient
                    // arrays match. These probes separate the remaining
                    // suspects: slot sizing (no-shrink), reservoir
                    // placement (streamable forces main_data_begin = 0)
                    // and table selection (no-huffman).
                    auto probe = [&](const char* tag, auto tweak) {
                        OptimizerConfig pc = config_for(c, cfg, 1, false);
                        tweak(pc);
                        Mp3Optimizer po{pc};
                        auto pr = po.optimize(ByteView{c.input});
                        if (!pr.has_value()) {
                            std::fprintf(stderr,
                                "[pcm-bisect] %s: %s -> optimize failed\n",
                                c.name.c_str(), tag);
                            return;
                        }
                        auto pd = decode_mp3_to_pcm16(ByteView{pr->output});
                        const bool same = pd.has_value()
                            && pd->samples == a->samples;
                        std::fprintf(stderr,
                            "[pcm-bisect] %s: %s -> %s (out=%zu bytes)\n",
                            c.name.c_str(), tag,
                            same ? "PCM MATCH" : "PCM DIFF",
                            pr->output.size());
                    };
                    probe("no-shrink", [](OptimizerConfig& o) {
                        o.enable_frame_shrinking = false; });
                    probe("streamable", [](OptimizerConfig& o) {
                        o.packer.streamable = true; });
                    probe("no-huffman", [](OptimizerConfig& o) {
                        o.enable_huffman_recompression = false; });
                    probe("no-shrink+no-huffman", [](OptimizerConfig& o) {
                                                o.enable_frame_shrinking = false;
                                                o.enable_huffman_recompression = false; });
                                            // Isolation: table31 changes ONLY count1 (big_values
                                            // bits are identical), so these two probes separate
                                            // "count1 switch" from "any table switch".
                                            probe("count1-fixed", [](OptimizerConfig& o) {
                                                o.huffman.switch_count1_table = false; });
                                            probe("tables-fixed", [](OptimizerConfig& o) {
                                                o.huffman.keep_original_table = true; });
                                            // Missing 2x2 cell: tables-fixed pins BOTH switches,
                                            // count1-fixed pins only count1. This pins only the
                                            // big_values tables, leaving count1 free.
                                            probe("bv-fixed", [](OptimizerConfig& o) {
                                                o.huffman.switch_big_values_table = false; });
                                            // E1: decode frame 0 IN ISOLATION from both streams. Splits "frame 0's
                                            // own bits differ" from "stream context differs" (reservoir borrow /
                                            // synthesis overlap) — the whole-stream comparison cannot tell them apart.
                                            {
                                                Mp3Parser p0{};
                                                auto si0 = p0.parse(ByteView{c.input});
                                                auto so0 = p0.parse(ByteView{r1->output});
                                                if (si0.has_value() && so0.has_value()
                                                    && !si0->frames.empty() && !so0->frames.empty()) {
                                                    const auto& fi = si0->frames[0];
                                                    const auto& fo = so0->frames[0];
                                                    const usize oi = static_cast<usize>(fi.source_offset);
                                                    const usize oo = static_cast<usize>(fo.source_offset);
                                                    const usize ni = fi.header.frame_bytes();
                                                    const usize no = fo.header.frame_bytes();
                                                    if (oi + ni <= c.input.size() && oo + no <= r1->output.size()) {
                                                        auto di0 = decode_mp3_to_pcm16(ByteView{c.input.data() + oi, ni});
                                                        auto do0 = decode_mp3_to_pcm16(ByteView{r1->output.data() + oo, no});
                                                        if (di0.has_value() && do0.has_value()) {
                                                            const auto sa0 = pcm_samples_of(*di0);
                                                            const auto sb0 = pcm_samples_of(*do0);
                                                            const auto pd0 = pcm_diff(sa0.data(), sa0.size(),
                                                                                      sb0.data(), sb0.size());
                                                            char buf0[256];
                                                            const auto n0 = format_pcm_diff(pd0, pcm_channels_of(*di0),
                                                                                            1152u, buf0, sizeof buf0);
                                                            std::fprintf(stderr, "[pcm-f0] %s isolated: %.*s\n",
                                                                c.name.c_str(), static_cast<int>(n0), buf0);
                                                            // Magnitude metric: a noise-floor artefact stays at
                                                            // a few LSB with tiny max|diff|; a real spectral
                                                            // divergence scales with the signal.
                                                            {
                                                                const usize mn = std::min(sa0.size(), sb0.size());
                                                                usize ndiff = 0;
                                                                long maxd = 0, sumabs = 0;
                                                                for (usize k = 0; k < mn; ++k) {
                                                                    const long d = static_cast<long>(sa0[k])
                                                                                 - static_cast<long>(sb0[k]);
                                                                    if (d != 0) ++ndiff;
                                                                    const long ad = d < 0 ? -d : d;
                                                                    if (ad > maxd) maxd = ad;
                                                                    sumabs += ad;
                                                                }
                                                                long peak = 0;
                                                                usize clipped = 0;
                                                                for (usize k = 0; k < mn; ++k) {
                                                                    // 'a' shadowed the outer DecodedPcm 'a'.
                                                                    const long av = sa0[k] < 0 ? -long(sa0[k])
                                                                                               : long(sa0[k]);
                                                                    if (av > peak) peak = av;
                                                                    if (av >= 32767) ++clipped;
                                                                }
                                                                // clipped > 0 means the working point drives the
                                                                // decoder into int16 saturation: the comparison
                                                                // then measures overflow behaviour, not coding.
                                                                std::fprintf(stderr,
                                                                    "[pcm-mag] %s diffs=%zu/%zu max|d|=%ld "
                                                                    "mean|d|=%.3f peak_in=%ld clipped=%zu gain=%u\n",
                                                                    c.name.c_str(), ndiff, mn, maxd,
                                                                    mn ? double(sumabs) / double(mn) : 0.0,
                                                                    peak, clipped,
                                                                    static_cast<unsigned>(
                                                                        fi.side_info.gr_ch[0][0].global_gain));
                                                            }
                                                        }
                                                    }
                                                    // E2: our own spectrum view of frame 0 (only differences) plus the
                                                    // first main_data bytes, so the exact symbol can be named.
                                                    for (usize gr = 0; gr < fi.header.granules(); ++gr) {
                                                        for (usize ch = 0; ch < fi.header.channels(); ++ch) {
                                                            const auto bvi = fi.big_values_view(gr, ch);
                                                            const auto bvo = fo.big_values_view(gr, ch);
                                                            const auto q1i = fi.count1_view(gr, ch);
                                                            const auto q1o = fo.count1_view(gr, ch);
                                                            std::fprintf(stderr,
                                                                "[spec] %s gr=%zu ch=%zu bv=%zu/%zu c1=%zu/%zu\n",
                                                                c.name.c_str(), gr, ch, bvi.size(), bvo.size(),
                                                                q1i.size(), q1o.size());
                                                            for (usize k = 0; k < bvi.size() && k < bvo.size(); ++k) {
                                                                if (bvi[k] != bvo[k])
                                                                    std::fprintf(stderr, "[spec]  bv[%zu] %d,%d vs %d,%d\n",
                                                                        k, static_cast<int>(bvi[k].x), static_cast<int>(bvi[k].y),
                                                                        static_cast<int>(bvo[k].x), static_cast<int>(bvo[k].y));
                                                            }
                                                            for (usize k = 0; k < q1i.size() && k < q1o.size(); ++k) {
                                                                if (q1i[k] != q1o[k])
                                                                    std::fprintf(stderr,
                                                                        "[spec]  c1[%zu] %d,%d,%d,%d vs %d,%d,%d,%d\n", k,
                                                                        static_cast<int>(q1i[k].v), static_cast<int>(q1i[k].w),
                                                                        static_cast<int>(q1i[k].x), static_cast<int>(q1i[k].y),
                                                                        static_cast<int>(q1o[k].v), static_cast<int>(q1o[k].w),
                                                                        static_cast<int>(q1o[k].x), static_cast<int>(q1o[k].y));
                                                            }
                                                        }
                                                    }
                                                    auto md_hex = [&](const char* tag, const DecodedFrame& f, ByteView src) {
                                                        const usize off = static_cast<usize>(f.source_offset)
                                                                        + main_data_offset(f.header);
                                                        for (usize row = 0; row < 3; ++row) {
                                                            char line[64]; line[0] = '\0';
                                                            int pos = 0;
                                                            for (usize k = 0; k < 8; ++k) {
                                                                const usize at = off + row * 8u + k;
                                                                if (at >= src.size()) break;
                                                                pos += std::snprintf(line + pos,
                                                                    sizeof(line) - static_cast<usize>(pos), "%02X ",
                                                                    static_cast<unsigned>(src[at]));
                                                            }
                                                            if (pos > 0)
                                                                std::fprintf(stderr, "[md] %s +%02zu: %s\n",
                                                                    tag, row * 8u, line);
                                                        }
                                                    };
                                                    md_hex("in ", fi, ByteView{c.input});
                                                    md_hex("out", fo, ByteView{r1->output});
                                                }
                                            }
                    // DECISIVE: part2_3_length is assembled from the COST
                    // MODEL (bv_cost + c1_cost + sf), never from the bits
                    // the encoder actually wrote. Measure both. A non-zero
                    // delta on the OUTPUT frame proves cost/encoder drift;
                    // delta==0 everywhere exonerates the accounting and
                    // points at the codeword emission itself.
                    auto dump_bits = [&](const char* tag,
                                         const DecodedFrame& df) {
                        for (usize gr = 0; gr < df.header.granules(); ++gr) {
                            for (usize ch = 0; ch < df.header.channels(); ++ch) {
                                const auto& gc = df.side_info.gr_ch[gr][ch];
                                const auto bv  = df.big_values_view(gr, ch);
                                const auto c1  = df.count1_view(gr, ch);
                                const auto regs = compute_big_values_regions(
                                    gc.big_values, gc.window_switching != 0,
                                    gc.block_type, gc.table_select,
                                    gc.table_select_b, gc.table_select_c,
                                    gc.region0_count, gc.region1_count,
                                    df.header.sample_rate_hz());
                                std::size_t bv_cost = 0, cur = 0;
                                for (usize r = 0; r < 3; ++r) {
                                    const auto& t = get_huffman_table(regs.table[r]);
                                    for (usize k = 0; k < regs.count[r]; ++k) {
                                        const std::size_t pc = bit_cost(t, bv[cur + k]);
                                        if (pc != kImpossibleCost) bv_cost += pc;
                                    }
                                    cur += regs.count[r];
                                }
                                std::size_t c1_cost = 0;
                                {
                                    const auto& t = get_huffman_table(
                                        gc.count1table_select ? kCount1TableB
                                                              : kCount1TableA);
                                    for (const auto& q : c1) {
                                        c1_cost += t.encode[q.magnitude()].length
                                            + static_cast<std::size_t>(q.v != 0)
                                            + static_cast<std::size_t>(q.w != 0)
                                            + static_cast<std::size_t>(q.x != 0)
                                            + static_cast<std::size_t>(q.y != 0);
                                    }
                                }
                                std::array<u8, 8192> scratch{};
                                BitWriter w{std::span<u8>{scratch.data(),
                                                          scratch.size()}};
                                std::size_t bv_act = 0, c1_act = 0;
                                if (auto e = encode_big_values_regions(w, regs, bv);
                                    e.has_value()) bv_act = *e;
                                if (!c1.empty()) {
                                    if (auto e = encode_count1(
                                            w, gc.count1table_select, c1);
                                        e.has_value()) c1_act = *e;
                                }
                                const unsigned sf = df.scalefac_bit_count[gr][ch];
                                const std::size_t sum = sf + bv_act + c1_act;
                                std::fprintf(stderr,
                                    "[pcm-bits] %s %s gr=%zu ch=%zu "
                                    "sf=%u p23=%u bv cost/act=%zu/%zu "
                                    "c1 cost/act=%zu/%zu sum=%zu delta=%d\n",
                                    c.name.c_str(), tag, gr, ch, sf,
                                    static_cast<unsigned>(gc.part2_3_length),
                                    bv_cost, bv_act, c1_cost, c1_act, sum,
                                    static_cast<int>(sum)
                                        - static_cast<int>(gc.part2_3_length));
                            }
                        }
                    };
                    {
                        Mp3Parser pi{};
                        Mp3Parser po{};
                        auto si = pi.parse(ByteView{c.input});
                        auto so = po.parse(ByteView{r1->output});
                        if (si.has_value() && !si->frames.empty())
                            dump_bits("in ", si->frames[0]);
                        if (so.has_value() && !so->frames.empty())
                            dump_bits("out", so->frames[0]);
                    }
                    // Frame 0 side info, input vs output: part2_3 / sf
                    // bits / bv pairs / c1 quads / tables / mdb / sizes.
                    {
                        Mp3Parser pi{};
                        Mp3Parser po2{};
                        auto si = pi.parse(ByteView{c.input});
                        auto so = po2.parse(ByteView{r1->output});
                        if (si.has_value() && so.has_value()
                            && !si->frames.empty() && !so->frames.empty()) {
                            const auto& fa = si->frames[0];
                            const auto& fb = so->frames[0];
                            for (usize gr = 0; gr < fa.header.granules(); ++gr) {
                                for (usize ch = 0; ch < fa.header.channels(); ++ch) {
                                    const auto& ga = fa.side_info.gr_ch[gr][ch];
                                    const auto& gb = fb.side_info.gr_ch[gr][ch];
                                    std::fprintf(stderr,
                                        "[pcm-si] %s gr=%zu ch=%zu "
                                        "p23=%u/%u sf=%u/%u bv=%u/%u "
                                        "c1=%zu/%zu ts=%u/%u/%u vs %u/%u/%u "
                                        "c1t=%u/%u mdb=%u/%u fb=%zu/%zu "
                                        "md=%zu/%zu\n",
                                        c.name.c_str(), gr, ch,
                                        static_cast<unsigned>(ga.part2_3_length),
                                        static_cast<unsigned>(gb.part2_3_length),
                                        static_cast<unsigned>(fa.scalefac_bit_count[gr][ch]),
                                        static_cast<unsigned>(fb.scalefac_bit_count[gr][ch]),
                                        static_cast<unsigned>(ga.big_values),
                                        static_cast<unsigned>(gb.big_values),
                                        fa.count1_view(gr, ch).size(),
                                        fb.count1_view(gr, ch).size(),
                                        static_cast<unsigned>(ga.table_select),
                                        static_cast<unsigned>(ga.table_select_b),
                                        static_cast<unsigned>(ga.table_select_c),
                                        static_cast<unsigned>(gb.table_select),
                                        static_cast<unsigned>(gb.table_select_b),
                                        static_cast<unsigned>(gb.table_select_c),
                                        static_cast<unsigned>(ga.count1table_select),
                                        static_cast<unsigned>(gb.count1table_select),
                                        static_cast<unsigned>(fa.side_info.main_data_begin),
                                        static_cast<unsigned>(fb.side_info.main_data_begin),
                                        fa.header.frame_bytes(),
                                        fb.header.frame_bytes(),
                                        fa.header.main_data_bytes(),
                                        fb.header.main_data_bytes());
                                }
                            }
                        }
                    }
                }
                fail(std::string(pbuf, pn));
            }
                return;
            }
        }
    }
    ++rep.cases_passed;
}

void run_corpus_dir(const Config& cfg, Report& rep)
{
    const std::string corpus_trace = cfg.corpus_dir.string();
    trace("[self-test] corpus_dir: ", corpus_trace.c_str());
    rep.corpus_dir = cfg.corpus_dir.string();
    std::error_code ec;
    const usize limit = (cfg.depth == Depth::Full) ? 512u : 64u;
    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it{cfg.corpus_dir, ec}, end;
         it != end && !ec; it.increment(ec)) {
        if (cancelled(cfg)) { rep.cancelled = true; return; }
        const auto& p = it->path();
        std::error_code fec;
        if (!fs::is_regular_file(p, fec) || fec) continue;
        if (!platform::upath::has_extension(p, ".mp3")) continue;
        const auto sz = fs::file_size(p, fec);
        if (fec || sz == 0 || sz > 32u * 1024u * 1024u) continue;
        files.push_back(p);
        if (files.size() >= limit) break;
    }
    rep.corpus_files = files.size();
    for (const auto& p : files) {
        if (cancelled(cfg)) { rep.cancelled = true; return; }
        auto read = file_io::read_file_bytes(p);
        if (!read.ok) { ++rep.cases_total; ++rep.cases_skipped; continue; }
        Case c;
        c.name = p.filename().string();
        c.input = std::move(read.data);
        const usize before_fail = rep.cases_failed;
        const usize before_pass = rep.cases_passed;
        run_case(c, cfg, rep);
        // A genuinely broken source file is not a regression: count it as
        // skipped rather than failed, but never let it mask a real failure.
        if (rep.cases_failed > before_fail
            && rep.cases_passed == before_pass) {
            const auto& msg = rep.failures.back();
            // Only a SOURCE parse failure means "broken input". An
            // optimize failure on a cleanly parsed file is a real bug.
            if (msg.find("parse:") != std::string::npos) {
                --rep.cases_failed;
                ++rep.cases_skipped;
                rep.failures.pop_back();
            }
        }
    }
}

void run_fuzz_lite(const Config& cfg, Report& rep)
{
    rep.fuzz_iterations = cfg.fuzz_iterations;
    Rng rng{static_cast<u32>(cfg.seed) ^ 0x9E3779B9u};
    ParseConfig pc;
    pc.max_frames = 64;
    pc.tolerate_bad_frames = true;
    pc.cancel_flag = cfg.cancel_flag;
    std::vector<u8> buf;
    for (usize i = 0; i < cfg.fuzz_iterations; ++i) {
        if (cancelled(cfg)) { rep.cancelled = true; return; }
        const usize n = 16 + rng.below(4096);
        buf.assign(n, 0);
        for (auto& b : buf) b = static_cast<u8>(rng.next() & 0xFFu);
        // Bias toward plausible syncs so the parser reaches deeper paths.
        for (usize k = 0; k < n / 64 + 1; ++k) {
            const usize at = rng.below(static_cast<u32>(n));
            if (at + 1 < n) {
                buf[at] = 0xFF;
                buf[at + 1] = static_cast<u8>(0xE0 | (rng.next() & 0x1Fu));
            }
        }
        Mp3Parser parser{pc};
        auto rc = parser.parse(ByteView{buf});
        if (rc.has_value()
            && rc->stats.frames_parsed != rc->frames.size()) {
            ++rep.fuzz_failures;
            rep.failures.push_back(::mp3packer::core::consume_verify_detail("fuzz-lite iteration " + std::to_string(i)
                                   + ": frames_parsed != frames.size()"));
            return;
        }
    }
}

// ---------------------------------------------------------------------------
//  Tier 0.10 — buffered bit IO vs unbuffered (API parity)
// ---------------------------------------------------------------------------
Check check_bit_io_buffered()
{
    const char* kName = "Buffered bit IO vs unbuffered (API parity)";
    Rng rng{0xB0FFEEu};
    std::array<u8, 64> src{};
    for (auto& b : src) b = static_cast<u8>(rng.next() & 0xFFu);
    BitReader a{std::span<const u8>{src}};
    BitReaderBuffered b{std::span<const u8>{src}};
    for (int i = 0; i < 40; ++i) {
        const u32 n = 1 + rng.below(32);
        if (a.bits_remaining() != b.bits_remaining())
            return fail_check(kName, "bits_remaining divergence");
        if (a.bits_remaining() < n) break;
        if (a.read(n) != b.read(n)) return fail_check(kName, "read divergence");
        if (a.bit_position() != b.bit_position())
            return fail_check(kName, "position divergence");
    }
    std::array<u8, 64> wa{}, wb{};
    BitWriter x{std::span<u8>{wa}};
    BitWriterBuffered y{std::span<u8>{wb}};
    for (int i = 0; i < 30; ++i) {
        const u32 n = 1 + rng.below(16);
        const u32 v = rng.next();
        x.write(v, n);
        y.write(v, n);
    }
    x.flush();
    y.flush();
    if (!x.ok() || !y.ok()) return fail_check(kName, "writer error");
    if (x.byte_position() != y.byte_position())
        return fail_check(kName, "byte_position divergence");
    if (!std::equal(wa.begin(), wa.end(), wb.begin()))
        return fail_check(kName, "write divergence");
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.11 — scalefactor layout vs the INDEPENDENT corpus formula
// ---------------------------------------------------------------------------
Check check_scalefactor_layout()
{
    const char* kName = "Scalefactor layout vs independent corpus formula";
    for (auto v : {MpegVersion::Mpeg1, MpegVersion::Mpeg2}) {
        for (u32 bk = 0; bk < 3; ++bk) {
            for (u32 sfc : {0u, 5u}) {
                FrameSpec s;
                s.version = v;
                s.block_kind = static_cast<u8>(bk);
                s.scalefac_compress = static_cast<u8>(sfc);
                FrameHeader h{};
                h.version = v;
                h.mode = ChannelMode::Stereo;
                GranuleChannelSideInfo gc{};
                MP3PACKER_WARN_CONVERSION_PUSH
                gc.scalefac_compress = mask_to<u16, 9>(sfc);
                gc.block_type = mask_to<u8, 2>(bk == 0 ? 0u : 2u);
                MP3PACKER_WARN_CONVERSION_POP
                gc.window_switching = (bk != 0);
                gc.mixed_block_flag = (bk == 2);
                const auto L = detail::scalefactor_layout(gc, h, 0, 0);
                if (!L.has_value()) return fail_check(kName, "layout rejected");
                u32 bits = 0;
                for (u8 i = 0; i < L->count; ++i) bits += L->len[i];
                if (bits != sf_bits_of(s))
                    return fail_check(kName, "bit count mismatch");
                if (L->count > L->total)
                    return fail_check(kName, "count exceeds total");
            }
        }
    }
    FrameHeader h{};
    h.version = MpegVersion::Mpeg1;
    GranuleChannelSideInfo gc{};
    MP3PACKER_WARN_CONVERSION_PUSH
    gc.scalefac_compress = mask_to<u16, 9>(5u);
    MP3PACKER_WARN_CONVERSION_POP
    const auto L = detail::scalefactor_layout(gc, h, 1, 0x0Fu);
    if (!L.has_value() || L->count != 1 || L->dest[0] != 21)
        return fail_check(kName, "scfsi inheritance layout");
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.12 — region decode APIs parity + recompress_frame_huffman
// ---------------------------------------------------------------------------
Check check_region_api_parity()
{
    const char* kName = "Region decode APIs parity (vector vs span)";
    FrameSpec s;
    s.big_values = 60; s.table = 7; s.table_b = 9;
    s.block_kind = 1; s.seed = 4242;
    const auto frame = make_frame(s);
    if (frame.empty()) return fail_check(kName, "corpus frame empty");
    Mp3Parser parser{};
    auto parsed = parser.parse(ByteView{frame});
    if (!parsed.has_value()) return fail_check(kName, "parse failed");
    const auto& df = parsed->frames[0];
    const auto& gc = df.side_info.gr_ch[0][0];
        // Корпусный кадр обязан быть самосогласованным: если bv-декод съел
        // не все записанные биты, count1-бюджет получит мусор и крахнет не
        // тест, а парсер. Поймаем расхождение здесь, как fail_check.
        {
            const auto bv = df.big_values_view(0, 0);
            if (bv.size() != s.big_values) {
                return fail_check(kName, "corpus bv size mismatch");
            }
            if (gc.part2_3_length == 0 || gc.part2_3_length > 4095) {
                return fail_check(kName, "corpus part2_3 out of range");
            }
        }
        const auto regs = compute_big_values_regions(
        gc.big_values, gc.window_switching != 0, gc.block_type,
        gc.table_select, gc.table_select_b, gc.table_select_c,
        gc.region0_count, gc.region1_count, df.header.sample_rate_hz());
    std::array<u8, 2048> buf{};
    BitWriter w{std::span<u8>{buf}};
    const auto bv = df.big_values_view(0, 0);
    if (!encode_big_values_regions(w, regs, bv).has_value())
        return fail_check(kName, "encode failed");
    w.flush();
    const std::size_t used = w.byte_position();
    BitReader r1{std::span<const u8>{buf.data(), used}};
    auto vec = decode_big_values_regions(r1, regs);
    if (!vec.has_value()) return fail_check(kName, "vector decode failed");
    std::vector<QuantPair> span_out(regs.total_pairs);
    BitReader r2{std::span<const u8>{buf.data(), used}};
    if (!decode_big_values_regions_into(r2, regs, span_out).has_value())
        return fail_check(kName, "span decode failed");
    if (vec->size() != span_out.size()
        || !std::equal(vec->begin(), vec->end(), span_out.begin()))
        return fail_check(kName, "API divergence");
    std::array<u8, 2048> ob{};
    BitReader rr{std::span<const u8>{buf.data(), used}};
    BitWriter ow{std::span<u8>{ob}};
    RecompressionConfig rc;
    rc.verify_round_trip = true;
    if (!recompress_frame_huffman(rr, ow, regs.table[0], regs.count[0], rc)
             .has_value())
        return fail_check(kName, "recompress_frame_huffman");
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.13 — FramePacker one-shot vs streaming APIs + stats accessors
// ---------------------------------------------------------------------------
Check check_frame_packer_api()
{
    const char* kName = "FramePacker one-shot vs streaming APIs";
    FrameSpec s;
    s.seed = 77; s.big_values = 32;
    const auto bytes = make_frame(s);
    if (bytes.empty()) return fail_check(kName, "corpus frame empty");
    Mp3Parser parser{};
    auto parsed = parser.parse(ByteView{bytes});
    if (!parsed.has_value()) return fail_check(kName, "parse failed");
    FramePacker pk{FramePackerConfig{}};
    const auto& df = parsed->frames[0];
    auto one = pk.encode_frame_audio(df, df.header);
    if (!one.has_value()) return fail_check(kName, "encode_frame_audio");
    ByteVector acc;
    auto into = pk.encode_frame_audio_into(df, df.header, acc);
    if (!into.has_value() || *into != one->size()
        || !std::equal(one->begin(), one->end(), acc.begin()))
        return fail_check(kName, "audio encode divergence");
    std::vector<u16> mdb(parsed->frames.size(), 0);
    std::vector<u8> out(parsed->frames.size() * kMaxFrameBytes, 0);
    auto n = pk.pack_stream(parsed->frames, mdb, out);
    if (!n.has_value()) return fail_check(kName, "pack_stream");
    if (pk.stats().frames_packed != parsed->frames.size())
        return fail_check(kName, "FramePackerStats not updated");
    if (pk.stats().bytes_written != *n)
        return fail_check(kName, "bytes_written mismatch");
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.14 — two-phase / one-shot optimizer API parity
// ---------------------------------------------------------------------------
Check check_two_phase_api()
{
    const char* kName = "Two-phase / one-shot optimizer API parity";
    const auto bytes = make_stream(uniform(6, FrameSpec{}, 900));
    if (bytes.empty()) return fail_check(kName, "corpus empty");
    OptimizerConfig cfg;
    cfg.output_mode = OutputMode::Preserve;
    cfg.xing.write_for_cbr = false;
    cfg.huffman.brute_force = false;
    Mp3Optimizer a{cfg};
    auto r1 = a.optimize(ByteView{bytes});
    if (!r1.has_value()) return fail_check(kName, "optimize");
    Mp3Optimizer b{cfg};
    auto prep = b.prepare(ByteView{bytes});
    if (!prep.has_value()) return fail_check(kName, "prepare");
    auto r2 = b.pack(std::move(*prep));
    if (!r2.has_value()) return fail_check(kName, "pack(Prepared)");
    if (r1->output != r2->output)
        return fail_check(kName, "two-phase divergence");
    auto pm = parse_mp3(ByteView{bytes});
    if (!pm.has_value()) return fail_check(kName, "parse_mp3");
    Mp3Optimizer c{cfg};
    auto r3 = c.optimize(std::move(*pm));
    if (!r3.has_value()) return fail_check(kName, "optimize(ParsedStream)");
    auto r4 = optimize_mp3(ByteView{bytes}, cfg);
    if (!r4.has_value()) return fail_check(kName, "optimize_mp3");
    if (r4->output != r1->output)
        return fail_check(kName, "one-shot divergence");
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.15 — XING stream wrappers vs manual descriptor assembly
// ---------------------------------------------------------------------------
Check check_xing_wrapper_api()
{
    const char* kName = "XING stream wrapper vs manual assembly";
    std::array<u8, kSeekTocSize> toc{};
    const auto toc_span = std::span<const u8, kSeekTocSize>{toc};
    XingWriterConfig cfg;
    cfg.include_toc = false;
    cfg.write_lame_tag = false;
    std::array<u8, 512> buf{};
    auto n = write_xing_header_for_stream(
        MutableByteView{buf}, 0, /*is_cbr=*/false, 10, 4000, toc_span, cfg);
    if (!n.has_value()) return fail_check(kName, "wrapper write");
    XingHeaderFull x{};
    x.is_info     = false;
    x.has_frames  = cfg.include_frame_count;
    x.has_bytes   = cfg.include_byte_count;
    x.has_toc     = cfg.include_toc;
    x.has_quality = cfg.include_quality;
    x.frame_count = 10;
    x.byte_count  = 4000;
    std::array<u8, 512> ref{};
    auto m = write_xing_header(MutableByteView{ref}, 0, x, cfg);
    if (!m.has_value() || *m != *n
        || !std::equal(buf.begin(),
                       buf.begin() + static_cast<std::ptrdiff_t>(*n),
                       ref.begin()))
        return fail_check(kName, "manual assembly divergence");
    std::array<u8, 8> audio{};
    XingWriterConfig lc;
    lc.include_toc = false;
    lc.write_lame_tag = true;
    std::array<u8, 512> buf2{};
    auto n2 = write_xing_header_for_stream(
        MutableByteView{buf2}, 0, false, 10, 4000, toc_span,
        ByteView{audio}, lc);
    if (!n2.has_value()) return fail_check(kName, "MusicCRC overload");
    XingHeaderFull xr{};
    xr.is_info     = false;
    xr.has_frames  = lc.include_frame_count;
    xr.has_bytes   = lc.include_byte_count;
    xr.has_toc     = lc.include_toc;
    xr.has_quality = lc.include_quality;
    xr.frame_count = 10;
    xr.byte_count  = 4000;
    xr.lame = make_lame_tag(lc, 10, 4000);
    xr.lame->music_crc = compute_music_crc(ByteView{audio});
    finalize_lame_tag(*xr.lame);
    std::array<u8, 512> ref2{};
    auto m2 = write_xing_header(MutableByteView{ref2}, 0, xr, lc);
    if (!m2.has_value() || *m2 != *n2
        || !std::equal(buf2.begin(),
                       buf2.begin() + static_cast<std::ptrdiff_t>(*n2),
                       ref2.begin())) {
        return fail_check(kName, "MusicCRC overload divergence");
    }
    return ok_check(kName);
}

} // anonymous namespace

// ---------------------------------------------------------------------------
//  Tier 0.16 — padding pattern / achieved bitrate (revives
//  compute_padding_pattern, padding_pattern_error, achieved_bitrate_bps)
// ---------------------------------------------------------------------------
Check check_padding_pattern()
{
    const char* kName = "Padding pattern / achieved bitrate";
    const auto pattern = compute_padding_pattern(128, 44100, 1000);
    if (pattern.size() != 1000) return fail_check(kName, "pattern size");
    if (detail::padding_pattern_error(128, 44100, 1000) > 1) {
        return fail_check(kName, "pattern drift > 1 frame");
    }
    const auto bps = detail::achieved_bitrate_bps(128, 44100, 1000);
    if (bps < 127000 || bps > 129000) {
        return fail_check(kName, "achieved bitrate off target");
    }
    if (detail::padding_pattern_error(128, 32000, 500) != 0) {
        return fail_check(kName, "exact-rate pattern must be empty");
    }
    return ok_check(kName);
}

Report run(const Config& cfg)
{
    Report rep;
    try {
        trace("[self-test] trace gate: ",
              kTraceEnabled ? "compiled-in" : "disabled");
        // Diagnostic trace: a hard crash localises to the last line
        // printed on stderr.
        const std::pair<const char*, Check (*)()> kInvariants[] = {
            {"huffman_tables", &check_huffman_tables},
            {"huffman_escape_parity", &check_huffman_escape_parity},
            {"crc",            &check_crc},
            {"bit_io",         &check_bit_io},
            {"sfb",            &check_sfb},
            {"reservoir",      &check_reservoir},
            {"prefix_sums",    &check_prefix_sums},
            {"prefix_sums_boundary", &check_prefix_sums_boundary},
            {"simd_override",  &check_simd_override},
            {"geometry",      &check_geometry},
            {"header_bits",   &check_header_bits},
            {"simd_active",    &check_simd_active},
            {"simd_cross",     &check_simd_cross},
    {"bit_io_buffered",    &check_bit_io_buffered},
    {"scalefactor_layout", &check_scalefactor_layout},
    {"region_api_parity",  &check_region_api_parity},
    {"frame_packer_api",   &check_frame_packer_api},
    {"two_phase_api",      &check_two_phase_api},
    {"xing_wrapper_api",   &check_xing_wrapper_api},
        {"padding_pattern",  &check_padding_pattern},
        };
        for (const auto& [name, fn] : kInvariants) {
            trace("[self-test] invariant: ", name);
            rep.invariants.push_back(fn());
        }

        if (decoder_available()) {
            rep.pcm_ran = true;
        } else {
            rep.pcm_skip_reason = "minimp3 not compiled in "
                                  "(-DMP3PACKER_FETCH_MINIMP3=ON)";
        }

        for (const auto& c : build_cases(cfg.depth, cfg.seed)) {
            if (cancelled(cfg)) { rep.cancelled = true; break; }
            run_case(c, cfg, rep);
        }
        if (!cfg.corpus_dir.empty() && !rep.cancelled) {
            run_corpus_dir(cfg, rep);
        }
        if (cfg.fuzz_iterations != 0 && !rep.cancelled) {
            run_fuzz_lite(cfg, rep);
        }
    } catch (const std::exception& e) {
        rep.failures.push_back(::mp3packer::core::consume_verify_detail(std::string("exception: ") + e.what()));
    } catch (...) {
        rep.failures.emplace_back(::mp3packer::core::consume_verify_detail("unknown exception"));
    }
    return rep;
}

} // namespace mp3packer::cli::selftest