// ============================================================================
//  mp3packercpp — Internal minimp3 wrapper (implementation)
//  ---------------------------------------------------------------------------
//  See decoder.hpp for rationale and semantics.
//
//  Compilation modes:
//    MP3PACKER_HAVE_MINIMP3=1  → real minimp3-backed implementation.
//    MP3PACKER_HAVE_MINIMP3=0  → stub returning DecodeError::Unsupported.
// ============================================================================

#include "core/decoder.hpp"
#include <algorithm>
#include <limits>

#if defined(MP3PACKER_HAVE_MINIMP3) && MP3PACKER_HAVE_MINIMP3

// This is the only translation unit that defines MINIMP3_IMPLEMENTATION.
// Any other TU that includes minimp3.h must do so *without* this define
// (declarations only). The CMake build only links minimp3 into the core
// library; tests use decode_mp3_to_pcm16() instead of including minimp3.h
// directly.
#define MINIMP3_IMPLEMENTATION
// NOTE: minimp3 picks the sample type by DEFINEDNESS of
// MINIMP3_FLOAT_OUTPUT (defined => float, undefined => int16_t),
// NOT by its value. The historical "#define MINIMP3_FLOAT_OUTPUT 0"
// therefore requested float output and broke mp3dec_decode_frame()
// (cannot convert short int* to float*). Leave it undefined to keep
// int16_t samples, matching DecodedPcm::samples.
#include "minimp3.h"
// Loud guard against upstream semantics drift.
static_assert(std::is_same_v<mp3d_sample_t, std::int16_t>,
    "minimp3 must provide int16 samples; do not define MINIMP3_FLOAT_OUTPUT");

namespace mp3packer::core {

bool decoder_available() noexcept { return true; }

std::expected<DecodedPcm, DecodeError>
decode_mp3_to_pcm16(ByteView mp3_bytes) noexcept
{
    if (mp3_bytes.empty()) {
        return std::unexpected(DecodeError::EmptyInput);
    }

    mp3dec_t dec;
    mp3dec_init(&dec);

    constexpr int kFrameMax = MINIMP3_MAX_SAMPLES_PER_FRAME;
    std::vector<std::int16_t> frame;
    try {
        frame.resize(kFrameMax);
    } catch (...) {
        return std::unexpected(DecodeError::OutOfMemory);
    }

    DecodedPcm out;
    std::size_t offset = 0;
    bool any = false;

    try {
        while (offset < mp3_bytes.size()) {
            mp3dec_frame_info_t info{};
            const int samples = mp3dec_decode_frame(
                &dec,
                mp3_bytes.data() + offset,
                static_cast<int>(std::min<std::size_t>(
    mp3_bytes.size() - offset,
    static_cast<std::size_t>(std::numeric_limits<int>::max()))),
                frame.data(),
                &info);
            if (info.frame_bytes == 0) break;
            offset += static_cast<std::size_t>(info.frame_bytes);
            if (samples > 0) {
                out.sample_rate = info.hz;
                out.channels    = info.channels;
                out.samples.insert(
                    out.samples.end(),
                    frame.begin(),
                    frame.begin() + samples * info.channels);
                any = true;
            }
        }
    } catch (...) {
        return std::unexpected(DecodeError::OutOfMemory);
    }

    if (!any) return std::unexpected(DecodeError::NoFramesDecoded);
    return out;
}

} // namespace mp3packer::core

#else // !MP3PACKER_HAVE_MINIMP3
// Intentional compile-time stub: PCM verification is optional.
// Tests probe decoder_available() and skip when Unsupported.

namespace mp3packer::core {

bool decoder_available() noexcept { return false; }

std::expected<DecodedPcm, DecodeError>
decode_mp3_to_pcm16(ByteView /*mp3_bytes*/) noexcept
{
    return std::unexpected(DecodeError::Unsupported);
}

} // namespace mp3packer::core

#endif // MP3PACKER_HAVE_MINIMP3