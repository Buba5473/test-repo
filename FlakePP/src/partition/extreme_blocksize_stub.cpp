// Flake++ — extreme_blocksize_stub.cpp
// Fallback for partition_extreme() when FLAKEPP_ENABLE_EXTREME_BLOCKSIZE
// is OFF (the CMake default). Exactly one of this TU and
// extreme_blocksize.cpp contributes a definition.
//
// zhao-b1-includes-outside-guard: include stays OUTSIDE the #ifndef so the
// TU is never empty (-Wpedantic forbids empty TUs; CI uses -Werror).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/partition.hpp"
#ifndef FLAKEPP_ENABLE_EXTREME_BLOCKSIZE
namespace flakepp::partition {
PartitionResult partition_extreme(std::span<const i32>,
                                  const PartitionConfig&,
                                  const lpc::SearchConfig&) {
    throw FormatError(
        "partition_extreme: extreme block-size search is disabled in this "
        "build; rebuild with -DFLAKEPP_ENABLE_EXTREME_BLOCKSIZE=ON "
        "(Zhao-2007 interval DP; hours of CPU per minute of audio)");
}
} // namespace flakepp::partition
#endif
