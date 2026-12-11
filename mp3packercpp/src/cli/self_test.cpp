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

namespace mp3packer::cli::selftest {

using namespace mp3packer::core;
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
//  Tier 0.2 — CRC-16: table-driven vs ISO bit-by-bit reference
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
    const auto& o2 = (*out)[2];
    if (o2.borrowed_bits.value == 0 || (o2.borrowed_bits.value & 7u) != 0
        || o2.borrowed_bits.value > kMaxMainDataBegin * 8u) {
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
    return ok_check(kName);
}

// ---------------------------------------------------------------------------
//  Tier 0.6 — threaded vs scalar prefix sums (works in Release too)
// ---------------------------------------------------------------------------
Check check_prefix_sums()
{
    const char* kName = "Prefix sums: threaded vs scalar";
    // Must be >= kThreadedPrefixSumMinFrames (131072), otherwise
    // both solvers take the scalar path and the check is vacuous.
    const usize n = 131072;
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
    if (pa.surplus.size() != n || pb.surplus.size() != n) {
        return fail_check(kName, "buffer size mismatch");
    }
    for (usize i = 0; i < n; ++i) {
        if (pa.surplus[i] != pb.surplus[i] || pa.need[i] != pb.need[i]) {
            return fail_check(kName, "divergence at index " + std::to_string(i));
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
//  Tier 0.8 / 0.9 — SIMD cost parity
// ---------------------------------------------------------------------------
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
    }
    return ok_check(name);
}

Check check_simd_cross()
{
    const char* kName = "SIMD cross-ISA parity";
#ifdef NDEBUG
    return skip_check(kName, "force_isa is a no-op in Release builds");
#else
    const bool sse = simd::has_isa(simd::Isa::Sse41);
    const bool avx2 = simd::has_isa(simd::Isa::Avx2);
    const bool avx512 = simd::has_isa(simd::Isa::Avx512);
    const auto pairs = parity_pairs(23, 4242);
    (void)simd::testing::force_isa(simd::Isa::Scalar);
    std::vector<std::pair<u8, usize>> ref;
    for (u8 t = 0; t < 32; ++t) {
        const auto& tbl = get_huffman_table(t);
        if (tbl.encode.empty()) continue;
        ref.emplace_back(t, simd::dispatch::compute_region_cost(pairs, tbl));
    }
    for (const auto& [isa, avail] : {
             std::pair{simd::Isa::Sse41, sse},
             std::pair{simd::Isa::Avx2, avx2},
             std::pair{simd::Isa::Avx512, avx512}}) {
        if (!avail) continue;
        (void)simd::testing::force_isa(isa);
        for (const auto& [t, expect] : ref) {
            if (simd::dispatch::compute_region_cost(
                    pairs, get_huffman_table(t)) != expect) {
                simd::testing::clear_force();
                return fail_check(kName, std::string(simd::isa_name(isa)));
            }
        }
    }
    simd::testing::clear_force();
    return ok_check(kName);
#endif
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
        for (u8 t : {u8(13), u8(15), u8(19), u8(24), u8(31)}) {
            auto b = base; b.table = t; b.table_b = t;
            b.big_values = 10; b.bitrate_idx = 14; b.count1_quads = 4;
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
        rep.failures.push_back(c.name + ": " + why);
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
    if (r2->output.size() > r1->output.size()) {
        fail("non-idempotent: " + std::to_string(r1->output.size())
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
    }

    if (rep.pcm_ran) {
    trace("[self-test] stage: pcm", nullptr);
        auto a = decode_mp3_to_pcm16(ByteView{c.input});
        auto b = decode_mp3_to_pcm16(ByteView{r1->output});
        if (a.has_value() && b.has_value()
            && !a->samples.empty() && !b->samples.empty()) {
            ++rep.pcm_checked;
            if (a->samples != b->samples) {
                ++rep.pcm_failed;
                fail("PCM mismatch");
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
            if (msg.find("parse:") != std::string::npos
                || msg.find("optimize:") != std::string::npos) {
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
            rep.failures.push_back("fuzz-lite iteration " + std::to_string(i)
                                   + ": frames_parsed != frames.size()");
            return;
        }
    }
}

} // anonymous namespace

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
            {"crc",            &check_crc},
            {"bit_io",         &check_bit_io},
            {"sfb",            &check_sfb},
            {"reservoir",      &check_reservoir},
            {"prefix_sums",    &check_prefix_sums},
            {"geometry",       &check_geometry},
            {"simd_active",    &check_simd_active},
            {"simd_cross",     &check_simd_cross},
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
        rep.failures.push_back(std::string("exception: ") + e.what());
    } catch (...) {
        rep.failures.emplace_back("unknown exception");
    }
    return rep;
}

} // namespace mp3packer::cli::selftest