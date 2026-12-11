#include "core/optimizer.hpp"
#include "synthetic_frame.hpp"
#include <gtest/gtest.h>
using namespace mp3packer;
using namespace mp3packer::core;
namespace {
OptimizerConfig base_cfg() {
OptimizerConfig cfg;
cfg.output_mode = OutputMode::Preserve;
cfg.xing.write_for_cbr = false;
cfg.verify_round_trip = true;
return cfg;
}
}
TEST(FrameShrink, ReducesSizeOfOverProvisionedStream) {
const auto bytes = mp3packer::test::make_stream(24);
auto cfg = base_cfg(); cfg.enable_frame_shrinking = true;
Mp3Optimizer opt{cfg};
auto r = opt.optimize(ByteView{bytes});
ASSERT_TRUE(r.has_value()) << to_string(r.error());
EXPECT_LT(r->output.size(), bytes.size());
EXPECT_GT(r->stats.frames_bitrate_lowered, 0u);
}
TEST(FrameShrink, DisabledKeepsInputLayout) {
const auto bytes = mp3packer::test::make_stream(24);
auto cfg = base_cfg(); cfg.enable_frame_shrinking = false;
Mp3Optimizer opt{cfg};
auto r = opt.optimize(ByteView{bytes});
ASSERT_TRUE(r.has_value()) << to_string(r.error());
EXPECT_EQ(r->stats.frames_bitrate_lowered, 0u);
EXPECT_EQ(r->output.size(), bytes.size());
}
TEST(FrameShrink, IdempotentOnAlreadyMinimalStream) {
const auto bytes = mp3packer::test::make_stream(16);
auto cfg = base_cfg();
Mp3Optimizer o1{cfg}; auto r1 = o1.optimize(ByteView{bytes});
ASSERT_TRUE(r1.has_value());
Mp3Optimizer o2{cfg}; auto r2 = o2.optimize(ByteView{r1->output});
ASSERT_TRUE(r2.has_value());
EXPECT_LE(r2->output.size(), r1->output.size());
}