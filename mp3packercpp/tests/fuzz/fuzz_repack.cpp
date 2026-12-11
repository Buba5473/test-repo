// ============================================================================
//  libFuzzer harness for the full optimizer.
//  ---------------------------------------------------------------------------
//  Прогоняем произвольные байты через пайплайн оптимизации.
//  Цель — отсутствие паник и утечек.
//
//  License: MIT
// ============================================================================

#include "core/optimizer.hpp"

#include <cstddef>
#include <cstdint>

using namespace mp3packer::core;

extern "C" int
LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size < 16) return 0;

    OptimizerConfig cfg;
    cfg.enable_huffman_recompression = true;
    cfg.enable_reservoir_resolve     = true;
    cfg.huffman.brute_force          = false;

    Mp3Optimizer opt{cfg};
    (void)opt.optimize(ByteView{data, size});
    return 0;
}