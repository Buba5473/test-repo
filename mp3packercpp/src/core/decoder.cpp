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

#if defined(MP3PACKER_HAVE_MINIMP3) && MP3PACKER_HAVE_MINIMP3

// This is the only translation unit that defines MINIMP3_IMPLEMENTATION.
// Any other TU that includes minimp3.h must do so *without* this define
// (declarations only). The CMake build only links minimp3 into the core
// library; tests use decode_mp3_to_pcm16() instead of including minimp3.h
// directly.
#define MINIMP3_IMPLEMENTATION
#define MINIMP3_FLOAT_OUTPUT 0
#include "minimp3.h"

namespace mp3packer::core {

bool decoder_available() noexcept { return true; }

std::expected<DecodedPcm, DecodeError>
decode_mp3_to_pcm16(ByteView mp3_bytes) noexcept
{
    if (mp3_bytes.empty()) {
        return std::unexpected(DecodeError::EmptyInput);  // Descriptive error
    }

    mp3dec_t dec;
    mp3dec_init(&dec);

    constexpr int kFrameMax = MINIMP3_MAX_SAMPLES_PER_FRAME;
    std::vector<std::int16_t> frame;
    try {
        frame.resize(kFrameMax);
    } catch (...) {
        return std::unexpected(DecodeError::OutOfMemory);  // Descriptive error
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
                static_cast<int>(mp3_bytes.size() - offset),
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
        return std::unexpected(DecodeError::OutOfMemory);  // Descriptive error
    }

    if (!any) return std::unexpected(DecodeError::NoFramesDecoded);  // Descriptive error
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
    return std::unexpected(DecodeError::Unsupported);  // Descriptive error
}

} // namespace mp3packer::core

#endif // MP3PACKER_HAVE_MINIMP3