// Flake++ — frame.hpp
// Shared FLAC frame parsing: header + subframe traversal. Extracted so
// that encoder verification and the recompressor decoder use the same
// code path (no duplicated parsing logic).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <cstddef>
#include <span>

namespace flakepp::frame {

// Sentinel for "not found" / "malformed".
inline constexpr std::size_t npos = static_cast<std::size_t>(-1);

struct Header {
    int  block_size = 0;
    int  sample_rate = 0;
    int  channels = 0;
    int  chan_code = 0;          // 0..7 independent, 8/9/10 stereo
    int  bits_per_sample = 0;
    u64  number = 0;
    bool variable_blocking = false;
};

// Parse the frame header. `br` must be positioned at the 14-bit sync code.
// Throws FormatError on malformed input.
Header parse_header(BitReader& br, int stream_bps);

// Skip all subframes of a frame. `br` must be positioned immediately
// after the header (i.e. after the CRC-8 byte).
void skip_subframes(BitReader& br, const Header& h);

// Read the trailing CRC-16 (aligns to byte boundary first).
u16 read_crc16(BitReader& br);

// Locate the end of the frame that starts at byte offset `start` in
// `data`. Returns the offset just past the CRC-16, or `npos` on failure.
std::size_t find_frame_end(const u8* data, std::size_t size,
                           std::size_t start, int stream_bps);

// Scan frames starting at `audio_start` and report their min/max
// byte sizes. Returns {0, 0, 0} when no frame was found. Used by the
// seekable stream writer and by recompression after frame reuse to
// refresh STREAMINFO's min/max frame size fields.
struct FrameSizeRange {
    u32 min_size = 0;
    u32 max_size = 0;
    std::size_t scanned = 0;
};

FrameSizeRange scan_frame_sizes(std::span<const u8> data,
                                std::size_t audio_start,
                                int stream_bps);

} // namespace flakepp::frame

// ---------------------------------------------------------------------------
// buffering the whole FLAC stream: feed() accepts arbitrary chunks,
// next_frame() yields the bytes of one complete frame.
//
// Compaction runs in feed(), not in next_frame(), so any span returned
// by next_frame() remains valid until the next feed() call.
//
// Invalid input (no sync, CRC mismatch) is not fatal: next_frame()
// returns std::nullopt, callers should treat this as "stream corrupt"
// or "need more bytes".
// ---------------------------------------------------------------------------
// Headers that FrameScanner needs but core.hpp does not guarantee
// transitively. Idempotent — header guards make repeats free.
#include <optional>
#include <vector>

namespace flakepp::frame {

class FrameScanner {
public:
    explicit FrameScanner(int stream_bps = 16) noexcept
        : stream_bps_(stream_bps) {}

    void feed(std::span<const u8> data);

    std::optional<std::span<const u8>> next_frame();

    bool consumed_all() const noexcept { return pos_ >= buf_.size(); }
    std::size_t buffered() const noexcept { return buf_.size() - pos_; }
    // FUTURE-API: scanner introspection (stream_bps / bytes_discarded);
    // stable public surface, not consumed by the codec itself.
int stream_bps() const noexcept { return stream_bps_; }
    // FUTURE-API: scanner diagnostics for external tools.
std::size_t frames_emitted() const noexcept { return frames_emitted_; }
    std::size_t bytes_discarded() const noexcept { return bytes_discarded_; }

private:
    std::vector<u8> buf_;
    std::size_t     pos_ = 0;
    int             stream_bps_ = 16;
    std::size_t     frames_emitted_ = 0;
    std::size_t     bytes_discarded_ = 0;
};

} // namespace flakepp::frame