// ============================================================================
//  mp3packercpp — libFuzzer harness for frame probe parsing
//  ---------------------------------------------------------------------------
//  parse_side_info() lives in parse.cpp's anonymous namespace and
//  is not directly callable from a fuzz target. This harness
//  exercises the closest public surface:
//
//      Mp3Parser::probe_first_frame()
//      FrameHeader::from_bytes()
//
//  The full side-info parse path is fuzzed indirectly through
//  fuzz_frame_decode (which reaches parse_side_info via
//  decode_frame).
//
// ============================================================================

#include "core/frame_packer.hpp"
#include "core/parse.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

using namespace mp3packer::core;

extern "C" int
LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size < 2) return 0;

    // Пробуем сконструировать синтетический header и подать
    // оставшиеся байты в BitReader.
    FrameHeader h{};
    h.version        = ((data[0] >> 7) & 1u) ? MpegVersion::Mpeg1
                                             : MpegVersion::Mpeg2;
    h.layer          = MpegLayer::Layer3;
    h.has_crc        = (data[0] & 1u) != 0;
    h.bitrate_idx    = 1;   // минимальный валидный
    h.samplerate_idx = 0;
    h.padding        = false;
    h.mode           = (data[1] & 1u) ? ChannelMode::Mono
                                      : ChannelMode::Stereo;

    // Payload (data+2..size) is fed indirectly through
    // probe_first_frame below; no separate BitReader is needed here.

    // parse_side_info() lives in parse.cpp's anonymous namespace
    // and is not callable here. We exercise the public surface:
    // probe_first_frame() (full header validation) and
    // FrameHeader::from_bytes() (raw header). Side-info syntax
    // is covered indirectly by fuzz_frame_decode (full stream
    // parse), which reaches parse_side_info via decode_frame.
    (void)Mp3Parser::probe_first_frame(ByteView{data, size});

    // Дополнительно: валидируем сам header через from_bytes.
    if (size >= 4) {
        std::array<std::uint8_t, 4> hdr{
            data[0], data[1], data[2], data[3]};
        (void)FrameHeader::from_bytes(
            std::span<const std::uint8_t, 4>{hdr});
    }

    return 0;
}