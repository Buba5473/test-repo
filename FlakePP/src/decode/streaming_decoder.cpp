// Flake++ — streaming_decoder.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/streaming_decoder.hpp"
#include "flakepp/frame.hpp"
#include "flakepp/metadata.hpp"
#include "flakepp/seektable.hpp"
#include "flakepp/pcm_common.hpp"

#include <cstring>
#include <algorithm>
#include <vector>

namespace flakepp::decode {

namespace {

struct FrameIndexEntry {
    u64 sample_start = 0;
    std::size_t byte_offset = 0;
    u32 block_size = 0;
};

std::vector<FrameIndexEntry> build_index(std::span<const u8> data,
                                         std::size_t audio_start,
                                         int stream_bps) {
    std::vector<FrameIndexEntry> idx;
    std::size_t pos = audio_start;
    u64 sample = 0;
    while (pos + 2 <= data.size()) {
        if (!(data[pos] == 0xFFu && (data[pos + 1] & 0xFEu) == 0xF8u)) break;
        const std::size_t end = frame::find_frame_end(
            data.data(), data.size(), pos, stream_bps);
        if (end == frame::npos) break;
        try {
            BitReader br(data.data() + pos, end - pos);
            const auto h = frame::parse_header(br, stream_bps);
            idx.push_back({sample, pos, static_cast<u32>(h.block_size)});
            sample += static_cast<u64>(h.block_size);
        } catch (...) {
            break;
        }
        pos = end;
    }
    return idx;
}

} // namespace

struct StreamingDecoder::Impl {
    std::span<const u8> data;
    std::size_t audio_start = 0;
    std::size_t max_alloc = 0;
    int stream_bps = 16;
    int stream_rate = 44100;
    int last_good_block_size = 0;  // for DamagePolicy::Silence

    // Built lazily on the first seek(). Sequential reads never
    // touch it (AudioKodec pattern).
    std::vector<FrameIndexEntry> index;
    bool index_built = false;

    // Sequential read cursor.
    std::size_t sequential_pos = 0;
    u64 sequential_sample = 0;

    // Random-access state.
    std::size_t next_idx = 0;
    bool random_mode = false;
    bool seek_failed = false;

    // Extended state (Phase 5).
    StreamingDecoder::DamagePolicy policy =
        StreamingDecoder::DamagePolicy::Silence;
    StreamingDecoder::DamageCallback callback;
    bool md5_check_enabled = false;
    bool md5_finalized     = false;
    flakepp::Md5 md5_state;
    std::array<u8, 16> stored_md5{};
    bool has_stored_md5 = false;
    flakepp::u32 last_frame_bits = 0;
    StreamingDecoder::DecodeStats stats;
    flakepp::u64 last_frame_size_bytes = 0;

    void ensure_index() {
        if (index_built) return;
        index = build_index(data, audio_start, stream_bps);
        index_built = true;
    }

    void seek_via_seektable(flakepp::u64 target,
                            flakepp::u64& out_sample,
                            std::size_t& out_byte) {
        using namespace flakepp::metadata::seektable;
        try {
            const auto walk = flakepp::metadata::walk_metadata(data);
            for (const auto& b : walk.blocks) {
                if (b.type != 3) continue;
                const auto body = data.subspan(b.offset + 4, b.length - 4);
                const auto points = parse_body(body);
                if (points.empty()) return;
                flakepp::u64 best_s = 0;
                flakepp::u64 best_o = 0;
                for (const auto& pt : points) {
                    if (pt.sample_number == static_cast<flakepp::u64>(-1)) continue;
                    if (pt.sample_number <= target
                        && pt.sample_number >= best_s) {
                        best_s = pt.sample_number;
                        best_o = pt.stream_offset;
                    }
                }
                if (best_o > 0) {
                    out_sample = best_s;
                    out_byte   = walk.audio_start + best_o;
                }
                return;
            }
        } catch (...) { /* fall through to full index */ }
    }

    void record_frame(const decode::Frame& fr, std::size_t bytes) {
        if (fr.block_size > 0) last_good_block_size = fr.block_size;
        stats.read_samples += static_cast<flakepp::u64>(fr.block_size);
        stats.total_frames += 1;
        last_frame_size_bytes = static_cast<flakepp::u64>(bytes);
        last_frame_bits = static_cast<flakepp::u32>(
            bytes * 8u * static_cast<flakepp::u32>(std::max(1, stream_rate)) /
            std::max<flakepp::u64>(1u, static_cast<flakepp::u64>(fr.block_size)));
        if (md5_check_enabled) {
            const int bp = (stream_bps + 7) / 8;
            std::vector<u8> raw(fr.samples.size()
                                * static_cast<std::size_t>(bp));
            u8* dst = raw.data();
            for (flakepp::i32 s : fr.samples) {
pcm_common::pack_i32_le(dst, s, bp);
dst += bp;
}
            md5_state.update(raw.data(), raw.size());
        }
    }

    void handle_damage(flakepp::u64 sample_pos, flakepp::u64 size) {
        stats.damaged_samples += size;
        stats.skipped_frames += 1;
        if (callback) callback({sample_pos, size});
    }

    void finalize_md5() {
        if (!md5_check_enabled || md5_finalized) return;
        md5_finalized = true;
        const auto digest = md5_state.finalize();
        stats.md5_verified = true;
        if (!has_stored_md5) return;
        bool zero = true;
        for (u8 b : stored_md5) if (b != 0) { zero = false; break; }
        if (zero) return;
        stats.md5_matches = (digest == stored_md5);
    }
};

ProbeInfo probe(std::span<const u8> native_flac) {
    ProbeInfo out;
    if (native_flac.size() < 4 ||
        std::memcmp(native_flac.data(), "fLaC", 4) != 0) {
        throw FormatError("probe: not a native FLAC stream");
    }
    const auto walk = metadata::walk_metadata(native_flac);
    if (!walk.found_streaminfo) {
        throw FormatError("probe: missing STREAMINFO");
    }
    const auto si = metadata::StreamInfo::parse(
        std::span<const u8>(native_flac.data() + walk.streaminfo_body_pos,
                            walk.streaminfo_body_len));
    out.channels        = si.channels;
    out.bits_per_sample = si.bits_per_sample;
    out.sample_rate     = si.sample_rate;
    out.total_samples   = si.total_samples;
    out.audio_start     = walk.audio_start;
    out.stored_md5      = si.md5;
    static constexpr std::array<u8, 16> kZero{};
    out.has_md5 = (si.md5 != kZero);
    return out;
}

StreamingDecoder::StreamingDecoder(std::span<const u8> native_flac,
                                   std::size_t max_allocation_bytes)
    : impl_(std::make_unique<Impl>()) {
    info_ = probe(native_flac);
    impl_->data = native_flac;
    impl_->audio_start = info_.audio_start;
    impl_->stream_bps = info_.bits_per_sample;
    impl_->stream_rate = info_.sample_rate > 0 ? info_.sample_rate : 44100;
    impl_->max_alloc = max_allocation_bytes;
    impl_->sequential_pos = info_.audio_start;
    // The frame index is NOT built here. Pure sequential reads
    // stream straight through the file (audiojs/decode pattern);
    // seek() builds it on demand.
}

StreamingDecoder::~StreamingDecoder() = default;

void StreamingDecoder::set_damage_policy(DamagePolicy p) {
    impl_->policy = p;
}

void StreamingDecoder::set_damage_callback(DamageCallback cb) {
    impl_->callback = std::move(cb);
}

void StreamingDecoder::enable_md5_check(bool on) {
    impl_->md5_check_enabled = on;
    if (on && !impl_->has_stored_md5) {
        impl_->stored_md5 = info_.stored_md5;
        impl_->has_stored_md5 = info_.has_md5;
    }
}

StreamingDecoder::DecodeStats StreamingDecoder::stats() const {
    auto s = impl_->stats;
    if (eof_) impl_->finalize_md5();
    s.md5_verified   = impl_->stats.md5_verified;
    s.md5_matches    = impl_->stats.md5_matches;
    s.stream_samples = info_.total_samples;
    // Mirror decode_stream's trailing-truncation so callers
    // can detect a spurious trailing block without decoding
    // the whole stream again.
    if (info_.total_samples > 0 && s.read_samples > info_.total_samples) {
        s.truncated_samples = static_cast<std::size_t>(
            s.read_samples - info_.total_samples);
    }
    return s;
}

bool StreamingDecoder::seek_failed() const noexcept {
    return impl_->seek_failed;
}

void StreamingDecoder::clear_seek_error() noexcept {
    impl_->seek_failed = false;
}

flakepp::u32 StreamingDecoder::last_frame_bits() const {
    return impl_->last_frame_bits;
}

void StreamingDecoder::set_max_allocation_bytes(std::size_t bytes) noexcept {
    impl_->max_alloc = bytes;
}

void StreamingDecoder::seek(u64 target_sample) {
    // Prefer the file's own SEEKTABLE.
    {
        flakepp::u64 st_sample = 0;
        std::size_t st_byte = 0;
        impl_->seek_via_seektable(target_sample, st_sample, st_byte);
        if (st_byte > 0) {
            impl_->random_mode = true;
            impl_->ensure_index();
            // Phase 1: find the frame whose byte_offset matches the
            // SEEKTABLE entry — this is our lower bound.
            std::size_t lo = 0, hi = impl_->index.size();
            while (lo + 1 < hi) {
                const std::size_t mid = (lo + hi) / 2;
                if (impl_->index[mid].byte_offset <= st_byte) lo = mid;
                else hi = mid;
            }
            // Phase 2: from that lower bound, binary-search forward by
            // sample_start to land on floor(target). The SEEKTABLE point
            // is <= target but may be far behind it on sparse tables;
            // stopping at the SEEKTABLE frame would make Fast-seek land
            // well before floor(target), and Accurate-seek would falsely
            // report seek_failed on every target inside the next frame.
            if (!impl_->index.empty() && lo < impl_->index.size()) {
                std::size_t lo2 = lo, hi2 = impl_->index.size();
                while (lo2 + 1 < hi2) {
                    const std::size_t mid2 = (lo2 + hi2) / 2;
                    if (impl_->index[mid2].sample_start <= target_sample)
                        lo2 = mid2;
                    else hi2 = mid2;
                }
                impl_->next_idx = lo2;
                current_sample_ = impl_->index[lo2].sample_start;
                impl_->seek_failed = false; // seektable-seek: clear stale failure
eof_ = false;
return;
}
        }
    }
    impl_->ensure_index();
    impl_->random_mode = true;
    if (impl_->index.empty()) {
        impl_->seek_failed = true;
        current_sample_ = 0;
        eof_ = false;
        impl_->next_idx = 0;
        return;
    }
    impl_->seek_failed = false;
    std::size_t lo = 0, hi = impl_->index.size();
    while (lo + 1 < hi) {
        const std::size_t mid = (lo + hi) / 2;
        if (impl_->index[mid].sample_start <= target_sample) lo = mid;
        else hi = mid;
    }
    impl_->next_idx = lo;
    current_sample_ = impl_->index[lo].sample_start;
    eof_ = false;
}

void StreamingDecoder::seek(u64 target_sample, SeekMode mode) {
    // Frame-aligned seek first (existing behaviour).
    seek(target_sample);
    if (mode != SeekMode::Accurate) return;
    if (eof_) return;
    // Exactness check: whole-frame formats can only land at
    // frame boundaries. If the caller wanted an exact
    // sample and the nearest frame boundary is before it,
    // flag the failure and leave current_sample_ at floor.
    // Callers who need exact positioning should seek(Fast)
    // and skip the remainder manually (RegionDecoder does
    // exactly this).
    if (current_sample_ != target_sample) {
        impl_->seek_failed = true;
    }
}

Frame StreamingDecoder::nextFrame() {
    if (eof_) return {};
auto finish = [&](Frame&& fr, std::size_t bytes) -> Frame {
        impl_->record_frame(fr, bytes);
        if (impl_->sequential_pos >= impl_->data.size()) eof_ = true;
        if (eof_) impl_->finalize_md5();
        return std::move(fr);
    };
    if (impl_->random_mode) {
        if (impl_->next_idx >= impl_->index.size()) {
            eof_ = true;
            return {};
        }
        const auto& entry = impl_->index[impl_->next_idx];
        const std::size_t next_off =
            (impl_->next_idx + 1 < impl_->index.size())
                ? impl_->index[impl_->next_idx + 1].byte_offset
                : impl_->data.size();
        const std::size_t len = next_off - entry.byte_offset;

        if (impl_->max_alloc > 0) {
            const std::size_t need =
                static_cast<std::size_t>(entry.block_size) *
                static_cast<std::size_t>(info_.channels) * sizeof(i32);
            if (need > impl_->max_alloc) {
                throw FormatError(
                    "StreamingDecoder: block allocation exceeds "
                    "max_allocation_bytes");
            }
        }
        Frame fr;
        try {
            fr = decode::decode_frame(
                std::span<const u8>(
                    impl_->data.data() + entry.byte_offset, len),
                info_.bits_per_sample);
        } catch (...) {
            impl_->handle_damage(current_sample_,
                                 static_cast<flakepp::u64>(
                                     impl_->last_good_block_size));
            impl_->stats.damaged_frames += 1;
            if (impl_->stats.first_error_offset == 0) {
                impl_->stats.first_error_offset = current_sample_;
            }
            switch (impl_->policy) {
                case DamagePolicy::Fail:
                    throw FormatError("streaming: damaged frame");
                case DamagePolicy::Skip:
                    eof_ = true;
                    return {};
                case DamagePolicy::Silence: {
                    Frame zero;
                    zero.channels        = info_.channels;
                    zero.bits_per_sample = info_.bits_per_sample;
                    zero.block_size      = impl_->last_good_block_size;
                    if (impl_->last_good_block_size > 0 &&
                        info_.channels > 0) {
                        zero.samples.assign(
                            static_cast<std::size_t>(impl_->last_good_block_size)
                            * static_cast<std::size_t>(info_.channels),
                            0);
                    }
                    // consume the damaged frame so callers
                    // looping until eof() make progress.
                    current_sample_ = entry.sample_start +
                        static_cast<u64>(impl_->last_good_block_size);
                    ++impl_->next_idx;
                    if (impl_->next_idx >= impl_->index.size()) eof_ = true;
                    return zero;
                }
            }
            return {};
        }
        current_sample_ = entry.sample_start;
        ++impl_->next_idx;
        if (impl_->next_idx >= impl_->index.size()) eof_ = true;
        return finish(std::move(fr), len);
    }

    // Sequential path — no index, no per-frame bookkeeping.
    if (impl_->sequential_pos + 2 > impl_->data.size()) {
        eof_ = true;
        return {};
    }
const std::size_t start_of_frame =
            impl_->sequential_pos;

    const std::size_t end = frame::find_frame_end(
        impl_->data.data(), impl_->data.size(),
        impl_->sequential_pos, info_.bits_per_sample);
    if (end == frame::npos) {
        eof_ = true;
        return {};
    }
    Frame fr;
    try {
        fr = decode::decode_frame(
            std::span<const u8>(
                impl_->data.data() + impl_->sequential_pos,
                end - impl_->sequential_pos),
            info_.bits_per_sample);
    } catch (...) {
        // honour the configured policy here too.
        impl_->handle_damage(impl_->sequential_sample,
            static_cast<flakepp::u64>(impl_->last_good_block_size));
        impl_->stats.damaged_frames += 1;
        if (impl_->stats.first_error_offset == 0)
            impl_->stats.first_error_offset = impl_->sequential_sample;
        if (impl_->policy == DamagePolicy::Fail)
            throw FormatError("streaming: damaged frame");
        impl_->sequential_pos = end;
        if (impl_->policy == DamagePolicy::Silence &&
            impl_->last_good_block_size > 0) {
            Frame zero;
            zero.channels        = info_.channels;
            zero.bits_per_sample = info_.bits_per_sample;
            zero.block_size      = impl_->last_good_block_size;
            zero.samples.assign(static_cast<std::size_t>(zero.block_size) *
                static_cast<std::size_t>(info_.channels), 0);
            current_sample_ = impl_->sequential_sample;
            impl_->sequential_sample += static_cast<u64>(zero.block_size);
            if (impl_->sequential_pos >= impl_->data.size()) eof_ = true;
            return zero;
        }
        eof_ = true;
        return {};
    }
    current_sample_ = impl_->sequential_sample;
    impl_->sequential_sample += static_cast<u64>(fr.block_size);
    impl_->sequential_pos = end;
    if (impl_->sequential_pos >= impl_->data.size()) eof_ = true;
    return finish(std::move(fr), end - start_of_frame);
}

} // namespace flakepp::decode