// ============================================================================
//  PCM-level round-trip test via the internal minimp3 wrapper.
//  ---------------------------------------------------------------------------
//  Structural verification (golden/test_roundtrip.cpp) confirms that the
//  Huffman coefficients, side-info and scalefactors survive re-packing.
//  PCM-level verification confirms that the *decoded audio* is identical
//  sample-by-sample. Both are valuable; this file covers the latter.
//
//  Uses core/decoder.hpp — a thin wrapper over minimp3 that lives in
//  mp3packercore. When minimp3 is not available
//  (MP3PACKER_FETCH_MINIMP3=OFF and no third_party/minimp3/minimp3.h),
//  the wrapper returns DecodeError::Unsupported and this test is
//  skipped at runtime.
//
//  MINIMP3_IMPLEMENTATION is defined in exactly one place — src/core/
//  decoder.cpp — which eliminates the duplicate-symbol hazard that
//  would otherwise appear if a second test file added it.
// ============================================================================

#include "core/decoder.hpp"
#include "core/file_io.hpp"
#include "core/optimizer.hpp"

#include <gtest/gtest.h>

#include <filesystem>

namespace fs = std::filesystem;
using namespace mp3packer;
using namespace mp3packer::core;

TEST(PcmRoundTrip, CorpusSampleBySample)
{
    const fs::path dir{"testdata"};
    if (!fs::exists(dir) || !fs::is_directory(dir)) {
        GTEST_SKIP() << "testdata/ not present";
    }

    // Quick probe: is the internal decoder compiled with real minimp3?
    if (!decoder_available()) {
GTEST_SKIP() << "minimp3 not available "
"(configure with -DMP3PACKER_FETCH_MINIMP3=ON)";
}

    std::size_t checked = 0;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (entry.path().extension() != ".mp3") continue;

        auto read = file_io::read_file_bytes(entry.path());
        if (!read.ok) continue;

        OptimizerConfig cfg;
        cfg.verify_round_trip = true;
        Mp3Optimizer opt{cfg};
        auto res = opt.optimize(ByteView{read.data});
        if (!res.has_value()) continue;

        auto pcm_in  = decode_mp3_to_pcm16(ByteView{read.data});
        auto pcm_out = decode_mp3_to_pcm16(ByteView{res->output});
        if (!pcm_in.has_value() || !pcm_out.has_value()) continue;
        if (pcm_in->samples.empty() || pcm_out->samples.empty()) continue;

        ASSERT_EQ(pcm_in->sample_rate, pcm_out->sample_rate)
            << entry.path();
        ASSERT_EQ(pcm_in->channels, pcm_out->channels)
            << entry.path();
        ASSERT_EQ(pcm_in->samples.size(), pcm_out->samples.size())
            << entry.path();
        for (std::size_t i = 0; i < pcm_in->samples.size(); ++i) {
            ASSERT_EQ(pcm_in->samples[i], pcm_out->samples[i])
                << "sample " << i << " of " << entry.path();
        }
        ++checked;
    }
    if (checked == 0) {
        GTEST_SKIP() << "testdata/ contains no readable MP3 files";
    }
    SUCCEED() << "PCM-identical for " << checked << " file(s)";
}