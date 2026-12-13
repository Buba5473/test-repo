// Flake++ — self_test.cpp
#include "self_test.hpp"
#include "flakepp/core.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/metadata.hpp"
#include "flakepp/ogg.hpp"
#include "flakepp/replaygain.hpp"
#include "flakepp/simd.hpp"
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>
namespace flakepp::cli {
namespace {
int g_failures = 0;
#define SELF_CHECK(c) do { if (!(c)) { \
    std::fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
    ++g_failures; } } while (0)
void test_bitstream_roundtrip() {
    std::vector<flakepp::u8> buf;
    flakepp::BitWriter w(buf);
    w.write_bits(0xABu, 8); w.write_bits(0x1234u, 16);
    w.write_bits(1u, 1); w.write_bits(0u, 1);
    w.write_signed(-42, 16); w.flush();
    flakepp::BitReader r(buf.data(), buf.size());
    SELF_CHECK(r.read_bits(8) == 0xABu);
    SELF_CHECK(r.read_bits(16) == 0x1234u);
    SELF_CHECK(r.read_signed(16) == -42);
}
void test_zigzag() {
    const flakepp::i32 cs[] = {0, 1, -1, 32767, -32768,
                               2147483647, -2147483647 - 1};
    for (flakepp::i32 v : cs)
        SELF_CHECK(flakepp::zigzag_decode(flakepp::zigzag_encode(v)) == v);
}
void test_md5() {
    flakepp::Md5 m;
    const flakepp::u8 abc[] = {'a', 'b', 'c'};
    m.update(abc, 3);
    SELF_CHECK(flakepp::Md5::to_hex(m.finalize()) ==
               "900150983cd24fb0d6963f7d28e17f72");
}
flakepp::encode::AudioBuffer make_audio(int ch, std::size_t n, unsigned seed) {
    flakepp::encode::AudioBuffer a;
    a.channels = ch; a.bits_per_sample = 16; a.sample_rate = 44100;
    a.total_frames = static_cast<flakepp::u64>(n);
    a.samples.resize(n * static_cast<std::size_t>(ch));
    std::mt19937 rng(seed);
    for (auto& s : a.samples) s = static_cast<flakepp::i32>(rng() % 20000) - 10000;
    return a;
}
void test_roundtrip(int ch, std::size_t n, unsigned seed) {
    auto audio = make_audio(ch, n, seed);
    flakepp::encode::EncoderConfig cfg; cfg.block_size = 1024;
    const auto flac = flakepp::encode::encode_buffer(audio, cfg);
    SELF_CHECK(flac.size() > 4 && flac[0] == 'f' && flac[1] == 'L');
    const auto ds = flakepp::decode::decode_stream(flac);
    SELF_CHECK(ds.channels == ch);
    SELF_CHECK(ds.samples == audio.samples);
}
void test_simd_equivalence() {
    std::vector<flakepp::i32> s(1024);
    std::mt19937 rng(99);
    for (auto& v : s) v = static_cast<flakepp::i32>(rng() % 10000) - 5000;
    std::vector<flakepp::i32> c = {100, -50, 25, -12};
    std::vector<flakepp::i32> a(s.size(), 0), b(s.size(), 0);
    const auto saved = flakepp::simd::current_level();
    flakepp::simd::set_level(flakepp::simd::Level::Scalar);
    flakepp::simd::compute_residual(s, c, 7, a);
    flakepp::simd::set_level(saved);
    flakepp::simd::compute_residual(s, c, 7, b);
    SELF_CHECK(a == b);
}
void test_metadata_roundtrip() {
    flakepp::metadata::VorbisComment vc;
    vc.vendor = "flakepp test";
    vc.set("TITLE", "Test Song");
    const auto p = flakepp::metadata::VorbisComment::parse(vc.serialize());
    SELF_CHECK(p.vendor == "flakepp test");
    SELF_CHECK(p.get("TITLE").value_or("") == "Test Song");
}
void test_ogg_roundtrip() {
    auto audio = make_audio(1, 4096, 123);
    flakepp::encode::EncoderConfig cfg; cfg.block_size = 1024;
    const auto native = flakepp::encode::encode_buffer(audio, cfg);
    cfg.container = flakepp::encode::EncoderConfig::Container::Ogg;
    const auto ogg = flakepp::encode::encode_buffer(audio, cfg);
    SELF_CHECK(ogg.size() > 4 && ogg[0] == 'O' && ogg[1] == 'g');
    SELF_CHECK(flakepp::ogg::unwrap_flac(ogg) == native);
}
void test_lpc_basic() {
    std::vector<flakepp::i32> sig(1024);
    double prev = 0.0;
    std::mt19937 rng(55);
    std::normal_distribution<double> noise(0.0, 100.0);
    for (auto& s : sig) { prev = 0.9 * prev + noise(rng); s = static_cast<flakepp::i32>(prev); }
    flakepp::lpc::SearchConfig cfg; cfg.max_order = 8;
    const auto r = flakepp::lpc::find_best_lpc(sig, cfg);
    SELF_CHECK(r.order >= 1 && r.order <= 8);
}
void test_replaygain_render() {
    std::vector<flakepp::i32> s(44100);
    for (std::size_t i = 0; i < s.size(); ++i)
        s[i] = static_cast<flakepp::i32>(
            16000.0 * std::sin(2.0 * 3.14159265358979 * 1000.0 *
                               static_cast<double>(i) / 44100.0));
    const auto g = flakepp::replaygain::analyze(s, 1, 16, 44100);
    SELF_CHECK(g.track_peak > 0.4 && g.track_peak < 0.6);
    bool gain = false, peak = false;
    for (const auto& kv : flakepp::replaygain::render_tags(g)) {
        if (kv.first == "REPLAYGAIN_TRACK_GAIN") gain = true;
        if (kv.first == "REPLAYGAIN_TRACK_PEAK") peak = true;
    }
    SELF_CHECK(gain && peak);
}
} // namespace
int run_self_tests() {
    std::printf("flakepp self-test: running built-in regression tests...\n");
    struct Test { const char* name; void (*fn)(); };
    const Test tests[] = {
        {"bitstream_roundtrip",  test_bitstream_roundtrip},
        {"zigzag",               test_zigzag},
        {"md5",                  test_md5},
        {"encode_decode_mono",   [] { test_roundtrip(1, 4096, 42); }},
        {"encode_decode_stereo", [] { test_roundtrip(2, 2048, 7); }},
        {"simd_equivalence",     test_simd_equivalence},
        {"metadata_roundtrip",   test_metadata_roundtrip},
        {"ogg_roundtrip",        test_ogg_roundtrip},
        {"lpc_basic",            test_lpc_basic},
        {"replaygain_render",    test_replaygain_render},
    };
    for (const auto& t : tests) {
        const int before = g_failures;
        try { t.fn(); }
        catch (const std::exception& e) {
            std::fprintf(stderr, "  FAIL %s: %s\n", t.name, e.what());
            ++g_failures;
        }
        std::printf("  [%s] %s\n", (g_failures == before) ? " OK " : "FAIL", t.name);
    }
    if (g_failures == 0) {
        std::printf("\nself-test: ALL PASSED (%d tests)\n",
                    static_cast<int>(sizeof(tests) / sizeof(tests[0])));
        return 0;
    }
    std::fprintf(stderr, "\nself-test: %d FAILURE(S)\n", g_failures);
    return 1;
}
} // namespace flakepp::cli
