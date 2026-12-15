// Flake++ — src/intermediate/demuxer.cpp
// Demuxer / PacketDecoder implementation, stage E.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/intermediate/demuxer.hpp"
#include "flakepp/intermediate/decoder.hpp"

#include "flakepp/decode.hpp"
#include "flakepp/frame.hpp"
#include "flakepp/intermediate/alac_codec.hpp"
#include "flakepp/intermediate/ape.hpp"
#include "flakepp/intermediate/dsd.hpp"
#include "flakepp/intermediate/mp4_atoms.hpp"
#include "flakepp/intermediate/tak_decode.hpp"
#include "flakepp/bytes.hpp"
#include "flakepp/intermediate/wavpack.hpp"
#include "flakepp/io/source.hpp"
#include "flakepp/metadata.hpp"
#include "flakepp/ogg.hpp"

#include <cstring>
#include <utility>

namespace flakepp::intermediate {

namespace {

// ===========================================================================
// FlacDemuxer — stateful FrameScanner, O(max_frame) memory.
// ===========================================================================
class FlacDemuxer final : public Demuxer {
public:
    void open(io::Source& src) override {
        // Read the FLAC header (magic + metadata chain) into the
        // scanner's buffer first, then stream audio bytes through
        // feed() as needed. We do NOT buffer the whole file.
        //
        // The simplest correct approach: peek the first ~8 KiB to
        // parse metadata (STREAMINFO is at offset 8; metadata chain
        // rarely exceeds a few KiB unless there are large pictures).
        // If the chain turns out to be larger, we keep reading.
        //
        // For a first cut, read up to 256 KiB — enough for any
        // normal metadata chain — then keep the rest as a "pending"
        // buffer.
        std::vector<u8> head;
        head.reserve(64u * 1024u * 1024u);
        u8 chunk[8192];
        bool saw_magic = false;
        bool saw_streaminfo = false;
        std::size_t scan_pos = 0;
        while (head.size() < 64u * 1024u * 1024u) {
            const std::size_t n = src.read(std::span<u8>(chunk, sizeof(chunk)));
            if (n == 0) break;
            head.insert(head.end(), chunk, chunk + n);
            if (!saw_magic && head.size() >= 4) {
                if (head[0] == 'O' && head[1] == 'g'
                    && head[2] == 'g' && head[3] == 'S') {
                    // Ogg-FLAC: no cheap streaming path yet —
                    // fall back to full decode via SingleShotDemuxer.
                    // Signal by clearing and letting the factory
                    // choose SingleShot.
                    throw FormatError(
                        "FlacDemuxer: Ogg-FLAC uses SingleShotDemuxer");
                }
                if (std::memcmp(head.data(), "fLaC", 4) != 0) {
                    throw FormatError("FlacDemuxer: missing fLaC marker");
                }
                saw_magic = true;
                scan_pos = 4;
            }
            if (saw_magic) {
                // Walk metadata chain.
                while (scan_pos + 4 <= head.size()) {
                    const u8 first = head[scan_pos];
                    const bool last = (first & 0x80u) != 0;
                    const int type = first & 0x7Fu;
                    const std::size_t body_len =
                        (std::size_t(head[scan_pos + 1]) << 16)
                      | (std::size_t(head[scan_pos + 2]) << 8)
                      |  std::size_t(head[scan_pos + 3]);
                    if (scan_pos + 4 + body_len > head.size()) break;
                    if (type == 0) {
                        if (body_len < 34) {
                            throw FormatError(
                                "FlacDemuxer: short STREAMINFO");
                        }
                        const auto si = metadata::StreamInfo::parse(
                            std::span<const u8>(
                                head.data() + scan_pos + 4, body_len));
                        track_ = TrackInfo{};
                        track_.id              = 0;
                        track_.codec           = Codec::Flac;
                        track_.channels        = si.channels;
                        track_.bits_per_sample = si.bits_per_sample;
                        track_.sample_rate     = si.sample_rate;
                        track_.total_frames    = si.total_samples;
                        static constexpr std::array<u8, 16> kZero{};
                        if (si.md5 != kZero) track_.md5 = si.md5;
                        saw_streaminfo = true;
                    }
                    scan_pos += 4 + body_len;
                    if (last) {
                        // Everything from scan_pos onwards is audio.
                    audio_start_ = scan_pos;
                    scanner_ = frame::FrameScanner(track_.bits_per_sample);
                    scanner_.feed(std::span<const u8>(
                            head.data() + scan_pos, head.size() - scan_pos));
                        audio_started_ = true;
                        return;
                    }
                }
            }
        }
        if (!saw_streaminfo) {
            throw FormatError("FlacDemuxer: missing STREAMINFO");
        }
        throw FormatError(
            "FlacDemuxer: metadata chain truncated or exceeds 64 MiB");
    }

    std::span<const TrackInfo> tracks() const override {
        return std::span<const TrackInfo>(&track_, 1);
    }

    std::optional<Packet> next_packet() override {
        if (eof_) return std::nullopt;
        while (true) {
            auto frame = scanner_.next_frame();
            if (frame) {
                Packet pkt;
                pkt.track_id    = 0;
                pkt.pts         = current_samples_;
                pkt.is_keyframe = true;
                pkt.data.assign(frame->begin(), frame->end());
                try {
                    BitReader br(pkt.data.data(), pkt.data.size());
                    const auto h = frame::parse_header(
                        br, track_.bits_per_sample);
                    pkt.duration = static_cast<u64>(h.block_size);
                } catch (...) { pkt.duration = 0; }
                current_samples_ += pkt.duration;
                if (scanner_.consumed_all() && src_eof_) pkt.is_last = true;
                return pkt;
            }
            if (src_eof_) {
                eof_ = true;
                return std::nullopt;
            }
            // Pull more bytes.
            u8 chunk[8192];
            const std::size_t n = src_->read(std::span<u8>(chunk, sizeof(chunk)));
            if (n == 0) { src_eof_ = true; continue; }
            scanner_.feed(std::span<const u8>(chunk, n));
        }
    }

    void seek(u32 track_id, u64 sample, SeekMode mode) override {
        if (track_id != 0) throw FormatError("FlacDemuxer: invalid track id");
        // floor-seek: reset to audio start, drain whole frames that end at or
        // before the target; roll back the frame that would overshoot.
        src_->seek(audio_start_);
        scanner_ = frame::FrameScanner(track_.bits_per_sample);
        current_samples_ = 0;
        src_eof_ = false;
        eof_ = false;
        while (current_samples_ < sample) {
            // A FLAC frame holds <= 65535 samples, so only frames
            // within one max-block of the target can overshoot.
            // Copy scanner state only there (was O(frames^2)).
            const bool near_target =
                (sample - current_samples_) <= 65535;
            frame::FrameScanner saved_scanner(16);
            u64 saved_cur = 0;
            bool saved_eof = false;
            std::size_t saved_pos = 0;
            if (near_target) {
                saved_scanner = scanner_;
                saved_cur = current_samples_;
                saved_eof = src_eof_;
                saved_pos = src_->tell();
            }
            auto pkt = next_packet();
            if (!pkt) break;
            if (current_samples_ > sample) {
                if (near_target) {
                    scanner_ = std::move(saved_scanner);
                    current_samples_ = saved_cur;
                    src_eof_ = saved_eof;
                    src_->seek(saved_pos);
                }
                break;
            }
        }
        if (mode == SeekMode::Accurate && current_samples_ != sample) {
            throw FormatError(
                "FlacDemuxer: accurate seek impossible (target inside frame)");
        }
    }

    bool can_seek() const noexcept override { return true; }

    StreamTimestamp current_timestamp() const override {
        StreamTimestamp t;
        t.track_id    = 0;
        t.samples     = current_samples_;
        t.sample_rate = track_.sample_rate;
        return t;
    }

    const char* container_name() const noexcept override {
        return "FLAC";
    }

    void attach_source(io::Source& src) { src_ = &src; }

private:
    io::Source* src_ = nullptr;
    frame::FrameScanner scanner_{16};
    TrackInfo track_;
    u64 current_samples_ = 0;
    std::size_t audio_start_ = 0;
    bool audio_started_  = false;
    bool src_eof_        = false;
    bool eof_            = false;
};

class FlacPacketDecoder final : public PacketDecoder {
public:
    void configure(const TrackInfo& info) override { info_ = info; }
    encode::AudioBuffer decode(const Packet& pkt) override {
        if (pkt.data.size() < 2) return {};
        const auto fr = decode::decode_frame(
            std::span<const u8>(pkt.data.data(), pkt.data.size()),
            info_.bits_per_sample);
        encode::AudioBuffer out;
        out.samples         = fr.samples;
        out.channels        = fr.channels;
        out.bits_per_sample = fr.bits_per_sample;
        out.sample_rate     = info_.sample_rate;
        out.channel_mask    = info_.channel_mask;
        out.total_frames    = static_cast<u64>(fr.block_size);
        return out;
    }
    void reset() override {}
private:
    TrackInfo info_;
};

// ===========================================================================
// WavPackDemuxer — one WavPack block per packet.
// ===========================================================================
class SeqWindow {
public:
    explicit SeqWindow(io::Source& src, std::size_t cap = 1u << 20)
        : src_(&src), cap_(cap) {}
    bool available(std::size_t pos, std::size_t len) {
        fill(pos + len);
        return pos >= base_ && pos + len <= base_ + buf_.size();
    }
    std::span<const u8> view(std::size_t pos, std::size_t len) {
        if (!available(pos, len)) {
            throw FormatError("SeqWindow: truncated stream");
        }
        return std::span<const u8>(buf_.data() + (pos - base_), len);
    }
    void advance(std::size_t nb) {
        if (nb <= base_) return;
        const std::size_t d = nb - base_;
        if (d >= buf_.size()) buf_.clear();
        else buf_.erase(buf_.begin(),
                        buf_.begin() + static_cast<std::ptrdiff_t>(d));
        base_ = nb;
    }
private:
    void fill(std::size_t need) {
        while (!eof_ && base_ + buf_.size() < need) {
            std::size_t want = std::max<std::size_t>(
                8192, need - (base_ + buf_.size()));
            want = std::min(want, cap_);
            const std::size_t off = buf_.size();
            buf_.resize(off + want);
            const std::size_t n =
                src_->read(std::span<u8>(buf_.data() + off, want));
            buf_.resize(off + n);
            if (n == 0) eof_ = true;
        }
    }
    io::Source* src_ = nullptr;
    std::vector<u8> buf_;
    std::size_t base_ = 0;
    std::size_t cap_ = 0;
    bool eof_ = false;
};

class WavPackDemuxer final : public Demuxer {
public:
    void open(io::Source& src) override {
        win_.emplace(src); pos_ = 0; have_track_ = false; cur_ = 0;
    }
    std::span<const TrackInfo> tracks() const override {
        return std::span<const TrackInfo>(&track_, 1);
    }
    std::optional<Packet> next_packet() override {
        if (!win_) return std::nullopt;
        for (;;) {
            if (!win_->available(pos_, 32)) return std::nullopt;
            const auto h = win_->view(pos_, 32);
            if (std::memcmp(h.data(), "wvpk", 4) != 0) return std::nullopt;
            const u32 bs = bytes::rd_le32(h.data() + 4) + 8;
            if (!win_->available(pos_, bs)) return std::nullopt;
            const u32 n = bytes::rd_le32(h.data() + 20);
            if (n == 0) { pos_ += bs; win_->advance(pos_); continue; }
            if (!have_track_) {
                track_ = TrackInfo{};
                track_.id = 0; track_.codec = Codec::WavPack;
                try {
                    const auto pr = wavpack::probe(h);
                    track_.channels = pr.channels;
                    track_.bits_per_sample = pr.bits_per_sample;
                    track_.sample_rate = pr.sample_rate;
                    track_.total_frames = pr.total_frames;
                } catch (...) {}
                have_track_ = true;
            }
            const auto blk = win_->view(pos_, bs);
            Packet pkt;
            pkt.track_id = 0; pkt.pts = cur_;
            pkt.duration = n; pkt.is_keyframe = true;
            pkt.data.assign(blk.begin(), blk.end());
            cur_ += n; pos_ += bs; win_->advance(pos_);
            if (!win_->available(pos_, 32)) pkt.is_last = true;
            return pkt;
        }
    }
    void seek(u32, u64, SeekMode) override {
        throw FormatError("WavPackDemuxer: streaming seek not supported");
    }
    bool can_seek() const noexcept override { return false; }
    StreamTimestamp current_timestamp() const override {
        StreamTimestamp t; t.track_id = 0; t.samples = cur_;
        t.sample_rate = track_.sample_rate; return t;
    }
    const char* container_name() const noexcept override { return "WavPack"; }
private:
    std::optional<SeqWindow> win_;
    std::size_t pos_ = 0;
    TrackInfo track_;
    u64 cur_ = 0;
    bool have_track_ = false;
};

class WavPackPacketDecoder final : public PacketDecoder {
public:
    void configure(const TrackInfo& info) override {
        info_ = info;
    }
    encode::AudioBuffer decode(const Packet& pkt) override {
        return wavpack::decode_block(
            std::span<const u8>(pkt.data.data(),
                                pkt.data.size()));
    }
    void reset() override {}
private:
    TrackInfo info_;
};
// ===========================================================================
// ApeDemuxer — first frame only (predictor history blocks continuation).
// ===========================================================================
// ApeDemuxer: iterates over all audio blocks, not just the first.
// Uses the same [size:4][crc:4][payload] layout the one-shot
// decoder expects, so each Packet can be passed straight to
// ApeFrameDecoder.
class ApeDemuxer final : public Demuxer {
public:
    void open(io::Source& src) override {
        win_.emplace(src);
        if (!win_->available(0, 48))
            throw FormatError("ApeDemuxer: truncated header");
        const auto h = win_->view(0, 48);
        if (std::memcmp(h.data(), "MAC ", 4) != 0)
            throw FormatError("ApeDemuxer: missing MAC magic");
        const u16 ver = static_cast<u16>(h[4]) | (static_cast<u16>(h[5]) << 8);
        if (ver < 3980 || ver > 3990)
            throw FormatError("ApeDemuxer: unsupported APE version");
        const u16 comp = static_cast<u16>(h[6]) | (static_cast<u16>(h[7]) << 8);
        auto rd = [&](int o) { return bytes::rd_le32(h.data() + o); };
        const u32 hb = rd(12), tf = rd(28), fb = rd(32), tb = rd(36);
        const u16 bits = static_cast<u16>(h[40]) | (static_cast<u16>(h[41]) << 8);
        const int ch = bits >> 13, bps = (bits >> 5) & 0xFF;
        if (ch < 1 || ch > 2)
            throw FormatError("ApeDemuxer: unsupported channel count");
        if (bps != 8 && bps != 16 && bps != 24)
            throw FormatError("ApeDemuxer: unsupported bit depth");
        track_ = TrackInfo{};
        track_.id = 0; track_.codec = Codec::Monkey;
        track_.channels = ch; track_.bits_per_sample = bps;
        track_.sample_rate = static_cast<int>(rd(44));
        track_.total_frames = tf;
        track_.preset = static_cast<int>(comp);
        full_ = (ver >= 3990) ? 73728u * 4 : 73728u;
        final_ = fb; total_ = tb; idx_ = 0; pos_ = hb; pts_ = 0;
    }
    std::span<const TrackInfo> tracks() const override {
        return std::span<const TrackInfo>(&track_, 1);
    }
    std::optional<Packet> next_packet() override {
        if (!win_ || idx_ >= total_) return std::nullopt;
        if (!win_->available(pos_, 8)) return std::nullopt;
        const auto hh = win_->view(pos_, 8);
        const std::size_t len = 8u + bytes::rd_le32(hh.data());
        if (!win_->available(pos_, len)) return std::nullopt;
        const auto blk = win_->view(pos_, len);
        Packet pkt;
        pkt.track_id = 0; pkt.pts = pts_; pkt.is_keyframe = true;
        pkt.duration = (idx_ + 1 == total_) ? final_ : full_;
        pkt.data.assign(blk.begin(), blk.end());
        pos_ += len; pts_ += pkt.duration; ++idx_;
        win_->advance(pos_);
        if (idx_ >= total_) pkt.is_last = true;
        return pkt;
    }
    void seek(u32, u64, SeekMode) override {
        throw FormatError("ApeDemuxer: seek not supported (streaming)");
    }
    bool can_seek() const noexcept override { return false; }
    StreamTimestamp current_timestamp() const override {
        StreamTimestamp t; t.track_id = 0; t.samples = pts_;
        t.sample_rate = track_.sample_rate; return t;
    }
    const char* container_name() const noexcept override { return "APE"; }
private:
    std::optional<SeqWindow> win_;
    std::size_t pos_ = 0;
    u32 idx_ = 0, total_ = 0, full_ = 73728, final_ = 0;
    u64 pts_ = 0;
    TrackInfo track_;
};

class ApePacketDecoder final : public PacketDecoder {
public:
    void configure(const TrackInfo& info) override {
        info_ = info;
        state_.configure(info.channels, info.bits_per_sample,
                          info.sample_rate,
                          info.preset.value_or(2000));
    }
    encode::AudioBuffer decode(const Packet& pkt) override {
        return state_.decode_block(
            std::span<const u8>(pkt.data.data(), pkt.data.size()),
            static_cast<u32>(pkt.duration));
    }
    void reset() override { state_.reset(); }
private:
    TrackInfo info_;
    ape::ApeFrameDecoder state_;
};
// ===========================================================================
// TakDemuxer — sync-based split (0xFF 0xA0).
// ===========================================================================
class TakDemuxer final : public Demuxer {
public:
    void open(io::Source& src) override {
        data_ = io::drain(src);
        // Header walk omitted; per-frame packets are self-delimited
        // by sync codes. Track info is left minimal.
        track_ = TrackInfo{};
        track_.id    = 0;
        track_.codec = Codec::Tak;
        // First audio frame starts after the metadata chain. For
        // simplicity scan for the first sync pair past the header.
        std::size_t p = 4;
        while (p + 2 <= data_.size()) {
            if (data_[p] == 0xFF && data_[p + 1] == 0xA0) break;
            ++p;
        }
        pos_ = p;
    }
    std::span<const TrackInfo> tracks() const override {
        return std::span<const TrackInfo>(&track_, 1);
    }
    std::optional<Packet> next_packet() override {
        if (pos_ + 2 > data_.size()) return std::nullopt;
        if (!(data_[pos_] == 0xFF && data_[pos_ + 1] == 0xA0)) {
            return std::nullopt;
        }
        std::size_t end = pos_ + 2;
        while (end + 2 <= data_.size()) {
            if (data_[end] == 0xFF && data_[end + 1] == 0xA0) break;
            ++end;
        }
        if (end + 2 > data_.size()) end = data_.size();
        Packet pkt;
        pkt.track_id    = 0;
        pkt.pts         = current_samples_;
        pkt.is_keyframe = true;
        pkt.data.assign(
            data_.begin() + static_cast<std::ptrdiff_t>(pos_),
            data_.begin() + static_cast<std::ptrdiff_t>(end));
        pos_ = end;
        if (pos_ + 2 > data_.size()) pkt.is_last = true;
        return pkt;
    }
    void seek(u32, u64, SeekMode) override {
        throw FormatError("TakDemuxer: seek not supported");
    }
    bool can_seek() const noexcept override { return false; }
    StreamTimestamp current_timestamp() const override { return {}; }
    const char* container_name() const noexcept override { return "TAK"; }
private:
    std::vector<u8> data_;
    std::size_t pos_ = 0;
    TrackInfo track_;
    u64 current_samples_ = 0;
};

class TakPacketDecoder final : public PacketDecoder {
public:
    void configure(const TrackInfo& info) override {
        info_ = info;
        state_.configure(info.channels,
                          info.bits_per_sample,
                          info.sample_rate);
    }
    encode::AudioBuffer decode(const Packet& pkt) override {
        return state_.decode_frame(
            std::span<const u8>(pkt.data.data(),
                                pkt.data.size()));
    }
    void reset() override { state_.reset(); }
private:
    TrackInfo info_;
    tak_decode::TakFrameDecoder state_;
};
// ===========================================================================
// DsfDemuxer — fixed-block split (block_size from DSF 'fmt ').
// ===========================================================================
class DsfDemuxer final : public Demuxer {
public:
    void open(io::Source& src) override;
    std::span<const TrackInfo> tracks() const override {
        return std::span<const TrackInfo>(&track_, 1);
    }
    std::optional<Packet> next_packet() override;
    void seek(u32, u64, SeekMode) override {
        throw FormatError("DsfDemuxer: seek not supported");
    }
    bool can_seek() const noexcept override { return false; }
    StreamTimestamp current_timestamp() const override { return {}; }
    const char* container_name() const noexcept override { return "DSF"; }
private:
    std::vector<u8> data_;
    std::size_t data_off_  = 0;
    std::size_t block_size_ = 0;
    std::size_t block_index_ = 0;
    int channels_ = 0;
    TrackInfo track_;
};

std::optional<Packet> DsfDemuxer::next_packet() {
    if (block_size_ == 0) return std::nullopt;
    const std::size_t bytes_per_block =
        block_size_ * static_cast<std::size_t>(channels_);
    const std::size_t off = data_off_ + block_index_ * bytes_per_block;
    if (off + bytes_per_block > data_.size()) return std::nullopt;
    Packet pkt;
    pkt.track_id    = 0;
    pkt.pts         = 0;
    pkt.is_keyframe = true;
    pkt.data.assign(
        data_.begin() + static_cast<std::ptrdiff_t>(off),
        data_.begin() + static_cast<std::ptrdiff_t>(off + bytes_per_block));
    ++block_index_;
    if (off + 2 * bytes_per_block > data_.size()) pkt.is_last = true;
    return pkt;
}

void DsfDemuxer::open(io::Source& src) {
    data_ = io::drain(src);
    if (data_.size() < 28 + 52 + 12) {
        throw FormatError("DsfDemuxer: too small");
    }
    if (std::memcmp(data_.data(), "DSD ", 4) != 0) {
        throw FormatError("DsfDemuxer: missing DSD chunk");
    }
    // Итерируем по chunk'ам: 'fmt ' и 'data'.
    std::size_t p = 28;
    int channels       = 0;
    u32 sampling_freq  = 2822400;
    u32 block_size     = 0;
    std::size_t data_off = 0;
    while (p + 12 <= data_.size()) {
        if (std::memcmp(data_.data() + p, "fmt ", 4) == 0) {
            if (p + 12 + 52 > data_.size()) {
                throw FormatError("DsfDemuxer: truncated fmt chunk");
            }
            const u8* f = data_.data() + p + 12;
            channels      = static_cast<int>(
                u32(f[4]) | (u32(f[5]) << 8)
                | (u32(f[6]) << 16) | (u32(f[7]) << 24));
            sampling_freq = u32(f[8]) | (u32(f[9]) << 8)
                | (u32(f[10]) << 16) | (u32(f[11]) << 24);
            block_size    = u32(f[24]) | (u32(f[25]) << 8)
                | (u32(f[26]) << 16) | (u32(f[27]) << 24);
            const u64 fmt_size = bytes::rd_le64(data_.data() + p + 4);
            p += 12 + static_cast<std::size_t>(fmt_size);
            continue;
        }
        if (std::memcmp(data_.data() + p, "data", 4) == 0) {
            data_off = p + 12;
            break;
        }
        const u64 chunk_size = bytes::rd_le64(data_.data() + p + 4);
        if (chunk_size == ~0ull || p + 12 + chunk_size > data_.size()) {
            break;
        }
        p += 12 + static_cast<std::size_t>(chunk_size);
    }
    if (data_off == 0) {
        throw FormatError("DsfDemuxer: missing data chunk");
    }
    if (channels < 1 || channels > 6 || block_size == 0) {
        throw FormatError("DsfDemuxer: invalid fmt");
    }
    data_off_      = data_off;
    block_size_    = block_size;
    block_index_   = 0;
    channels_      = channels;
    track_ = TrackInfo{};
    track_.id           = 0;
    track_.codec        = Codec::Dsd;
    track_.channels     = channels;
    track_.sample_rate  = static_cast<int>(sampling_freq);
    track_.last_frame_size = block_size;
}

class DsfPacketDecoder final : public PacketDecoder {
public:
    void configure(const TrackInfo& info) override {
        info_ = info;
        const u32 dsd_rate = static_cast<u32>(
            info.sample_rate > 0 ? info.sample_rate : 2822400);
        const int block = static_cast<int>(
            info.last_frame_size.value_or(4096u));
        state_.configure(info.channels, block, dsd_rate);
    }
    encode::AudioBuffer decode(const Packet& pkt) override {
        return state_.decode_block(
            std::span<const u8>(pkt.data.data(),
                                pkt.data.size()));
    }
    void reset() override { state_.reset(); }
private:
    TrackInfo info_;
    dsd::DsfBlockDecoder state_;
};
// ===========================================================================
// Mp4Demuxer — multi-track, ALAC packets per stbl.
// ===========================================================================
struct Mp4Track {
    u32                 id = 0;
    alac::Cookie        cookie;
    std::vector<std::pair<std::size_t, std::size_t>> samples;
    u64                 duration = 0;
    u32                 timescale = 44100;
    TrackInfo           info;
};

class Mp4Demuxer final : public Demuxer {
public:
    void open(io::Source& src) override;
    std::span<const TrackInfo> tracks() const override {
        return std::span<const TrackInfo>(infos_);
    }
    std::optional<Packet> next_packet() override;
    void seek(u32 track_id, u64 sample, SeekMode mode) override;
    bool can_seek() const noexcept override { return true; }
    StreamTimestamp current_timestamp() const override {
        StreamTimestamp t;
        t.track_id    = active_track_;
        t.samples     = current_sample_;
        if (active_track_ < tracks_.size()) {
            t.sample_rate = tracks_[active_track_].info.sample_rate;
        }
        return t;
    }
    const char* container_name() const noexcept override { return "MP4"; }

private:
    std::vector<u8>          data_;
    std::vector<Mp4Track>    tracks_;
    std::vector<TrackInfo>   infos_;   // stable view for tracks()
    std::size_t              sample_index_ = 0;
    u32                      active_track_ = 0;
    u64                      current_sample_ = 0;

    void rebuild_track_info_views();
};

void Mp4Demuxer::rebuild_track_info_views() {
    infos_.clear();
    infos_.reserve(tracks_.size());
    for (const auto& t : tracks_) infos_.push_back(t.info);
}

void Mp4Demuxer::open(io::Source& src) {
    data_ = io::drain(src);
    using namespace mp4;
    Atom ftyp;
    if (!read_atom(std::span<const u8>(data_.data(), data_.size()),
                    0, ftyp) || ftyp.type != kFtyp) {
        throw FormatError("Mp4Demuxer: missing ftyp atom");
    }
    Atom moov;
    bool have_moov = false;
    std::size_t off = 0;
    while (off + 8 <= data_.size()) {
        Atom a;
        if (!read_atom(std::span<const u8>(data_.data(), data_.size()),
                       off, a)) break;
        if (a.type == kMoov) { moov = a; have_moov = true; break; }
        off += a.size;
    }
    if (!have_moov) {
        throw FormatError("Mp4Demuxer: missing moov atom");
    }
    const auto full = std::span<const u8>(data_.data(), data_.size());
    // Iterate every trak in moov.
    u32 next_track_id = 0;
    for_each_child(full, moov.payload, moov.body, kTrak,
        [&](const Atom& trak) {
            const u32 path[] = { kMdia, kMinf, kStbl };
            Atom stbl;
            if (!find_path(full, trak.payload, trak.body, path, stbl)) {
                return;
            }
            // hdlr filter: only audio tracks ('soun').
            const u32 hpath[] = { kMdia, kHdlr };
            Atom hdlr;
            if (find_path(full, trak.payload, trak.body, hpath, hdlr)) {
                const std::string h = read_handler_type(full, hdlr);
                if (h != "soun") return;  // skip non-audio
            }
            Mp4Track t;
            t.id = next_track_id++;
            Atom stsd, stsz, stco, co64, stsc;
            if (!find_child(full, stbl.payload, stbl.body, kStsd, stsd)) return;
            std::span<const u8> cookie_bytes;
            parse_stsd(full, stsd, &cookie_bytes);
            if (cookie_bytes.empty()) return;
            try {
                t.cookie = alac::parse_cookie(cookie_bytes);
            } catch (...) { return; }
            if (!find_child(full, stbl.payload, stbl.body, kStsz, stsz)) return;
            std::vector<u32> sizes, sc_first, sc_spc;
            std::vector<u64> chunks;
            parse_stsz(full, stsz, sizes);
            if (find_child(full, stbl.payload, stbl.body, kStco, stco)) {
                parse_stco(full, stco, chunks);
            } else if (find_child(full, stbl.payload, stbl.body,
                                   kCo64, co64)) {
                parse_co64(full, co64, chunks);
            }
            if (!find_child(full, stbl.payload, stbl.body, kStsc, stsc)) return;
            parse_stsc(full, stsc, sc_first, sc_spc);
        t.samples = enumerate_samples(chunks, sizes, sc_first, sc_spc);
        if (t.samples.empty()) return;
        const u64 nominal = static_cast<u64>(t.cookie.frame_length)
                          * static_cast<u64>(t.samples.size());
        t.duration = nominal;
        const u32 mdhd_path[] = { kMdia, kMdhd };
        Atom mdhd;
        if (find_path(full, trak.payload, trak.body, mdhd_path, mdhd)
            && mdhd.body >= 20) {
            const u8* mp = full.data() + mdhd.payload;
            u32 ts = 0; u64 dur = 0;
            if (mp[0] == 0) {
                ts  = (u32(mp[12]) << 24) | (u32(mp[13]) << 16)
                    | (u32(mp[14]) << 8)  |  u32(mp[15]);
                dur = (u32(mp[16]) << 24) | (u32(mp[17]) << 16)
                    | (u32(mp[18]) << 8)  |  u32(mp[19]);
            } else if (mp[0] == 1 && mdhd.body >= 32) {
                ts  = (u32(mp[20]) << 24) | (u32(mp[21]) << 16)
                    | (u32(mp[22]) << 8)  |  u32(mp[23]);
                dur = (u64(mp[24]) << 56) | (u64(mp[25]) << 48)
                    | (u64(mp[26]) << 40) | (u64(mp[27]) << 32)
                    | (u64(mp[28]) << 24) | (u64(mp[29]) << 16)
                    | (u64(mp[30]) << 8)  |  u64(mp[31]);
            }
            if (ts > 0 && dur > 0) {
                const u64 exact =
                    (dur * u64(t.cookie.sample_rate)) / ts;
                if (exact > 0 && exact <= nominal) t.duration = exact;
            }
        }
        t.info = TrackInfo{};
        t.info.id              = t.id;
        t.info.codec           = Codec::Alac;
        t.info.channels        = t.cookie.num_channels;
        t.info.bits_per_sample = t.cookie.bit_depth;
        t.info.sample_rate     = static_cast<int>(t.cookie.sample_rate);
        t.info.total_frames    = t.duration;
        t.info.extradata.assign(cookie_bytes.begin(),
                                cookie_bytes.end());
            tracks_.push_back(std::move(t));
        });
    if (tracks_.empty()) {
        throw FormatError("Mp4Demuxer: no ALAC audio tracks found");
    }
    rebuild_track_info_views();
    active_track_ = 0;
    sample_index_ = 0;
    current_sample_ = 0;
}

std::optional<Packet> Mp4Demuxer::next_packet() {
    if (active_track_ >= tracks_.size()) return std::nullopt;
    auto& t = tracks_[active_track_];
    if (sample_index_ >= t.samples.size()) return std::nullopt;
    const auto [off, len] = t.samples[sample_index_];
    if (off + len > data_.size()) {
        throw FormatError("Mp4Demuxer: sample extends past mdat");
    }
    const u64 pts = static_cast<u64>(sample_index_)
                  * static_cast<u64>(t.cookie.frame_length);
    u64 dur = t.cookie.frame_length;
    if (t.duration > pts && t.duration - pts < dur) {
        dur = t.duration - pts;
    }
    Packet pkt;
    pkt.track_id    = t.info.id;
    pkt.pts         = pts;
    pkt.duration    = dur;
    pkt.is_keyframe = true;
    pkt.data.assign(
        data_.begin() + static_cast<std::ptrdiff_t>(off),
        data_.begin() + static_cast<std::ptrdiff_t>(off + len));
    ++sample_index_;
    current_sample_ = pkt.pts;
    if (sample_index_ >= t.samples.size()) pkt.is_last = true;
    return pkt;
}

void Mp4Demuxer::seek(u32 track_id, u64 sample, SeekMode mode) {
    if (track_id >= tracks_.size()) {
        throw FormatError("Mp4Demuxer: invalid track id");
    }
    auto& t = tracks_[track_id];
    if (t.samples.empty() || t.cookie.frame_length == 0) {
        throw FormatError("Mp4Demuxer: track has no samples");
    }
    const u32 frame_len = t.cookie.frame_length;
    const u64 target_frame = sample / frame_len;
    if (target_frame >= t.samples.size()) {
        throw FormatError("Mp4Demuxer: seek past end");
    }
    if (mode == SeekMode::Accurate && (sample % frame_len) != 0) {
        throw FormatError(
            "Mp4Demuxer: accurate seek not possible "
            "(sample inside frame; use SeekMode::Fast)");
    }
    active_track_   = track_id;
    sample_index_   = static_cast<std::size_t>(target_frame);
    current_sample_ = target_frame * frame_len;
}

class AlacPacketDecoder final : public PacketDecoder {
public:
void configure(const TrackInfo& info) override {
        if (!info.extradata.empty()) {
            cookie_ = alac::parse_cookie(
                std::span<const u8>(info.extradata.data(),
                                    info.extradata.size()));
            configured_ = true;
            return;
        }
        if (info.channels > 0 && info.bits_per_sample > 0 &&
            info.sample_rate > 0) {
            cookie_ = alac::Cookie{};
            cookie_.num_channels = static_cast<u8>(info.channels);
            cookie_.bit_depth = static_cast<u8>(info.bits_per_sample);
            cookie_.sample_rate = static_cast<u32>(info.sample_rate);
            cookie_.frame_length = 4096;
            configured_ = true;
            return;
        }
        throw FormatError(
            "AlacPacketDecoder::configure: missing ALAC cookie");
    }
    void set_cookie(const alac::Cookie& c) { cookie_ = c; configured_ = true; }
    encode::AudioBuffer decode(const Packet& pkt) override {
        if (!configured_) {
            throw FormatError("AlacPacketDecoder: not configured");
        }
        return alac::decode_frame(
            std::span<const u8>(pkt.data.data(), pkt.data.size()),
            cookie_);
    }
    void reset() override {}
private:
    alac::Cookie cookie_;
    bool configured_ = false;
};

// ===========================================================================
// SingleShotDemuxer — unchanged from stage 3 (fallback).
// ===========================================================================
class SingleShotDemuxer final : public Demuxer {
public:
    void open(io::Source& src) override {
        data_ = io::drain(src);
        const Format fmt = detect(std::span<const u8>(
            data_.data(), data_.size()));
        if (fmt == Format::Unknown) {
            throw FormatError("SingleShotDemuxer: unrecognised container");
        }
        buffer_ = decode(std::span<const u8>(
            data_.data(), data_.size()));
        if (buffer_.channels <= 0) {
            throw FormatError("SingleShotDemuxer: no channels");
        }
        track_ = TrackInfo{};
        track_.id              = 0;
        track_.codec           = Codec::PcmI32le;
        track_.channels        = buffer_.channels;
        track_.bits_per_sample = buffer_.bits_per_sample;
        track_.sample_rate     = buffer_.sample_rate;
        track_.total_frames    = buffer_.total_frames;
        track_.channel_mask    = buffer_.channel_mask;
        emitted_               = false;
    }
    std::span<const TrackInfo> tracks() const override {
        return std::span<const TrackInfo>(&track_, 1);
    }
    std::optional<Packet> next_packet() override {
        if (emitted_) return std::nullopt;
        emitted_ = true;
        Packet pkt;
        pkt.track_id    = 0;
        pkt.pts         = 0;
        pkt.duration    = buffer_.total_frames;
        pkt.is_keyframe = true;
        pkt.is_last     = true;
        pkt.data.resize(buffer_.samples.size() * sizeof(i32));
        if (!buffer_.samples.empty()) {
            std::memcpy(pkt.data.data(), buffer_.samples.data(),
                        pkt.data.size());
        }
        return pkt;
    }
    void seek(u32, u64, SeekMode) override {
        throw FormatError("SingleShotDemuxer: seek not supported");
    }
    bool can_seek() const noexcept override { return false; }
    StreamTimestamp current_timestamp() const override { return {}; }
    const char* container_name() const noexcept override {
        return "unknown";
    }
private:
    std::vector<u8> data_;
    encode::AudioBuffer buffer_;
    TrackInfo track_;
    bool emitted_ = false;
};

class PcmPassthroughDecoder final : public PacketDecoder {
public:
    void configure(const TrackInfo& info) override { info_ = info; }
    encode::AudioBuffer decode(const Packet& pkt) override {
        if (pkt.data.size() % sizeof(i32) != 0) {
            throw FormatError("PcmPassthroughDecoder: bad packet size");
        }
        encode::AudioBuffer out;
        out.channels        = info_.channels;
        out.bits_per_sample = info_.bits_per_sample;
        out.sample_rate     = info_.sample_rate;
        out.channel_mask    = info_.channel_mask;
        out.total_frames    = pkt.duration;
        out.samples.resize(pkt.data.size() / sizeof(i32));
        if (!out.samples.empty()) {
            std::memcpy(out.samples.data(), pkt.data.data(), pkt.data.size());
        }
        return out;
    }
    void reset() override {}
private:
    TrackInfo info_;
};

} // namespace

std::unique_ptr<Demuxer> make_demuxer(io::Source& src,
                                       std::string_view hint) {
    (void)hint;
    if (src.size() == io::kUnknownSize) {
        return std::make_unique<SingleShotDemuxer>();
    }
    u8 head[16] = {};
    const std::size_t n = src.read(std::span<u8>(head, 16));
    src.seek(0);
    if (n < 4) return std::make_unique<SingleShotDemuxer>();
    if (std::memcmp(head, "fLaC", 4) == 0) {
        auto d = std::make_unique<FlacDemuxer>();
        d->attach_source(src);
        return d;
    }
    if (std::memcmp(head, "wvpk", 4) == 0) {
        return std::make_unique<WavPackDemuxer>();
    }
    if (std::memcmp(head, "MAC ", 4) == 0
        || std::memcmp(head, "MACF", 4) == 0
        || std::memcmp(head, "MACR", 4) == 0) {
        return std::make_unique<ApeDemuxer>();
    }
    if (std::memcmp(head, "tBaK", 4) == 0) {
        return std::make_unique<TakDemuxer>();
    }
    if (std::memcmp(head, "DSD ", 4) == 0) {
        return std::make_unique<DsfDemuxer>();
    }
    if (n >= 8 && head[4] == 'f' && head[5] == 't'
        && head[6] == 'y' && head[7] == 'p') {
        return std::make_unique<Mp4Demuxer>();
    }
    // Fallback: TTA / Shorten / Bonk / WMA / DFF / Ogg-FLAC.
    return std::make_unique<SingleShotDemuxer>();
}

std::unique_ptr<PacketDecoder> make_packet_decoder(Codec codec) {
    switch (codec) {
        case Codec::Flac:
            return std::make_unique<FlacPacketDecoder>();
        case Codec::PcmI32le:
            return std::make_unique<PcmPassthroughDecoder>();
        case Codec::WavPack:
            return std::make_unique<WavPackPacketDecoder>();
        case Codec::Monkey:
            return std::make_unique<ApePacketDecoder>();
        case Codec::Tak:
            return std::make_unique<TakPacketDecoder>();
        case Codec::Dsd:
            return std::make_unique<DsfPacketDecoder>();
        case Codec::Alac:
            return std::make_unique<AlacPacketDecoder>();
        default:
            throw FormatError(
                "make_packet_decoder: no streaming decoder for this codec");
    }
}

} // namespace flakepp::intermediate