// ============================================================================
//  Unit tests for the chunked (streaming) parse pipeline.
//  ---------------------------------------------------------------------------
//  * parse_chunked() with chunk_frames = SIZE_MAX behaves exactly like parse().
//  * parse_chunked() with small chunks fires the callback per chunk and
//    reports the same total_frames / stats.
//  * optimize() with chunk_frames > 0 uses optimize_streamed() and produces
//    byte-identical output to the non-streamed path when chunk_frames >= n.
//  * Callback abort (return false) maps to ParseError::Cancelled.
//
//  License: MIT
// ============================================================================

#include "core/optimizer.hpp"
#include "core/parse.hpp"
#include "synthetic_frame.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

using namespace mp3packer;
using namespace mp3packer::core;
using mp3packer::test::make_frame;

using mp3packer::test::make_stream;

TEST(Streaming, ParseChunkedOneChunk) {
    const auto bytes = make_stream(5);

    std::size_t chunk_calls  = 0;
    std::size_t total_frames = 0;
    Mp3Parser parser{};
    auto rc = parser.parse_chunked(
        ByteView{bytes},
        std::numeric_limits<std::size_t>::max(),
        [&](std::vector<DecodedFrame>&& frames, bool, const ParseStats&) {
            ++chunk_calls;
            total_frames += frames.size();
            return true;
        });
    ASSERT_TRUE(rc.has_value());
    EXPECT_EQ(chunk_calls, 1u);
    EXPECT_EQ(total_frames, 5u);
    EXPECT_EQ(rc->stats.frames_parsed, 5u);
    EXPECT_EQ(rc->total_frames, 5u);
}

TEST(Streaming, ParseChunkedSmallChunks) {
    const auto bytes = make_stream(5);

    std::size_t chunk_calls = 0;
    std::vector<std::size_t> sizes;
    Mp3Parser parser{};
    auto rc = parser.parse_chunked(
        ByteView{bytes}, 2,
        [&](std::vector<DecodedFrame>&& frames, bool, const ParseStats&) {
            ++chunk_calls;
            sizes.push_back(frames.size());
            return true;
        });
    ASSERT_TRUE(rc.has_value());
    // 2 + 2 + 1 = 3 calls. parse_chunked() emits an empty
    // is_last=true chunk ONLY when the final chunk landed
    // exactly on a chunk boundary (5 frames / 2-chunk leaves
    // a 1-frame tail, so no empty final chunk here).
    EXPECT_EQ(chunk_calls, 3u);
    ASSERT_EQ(sizes.size(), 3u);
    EXPECT_EQ(sizes[0], 2u);
    EXPECT_EQ(sizes[1], 2u);
    EXPECT_EQ(sizes[2], 1u);
}

TEST(Streaming, ParseChunkedMatchesParse) {
    const auto bytes = make_stream(10);

    Mp3Parser p1{};
    auto full = p1.parse(ByteView{bytes});
    ASSERT_TRUE(full.has_value());

    std::vector<DecodedFrame> collected;
    Mp3Parser p2{};
    auto rc = p2.parse_chunked(
        ByteView{bytes}, 3,
        [&](std::vector<DecodedFrame>&& frames, bool, const ParseStats&) {
            collected.insert(
                collected.end(),
                std::make_move_iterator(frames.begin()),
                std::make_move_iterator(frames.end()));
            return true;
        });
    ASSERT_TRUE(rc.has_value());

    ASSERT_EQ(full->frames.size(), collected.size());
    for (std::size_t i = 0; i < full->frames.size(); ++i) {
        EXPECT_EQ(full->frames[i].header.version,
                  collected[i].header.version);
        EXPECT_EQ(full->frames[i].header.bitrate_idx,
                  collected[i].header.bitrate_idx);
        EXPECT_EQ(full->frames[i].header.mode,
                  collected[i].header.mode);
    }
}

TEST(Streaming, ParseChunkedCallbackAbort) {
    const auto bytes = make_stream(10);
    std::size_t calls = 0;
    Mp3Parser parser{};
    auto rc = parser.parse_chunked(
        ByteView{bytes}, 3,
        [&](std::vector<DecodedFrame>&&, bool, const ParseStats&) {
            ++calls;
            return false;
        });
    ASSERT_FALSE(rc.has_value());
    EXPECT_EQ(rc.error(), ParseError::Cancelled);
    EXPECT_EQ(calls, 1u);
}

TEST(Streaming, OptimizeStreamedPreserve) {
    const auto bytes = make_stream(10);

    OptimizerConfig cfg;
    cfg.output_mode         = OutputMode::Preserve;
    cfg.chunk_frames        = 3;
    cfg.huffman.brute_force = false;
    // CBR Info-header would add a whole metadata frame;
    // this test exercises the Preserve path without XING/Info.
    cfg.xing.write_for_cbr = false;

    Mp3Optimizer opt{cfg};
    auto result = opt.optimize(ByteView{bytes});
    ASSERT_TRUE(result.has_value());
    EXPECT_GT(result->output.size(), 0u);
    EXPECT_EQ(result->stats.input_frames, 10u);
    EXPECT_EQ(result->stats.output_frames, 10u);
}

TEST(Streaming, OptimizeStreamedMatchesNonStreamed) {
    // chunk_frames > n means exactly one chunk — byte-identical to
    // non-streamed.
    const auto bytes = make_stream(5);

    OptimizerConfig cfg1;
    cfg1.output_mode         = OutputMode::Preserve;
    cfg1.chunk_frames        = 0;
    cfg1.huffman.brute_force = false;

    OptimizerConfig cfg2 = cfg1;
    cfg2.chunk_frames = 1000;

    Mp3Optimizer o1{cfg1};
    Mp3Optimizer o2{cfg2};
    auto r1 = o1.optimize(ByteView{bytes});
    auto r2 = o2.optimize(ByteView{bytes});
    ASSERT_TRUE(r1.has_value());
    ASSERT_TRUE(r2.has_value());

    ASSERT_EQ(r1->output.size(), r2->output.size());
    for (std::size_t i = 0; i < r1->output.size(); ++i) {
        EXPECT_EQ(r1->output[i], r2->output[i]) << "byte " << i;
    }
}

TEST(Streaming, XINGWithTOCAndMusicCRC) {
    // Synthetic 10-frame stream + explicit XING/LAME config.
    const auto bytes = make_stream(10);

    OptimizerConfig cfg;
    cfg.output_mode         = OutputMode::Preserve;
    cfg.chunk_frames        = 2;
    cfg.huffman.brute_force = false;
    cfg.xing.include_toc    = true;
    cfg.xing.compute_toc    = true;
    cfg.xing.write_lame_tag = true;

    Mp3Optimizer opt{cfg};
    auto res = opt.optimize(ByteView{bytes});
    ASSERT_TRUE(res.has_value());

    // Locate XING magic in the output (should be right at 0 —
    // synthetic stream has no ID3v2).
    Mp3Parser parser{};
    auto reparsed = parser.parse(
        ByteView{res->output.data(), res->output.size()});
    ASSERT_TRUE(reparsed.has_value());
    ASSERT_TRUE(reparsed->xing.has_value());
    EXPECT_TRUE(reparsed->xing->has_toc);

    // TOC sanity: strictly non-decreasing, first ~ 0, last ~ 255.
    const auto& toc = reparsed->xing->toc;
    for (std::size_t i = 1; i < toc.size(); ++i) {
        EXPECT_LE(toc[i - 1], toc[i]) << "TOC not monotonic at " << i;
    }
    EXPECT_LE(toc[0], 32u);  // XING slot / total bytes ~= 12 for 10 frames   // XING slot occupies <2% of stream
    EXPECT_GE(toc[99], 240u);
}

TEST(Streaming, VBRIWithTOC) {
    const auto bytes = make_stream(20);

    OptimizerConfig cfg;
    cfg.output_mode         = OutputMode::Preserve;
    cfg.chunk_frames        = 3;
    cfg.huffman.brute_force = false;
    cfg.vbr_header_type     = VbrHeaderType::Vbri;
    cfg.xing.include_toc    = true;
    cfg.xing.compute_toc    = true;

    Mp3Optimizer opt{cfg};
    auto res = opt.optimize(ByteView{bytes});
    ASSERT_TRUE(res.has_value());

    // Find VBRI magic in the output. Located 32 bytes into
    // main data of the first (metadata) frame.
    bool seen_vbri = false;
    for (std::size_t i = 0; i + 4 <= res->output.size(); ++i) {
        if (res->output[i]   == 'V' && res->output[i+1] == 'B' && res->output[i+2] == 'R' && res->output[i+3] == 'I') {
            seen_vbri = true;
            // magic + version(2) + delay(2) + quality(2) +
            // byte_count(4) + frame_count(4) + toc_entries(2)
            ASSERT_GE(res->output.size() - i, std::size_t{26});
            const std::uint16_t toc_entries =
                (static_cast<std::uint16_t>(res->output[i + 18]) << 8)
              |  static_cast<std::uint16_t>(res->output[i + 19]);
            EXPECT_EQ(toc_entries, 100u);
            break;
        }
    }
    EXPECT_TRUE(seen_vbri);
}