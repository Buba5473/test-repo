// Flake++ — io/source.hpp
// Unified byte-source abstraction, inspired by miniaudio's
// ma_data_source: one interface for memory, files, streams, and
// future network sources, with a bidirectional std::istream adapter
// (SourceIstream) so existing istream-based parsers work over any
// source without refactoring.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <istream>
#include <memory>
#include <span>
#include <streambuf>
#include <vector>

namespace flakepp::io {

inline constexpr std::size_t kUnknownSize = static_cast<std::size_t>(-1);

// ---------------------------------------------------------------------------
// Source — the unified interface.
// ---------------------------------------------------------------------------
class Source {
public:
    virtual ~Source() = default;

    // Read up to dst.size() bytes into dst. Returns bytes actually
    // read (0 means EOF).
    virtual std::size_t read(std::span<u8> dst) = 0;

    // Current offset, or kUnknownSize if the source does not support
    // seeking (e.g. a live pipe).
    virtual std::size_t tell() = 0;

    // Seek to an absolute offset. Throws IoError if unsupported.
    virtual void seek(std::size_t pos) = 0;

    // Total size in bytes, or kUnknownSize if unknown.
    virtual std::size_t size() const { return kUnknownSize; }

    // source is seekable iff it reports a known size. The
    // distinction matters for pcm::open(Source&) and for any
    // caller that needs to decide between random access and
    // streaming-only processing. Memory and file sources are
    // always seekable; stream sources may or may not be.
    virtual bool is_seekable() { return size() != kUnknownSize; }

    // True iff no further bytes can be read.
    virtual bool at_end() = 0;

    // Convenience: read exactly dst.size() bytes or throw FormatError.
    void read_exact(std::span<u8> dst) {
        std::size_t total = 0;
        while (total < dst.size()) {
            const std::size_t n = read(dst.subspan(total));
            if (n == 0) {
                // Unexpected EOF is an I/O condition, not a
                // format error: callers using `catch (IoError&)`
                // to distinguish transport failures from bad
                // payloads need this to be IoError.
                throw IoError(
                    "io::Source: unexpected end of stream");
            }
            total += n;
        }
    }
};

// ---------------------------------------------------------------------------
// Factories.
// ---------------------------------------------------------------------------
std::unique_ptr<Source> make_memory_source(std::span<const u8> data);
std::unique_ptr<Source> make_stream_source(std::istream& in);
std::unique_ptr<Source> make_file_source(const std::filesystem::path& path);

// Drain the source into a vector<u8>. Stops after max_bytes when
// max_bytes != kUnknownSize.
std::vector<u8> drain(Source& src, std::size_t max_bytes = kUnknownSize);

// ---------------------------------------------------------------------------
// SourceStreambuf / SourceIstream — wrap any Source as a std::istream.
// ---------------------------------------------------------------------------
class SourceStreambuf final : public std::streambuf {
public:
    explicit SourceStreambuf(Source& src) : src_(src) {
        setg(nullptr, nullptr, nullptr);
    }

protected:
    int_type underflow() override;
    pos_type seekoff(off_type off, std::ios_base::seekdir dir,
                     std::ios_base::openmode which) override;
    pos_type seekpos(pos_type pos,
                     std::ios_base::openmode which) override;

private:
    Source& src_;
    std::array<char, 4096> buf_{};
};

class SourceIstream final : public std::istream {
public:
    explicit SourceIstream(Source& src)
        : std::istream(nullptr), buf_(src) {
        rdbuf(&buf_);
        clear();
    }

private:
    SourceStreambuf buf_;
};

} // namespace flakepp::io
