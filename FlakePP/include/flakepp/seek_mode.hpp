// Flake++ — seek_mode.hpp
// Seek precision modes (Symphonia-inspired). Shared by StreamingDecoder
// and Demuxer so callers can use one vocabulary across the two APIs.
//
//   Fast      — seek to the nearest preceding frame boundary (or
//               index point). Cheapest; caller may need to skip
//               a remainder to land on the exact target sample.
//   Accurate  — Fast + verify the resulting position exactly equals
//               the target. If the target falls inside a frame (so
//               exact positioning is impossible for whole-frame
//               codecs), the seek is reported as failed:
//                 - StreamingDecoder: seek_failed() == true
//                 - Demuxer: FormatError thrown
//
// Neither mode changes the FLAC bitstream; both operate on the
// container/index layer only.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace flakepp {

enum class SeekMode {
    Accurate = 0,
    Fast     = 1,
};

} // namespace flakepp
