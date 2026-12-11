// ============================================================================
//  mp3packercpp — Data placement policy
//  ---------------------------------------------------------------------------
//  Single source of truth for `PlacementPolicy`, previously defined inside
//  `bit_reservoir.hpp`. Extracted to break a circular include chain:
//
//      bitrate_ctrl.hpp  ->  vbr_cbr.hpp  ->  bit_reservoir.hpp
//
//  `BitrateCtrlConfig`, `VbrToCbrConfig`, and `CbrToVbrConfig` all carry a
//  `PlacementPolicy` field. Before the extraction they only saw it because
//  `bit_reservoir.hpp` was reached transitively through `vbr_cbr.hpp`; any
//  reordering of includes could silently break compilation.
//
//  This header depends only on `core/types.hpp`, so it is safe to include
//  from anywhere in the dependency graph.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_PLACEMENT_HPP
#define MP3PACKER_CORE_PLACEMENT_HPP

#include <string_view>

#include "core/types.hpp"

namespace mp3packer::core {

// ============================================================================
//  Placement policy
// ============================================================================
//
//  Defines how a frame's surplus capacity is handled:
//
//    Balanced     — solver decides per-frame (default).
//    PushForward  — surplus goes to the reservoir for later frames (-R).
//    PushBackward — surplus is consumed as padding immediately (-r).
//
//  The policy is translated into a ReservoirConfig (see
//  make_reservoir_config in bit_reservoir.hpp) and a per-frame hint
//  (see compute_reservoir_hint_bytes).
//
enum class PlacementPolicy : u8 {
    Balanced     = 0,
    PushForward  = 1,
    PushBackward = 2,
};

[[nodiscard]] constexpr std::string_view
to_string(PlacementPolicy p) noexcept
{
    switch (p) {
        case PlacementPolicy::Balanced:     return "balanced";
        case PlacementPolicy::PushForward:  return "push-forward";
        case PlacementPolicy::PushBackward: return "push-backward";
    }
    return "?";
}

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_PLACEMENT_HPP