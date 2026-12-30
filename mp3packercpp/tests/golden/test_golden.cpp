// mp3packercpp — golden PCM round-trip tests
#include <gtest/gtest.h>
#include "cli/self_test_corpus.hpp"
#include "core/optimizer.hpp"
#include "core/decoder.hpp"
#include "core/verify_report.hpp"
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
    ASSERT_TRUE(a.has_value()) << to_string(a.error());
    ASSERT_TRUE(b.has_value()) << to_string(b.error());
    std::vector<std::int16_t> ta = a->samples;
    std::vector<std::int16_t> tb = b->samples;
    cli::selftest::drop_metadata_silence(ta, tb, a->sample_rate, a->channels);
    if (ta != tb) {
        // Actionable diff instead of two truncated {0,0,...} dumps:
        // sizes, first differing sample, its frame/channel — the same
        // machinery the self-test PCM stage uses. "length differs only"
        // with delta = N*1152*ch points at a metadata (XING) frame,
        // an in-frame diff points at the encode side.
        const auto pd = pcm_diff(ta.data(), ta.size(), tb.data(), tb.size());
        char buf[384];
        const unsigned spf =
            (a->sample_rate > 0 && a->sample_rate <= 24000) ? 576u : 1152u;
        const auto n = format_pcm_diff(pd, pcm_channels_of(*a), spf,
                                       buf, sizeof buf);
        ADD_FAILURE() << std::string(buf, n)
            << " | in=" << a->samples.size() << " out=" << b->samples.size()
            << " samples, sr=" << a->sample_rate << "/" << b->sample_rate
            << ", ch=" << a->channels << "/" << b->channels;
    }
}