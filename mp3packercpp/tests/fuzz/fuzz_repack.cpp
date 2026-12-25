// libFuzzer: end-to-end optimizer pipeline on arbitrary bytes.
// License: MIT
#include "core/optimizer.hpp"
#include <cstddef>
#include <cstdint>
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size > 32768) return 0;
    mp3packer::core::OptimizerConfig cfg;
    cfg.huffman.brute_force   = (size & 1u) != 0u;
    cfg.enable_fill_reservoir = (size & 2u) != 0u;
    cfg.enable_frame_shrinking = (size & 8u) != 0u;
    cfg.bitrate_ctrl.placement = (size & 4u) != 0u
        ? mp3packer::core::PlacementPolicy::PushForward
        : mp3packer::core::PlacementPolicy::Balanced;
    cfg.packer.streamable     = (size & 16u) != 0u;
    cfg.max_frames            = 32;
    mp3packer::core::Mp3Optimizer opt{cfg};
    (void)opt.optimize(mp3packer::ByteView{data, size});
    return 0;
}