// Flake++ — pcm_stream.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/pcm_stream.hpp"
#include "flakepp/core.hpp"
#include "flakepp/io/source.hpp"
#include "flakepp/intermediate/decoder.hpp"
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
        std::vector<u8> buf(need);
        if (read_up_to(in_, buf) != need) return 0;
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

    std::istream& in_;
    StreamInfo info_;
    std::size_t pcm_offset_ = 0;
    std::size_t pcm_size_   = 0;
    std::size_t bytes_read_ = 0;
    int         container_bits_ = 0;
    int         shift_ = 0;
    bool        big_endian_ = false;
    bool        signed_8bit_ = false;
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
        if (pcm_size_ == 0) {
            // mChunkSize == -1: data chunk size unknown. Measure
            // by seeking to end and back; this works for any
            // seekable stream (file- or memory-backed), removing
            // the previous dependency on a filesystem path.
            const auto saved = in_.tellg();
            in_.clear();
            in_.seekg(0, std::ios::end);
            const auto end_pos = in_.tellg();
            if (end_pos != std::streampos(-1) &&
                end_pos > static_cast<std::streampos>(pcm_offset_)) {
                pcm_size_ = static_cast<std::size_t>(end_pos) -
                            pcm_offset_;
                const std::size_t fb =
                    static_cast<std::size_t>(container_bits_ / 8)
                  * static_cast<std::size_t>(info_.channels);
                if (fb > 0) {
                    info_.total_frames = pcm_size_ / fb;
                }
            }
            if (saved != std::streampos(-1)) {
                in_.clear();
                in_.seekg(saved);
            }
        }
        seek_to_pcm();
    }
};

} // namespace

namespace {

// Sniff the container magic and return the matching reader over `in`.
// `in` must be seekable: the factory reads 4 magic bytes, then
// rewinds so the concrete parser sees the file from offset 0.
std::unique_ptr<StreamReader> open_stream(std::istream& in);

// Owns a std::ifstream and forwards to a typed reader. Used by
// open_wav() / open_aiff() for the path-based public API.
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

// Owns a std::ifstream and sniffs the container type. Used by
// open(path).
class FileOwnedReader final : public StreamReader {
    std::ifstream file_;
    std::unique_ptr<StreamReader> inner_;
public:
    explicit FileOwnedReader(const std::filesystem::path& path)
        : file_(path, std::ios::binary) {
        if (!file_) throw IoError("pcm: cannot open " + path.string());
        inner_ = open_stream(file_);
    }
    StreamInfo info() const noexcept override { return inner_->info(); }
    std::size_t read_frames(std::span<i32> o, std::size_t f) override {
        return inner_->read_frames(o, f);
    }
};

// Owns an io::SourceIstream and the inner reader. Enables decoding
// straight from any io::Source without buffering.
class SourceOwnedReader final : public StreamReader {
    flakepp::io::SourceIstream stream_;
    std::unique_ptr<StreamReader> inner_;
public:
    explicit SourceOwnedReader(flakepp::io::Source& src)
        : stream_(src), inner_(open_stream(stream_)) {}
    StreamInfo info() const noexcept override { return inner_->info(); }
    std::size_t read_frames(std::span<i32> o, std::size_t f) override {
        return inner_->read_frames(o, f);
    }
};

std::unique_ptr<StreamReader> open_stream(std::istream& in) {
    u8 m[4] = {};
    in.read(reinterpret_cast<char*>(m), 4);
    const std::size_t got = static_cast<std::size_t>(in.gcount());
    if (got < 4) throw FormatError("pcm: file too small");
    in.clear();
    in.seekg(0, std::ios::beg);
    if (!in) {
        throw IoError(
            "pcm: source is not seekable; buffer into memory "
            "via io::drain() and pass as a memory source");
    }
    if (std::memcmp(m, "RIFF", 4) == 0 ||
        std::memcmp(m, "RF64", 4) == 0 ||
        std::memcmp(m, "BW64", 4) == 0) {
        return std::make_unique<WavReader>(in);
    }
    if (std::memcmp(m, "FORM", 4) == 0) {
        return std::make_unique<AiffReader>(in);
    }
    if (std::memcmp(m, "caff", 4) == 0) {
        return std::make_unique<CafReader>(in);
    }
    // Intermediate (WaxFlow-style) formats: M4A/WV/APE/WMA. These
    // are decoded eagerly into an AudioBuffer and then served
    // through an in-memory reader, because their block structure
    // is not compatible with the streaming Source API.
    {
        const auto& f = flakepp::intermediate::detect(
            std::span<const flakepp::u8>(m, 4));
        if (f != flakepp::intermediate::Format::Unknown) {
            in.clear();
            in.seekg(0, std::ios::beg);
            std::vector<flakepp::u8> blob(
                (std::istreambuf_iterator<char>(in)),
                std::istreambuf_iterator<char>());
            auto buf = flakepp::intermediate::decode(
                std::span<const flakepp::u8>(blob.data(), blob.size()));
            // Reuse the memory-source path: encode to a minimal WAV
            // in memory, then decode it. Cheap (one extra pass over
            // samples) and keeps a single reader implementation.
            return flakepp::pcm::open_memory_pcm(buf);
        }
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
    return std::make_unique<FileOwnedReader>(path);
}
std::unique_ptr<StreamReader> open(std::istream& in) {
    return open_stream(in);
}
std::unique_ptr<StreamReader> open(flakepp::io::Source& src) {
    return std::make_unique<SourceOwnedReader>(src);
}

} // namespace flakepp::pcm
