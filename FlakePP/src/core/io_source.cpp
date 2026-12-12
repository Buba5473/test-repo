// Flake++ — io_source.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/io/source.hpp"

#include <algorithm>
#include <cstring>

namespace flakepp::io {

namespace {

class MemorySource final : public Source {
public:
    explicit MemorySource(std::span<const u8> data) : data_(data) {}

    std::size_t read(std::span<u8> dst) override {
        const std::size_t avail =
            (pos_ < data_.size()) ? data_.size() - pos_ : 0;
        const std::size_t take = std::min(dst.size(), avail);
        if (take > 0) {
            std::memcpy(dst.data(), data_.data() + pos_, take);
        }
        pos_ += take;
        return take;
    }

    std::size_t tell() override { return pos_; }

    void seek(std::size_t pos) override {
        pos_ = std::min(pos, data_.size());
    }

    std::size_t size() const override { return data_.size(); }

    bool at_end() override { return pos_ >= data_.size(); }

private:
    std::span<const u8> data_;
    std::size_t pos_ = 0;
};

class StreamSource final : public Source {
public:
    explicit StreamSource(std::istream& in) : in_(in) {}

    std::size_t read(std::span<u8> dst) override {
        in_.read(reinterpret_cast<char*>(dst.data()),
                 static_cast<std::streamsize>(dst.size()));
        return static_cast<std::size_t>(in_.gcount());
    }

    std::size_t tell() override {
        const auto p = in_.tellg();
        return (p < 0) ? kUnknownSize : static_cast<std::size_t>(p);
    }

    void seek(std::size_t pos) override {
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(pos), std::ios::beg);
        if (!in_) {
            throw IoError("io::StreamSource: seek failed");
        }
    }

    bool at_end() override {
        return in_.peek() == std::char_traits<char>::eof();
    }

private:
    std::istream& in_;
};

class FileSource final : public Source {
public:
    explicit FileSource(const std::filesystem::path& path)
        : in_(path, std::ios::binary) {
        if (!in_) {
            throw IoError("io::FileSource: cannot open " + path.string());
        }
        in_.seekg(0, std::ios::end);
        const auto sz = in_.tellg();
        size_ = (sz < 0) ? kUnknownSize
                          : static_cast<std::size_t>(sz);
        in_.seekg(0, std::ios::beg);
    }

    std::size_t read(std::span<u8> dst) override {
        in_.read(reinterpret_cast<char*>(dst.data()),
                 static_cast<std::streamsize>(dst.size()));
        return static_cast<std::size_t>(in_.gcount());
    }

    std::size_t tell() override {
        const auto p = in_.tellg();
        return (p < 0) ? kUnknownSize : static_cast<std::size_t>(p);
    }

    void seek(std::size_t pos) override {
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(pos), std::ios::beg);
        if (!in_) {
            throw IoError("io::FileSource: seek failed");
        }
    }

    std::size_t size() const override { return size_; }

    bool at_end() override {
        return in_.peek() == std::char_traits<char>::eof();
    }

private:
    std::ifstream in_;
    std::size_t size_ = kUnknownSize;
};

} // namespace

std::unique_ptr<Source> make_memory_source(std::span<const u8> data) {
    return std::make_unique<MemorySource>(data);
}

std::unique_ptr<Source> make_stream_source(std::istream& in) {
    return std::make_unique<StreamSource>(in);
}

std::unique_ptr<Source> make_file_source(const std::filesystem::path& path) {
    return std::make_unique<FileSource>(path);
}

std::vector<u8> drain(Source& src, std::size_t max_bytes) {
    std::vector<u8> out;
    std::array<u8, 8192> buf{};
    while (true) {
        if (max_bytes != kUnknownSize && out.size() >= max_bytes) {
            break;
        }
        const std::size_t want =
            (max_bytes == kUnknownSize)
                ? buf.size()
                : std::min(buf.size(), max_bytes - out.size());
        const std::size_t n = src.read(std::span<u8>(buf.data(), want));
        if (n == 0) break;
        out.insert(out.end(), buf.begin(),
                   buf.begin() + static_cast<std::ptrdiff_t>(n));
    }
    return out;
}

// ---------------------------------------------------------------------------
// SourceStreambuf — the "miniaudio pattern": any Source becomes a
// std::istream, so all existing istream-based parsers work unchanged.
// ---------------------------------------------------------------------------

std::streambuf::int_type SourceStreambuf::underflow() {
    if (gptr() < egptr()) {
        return traits_type::to_int_type(*gptr());
    }
    const std::size_t n = src_.read(
        std::span<u8>(reinterpret_cast<u8*>(buf_.data()),
                      buf_.size()));
    if (n == 0) {
        return traits_type::eof();
    }
    setg(buf_.data(), buf_.data(),
         buf_.data() + static_cast<std::ptrdiff_t>(n));
    return traits_type::to_int_type(*gptr());
}

std::streambuf::pos_type SourceStreambuf::seekoff(
    off_type off, std::ios_base::seekdir dir, std::ios_base::openmode) {
    const std::size_t cur = src_.tell();
    if (cur == kUnknownSize) {
        return pos_type(off_type(-1));
    }
    std::size_t base = cur;
    if (dir == std::ios_base::beg) {
        base = 0;
    } else if (dir == std::ios_base::end) {
        const std::size_t sz = src_.size();
        if (sz == kUnknownSize) {
            return pos_type(off_type(-1));
        }
        base = sz;
    }
    const std::size_t target = static_cast<std::size_t>(
        static_cast<std::ptrdiff_t>(base) + off);
    try {
        src_.seek(target);
    } catch (...) {
        return pos_type(off_type(-1));
    }
    setg(nullptr, nullptr, nullptr);
    return pos_type(static_cast<off_type>(target));
}

std::streambuf::pos_type SourceStreambuf::seekpos(
    pos_type pos, std::ios_base::openmode) {
    try {
        src_.seek(static_cast<std::size_t>(pos));
    } catch (...) {
        return pos_type(off_type(-1));
    }
    setg(nullptr, nullptr, nullptr);
    return pos;
}

} // namespace flakepp::io
