// mp3packercpp — golden PCM round-trip tests
#include <gtest/gtest.h>
#include "cli/self_test_corpus.hpp"
#include "core/optimizer.hpp"
#include "core/decoder.hpp"
using namespace mp3packer;
using namespace mp3packer::core;
TEST(Golden, PcmIdentityOnSyntheticStream) {
    if (!decoder_available()) GTEST_SKIP() << "minimp3 not compiled in";
    cli::selftest::FrameSpec s;
    s.big_values = 48; s.table = 7; s.table_b = 7; s.count1_quads = 8;
    std::vector<cli::selftest::FrameSpec> specs(8, s);
    for (usize i = 0; i < specs.size(); ++i)
        specs[i].seed = 1000u + static_cast<u32>(i) * 7919u;
    const auto in = cli::selftest::make_stream(specs);
    ASSERT_FALSE(in.empty());
    OptimizerConfig cfg; cfg.verify_round_trip = true;
    Mp3Optimizer opt{cfg};
    auto out = opt.optimize(ByteView{in});
    ASSERT_TRUE(out.has_value());
    auto a = decode_mp3_to_pcm16(ByteView{in});
    auto b = decode_mp3_to_pcm16(ByteView{out->output});
    ASSERT_TRUE(a.has_value() && b.has_value());
    EXPECT_EQ(a->samples, b->samples);
}