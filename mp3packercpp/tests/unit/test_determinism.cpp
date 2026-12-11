// ============================================================================
//  Determinism tests — parallel vs serial must produce byte-identical output.
//  ---------------------------------------------------------------------------
//  The Huffman recompression stage partitions the frame vector across
//  worker threads (run_huffman_recompression). If any stage accidentally
//  introduces an order-dependent mutation, --serial and --jobs N would
//  diverge. This test locks in byte-identity as a hard invariant.
//
//  Idempotency is also checked: repacking an already-optimized stream
//  must not grow it further. A regression here usually means a stale
//  reservoir state or a non-deterministic table selection.
//
//  License: MIT
// ============================================================================

#include "core/optimizer.hpp"
#include "core/frame_packer.hpp"
#include "synthetic_frame.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

using namespace mp3packer;
using namespace mp3packer::core;
using mp3packer::test::make_frame;

using mp3packer::test::make_stream;

TEST(Determinism, HuffmanParallelMatchesSerial)
{
    const auto bytes = make_stream(50);

    OptimizerConfig base;
    base.output_mode         = OutputMode::Preserve;
    base.huffman.brute_force = false;
    base.threads             = 1;

    Mp3Optimizer opt1{base};
    auto r1 = opt1.optimize(ByteView{bytes});
    ASSERT_TRUE(r1.has_value()) << to_string(r1.error());

    for (u32 n : {2u, 4u, 8u}) {
        OptimizerConfig cfg = base;
        cfg.threads = n;
        Mp3Optimizer optn{cfg};
        auto rn = optn.optimize(ByteView{bytes});
        ASSERT_TRUE(rn.has_value()) << "threads=" << n;
        ASSERT_EQ(r1->output.size(), rn->output.size())
            << "threads=" << n;
        for (std::size_t i = 0; i < r1->output.size(); ++i) {
            ASSERT_EQ(r1->output[i], rn->output[i])
                << "threads=" << n << " byte " << i;
        }
    }
}

TEST(Determinism, RepackIsIdempotent)
{
    const auto bytes = make_stream(20);

    OptimizerConfig cfg;
    cfg.output_mode         = OutputMode::Preserve;
    cfg.huffman.brute_force = true;

    Mp3Optimizer opt{cfg};
    auto r1 = opt.optimize(ByteView{bytes});
    ASSERT_TRUE(r1.has_value());

    Mp3Optimizer opt2{cfg};
    auto r2 = opt2.optimize(ByteView{r1->output});
    ASSERT_TRUE(r2.has_value());

    // Second pass must not grow the output. It may shrink slightly if
    // the optimizer finds additional headroom on the already-optimized
    // stream (in practice it usually converges after one pass).
    EXPECT_LE(r2->output.size(), r1->output.size());
}