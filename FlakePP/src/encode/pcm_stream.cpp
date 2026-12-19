// Flake++ — pcm_stream.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/pcm_stream.hpp"
#include "flakepp/core.hpp"
#include "flakepp/io/source.hpp"
#include "flakepp/intermediate/decoder.hpp"
#include "flakepp/intermediate/demuxer.hpp"
#include "flakepp/pcm_common.hpp"
#include "flakepp/pcm_header.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <vector>

namespace flakepp::pcm {
namespace {

std::size_t read_up_to(std::istream& in, std::span<u8> buf) {
    in.read(reinterpret_cast<char*>(buf.data()),
            static_cast<std::streamsize>(buf.size()));
    return static_cast<std::size_t>(in.gcount());
}

// ------------------------------------------------------------------
// Shared base: chunked PCM frame reader.
//
// WavReader and AiffReader differ only in:
//   * which pcm_header::parse_* fills the fields
//   * big_endian_ / signed_8bit_ flags for decode_sample
// The buffering loop, seek, and byte accounting are identical and
// live here. Each subclass is ~15 lines.
// ------------------------------------------------------------------
class ContainerReader : public StreamReader {
public:
    ~ContainerReader() override = default;

    [[nodiscard]] StreamInfo info() const noexcept override { return info_; }

    std::size_t read_frames(std::span<i32> out,
                            std::size_t frames) override {
        const std::size_t ch = static_cast<std::size_t>(info_.channels);
        const std::size_t bps = static_cast<std::size_t>(container_bits_ / 8);
        const std::size_t frame_bytes = ch * bps;
        const std::size_t want = frames * frame_bytes;
        const std::size_t avail = pcm_size_ - bytes_read_;
        const std::size_t take_bytes = std::min(want, avail);
        const std::size_t take_frames = take_bytes / frame_bytes;
        const std::size_t need = take_frames * frame_bytes;
        if (need == 0) return 0;
        scratch_.resize(need);
        if (read_up_to(in_, scratch_) != need) return 0;
        auto& buf = scratch_;
        bytes_read_ += need;
        const std::size_t total = take_frames * ch;
        for (std::size_t i = 0; i < total; ++i) {
            i32 s = pcm_common::decode_sample(
                buf.data() + i * bps, container_bits_,
                big_endian_, signed_8bit_);
            if (shift_ > 0) s >>= shift_;
            out[i] = s;
        }
        return take_frames;
    }

protected:
    // API-extension: Takes any seekable istream, enabling
    // in-memory decoding through io::Source (via
    // SourceIstream) and streaming from any source.
    explicit ContainerReader(std::istream& in) : in_(in) {}

    void seek_to_pcm() {
            in_.clear();
            in_.seekg(static_cast<std::streamoff>(pcm_offset_));
        }
    // Containers may declare size unknown (CAF mChunkSize == -1,
    // AU data_size == 0xFFFFFFFF). Measure once from the stream.
    void measure_unknown_pcm_size() {
    if (pcm_size_ != 0) return;
    const auto saved = in_.tellg();
    in_.clear();
    in_.seekg(0, std::ios::end);
    const auto end_pos = in_.tellg();
    if (end_pos != std::streampos(-1) &&
    end_pos > static_cast<std::streampos>(pcm_offset_)) {
    pcm_size_ = static_cast<std::size_t>(end_pos) - pcm_offset_;
    const std::size_t fb =
    static_cast<std::size_t>(container_bits_ / 8) *
    static_cast<std::size_t>(info_.channels);
    if (fb > 0) info_.total_frames = pcm_size_ / fb;
    }
    if (saved != std::streampos(-1)) {
    in_.clear();
    in_.seekg(saved);
    }
    }

    std::istream& in_;
    StreamInfo info_;
    std::size_t pcm_offset_ = 0;
    std::size_t pcm_size_   = 0;
    std::size_t bytes_read_ = 0;
    int         container_bits_ = 0;
    int         shift_ = 0;
    bool        big_endian_ = false;
    bool        signed_8bit_ = false;
    std::vector<u8> scratch_;
};

class WavReader final : public ContainerReader {
public:
    explicit WavReader(std::istream& in)
        : ContainerReader(in) {
        auto src = pcm_header::make_stream_source(in_);
        const auto hdr = pcm_header::parse_wav(*src);
        info_.channels        = hdr.channels;
        info_.bits_per_sample = hdr.valid_bits;
        info_.sample_rate     = hdr.sample_rate;
        info_.total_frames    = hdr.total_frames;
        info_.is_aiff         = false;
        pcm_offset_     = hdr.pcm_offset;
        pcm_size_       = hdr.pcm_size;
        container_bits_ = hdr.container_bits;
        shift_          = hdr.container_bits - hdr.valid_bits;
        big_endian_     = false;
        signed_8bit_    = false;
        seek_to_pcm();
    }
};

class AiffReader final : public ContainerReader {
public:
    explicit AiffReader(std::istream& in)
        : ContainerReader(in) {
        auto src = pcm_header::make_stream_source(in_);
        const auto hdr = pcm_header::parse_aiff(*src);
        info_.channels        = hdr.channels;
        info_.bits_per_sample = hdr.valid_bits;
        info_.sample_rate     = hdr.sample_rate;
        info_.total_frames    = hdr.total_frames;
        info_.is_aiff         = true;
        pcm_offset_     = hdr.pcm_offset;
        pcm_size_       = hdr.pcm_size;
        container_bits_ = ((hdr.valid_bits + 7) / 8) * 8;
        shift_          = container_bits_ - hdr.valid_bits;
        big_endian_     = !hdr.little_endian;
        signed_8bit_    = true;
        seek_to_pcm();
    }
};

class CafReader final : public ContainerReader {
public:
    explicit CafReader(std::istream& in)
        : ContainerReader(in) {
        auto src = pcm_header::make_stream_source(in_);
        const auto hdr = pcm_header::parse_caf(*src);
        info_.channels        = hdr.channels;
        info_.bits_per_sample = hdr.valid_bits;
        info_.sample_rate     = hdr.sample_rate;
        info_.total_frames    = hdr.total_frames;
        info_.is_aiff         = false;
        pcm_offset_     = hdr.pcm_offset;
        pcm_size_       = hdr.pcm_size;
        container_bits_ = hdr.container_bits;
        shift_          = hdr.container_bits - hdr.valid_bits;
        big_endian_     = hdr.big_endian;
        signed_8bit_    = hdr.signed_8bit;
        measure_unknown_pcm_size();
        seek_to_pcm();
    }
};

// AU (Sun/NeXT) and Wave64 were handled by read_pcm()/probe_pcm()
// but not by pcm::open(), so `encode --stream` failed on files the
// normal path accepted. Both reuse ContainerReader's buffering loop.
class AuReader final : public ContainerReader {
public:
explicit AuReader(std::istream& in) : ContainerReader(in) {
auto src = pcm_header::make_stream_source(in_);
const auto hdr = pcm_header::parse_au(*src);
info_.channels        = hdr.channels;
info_.bits_per_sample = hdr.container_bits;
info_.sample_rate     = hdr.sample_rate;
info_.total_frames    = hdr.total_frames;
info_.is_aiff         = false;
pcm_offset_     = hdr.pcm_offset;
pcm_size_       = hdr.pcm_size;
container_bits_ = hdr.container_bits;
shift_          = 0;
big_endian_     = hdr.big_endian;
signed_8bit_    = hdr.signed_8bit;
measure_unknown_pcm_size();
seek_to_pcm();
}
};

class Wave64Reader final : public ContainerReader {
public:
explicit Wave64Reader(std::istream& in) : ContainerReader(in) {
auto src = pcm_header::make_stream_source(in_);
const auto hdr = pcm_header::parse_wave64(*src);
info_.channels        = hdr.channels;
info_.bits_per_sample = hdr.valid_bits;
info_.sample_rate     = hdr.sample_rate;
info_.total_frames    = hdr.total_frames;
info_.is_aiff         = false;
pcm_offset_     = hdr.pcm_offset;
pcm_size_       = hdr.pcm_size;
container_bits_ = hdr.container_bits;
shift_          = hdr.container_bits - hdr.valid_bits;
big_endian_     = false;
signed_8bit_    = false;   // RIFF-family: unsigned 8-bit
seek_to_pcm();
}
};
} // namespace

namespace {

// Sniff the container magic and return the matching reader over `in`.
// `in` must be seekable: the factory reads 4 magic bytes, then
// rewinds so the concrete parser sees the file from offset 0.
// TypedFileOwnedReader — owns an ifstream + a typed reader (open_wav/open_aiff).
template <typename Reader>
class TypedFileOwnedReader final : public StreamReader {
    std::ifstream file_;
    std::unique_ptr<StreamReader> inner_;
public:
    explicit TypedFileOwnedReader(const std::filesystem::path& path)
        : file_(path, std::ios::binary) {
        if (!file_) throw IoError("pcm: cannot open " + path.string());
        inner_ = std::make_unique<Reader>(file_);
    }
    StreamInfo info() const noexcept override { return inner_->info(); }
    std::size_t read_frames(std::span<i32> o, std::size_t f) override {
        return inner_->read_frames(o, f);
    }
};

// PrefixedOwnedSource — replays consumed header bytes on pipes.
class PrefixedOwnedSource final : public io::Source {
public:
    PrefixedOwnedSource(std::unique_ptr<io::Source> owned,
                        io::Source& inner,
                        const u8* p, std::size_t len)
        : owned_(std::move(owned)), inner_(inner), prefix_len_(len) {
        std::memcpy(prefix_.data(), p, len);
    }
    std::size_t read(std::span<u8> dst) override {
        std::size_t copied = 0;
        if (prefix_pos_ < prefix_len_) {
            const std::size_t take =
                std::min(dst.size(), prefix_len_ - prefix_pos_);
            std::memcpy(dst.data(), prefix_.data() + prefix_pos_, take);
            prefix_pos_ += take;
            copied += take;
            dst = dst.subspan(take);
        }
        if (!dst.empty()) copied += inner_.read(dst);
        return copied;
    }
    std::size_t tell() override { return io::kUnknownSize; }
    void seek(std::size_t) override {
        throw IoError("PrefixedOwnedSource: non-seekable");
    }
    std::size_t size() const override { return io::kUnknownSize; }
    bool at_end() override {
        return prefix_pos_ >= prefix_len_ && inner_.at_end();
    }
private:
    std::unique_ptr<io::Source> owned_;
    io::Source& inner_;
    std::array<u8, 16> prefix_{};
    std::size_t prefix_len_ = 0;
    std::size_t prefix_pos_ = 0;
};
// SourceIstreamReader — owns Source + SourceIstream + PCM reader.
class SourceIstreamReader final : public StreamReader {
public:
    SourceIstreamReader(std::unique_ptr<io::Source> owned,
                        std::unique_ptr<io::SourceIstream> sis,
                        std::unique_ptr<StreamReader> inner)
        : owned_(std::move(owned)), sis_(std::move(sis)),
          inner_(std::move(inner)) {}
    StreamInfo info() const noexcept override { return inner_->info(); }
    std::size_t read_frames(std::span<i32> out, std::size_t f) override {
        return inner_->read_frames(out, f);
    }
private:
    std::unique_ptr<io::Source> owned_;
    std::unique_ptr<io::SourceIstream> sis_;
    std::unique_ptr<StreamReader> inner_;
};
// DemuxerStreamReader — streaming adapter over Demuxer/PacketDecoder.
class DemuxerStreamReader final : public StreamReader {
public:
    DemuxerStreamReader(std::unique_ptr<io::Source> owned_src,
                        io::Source& src_ref,
                        std::string_view hint)
        : owned_src_(std::move(owned_src)),
          demux_(intermediate::make_demuxer(src_ref, hint)) {
        demux_->open(src_ref);
        const auto tracks = demux_->tracks();
        if (tracks.empty()) {
            throw FormatError("pcm: demuxer found no audio tracks");
        }
        const auto& trk = tracks[0];
        if (trk.channels < 1 || trk.channels > 8) {
            throw FormatError("pcm: unsupported channel count");
        }
        info_.channels        = trk.channels;
        info_.bits_per_sample = trk.bits_per_sample;
        info_.sample_rate     = trk.sample_rate;
        info_.total_frames    = trk.total_frames;
        info_.is_aiff         = false;
        ch_ = static_cast<std::size_t>(trk.channels);
        decoder_ = intermediate::make_packet_decoder(trk.codec);
        decoder_->configure(trk);
    }
    StreamInfo info() const noexcept override { return info_; }
    std::size_t read_frames(std::span<i32> out,
                            std::size_t f) override {
        if (f == 0 || ch_ == 0) return 0;
        const std::size_t want = f * ch_;
        std::size_t written = 0;
        while (written < want) {
            if (stash_pos_ < stash_.size()) {
                const std::size_t avail = stash_.size() - stash_pos_;
                const std::size_t take = std::min(want - written, avail);
                std::memcpy(out.data() + written,
                            stash_.data() + stash_pos_,
                            take * sizeof(i32));
                written += take;
                stash_pos_ += take;
                continue;
            }
            if (eof_) break;
            auto pkt = demux_->next_packet();
            if (!pkt) { eof_ = true; break; }
            auto buf = decoder_->decode(*pkt);
            if (pkt->is_last) eof_ = true;
            if (buf.samples.empty()) continue;
            if (info_.bits_per_sample == 0 ||
                info_.sample_rate == 0 ||
                info_.channels == 0) {
                info_.bits_per_sample = buf.bits_per_sample;
                info_.sample_rate     = buf.sample_rate;
                info_.channels        = buf.channels;
                ch_ = static_cast<std::size_t>(buf.channels);
            }
            stash_ = std::move(buf.samples);
            stash_pos_ = 0;
        }
        return written / ch_;
    }
private:
    std::unique_ptr<io::Source> owned_src_;
    std::unique_ptr<intermediate::Demuxer> demux_;
    std::unique_ptr<intermediate::PacketDecoder> decoder_;
    StreamInfo info_;
    std::size_t ch_ = 0;
    std::vector<i32> stash_;
    std::size_t stash_pos_ = 0;
    bool eof_ = false;
};
// open_from_source — unified factory. NOTE: the closing brace of this
// function is the original open_stream()'s brace that follows the
// replaced region.
std::unique_ptr<StreamReader> open_from_source(
    std::unique_ptr<io::Source> owned,
    io::Source& src,
    std::string_view hint) {
    u8 head[16] = {};
    const std::size_t got = src.read(std::span<u8>(head, 16));
    if (got < 4) throw FormatError("pcm: stream too small");
    const bool is_riff =
        std::memcmp(head, "RIFF", 4) == 0 ||
        std::memcmp(head, "RF64", 4) == 0 ||
        std::memcmp(head, "BW64", 4) == 0;
    const bool is_form = std::memcmp(head, "FORM", 4) == 0;
    const bool is_caff = std::memcmp(head, "caff", 4) == 0;
        const bool is_au   = std::memcmp(head, ".snd", 4) == 0;
    const bool is_w64  = got >= 16 && std::memcmp(head, "riff", 4) == 0 &&
    head[8] == 0x2E && head[9] == 0x91;
    if (is_riff || is_form || is_caff || is_au || is_w64) {
        if (!src.is_seekable()) {
            throw IoError(
                "pcm: WAV/AIFF/CAF source is not seekable; "
                "buffer into memory via io::drain() and pass "
                "as a memory source");
        }
        src.seek(0);
        auto sis = std::make_unique<io::SourceIstream>(src);
        std::unique_ptr<StreamReader> inner;
        if (is_riff)      inner = std::make_unique<WavReader>(*sis);
        else if (is_form) inner = std::make_unique<AiffReader>(*sis);
        else if (is_au)   inner = std::make_unique<AuReader>(*sis);
        else if (is_w64)  inner = std::make_unique<Wave64Reader>(*sis);
        else              inner = std::make_unique<CafReader>(*sis);
        return std::make_unique<SourceIstreamReader>(
            std::move(owned), std::move(sis), std::move(inner));
    }
    const auto fmt = intermediate::detect(
        std::span<const u8>(head, got), hint);
    const bool is_flac = std::memcmp(head, "fLaC", 4) == 0;
    const bool streamable =
            is_flac ||
    fmt == intermediate::Format::Alac ||
        fmt == intermediate::Format::WavPack ||
        fmt == intermediate::Format::Monkey ||
        fmt == intermediate::Format::Tak ||
        fmt == intermediate::Format::Dsd;
    if (streamable) {
        if (src.is_seekable()) {
            src.seek(0);
            return std::make_unique<DemuxerStreamReader>(
                std::move(owned), src, hint);
        }
        auto pfx = std::make_unique<PrefixedOwnedSource>(
            std::move(owned), src, head, got);
        io::Source& ref = *pfx;
        return std::make_unique<DemuxerStreamReader>(
            std::move(pfx), ref, hint);
    }
    if (fmt != intermediate::Format::Unknown) {
        std::unique_ptr<io::Source> src_owned = std::move(owned);
        io::Source* src_ptr = &src;
        std::unique_ptr<PrefixedOwnedSource> pfx;
        if (!src.is_seekable()) {
            pfx = std::make_unique<PrefixedOwnedSource>(
                std::move(src_owned), src, head, got);
            src_ptr = pfx.get();
        } else {
            src_ptr->seek(0);
        }
        auto blob = io::drain(*src_ptr);
        auto buf = intermediate::decode(
            std::span<const u8>(blob.data(), blob.size()));
        return open_memory_pcm(buf);
    }
    throw FormatError("pcm: unknown container");
}

class MemoryPcmReader final : public StreamReader {
    std::vector<i32> data_;
    std::size_t pos_ = 0;
    StreamInfo info_;
public:
    explicit MemoryPcmReader(const encode::AudioBuffer& buf)
        : data_(buf.samples) {
        info_.channels = buf.channels;
        info_.bits_per_sample = buf.bits_per_sample;
        info_.sample_rate = buf.sample_rate;
        info_.total_frames = buf.total_frames;
        info_.is_aiff = false;
    }
    StreamInfo info() const noexcept override { return info_; }
    std::size_t read_frames(std::span<i32> out,
                            std::size_t frames) override {
        const std::size_t ch = static_cast<std::size_t>(info_.channels);
        const std::size_t remaining_frames =
            (data_.size() - pos_) / ch;
        const std::size_t take_frames = std::min(frames, remaining_frames);
        const std::size_t take = take_frames * ch;
        for (std::size_t i = 0; i < take; ++i) {
            out[i] = data_[pos_ + i];
        }
        pos_ += take;
        return take_frames;
    }
};

} // namespace

std::unique_ptr<StreamReader> open_memory_pcm(
    const encode::AudioBuffer& buf) {
    return std::make_unique<MemoryPcmReader>(buf);
}

std::unique_ptr<StreamReader> open_wav(const std::filesystem::path& path) {
    return std::make_unique<TypedFileOwnedReader<WavReader>>(path);
}
std::unique_ptr<StreamReader> open_aiff(const std::filesystem::path& path) {
    return std::make_unique<TypedFileOwnedReader<AiffReader>>(path);
}
std::unique_ptr<StreamReader> open(const std::filesystem::path& path) {
{
std::ifstream probe(path, std::ios::binary);
char m[4] = {};
if (probe.read(m, 4)) {
if (std::memcmp(m, "RIFF", 4) == 0 || std::memcmp(m, "RF64", 4) == 0 ||
std::memcmp(m, "BW64", 4) == 0) return open_wav(path);
if (std::memcmp(m, "FORM", 4) == 0) return open_aiff(path);
}
}
auto fsrc = flakepp::io::make_file_source(path);
    io::Source& ref = *fsrc;
    return open_from_source(std::move(fsrc), ref,
                            path.extension().string());
}
std::unique_ptr<StreamReader> open(std::istream& in) {
    auto ssrc = flakepp::io::make_stream_source(in);
    io::Source& ref = *ssrc;
    return open_from_source(std::move(ssrc), ref, {});
}
std::unique_ptr<StreamReader> open(flakepp::io::Source& src) {
    return open_from_source(nullptr, src, {});
}

} // namespace flakepp::pcm