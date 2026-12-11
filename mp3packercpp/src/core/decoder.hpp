// ============================================================================
//  mp3packercpp — Internal minimp3 wrapper (test / verification only)
//  ---------------------------------------------------------------------------
//  A thin, allocation-bounded wrapper around minimp3, used by tests to
//  verify that optimized output decodes to bit-identical PCM. Compiled into
//  mp3packercore unconditionally:
//
//    * When MP3PACKER_HAVE_MINIMP3=1 (see CMakeLists.txt —
//      -DMP3PACKER_FETCH_MINIMP3=ON or a pre-placed minimp3.h),
//      decode_mp3_to_pcm16() returns the decoded samples.
//
//    * When MP3PACKER_HAVE_MINIMP3=0, it returns DecodeError::Unsupported.
//      Callers should probe with a decode_mp3_to_pcm16(ByteView{}) call and
//      GTEST_SKIP when the result is Unsupported.
//
//  This design centralises the MINIMP3_IMPLEMENTATION define in exactly one
//  translation unit. The previous arrangement duplicated it across every
//  test file that needed PCM decoding — adding a second source broke the
//  build with duplicate-symbol errors from mp3dec_init / mp3dec_decode_frame.
//
//  Production code (CLI, optimizer) never calls decode_mp3_to_pcm16().
//  The wrapper exists so tests can compare decoded PCM without pulling
//  external decoders into the build.
// ============================================================================

#ifndef MP3PACKER_CORE_DECODER_HPP
#define MP3PACKER_CORE_DECODER_HPP

#include <cstdint>
#include <expected>
#include <string_view>
#include <vector>

#include "core/types.hpp"

namespace mp3packer::core {

enum class DecodeError : u8 {
    Ok = 0,
    EmptyInput,
    NoFramesDecoded,
    Unsupported,       // minimp3 not available in this build
    OutOfMemory,
    Internal,
};

[[nodiscard]] constexpr std::string_view
to_string(DecodeError e) noexcept
{
    switch (e) {
        case DecodeError::Ok:              return "ok";
        case DecodeError::EmptyInput:      return "empty input";
        case DecodeError::NoFramesDecoded: return "no frames decoded";
        case DecodeError::Unsupported:     return "minimp3 not available";
        case DecodeError::OutOfMemory:     return "out of memory";
        case DecodeError::Internal:        return "internal error";
    }
    return "unknown";
}

struct DecodedPcm {
    std::vector<std::int16_t> samples;  // interleaved L,R,L,R,...
    int sample_rate{0};
    int channels{0};
};

/// Is a real decoder compiled in?
///
/// Replaces the "call decode_mp3_to_pcm16(ByteView{}) and inspect
/// the error" probe idiom: callers (tests, tools) can now ask the
/// question directly, without relying on an empty-input side effect.
[[nodiscard]] bool decoder_available() noexcept;

/// Decode an MP3 byte stream into interleaved 16-bit PCM.
/// Never throws; allocation failures become DecodeError::OutOfMemory.
[[nodiscard]] std::expected<DecodedPcm, DecodeError>
decode_mp3_to_pcm16(ByteView mp3_bytes) noexcept;

} // namespace mp3packer::core

#endif // MP3PACKER_CORE_DECODER_HPP