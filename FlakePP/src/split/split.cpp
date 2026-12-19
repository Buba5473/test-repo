// Flake++ — split.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/split.hpp"

#include "flakepp/io.hpp"
#include "flakepp/cue.hpp"
#include "flakepp/decode.hpp"
#include "flakepp/recompress.hpp"
#include "flakepp/metadata.hpp"
#include "flakepp/lock.hpp"
#include "flakepp/disk.hpp"
#include "flakepp/signal.hpp"
#include "flakepp/journal.hpp"
#include "flakepp/ogg.hpp"
#include "flakepp/streaming_decoder.hpp"
#include "flakepp/validation.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <sstream>

namespace flakepp::split {

namespace {

std::vector<flakepp::u8> prepare_native_flac(
    const std::filesystem::path& path) {
    auto data = flakepp::io::read_all(path);
    const std::size_t id3 = flakepp::metadata::skip_id3v2(
        std::span<const flakepp::u8>(data.data(), data.size()));
    if (id3 > 0) {
        data.erase(data.begin(),
                   data.begin() + static_cast<std::ptrdiff_t>(id3));
    }
    if (data.size() >= 4 && data[0] == 'O' && data[1] == 'g' &&
        data[2] == 'g' && data[3] == 'S') {
        flakepp::ogg::ChainedInfo info;
        data = flakepp::ogg::unwrap_flac_chained(data, &info);
        if (info.links.size() > 1) {
            throw flakepp::FormatError(
                "split: chained Ogg FLAC is not supported; "
                "use 'flakepp ogg --action unwrap' first");
        }
    }
    if (data.size() < 4 ||
        std::memcmp(data.data(), "fLaC", 4) != 0) {
        throw flakepp::FormatError("split: not a native FLAC stream");
    }
    return data;
}

std::string pad_int(int v, int width) {
    std::ostringstream os;
    os.width(width);
    os.fill('0');
    os << v;
    return os.str();
}

} // namespace

// CUE titles are untrusted input; never let them
// escape output_dir or produce invalid filenames.
static std::string sanitize_component(std::string s) {
    for (char& c : s) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|' || u < 0x20)
            c = '_';
    }
    if (s == "." || s == "..") s = "_";
    return s;
}

std::string expand_template(const std::string& pattern,
                            const cue::Album& album,
                            const cue::Track& track,
                            int track_index) {
    std::string out;
    out.reserve(pattern.size() + 32);

    std::size_t i = 0;
    while (i < pattern.size()) {
        if (pattern[i] != '{') {
            out.push_back(pattern[i++]);
            continue;
        }
        const auto close = pattern.find('}', i);
        if (close == std::string::npos) {
            out.push_back(pattern[i++]);
            continue;
        }
        const std::string key = pattern.substr(i + 1, close - i - 1);

        if (key.size() > 2 && key.substr(0, 2) == "n:") {
            try {
                out += pad_int(track.number, std::stoi(key.substr(2)));
            } catch (...) { out += key; }
        } else if (key == "n") {
            out += std::to_string(track.number);
        } else if (key == "i") {
            out += std::to_string(track_index);
        } else if (key == "title") {
            out += sanitize_component(track.title.empty() ? "Untitled" : track.title);
        } else if (key == "artist" || key == "performer") {
            out += sanitize_component(track.performer.empty() ? album.performer : track.performer);
        } else if (key == "album") {
            out += sanitize_component(album.title);
        } else if (key == "genre") {
            out += sanitize_component(album.genre);
        } else if (key == "date") {
            out += sanitize_component(album.date);
        } else {
            out += "{" + key + "}";
        }
        i = close + 1;
    }
    return out;
}

Stats split_image(const Config& cfg) {
    const auto t0 = std::chrono::steady_clock::now();

    std::unique_ptr<DirectoryLock> lock;
    std::unique_ptr<journal::Journal> jr;

    // Parse FLAC first so CUE timestamps are interpreted
    // with the actual stream sample rate, not the 44.1 kHz
    // default. Splitting a 48/96/192 kHz image with the
    // wrong rate shifts every track boundary.
    // Load native FLAC bytes once (handles ID3v2 + Ogg unwrap).
    const auto flac_bytes = prepare_native_flac(cfg.input_flac);

    // Extract STREAMINFO directly — no full parse_flac() needed.
    flakepp::metadata::BlockWalk walk;
    try {
        walk = flakepp::metadata::walk_metadata(
            std::span<const flakepp::u8>(
                flac_bytes.data(), flac_bytes.size()));
    } catch (const flakepp::FormatError& e) {
        throw flakepp::FormatError(
            std::string("split: ") + e.what());
    }
    if (!walk.found_streaminfo) {
        throw flakepp::FormatError("split: missing STREAMINFO");
    }
    const auto si = flakepp::metadata::StreamInfo::parse(
        std::span<const flakepp::u8>(
            flac_bytes.data() + walk.streaminfo_body_pos,
            walk.streaminfo_body_len));
    if (walk.audio_start >= flac_bytes.size()) {
        throw flakepp::FormatError("split: FLAC has no audio frames");
    }
    // STREAMINFO.total_samples is the only reliable source for
    // track boundaries in a CUE split.  Zero means "unknown"
    // per RFC 9639 §8.2 — refuse rather than guess.
    if (si.total_samples == 0) {
        throw flakepp::FormatError(
            "split: STREAMINFO.total_samples is unknown; "
            "cannot split without explicit total");
    }

    auto album = cue::parse_file(cfg.cue_path, si.sample_rate);
    if (album.tracks.empty()) {
        throw FormatError("split_image: CUE contains no tracks");
    }
    if (album.tracks.size() > 99) {
        throw FormatError("split_image: too many tracks (FLAC limit is 99)");
    }
    const std::size_t ch = static_cast<std::size_t>(si.channels);
    if (ch == 0) {
        throw FormatError("split_image: input FLAC has zero channels");
    }

    // Per-track streaming: only one track's PCM is held at a time.
    // Peak memory is O(flac_bytes) instead of O(flac + decoded_pcm).
    std::unique_ptr<flakepp::decode::StreamingDecoder> decoder;
    if (!cfg.dry_run) {
        decoder = std::make_unique<flakepp::decode::StreamingDecoder>(
            std::span<const flakepp::u8>(
                flac_bytes.data(), flac_bytes.size()));
    }

    const u64 total_frames = si.total_samples;

    // Track boundaries. With --prepend-pregap, each track absorbs its
    // own INDEX 00 pregap; both start and end must use effective_start
    // so adjacent tracks do not overlap on the pregap region.
    struct Bounds { u64 start; u64 end; };
    // Auto-detect CUE style when cfg.pregap == Auto.
    auto mode = cfg.pregap;
    if (mode == Config::Pregap::Auto) {
        const auto detected = cue::detect_style(album);
        switch (detected) {
            case cue::Style::GapsAppended:
                mode = Config::Pregap::Append;   break;
            case cue::Style::GapsPrepended:
            default:
                mode = Config::Pregap::Prepend;  break;
        }
    }
    const bool prepend = (mode == Config::Pregap::Prepend);
    const bool append  = (mode == Config::Pregap::Append);
    std::vector<Bounds> bounds(album.tracks.size());
    for (std::size_t i = 0; i < album.tracks.size(); ++i) {
        bounds[i].start = album.tracks[i].effective_start(prepend);
        if (i + 1 < album.tracks.size()) {
            // When pregap is discarded, the next track's
            // pregap must NOT be included in this track.
            // Truncate at the next track's pregap start
            // (or its INDEX 01 if no pregap exists).
            const auto& next = album.tracks[i + 1];
            if (prepend) {
                bounds[i].end = next.effective_start(true);
            } else if (append) {
                bounds[i].end = next.start_sample();
            } else {
                bounds[i].end = next.has_pregap
                    ? next.pregap_start_sample
                    : next.start_sample();
            }
        } else {
            bounds[i].end = total_frames;
        }
        if (bounds[i].end > total_frames) bounds[i].end = total_frames;
        if (bounds[i].start > bounds[i].end) bounds[i].start = bounds[i].end;
    }// HTOA (Hidden Track One Audio): gap at image start.
    bool htoa_keep = false;
u64 htoa_len = 0;
if (!album.tracks.empty()
&& album.tracks[0].has_pregap
&& album.tracks[0].pregap_start_sample == 0
&& album.tracks[0].start_sample() > 0) {
htoa_len = album.tracks[0].start_sample();
switch (cfg.htoa) {
case Config::HtoaPolicy::Keep: htoa_keep = true; break;
case Config::HtoaPolicy::Discard: break;
case Config::HtoaPolicy::Threshold: {
const u64 threshold = (cfg.htoa_threshold_ms > 0)
? static_cast<u64>(cfg.htoa_threshold_ms) *
static_cast<u64>(si.sample_rate) / 1000
: cfg.htoa_threshold_samples;
htoa_keep = htoa_len > threshold;
break;
}
}
// Prepend mode starts track 1 at sample 0; skip the HTOA region unless
// it is kept as a separate track. Append mode already starts at INDEX 01.
if (!htoa_keep && bounds[0].start == 0) bounds[0].start = htoa_len;
}


    if (!cfg.dry_run) {
        std::filesystem::create_directories(cfg.output_dir);
    }

    if (!cfg.dry_run && !cfg.no_lock) {
        lock = std::make_unique<DirectoryLock>(cfg.output_dir);
    }

    Stats stats;
    stats.total_input_bytes = std::filesystem::file_size(cfg.input_flac);
    // Pre-flight integrity checks (Flacon-inspired).
    {
        std::vector<std::filesystem::path> out_paths;
        out_paths.reserve(album.tracks.size());
        for (const auto& track : album.tracks) {
            out_paths.push_back(cfg.output_dir /
                expand_template(cfg.template_pattern, album, track,
                                static_cast<int>(&track - album.tracks.data() + 1)));
        }
        std::vector<int> discs(album.tracks.size(), 1);
        const auto warnings = flakepp::validation::validate_before_split(
            album, out_paths, discs);
        for (const auto& w : warnings) {
            std::fprintf(stderr, "split: warning: %s\n", w.message.c_str());
        }
    }

    if (!cfg.dry_run && !cfg.no_quota_check) {
        try {
            disk::check_space(cfg.output_dir,
                              stats.total_input_bytes);
        } catch (const IoError&) {
            throw;
        }
    }

    if (!cfg.dry_run && cfg.enable_journal) {
        jr = std::make_unique<journal::Journal>(
            cfg.output_dir / ".flakepp.journal");
    }

    if (htoa_keep && !cfg.dry_run) {
const auto hpath = cfg.output_dir / "00 - HTOA.flac";
bool write_it = true;
if (std::filesystem::exists(hpath)) {
if (cfg.overwrite == Config::Overwrite::Fail)
throw IoError("split_image: output exists: " + hpath.string());
if (cfg.overwrite == Config::Overwrite::Skip) write_it = false;
}
if (write_it) {
decoder->seek(0);
std::vector<flakepp::i32> hs;
hs.reserve(static_cast<std::size_t>(htoa_len) * ch);
u64 got = 0;
while (got < htoa_len && !decoder->eof()) {
auto fr = decoder->nextFrame();
if (fr.channels == 0) break;
const u64 take = std::min<u64>(
static_cast<u64>(fr.block_size), htoa_len - got);
hs.insert(hs.end(), fr.samples.begin(),
fr.samples.begin() + static_cast<std::ptrdiff_t>(take * ch));
got += take;
}
encode::AudioBuffer hb;
hb.channels = si.channels; hb.bits_per_sample = si.bits_per_sample;
hb.sample_rate = si.sample_rate; hb.total_frames = got;
hb.samples = std::move(hs);
auto hcfg = cfg.encoder;
if (hcfg.block_size <= 0) hcfg.block_size = 4096;
metadata::MetadataChain hc; metadata::VorbisComment hv;
hv.set("TITLE", "HTOA"); hc.add_vorbis(std::move(hv));
hcfg.metadata = std::move(hc);
auto hf = encode::encode_buffer(hb, hcfg);
if (jr) jr->record_created(hpath);
io::atomic_write(hpath, hf);
TrackResult ht;
ht.number = 0; ht.title = "HTOA"; ht.output_path = hpath;
ht.start_sample = 0; ht.length_samples = got; ht.output_bytes = hf.size();
stats.tracks.push_back(std::move(ht));
stats.total_output_bytes += hf.size();
}
}
for (std::size_t i = 0; i < album.tracks.size(); ++i) {
        signal::check_cancelled();
        const auto& track = album.tracks[i];
        TrackResult tr;
        tr.number = track.number;
        tr.title = track.title;
        tr.start_sample = bounds[i].start;
        tr.length_samples = bounds[i].end - bounds[i].start;
        tr.output_path = cfg.output_dir /
            expand_template(cfg.template_pattern, album, track,
                            static_cast<int>(i + 1));

        if (tr.length_samples == 0) {
            tr.skipped = true;
            stats.tracks.push_back(tr);
            continue;
        }

        if (cfg.overwrite == Config::Overwrite::Fail &&
            std::filesystem::exists(tr.output_path)) {
            throw IoError("split_image: output exists: " +
                          tr.output_path.string());
        }
        if (cfg.overwrite == Config::Overwrite::Skip &&
            std::filesystem::exists(tr.output_path)) {
            tr.skipped = true;
            stats.tracks.push_back(tr);
            continue;
        }

        if (!cfg.dry_run) {
            // Seek to track start (frame-accurate; skip within frame).
            decoder->seek(tr.start_sample);
            u64 skip = tr.start_sample - decoder->currentSample();

            std::vector<flakepp::i32> track_samples;
            track_samples.reserve(
                static_cast<std::size_t>(tr.length_samples) * ch);

            u64 collected = 0;
            while (collected < tr.length_samples && !decoder->eof()) {
                auto fr = decoder->nextFrame();
                if (fr.channels == 0) break;
                const flakepp::i32* src = fr.samples.data();
                u64 avail = static_cast<u64>(fr.block_size);
                if (skip > 0) {
                    const u64 s = std::min(skip, avail);
                    src += s * ch;
                    avail -= s;
                    skip -= s;
                }
                if (avail == 0) continue;
                const u64 need = tr.length_samples - collected;
                const u64 take = std::min(avail, need);
                track_samples.insert(track_samples.end(),
                                     src, src + take * ch);
                collected += take;
            }
            if (collected != tr.length_samples) {
                throw flakepp::FlakeError(
                    "split: track " + std::to_string(track.number) +
                    " got " + std::to_string(collected) + " of " +
                    std::to_string(tr.length_samples) + " samples");
            }

            encode::AudioBuffer buf;
            buf.channels        = si.channels;
            buf.bits_per_sample = si.bits_per_sample;
            buf.sample_rate     = si.sample_rate;
            buf.total_frames    = tr.length_samples;
            buf.samples         = std::move(track_samples);

            auto enc_cfg = cfg.encoder;
            if (enc_cfg.block_size <= 0) enc_cfg.block_size = 4096;

            metadata::MetadataChain chain;
            metadata::VorbisComment vc;
            if (!track.title.empty()) vc.set("TITLE", track.title);
            if (!track.performer.empty()) vc.set("ARTIST", track.performer);
            else if (!album.performer.empty())
                vc.set("ARTIST", album.performer);
            if (!album.title.empty()) vc.set("ALBUM", album.title);
            if (!album.genre.empty()) vc.set("GENRE", album.genre);
            if (!album.date.empty()) vc.set("DATE", album.date);
            vc.set("TRACKNUMBER", std::to_string(track.number));
            vc.set("TRACKTOTAL", std::to_string(album.tracks.size()));
            chain.add_vorbis(std::move(vc));
            enc_cfg.metadata = std::move(chain);

            auto flac = encode::encode_buffer(buf, enc_cfg);
            if (jr) jr->record_created(tr.output_path);
            io::atomic_write(tr.output_path, flac);
            tr.output_bytes = flac.size();
            stats.total_output_bytes += flac.size();

            if (cfg.verify && !encode::verify_flac(tr.output_path)) {
                throw FlakeError(
                    "split_image: verification failed for " +
                    tr.output_path.string());
            }
        }

        stats.tracks.push_back(tr);
        if (cfg.progress) {
            cfg.progress(track.number,
                         static_cast<int>(album.tracks.size()),
                         tr.output_path.string());
        }
    }

    if (cfg.delete_source && !cfg.dry_run) {
        bool any_skipped = false;
        for (const auto& t : stats.tracks) {
            if (t.skipped) { any_skipped = true; break; }
        }
        if (any_skipped) {
            std::fprintf(stderr,
                "split: not deleting source; some tracks "
                "were skipped\n");
        } else {
            std::error_code ec;
            std::filesystem::remove(cfg.input_flac, ec);
        }
    }

    const auto t1 = std::chrono::steady_clock::now();
    stats.elapsed_seconds = std::chrono::duration<double>(t1 - t0).count();

    if (jr) jr->commit();

    return stats;
}

} // namespace flakepp::split