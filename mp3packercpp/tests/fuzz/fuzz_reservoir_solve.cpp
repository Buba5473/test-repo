// libFuzzer: reservoir solver on synthetic (need, slot) bit patterns.
// License: MIT
#include "core/bit_reservoir.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    using namespace mp3packer::core;
    const std::size_t n = std::min<std::size_t>(size / 4, 128);
    std::vector<FrameInput> in(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t o = i * 4;
        const std::uint32_t need =
            static_cast<std::uint32_t>(data[o]) |
            (static_cast<std::uint32_t>(data[o + 1]) << 8);
        const std::uint32_t slot =
            static_cast<std::uint32_t>(data[o + 2]) |
            (static_cast<std::uint32_t>(data[o + 3]) << 8);
        in[i].main_data_bits       = BitCount{(need & 0x7FFu) * 8u};
        in[i].slot_bits            = BitCount{(slot & 0x7FFu) * 8u};
        in[i].max_main_data_begin  = ((need >> 12) & 1u) ? 255u : 511u;
        in[i].forces_flush         = ((slot >> 15) & 1u) != 0u;
        in[i].reservoir_hint       = static_cast<std::int16_t>(
            static_cast<std::int32_t>(need >> 13) - 3);
    }
    BitReservoirSolver solver;
    if (solver.can_satisfy(std::span<const FrameInput>{in})) {
        auto rc = solver.solve(std::span<const FrameInput>{in});
        if (rc.has_value()) {
            for (const auto& o : *rc) {
                if ((o.borrowed_bits.value & 7u) != 0) __builtin_trap();
            }
        }
    }
    return 0;
}