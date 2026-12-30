// ============================================================================
//  mp3packercpp — High-level optimizer orchestration implementation
//  ---------------------------------------------------------------------------
//  This translation unit implements the Mp3Optimizer class and the two free
//  functions (`optimize_mp3`, `estimate_savings`) declared in optimizer.hpp.
//
//  Pipeline stages
//  ---------------
//    1. parse          — Mp3Parser → ParsedStream
//    2. recompress     — HuffmanRecompressor (in place, updates side_info)
//    3. output_mode    — VbrToCbrConverter / CbrToVbrConverter (optional)
//    4. bitrate_ctrl   — BitrateController (applies -b, -r, -R)
//    5. reservoir      — BitReservoirSolver → main_data_begin[]
//    6. pack           — FramePacker → bytes
//    7. assemble       — ID3v2 + frames + XING + ID3v1
//
//  Design notes
//  ------------
//  * Every stage is separately cancellable via `cfg_.cancel_flag` and the
//    progress callback.
//
//  * XING / VBRI writing is delegated to `lame_header.hpp`. The helper
//    functions `write_xing_into_first_frame` and
//    `write_vbri_into_first_frame` each emit the MPEG frame header,
//    zero the side-info block, and place the metadata payload at the
//    correct offset — callers pass the full frame buffer, not a subspan.
//
//  * verify_round_trip() compares ONLY fields that must survive a
//    lossless round-trip:
//        - header.version / header.mode / header.layer
//        - header.samplerate_idx / mode_ext / emphasis
//        - header.copyright / original / is_private
//        - side_info.scfsi[0..1]
//        - side_info.gr_ch[..].{window_switching, block_type,
//                              mixed_block_flag, global_gain,
//                              scalefac_compress, big_values,
//                              preflag, scalefac_scale}
//        - big_values[gr][ch], count1[gr][ch]
//        - scalefac_bits[gr][ch], scalefac_bit_count[gr][ch]
//        - scalefactors[gr][ch].values
//    Fields that the optimizer legitimately rewrites are NOT compared:
//        - side_info.main_data_begin        (reservoir solver)
//        - side_info.gr_ch[..].table_select{,_b,_c} /
//          count1table_select / part2_3_length  (Huffman recompression)
//
//  License: MIT
// ============================================================================

#include "core/optimizer.hpp"
#include "core/optimizer_verify.hpp"
#include "core/bitrate_ctrl.hpp"
#include "core/parallel.hpp"
#include "core/range_split.hpp"
#include "core/mpeg_tables.hpp"
#include "simd/dispatch.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <format>
#include <limits>
#include <mutex>
#include <new>
#include <thread>
#include <utility>
#include <vector>


MP3PACKER_WARN_CONVERSION_PUSH

namespace mp3packer::core {


using detail::measure_frame;
// ============================================================================
//  Anonymous namespace: internal helpers
// ============================================================================

namespace {

using Clock = std::chrono::steady_clock;
using Ms    = std::chrono::milliseconds;
using Us    = std::chrono::microseconds;

// Upper bound on full-stream layout passes (shrink / fill). Keeps the
// worst case O(n) instead of O(n^2); ONE value for both passes.
inline constexpr usize kMaxLayoutPasses = 4096;

[[nodiscard]] inline Ms
elapsed_ms(Clock::time_point start) noexcept
{
    return std::chrono::duration_cast<Ms>(Clock::now() - start);
}

[[nodiscard]] inline Us
elapsed_us(Clock::time_point start) noexcept
{
    return std::chrono::duration_cast<Us>(Clock::now() - start);
}

// ---------------------------------------------------------------------------
//  recompress_granule_channel
// ---------------------------------------------------------------------------
//
//  Recompress a single (granule, channel) pair: choose the optimal Huffman
//  table for the big_values region and the optimal count1 table for the
//  count1 region. Updates `gc.table_select`, `gc.table_select_b`,
//  `gc.table_select_c`, `gc.count1table_select` and `gc.part2_3_length`
//  in place.
//
//  Returns the number of bits saved (positive = fewer bits).
//
[[nodiscard]] std::expected<i64, OptimizeError>
recompress_granule_channel(GranuleChannelSideInfo&     gc,
                           std::span<const QuantPair>  big_values,
                           std::span<const Count1Quad> count1,
                           u32                         sf_bits_count,
                           u32                         sample_rate_hz,
                           const RecompressionConfig&  huffman_cfg) noexcept
{
    HuffmanRecompressor recomp{huffman_cfg};

    // Snapshot original state for rollback if per-granule verification
    // fails.
    const u16  snap_part2_3 = gc.part2_3_length;
    const u8   snap_table   = gc.table_select;
    const u8   snap_table_b = gc.table_select_b;
    const u8   snap_table_c = gc.table_select_c;
    const bool snap_count1  = gc.count1table_select;

    // Restore `gc` to its pre-recompression state. Called on every
    // failure path below: a partially mutated GranuleChannelSideInfo
    // would otherwise produce a corrupted side-info block.
    auto rollback = [&]() noexcept {
        gc.part2_3_length     = mask_to<u16, 12>(snap_part2_3);
        gc.table_select       = mask_to<u8, 5>(snap_table);
        gc.table_select_b     = mask_to<u8, 5>(snap_table_b);
        gc.table_select_c     = mask_to<u8, 5>(snap_table_c);
        gc.count1table_select = snap_count1;
    };

    // ---- big_values (region-aware) ----------------------------------------
    BigValuesRegions regs = compute_big_values_regions(
        gc.big_values,
        gc.window_switching != 0,
        gc.block_type,
        gc.table_select,
        gc.table_select_b,
        gc.table_select_c,
        gc.region0_count,
        gc.region1_count,
        sample_rate_hz);
    // Recompress all three big_values regions in one pass and
    // return per-region best tables.
    const auto bv_agg = recompress_big_values_regions(
        big_values, regs, huffman_cfg);
    for (std::size_t r = 0; r < 3; ++r) {
        if (regs.count[r] == 0) continue;
        const auto& rr = bv_agg.regions[r];
        if (rr.best_table != kInvalidTable
            && rr.bits_saved() >= static_cast<i64>(huffman_cfg.min_savings))
        {
            const u32 bt = rr.best_table;
            if (r == 0) gc.table_select   = mask_to<u8, 5>(bt);
            if (r == 1) gc.table_select_b = mask_to<u8, 5>(bt);
            if (r == 2) gc.table_select_c = mask_to<u8, 5>(bt);
        }
    }

    // ---- count1 -----------------------------------------------------------
    const bool old_c1_table = gc.count1table_select;
    auto c1_result = recomp.recompress_count1(count1, old_c1_table);
    const bool c1_applied =
        c1_result.best_table != kInvalidTable
        && c1_result.bits_saved() >= static_cast<i64>(huffman_cfg.min_savings);
    if (c1_applied) {
        gc.count1table_select = (c1_result.best_table == kCount1TableB);
    }
    
    // ---- Assemble part2_3_length from precomputed costs ------------------
    //  part2_3_length = scalefactor_bits + huffman_bits. The region and
    //  count1 costs were already evaluated by recompress_big_values_regions()
    //  and recompress_count1(); reusing them removes a redundant
    //  compute_region_cost() sweep and a full count1 re-count from the
    //  hottest loop in the pipeline. The impossibility check is preserved:
    //  a region whose chosen table cannot encode the data still rolls back.
    const u32 sf_bits_total = sf_bits_count;
    std::size_t bv_cost = 0;
    for (std::size_t r = 0; r < 3; ++r) {
        if (regs.count[r] == 0) continue;
        const auto& rr = bv_agg.regions[r];
        const bool applied =
            rr.best_table != kInvalidTable
            && rr.bits_saved() >= static_cast<i64>(huffman_cfg.min_savings);
        const std::size_t region_cost =
            applied ? rr.best_bits : rr.original_bits;
        if (region_cost == std::numeric_limits<std::size_t>::max()) {
            rollback();
            return std::unexpected(OptimizeError::HuffmanRecompressFailed);
        }
        bv_cost += region_cost;
    }
    const u32 bv_bits = static_cast<u32>(bv_cost);
    const std::size_t c1_cost =
        c1_applied ? c1_result.best_bits : c1_result.original_bits;
    const u32 c1_bits = static_cast<u32>(c1_cost);

    const u32 new_part2_3 = sf_bits_total + bv_bits + c1_bits;
    if (new_part2_3 > 0xFFFu) {
        // part2_3_length is a 12-bit field.
        rollback();   // undo partial table swaps before bailing
        return std::unexpected(OptimizeError::HuffmanRecompressFailed);
    }

    const u32 old_part2_3 = gc.part2_3_length;

    if (huffman_cfg.verify_round_trip) {
        gc.part2_3_length = mask_to<u16, 12>(new_part2_3);
        auto vrc = verify_granule_recompression(gc, big_values, count1,
                                  sample_rate_hz);
        if (!vrc.has_value()) {
            rollback();
            return static_cast<i64>(0);
        }
        return static_cast<i64>(old_part2_3)
             - static_cast<i64>(new_part2_3);
    }

    gc.part2_3_length = mask_to<u16, 12>(new_part2_3);
    return static_cast<i64>(old_part2_3) - static_cast<i64>(new_part2_3);
}

// ---------------------------------------------------------------------------
//  FrameMeasurement extraction
// ---------------------------------------------------------------------------

[[nodiscard]] std::vector<FrameMeasurement>
measure_stream(const ParsedStream& stream) noexcept
{
    std::vector<FrameMeasurement> out;
    try {
        out.reserve(stream.frames.size());
    } catch (...) {
        return {};
    }
    for (std::size_t i = 0; i < stream.frames.size(); ++i) {
        auto m = measure_frame(stream.frames[i]);
        m.is_first = (i == 0);
        out.push_back(m);
    }
    return out;
}

[[nodiscard]] inline u32
sample_rate_hz(MpegVersion v, u8 idx) noexcept
{
    return mpeg_tables::sample_rate_hz(v, idx);
}

// ---------------------------------------------------------------------------
//  append_trailing_tags
// ---------------------------------------------------------------------------
//  Copy APE + Lyrics3 + ID3v1 from `original_input` to `assembled`,
//  honouring cfg.preserve_* flags. A template because ParsedStream and
//  ParsedMetadata share the field names but are distinct types.
//
template <typename TagContainer>
void append_trailing_tags(ByteVector&             assembled,
                          const TagContainer&     meta,
                          ByteView                original_input,
                          const OptimizerConfig&  cfg) noexcept
{
    if (meta.trailing_tags_offset == 0
        || meta.trailing_tags_offset >= original_input.size()) {
        return;
    }

    struct TagRange { usize start, end; bool keep; };
    TagRange ranges[3]{};
    usize n = 0;

    if (meta.ape.has_value()) {
        const usize end   = meta.ape->offset + kApeFooterSize;
        const usize start = end - meta.ape->total_size();
        ranges[n++] = {start, end, cfg.preserve_ape};
    }
    if (meta.lyrics.has_value() && meta.lyrics->total_size > 0) {
        ranges[n++] = {meta.lyrics->offset,
                       meta.lyrics->offset + meta.lyrics->total_size,
                       cfg.preserve_lyrics};
    }
    if (meta.has_id3v1) {
        const usize s = original_input.size() - kId3v1TagSize;
        ranges[n++] = {s, original_input.size(), cfg.preserve_id3v1};
    }

    // n is bounded by the three tag kinds above (APE, Lyrics3,
    // ID3v1). The explicit clamp gives the optimizer a hard
    // bound it can see through LTO inlining.
    if (n > 3) { n = 3; }
    // Stable insertion sort over at most 3 elements. std::sort's
    // introsort made GCC 16 -Wstringop-overflow lose the n <= 3
    // bound after inlining and report a bogus 1-byte write past
    // `ranges`; this form is cheaper for n <= 3 and analyzable.
    for (usize a = 1; a < n; ++a) {
        const TagRange key = ranges[a];
        usize b = a;
        while (b > 0 && ranges[b - 1].start > key.start) {
            ranges[b] = ranges[b - 1];
            --b;
        }
        ranges[b] = key;
    }

    for (usize k = 0; k < n; ++k) {
        if (!ranges[k].keep) continue;
        try {
            assembled.insert(assembled.end(),
                             original_input.data() + ranges[k].start,
                             original_input.data() + ranges[k].end);
        } catch (...) {
            // Drop on OOM; trailing tags are non-critical.
        }
    }
}

// ---------------------------------------------------------------------------
//  VBR metadata slot emission — ONE implementation
// ---------------------------------------------------------------------------
//  write_xing_header() and optimize_streamed() each assembled a VBRI/XING
//  frame buffer, serialized into it and placed it into the output. Only the
//  TOC computation genuinely differs between the two paths; everything
//  downstream of the descriptor is shared here. As a side effect the
//  streaming path now honours preserve_vbri_body too.
[[nodiscard]] std::expected<void, OptimizeError>
place_vbr_slot(ByteVector&             out,
               usize                  insert_offset,
               usize                  slot_size,
               const FrameHeader&     hdr,
               const XingHeaderFull&  xing,
               const XingWriterConfig& xcfg,
               VbrHeaderType          type,
               const VbriHeader*      src_vbri,
               bool                   slot_prereserved) noexcept
{
    if (slot_size == 0 || insert_offset > out.size()) {
        return std::unexpected(OptimizeError::XingWriteFailed);
    }
    std::vector<u8> slot;
    try { slot.assign(slot_size, 0); }
    catch (...) { return std::unexpected(OptimizeError::OutputTooLarge); }
    const MutableByteView view{slot.data(), slot.size()};
    if (type == VbrHeaderType::Vbri) {
        std::array<u8, kSeekTocSize> toc_bytes{};
        if (xing.has_toc) {
            std::copy(xing.toc.begin(), xing.toc.end(), toc_bytes.begin());
        }
        VbriHeaderFull vbri = make_vbri_header(
            xing.frame_count, xing.byte_count,
            std::span<const u8, kSeekTocSize>{toc_bytes},
            xcfg.encoder_delay);
        // Never advertise a zero-filled TOC: decoders trust the field.
        if (!xing.has_toc) { vbri.toc.clear(); vbri.toc_entries = 0; }
        const usize main_off = main_data_offset(hdr);
        if (main_off + kVbriMainDataOffset + vbri.serialized_size() > slot_size) {
            return std::unexpected(OptimizeError::XingWriteFailed);
        }
        constexpr usize kPreserveMax = kVbriHeaderMinSize + kXingTocSize * 2u;
        const bool can_preserve =
            xcfg.preserve_vbri_body && src_vbri != nullptr
            && !src_vbri->raw_body.empty()
            && src_vbri->raw_body.size() <= kPreserveMax;
        if (can_preserve) {
            try { vbri.raw_body = src_vbri->raw_body; }
            catch (...) { return std::unexpected(OptimizeError::OutputTooLarge); }
        }
        auto rc = can_preserve
            ? write_vbri_into_first_frame_preserved(view, hdr, vbri)
            : write_vbri_into_first_frame(view, hdr, vbri);
        if (!rc.has_value()) {
            return std::unexpected(OptimizeError::XingWriteFailed);
        }
    } else {
        if (!write_xing_into_first_frame(view, hdr, xing, xcfg).has_value()) {
            return std::unexpected(OptimizeError::XingWriteFailed);
        }
    }
    if (slot_prereserved) {
        if (insert_offset + slot_size > out.size()) {
            return std::unexpected(OptimizeError::XingWriteFailed);
        }
        std::memcpy(out.data() + insert_offset, slot.data(), slot_size);
    } else {
        try {
            out.insert(out.begin() + static_cast<std::ptrdiff_t>(insert_offset),
                       slot.begin(), slot.end());
        } catch (...) {
            return std::unexpected(OptimizeError::OutputTooLarge);
        }
    }
    return {};
}
} // anonymous namespace
// ============================================================================
//  Progress / cancellation
// ============================================================================

bool
Mp3Optimizer::should_continue() noexcept
{
    if (cfg_.cancel_flag
        && cfg_.cancel_flag->load(std::memory_order_relaxed))
    {
        return false;
    }
    return true;
}

bool
Mp3Optimizer::report_progress(const ProgressInfo& info) noexcept
{
    if (!progress_cb_) return true;
    try {
        return progress_cb_(info);
    } catch (...) {
        // noexcept boundary: a throwing callback must not terminate.
        return false;
    }
}

// ---------------------------------------------------------------------------
//  Reservoir failure diagnostics (stderr, --debug-parse only)
// ---------------------------------------------------------------------------
MP3PACKER_NOINLINE void
Mp3Optimizer::report_reservoir_failure() noexcept
{
if (!cfg_.parse.debug_parse) return;
const ReservoirFailureInfo& fi = last_reservoir_failure_;
const auto es = to_string(fi.solver_error);
if (!fi.valid) {
std::fprintf(stderr,
"[reservoir] %s: no frame-level cause "
"(policy-specific failure: %.*s)\n",
fi.from_precheck ? "precheck" : "solve",
static_cast<int>(es.size()), es.data());
return;
}
std::fprintf(stderr,
"[reservoir] %s: frame=%zu off=0x%zX need=%u slot=%u "
"pool=%u borrow=%u deficit=%u limit=%u (%.*s)\n",
fi.from_precheck ? "precheck" : "solve",
fi.frame_index,
static_cast<usize>(fi.source_offset),
fi.need_bits, fi.slot_bits, fi.pool_bits,
fi.borrow_bits, fi.deficit_bits, fi.hard_limit_bits,
static_cast<int>(es.size()), es.data());
}

// ============================================================================
//  Stage 1: Huffman recompression
// ============================================================================

std::expected<void, OptimizeError>
Mp3Optimizer::run_huffman_recompression(
    ParsedStream&                     stream,
    std::vector<RecompressionResult>& out_recompression,
    OptimizeStats&                    stats) noexcept
{
    const usize n = stream.frames.size();

    try {
        out_recompression.resize(n);
    } catch (...) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }

    const auto t_start = Clock::now();

    // Resolve thread count (shared with DirProcessor; clamps
    // explicit requests to 256 so a runaway cfg_.threads cannot
    // exhaust the OS thread limit).
    u32 thread_count = mp3packer::core::resolve_thread_count(
        cfg_.threads, /*max_auto=*/8u, /*max_explicit=*/256u);
    if (thread_count > static_cast<u32>(n))
        thread_count = static_cast<u32>(n > 0 ? n : 1);

    struct LocalStats {
        usize tables_switched{0};
        usize bits_saved{0};
    };

    std::vector<LocalStats> local;
    try {
        local.resize(thread_count);
    } catch (...) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }
    std::atomic<bool> abort_flag{false};
    std::mutex        progress_mtx;

    auto worker = [&](usize begin, usize end, LocalStats& ls) {
        for (usize i = begin; i < end; ++i) {
            if (abort_flag.load(std::memory_order_relaxed)) return;
            if (!should_continue()) {
                abort_flag.store(true, std::memory_order_relaxed);
                return;
            }

            if ((i % cfg_.progress_interval) == 0) {
                std::lock_guard<std::mutex> lock{progress_mtx};
                ProgressInfo pi{};
                pi.frame_index = i;
                pi.frame_count = n;
                pi.elapsed     = elapsed_ms(start_time_);
                pi.stage       = "recompressing";
                pi.input_bytes_consumed =
                    stats.input_bytes > 0
                    ? (static_cast<std::uint64_t>(stats.input_bytes) * i)
                          / n
                    : 0;
                if (i > 0 && pi.elapsed.count() > 0) {
                    const f64 per_frame =
                        static_cast<f64>(pi.elapsed.count())
                        / static_cast<f64>(i);
                    pi.eta = std::chrono::milliseconds{
                        static_cast<i64>(per_frame
                                         * static_cast<f64>(n - i))};
                }
                if (!report_progress(pi)) {
                    abort_flag.store(true, std::memory_order_relaxed);
                    return;
                }
            }

            DecodedFrame& df = stream.frames[i];
            i64 frame_savings = 0;
            i64 original_bits = 0;

            for (usize gr = 0; gr < df.header.granules(); ++gr) {
                for (usize ch = 0; ch < df.header.channels(); ++ch) {
                    GranuleChannelSideInfo& gc =
                        df.side_info.gr_ch[gr][ch];
                    const auto bv = df.big_values_view(gr, ch);
                    const auto c1 = df.count1_view(gr, ch);

                    const u32 old_len = gc.part2_3_length;
                    const u32 sf_bits_count =
                        df.scalefac_bit_count[gr][ch];
                    auto rc = recompress_granule_channel(
     gc, bv, c1, sf_bits_count,
     df.header.sample_rate_hz(), cfg_.huffman);
                    // Count original bits regardless of success:
                    // the frame aggregate must reflect the full input
                    // size, otherwise stats.huffman_bits_saved is
                    // under-reported for partially failed frames.
                    original_bits += static_cast<i64>(old_len);
                    if (!rc.has_value()) {
                        continue;   // skip this granule, leave as-is
                    }
                    frame_savings += *rc;
                }
            }

            RecompressionResult& rr = out_recompression[i];
            rr.original_bits = static_cast<usize>(original_bits);
            rr.best_bits     = static_cast<usize>(
                original_bits - std::max<i64>(0, frame_savings));
            rr.original_table = df.side_info.gr_ch[0][0].table_select;
            rr.best_table     = rr.original_table;

            if (frame_savings > 0) {
                ls.tables_switched++;
                ls.bits_saved += static_cast<usize>(frame_savings);
            }
        }
    };

    const bool ok = mp3packer::core::run_parallel_ranges(
        n, thread_count,
        [&](const mp3packer::core::Range& r, usize idx) {
            worker(r.begin, r.end, local[idx]);
        });
    if (!ok) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }

    for (const auto& ls : local) {
        stats.huffman_tables_switched += ls.tables_switched;
        stats.huffman_bits_saved      += ls.bits_saved;
    }

    if (abort_flag.load(std::memory_order_relaxed)) {
        stats.was_cancelled = true;
        return std::unexpected(OptimizeError::Cancelled);
    }

    stats.recompress_time += elapsed_us(t_start);
    return {};
}

// ============================================================================
//  Stage 2: Output mode
// ============================================================================

std::expected<void, OptimizeError>
Mp3Optimizer::apply_output_mode(
    ParsedStream&             stream,
    std::vector<FrameHeader>& out_headers,
    std::vector<u16>&         out_mdb,
    OptimizeStats&            stats) noexcept
{
    const usize n = stream.frames.size();

    try {
        out_headers.resize(n);
        out_mdb.resize(n, 0);
    } catch (...) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }

    // ---- CRC stripping (--no-crc) ----------------------------------------
    //  MUST run before apply_output_mode's converters: VbrToCbr and
    //  CbrToVbr plan the reservoir against main_data_bytes(), which
    //  grows by 2 bytes/frame once has_crc is cleared. Stripping first
    //  lets the converters plan against the correct capacity.
    if (cfg_.packer.strip_crc) {
        for (auto& df : stream.frames) {
            df.header.has_crc = false;
        }
    }

    // ---- Preserve / RecompressOnly: copy headers as-is --------------------
    if (cfg_.output_mode == OutputMode::Preserve
        || cfg_.output_mode == OutputMode::RecompressOnly)
    {
        for (usize i = 0; i < n; ++i) {
            out_headers[i] = stream.frames[i].header;
        }
        // RecompressOnly keeps the input bitrate layout intact:
        // header fields (bitrate_idx / padding) are copied
        // unchanged from stream.frames[i].header, so output
        // mode equals input mode.
        stats.output_mode = stats.input_mode;
        return {};
    }

    auto measurements = measure_stream(stream);
    if (measurements.size() != n) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }

    const auto t_start = Clock::now();

    if (cfg_.output_mode == OutputMode::ForceCbr) {
        VbrToCbrConverter conv{cfg_.vbr_to_cbr};

        auto rc = conv.convert(
            std::span<const FrameMeasurement>{measurements},
            std::span<FrameHeader>{out_headers},
            std::span<u16>{out_mdb});

        if (!rc.has_value()) {
            return std::unexpected(OptimizeError::VbrCbrConversionFailed);
        }

        // ABR uses the same ForceCbr conversion path but is
        // reported as ABR: XING gets written and stats stay
        // consistent with the input\'s detected mode.
        stats.output_mode = (cfg_.vbr_to_cbr.target_mode
                             == VbrToCbrConfig::TargetMode::Abr)
            ? BitrateMode::ABR
            : BitrateMode::CBR;
        stats.output_bitrate_avg_kbps = rc->output_avg_bitrate_kbps;
        stats.reservoir_time          = elapsed_us(t_start);
        return {};
    }

    if (cfg_.output_mode == OutputMode::ForceVbr) {
        CbrToVbrConverter conv{cfg_.cbr_to_vbr};

        auto rc = conv.convert(
            std::span<const FrameMeasurement>{measurements},
            std::span<FrameHeader>{out_headers},
            std::span<u16>{out_mdb});

        if (!rc.has_value()) {
            return std::unexpected(OptimizeError::VbrCbrConversionFailed);
        }

        stats.output_mode             = BitrateMode::VBR;
        stats.reservoir_time          = elapsed_us(t_start);

        stats.output_bitrate_avg_kbps = rc->output_avg_bitrate_kbps;
        return {};
    }

    return std::unexpected(OptimizeError::InvalidConfiguration);
}

// ============================================================================
//  Stage 3: Bitrate control (-b, -r, -R)
// ============================================================================

std::expected<void, OptimizeError>
Mp3Optimizer::apply_bitrate_control(
    const ParsedStream&            stream,
    std::vector<FrameHeader>&      headers,
    std::vector<FrameDirective>&   out_directives,
    OptimizeStats&                 stats) noexcept
{
    // Fast path: nothing to do.
    const BitrateCtrlConfig& bcfg = cfg_.bitrate_ctrl;
    const bool noop = !bcfg.enforce_min_bitrate
                    && bcfg.placement == PlacementPolicy::Balanced
                    && bcfg.padding_granularity == PaddingGranularity::SlotDefault
                    && !bcfg.force_uniform_padding;
    if (noop) {
        try {
            out_directives.clear();
        } catch (...) {
            return std::unexpected(OptimizeError::OutputTooLarge);
        }
        return {};
    }

    const usize n = stream.frames.size();
    if (headers.size() != n) {
        return std::unexpected(OptimizeError::InvalidConfiguration);
    }

    std::vector<FrameMeasurement> measurements;
    try {
        measurements.reserve(n);
    } catch (...) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }

    for (usize i = 0; i < n; ++i) {
        // Use the shared measure_frame() helper, then rebase the
        // fields the output-mode stage may have rewritten. Some
        // fields (bitrate index, CRC, padding) live on headers[] at
        // this point, not on stream.frames[i].header.
        auto m = detail::measure_frame(stream.frames[i]);
        m.original_bitrate_idx = headers[i].bitrate_idx;
        m.original_frame_bytes = static_cast<u16>(headers[i].frame_bytes());
        m.has_crc              = headers[i].has_crc;
        m.original_padding     = headers[i].padding;
        m.is_first             = (i == 0);
        measurements.push_back(m);
    }

    BitrateController ctrl{bcfg};

    auto rc = ctrl.compute(
        std::span<const FrameMeasurement>{measurements},
        std::span<const FrameHeader>{headers});

    if (!rc.has_value()) {
        return std::unexpected(OptimizeError::BitrateCtrlFailed);
    }

    auto apply_rc = ctrl.apply(
        std::span<const FrameDirective>{*rc},
        std::span<FrameHeader>{headers});

    if (!apply_rc.has_value()) {
        return std::unexpected(OptimizeError::BitrateCtrlFailed);
    }

    const auto& cstats = ctrl.stats();
    stats.frames_bitrate_raised   += cstats.frames_raised;
    stats.frames_padding_adjusted += cstats.frames_repadded;

    try {
        out_directives = std::move(*rc);
    } catch (...) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }

    return {};
}

// ============================================================================
//  Fill-reservoir pass (two-pass bitrate raising)
// ============================================================================
//
//  Growing the solver-side capacity vector cannot work: forward_pass()
//  reads a larger cap as "add padding", which drains the reservoir
//  instead of filling it. The transform must rewrite
//  FrameHeader::bitrate_idx, which only the orchestrator can do.
//
//  Pass 1 (this function): for each frame i with need_bytes > have_bytes,
//  raise bitrate_idx on earlier donor frames until the unified preflight
//  passes. Raising genuinely enlarges main_data_bytes(), so the surplus
//  becomes visible to the solver as extra pool_bits frame i can borrow.
//
//  Pass 2 (solve_reservoir_stream):
//    Runs unchanged. slot_bits for the raised frames already reflect
//    the enlarged bitrate, so the solver computes the correct plan
//    without any knowledge of the fill transform.
//
//  Constraints:
//    * Never lowers a bitrate; only raises.
//    * Never raises a frame above kBitrateIdxMax.
//    * Never raises the deficit frame itself: only earlier donor
//      frames are enlarged, so their unused surplus feeds the pool.
//    * Records the number of raised frames for OptimizeStats.
//
std::expected<void, OptimizeError>
Mp3Optimizer::apply_fill_reservoir(
ParsedStream&             stream,
std::vector<FrameHeader>& headers,
OptimizeStats&            stats) noexcept
{
const usize n = headers.size();
if (n < 2 || stream.frames.size() != n) {
return {};
}
const u8 max_raise = cfg_.fill_reservoir_max_raise;
if (max_raise == 0) {
return {};
}
const ReservoirConfig fill_rc =
detail::effective_reservoir_config(cfg_);
const u32 soft_bits = detail::soft_limit_bits_of(fill_rc);
const usize flush_period = (cfg_.chunk_frames != 0)
? std::min<usize>(cfg_.chunk_frames, n) : n;

// Padding is the cheapest donor step (+1 byte, no index change).
//Unavailable when the packer strips padding or forces uniformity.
const bool padding_donor_allowed =
!cfg_.packer.force_no_padding
&& !cfg_.bitrate_ctrl.force_uniform_padding;

std::vector<u8> original_idx;
std::vector<u8> original_pad;
std::vector<u8> donor_raised;
std::vector<u8> blocked;
std::vector<FrameInput> inputs;
std::vector<u32> pool;
try {
original_idx.reserve(n);
original_pad.reserve(n);
for (const auto& h : headers) {
original_idx.push_back(h.bitrate_idx);
original_pad.push_back(h.padding ? 1u : 0u);
}
donor_raised.assign(n, 0);
blocked.assign(n, 0);
inputs.resize(n);
pool.assign(n + 1, 0);
} catch (...) {
return std::unexpected(OptimizeError::OutputTooLarge);
}
const auto refresh = [&](usize i) noexcept {
inputs[i] = detail::make_frame_input(
stream.frames[i], headers[i], flush_period, i);
};
for (usize i = 0; i < n; ++i) refresh(i);

usize fail_idx = n;   // n == feasible
// Incremental pool cache: raising donor j only affects frames >= j.
// Recompute from j and stop as soon as the carry converges to the
// cached value — downstream state (including the failure index)
// is then unchanged. Typical update is O(local), not O(n).
const auto recompute_from = [&](usize j) noexcept {
for (usize i = j; i < n; ++i) {
const FrameInput* nxt = (i + 1 < n) ? &inputs[i + 1] : nullptr;
const auto s = detail::reservoir_step(
inputs[i], nxt, pool[i], soft_bits,
fill_rc.maximize_carryover, fill_rc.prefer_immediate_flush,
fill_rc.minimize_reservoir);
if (!s.ok) { fail_idx = i; return; }
const u32 nc = s.carry;
const bool same = (nc == pool[i + 1]);
pool[i + 1] = nc;
if (same && fail_idx > i) return;   // converged downstream
}
fail_idx = n;
};
recompute_from(0);

const usize max_iters = std::min<usize>(n * 8u + 16u, kMaxLayoutPasses);
usize last_k = n, last_donor = n;
u32   last_pool = 0;
u8    last_donor_idx = 0;
bool  last_donor_pad = false;
usize last_donor_added = 0;

for (usize iter = 0; iter < max_iters; ++iter) {
if (fail_idx == n) return {};
const usize k = fail_idx;
if (k == 0) {
stats.fill_reservoir_incomplete = true;
return {};
}
{
const u32 path_cap = detail::reservoir_clamp(
std::numeric_limits<u32>::max(), soft_bits, &inputs[k]);
if (pool[k] >= path_cap) {
stats.fill_reservoir_incomplete = true;
return {};
}
}
if (k != last_k) {
std::fill(blocked.begin(), blocked.end(), 0);
last_k = k;
last_donor = n;
} else if (last_donor < n && pool[k] <= last_pool) {
// The raise did not grow the pool at k: undo it and blacklist.
headers[last_donor].bitrate_idx = mask_to<u8, 4>(last_donor_idx);
headers[last_donor].padding = last_donor_pad;
stats.fill_reservoir_bytes_added -= last_donor_added;
if (donor_raised[last_donor]
&& headers[last_donor].bitrate_idx == original_idx[last_donor]
&& headers[last_donor].padding == (original_pad[last_donor] != 0)) {
donor_raised[last_donor] = 0;
--stats.frames_fill_reservoir_enlarged;
}
refresh(last_donor);
recompute_from(last_donor);
blocked[last_donor] = 1;
last_donor = n;
last_pool = pool[k];
continue;
}
last_pool = pool[k];
bool progress = false;
for (usize j = k; j-- > 0; ) {
if (blocked[j]) continue;
const u8 ceil_j = static_cast<u8>(std::min<u32>(
static_cast<u32>(original_idx[j]) + static_cast<u32>(max_raise),
static_cast<u32>(kBitrateIdxMax)));
const bool can_pad = padding_donor_allowed && !headers[j].padding;
const bool can_raise = headers[j].bitrate_idx < ceil_j;
if (!can_pad && !can_raise) continue;
const u8   prev_idx = headers[j].bitrate_idx;
const bool prev_pad = headers[j].padding;
const usize old_bytes = headers[j].frame_bytes();
if (can_pad) {
headers[j].padding = true;          // +1 byte, cheapest step
} else {
headers[j].bitrate_idx = mask_to<u8, 4>(prev_idx + 1u);
}
const usize added = headers[j].frame_bytes() - old_bytes;
stats.fill_reservoir_bytes_added += added;
if (!donor_raised[j]) {
donor_raised[j] = 1;
++stats.frames_fill_reservoir_enlarged;
}
refresh(j);
recompute_from(j);
last_donor = j;
last_donor_idx = prev_idx;
last_donor_pad = prev_pad;
last_donor_added = added;
progress = true;
break;
}
if (!progress) {
stats.fill_reservoir_incomplete = true;
return {};
}
}
stats.fill_reservoir_incomplete = true;   // iteration budget exhausted
return {};
}
// ============================================================================
//  Per-frame bitrate lowering (shrink)
// ============================================================================
std::expected<void, OptimizeError>
Mp3Optimizer::shrink_frame_bitrates(ParsedStream&             stream,
                                    std::vector<FrameHeader>& headers,
                                    OptimizeStats&            stats) noexcept
{
    const usize n = headers.size();
    if (n == 0 || stream.frames.size() != n) return {};
    if (!cfg_.enable_frame_shrinking) return {};

    std::vector<FrameHeader> original;
    std::vector<FrameInput>  inputs;
    try {
        original = headers;
        inputs.resize(n);
    } catch (...) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }

    u32 max_kbps = 0;
    for (const auto& h : original) max_kbps = std::max(max_kbps, h.bitrate_kbps());
    const u8 ceiling = BitrateController::find_max_bitrate_index(
        original[0].version, max_kbps);
    const bool allow_padding =
        !cfg_.packer.force_no_padding && !cfg_.bitrate_ctrl.force_uniform_padding;

    usize changed = 0;
    for (usize i = 0; i < n; ++i) {
        const DecodedFrame& df = stream.frames[i];
        const u32   bits    = total_main_data_bits(df, headers[i]);
        const usize payload = static_cast<usize>((bits + 7u) / 8u);
        const auto  slot    = detail::select_min_bitrate_slot(
            headers[i].version, headers[i].mode, headers[i].sample_rate_hz(),
            payload, headers[i].has_crc, allow_padding);
        if (slot.idx == 0 || slot.idx > headers[i].bitrate_idx) continue;
        FrameHeader lowered = headers[i];
        lowered.bitrate_idx = mask_to<u8, 4>(slot.idx);
        lowered.padding     = slot.padding;
        if (lowered.bitrate_idx != headers[i].bitrate_idx
            || lowered.padding != headers[i].padding) ++changed;
        headers[i] = lowered;
    }
if (changed == 0) return {};
std::vector<FrameHeader> lowered_layout;
try { lowered_layout = headers; }
catch (...) { headers = original; stats.shrink_rolled_back = true; return {}; }
ReservoirConfig rcfg = detail::effective_reservoir_config(cfg_);
const u32 soft_bits = detail::soft_limit_bits_of(rcfg);
// Incremental pool cache (same recurrence as apply_fill_reservoir):
// a raise at j only affects frames >= j, so recompute_from(j) is
// O(local) instead of a full O(n) solve per iteration.
std::vector<u32> pool;
try { pool.assign(n + 1, 0); }
catch (...) { headers = original; stats.shrink_rolled_back = true; return {}; }
const usize flush_period = (cfg_.chunk_frames != 0)
? std::min<usize>(cfg_.chunk_frames, n) : n;
const auto refresh_all = [&]() noexcept {
for (usize i = 0; i < n; ++i)
inputs[i] = detail::make_frame_input(
stream.frames[i], headers[i], flush_period, i);
};
refresh_all();
usize fail_idx = n;
const auto recompute_from = [&](usize j) noexcept {
for (usize i = j; i < n; ++i) {
const FrameInput* nxt = (i + 1 < n) ? &inputs[i + 1] : nullptr;
const auto s = detail::reservoir_step(
inputs[i], nxt, pool[i], soft_bits,
rcfg.maximize_carryover, rcfg.prefer_immediate_flush,
rcfg.minimize_reservoir);
if (!s.ok) { fail_idx = i; return; }
const u32 nc = s.carry;
const bool same = (nc == pool[i + 1]);
pool[i + 1] = nc;
if (same && fail_idx > i) return;
}
fail_idx = n;
};
recompute_from(0);
const auto feasible_now = [&]() noexcept -> bool {
return fail_idx == n;
};
// Padding-first: +1 byte is far cheaper than a whole bitrate step.
const auto raise_at = [&](usize i) noexcept -> bool {
    if (allow_padding && !headers[i].padding) {
        headers[i].padding = true;
        inputs[i] = detail::make_frame_input(
            stream.frames[i], headers[i], flush_period, i);
        recompute_from(i);
        return true;
    }
    if (headers[i].bitrate_idx >= original[i].bitrate_idx) return false;
    u32 next = static_cast<u32>(headers[i].bitrate_idx) + 1u;
    if (ceiling != 0 && next > static_cast<u32>(ceiling))
        next = static_cast<u32>(ceiling);
    headers[i].bitrate_idx = mask_to<u8, 4>(next);
    inputs[i] = detail::make_frame_input(
        stream.frames[i], headers[i], flush_period, i);
    recompute_from(i);
    return true;
};
const usize max_iters = std::min<usize>(n * 8u + 16u, kMaxLayoutPasses);
bool feasible = false;
for (usize iter = 0; iter < max_iters; ++iter) {
    if (feasible_now()) { feasible = true; break; }
    const usize k = fail_idx;
    if (k >= n) break;
    const usize chunk_floor =
        (flush_period != 0) ? (k / flush_period) * flush_period : 0;
    const usize lookback = 16;
    const usize floor =
        (k > lookback && k - lookback > chunk_floor) ? (k - lookback) : chunk_floor;
    bool raised = false;
    for (usize j = k + 1; j-- > floor; ) {
        if (raise_at(j)) { raised = true; break; }
    }
    // Adaptive expansion: a quiet run longer than lookback must not
    // force a premature prefix rollback.
    if (!raised && floor > chunk_floor) {
        for (usize j = floor; j-- > chunk_floor; ) {
            if (raise_at(j)) { raised = true; break; }
        }
    }
    if (!raised) break;
}
if (!feasible) {
    const auto apply_prefix = [&](usize m) noexcept {
        for (usize i = 0; i < n; ++i)
            headers[i] = (i < m) ? lowered_layout[i] : original[i];
        refresh_all();
        recompute_from(0);
    };
    apply_prefix(0);
    if (!feasible_now()) {
        headers = original;
        stats.shrink_rolled_back = true;
        return {};
    }
    usize lo = 0, hi = n;
    while (lo < hi) {
        const usize mid = lo + (hi - lo + 1u) / 2u;
        apply_prefix(mid);
        if (feasible_now()) lo = mid; else hi = mid - 1u;
    }
    apply_prefix(lo);
    if (lo == 0) {
        headers = original;
        stats.shrink_rolled_back = true;
        return {};
    }
}

// Commit through BitrateController::apply(): one validated write path
// for lowering and conflict-raising, one place that counts them.
std::vector<FrameDirective> commit;
try { commit.resize(n); }
catch (...) { headers = original; stats.shrink_rolled_back = true; return {}; }
for (usize i = 0; i < n; ++i) {
    FrameDirective& d = commit[i];
    d.bitrate_idx     = headers[i].bitrate_idx;
    d.padding         = headers[i].padding;
    d.bitrate_lowered = headers[i].bitrate_idx < original[i].bitrate_idx;
    d.bitrate_raised  = headers[i].bitrate_idx > original[i].bitrate_idx;
}
headers = original;
BitrateController committer{cfg_.bitrate_ctrl};
if (!committer.apply(std::span<const FrameDirective>{commit},
                     std::span<FrameHeader>{headers}).has_value()) {
    headers = original;
    stats.shrink_rolled_back = true;
    return {};
}
std::array<u32, 16> hist{};
u64 kbps_sum = 0;
usize real_lowered = 0;
for (usize i = 0; i < n; ++i) {
    hist[headers[i].bitrate_idx & 0x0Fu]++;
    kbps_sum += headers[i].bitrate_kbps();
    if (headers[i].bitrate_idx < original[i].bitrate_idx) ++real_lowered;
}
stats.frames_bitrate_lowered += real_lowered;
stats.output_mode = detail::classify_mode(hist, n).mode;
stats.output_bitrate_avg_kbps = static_cast<u32>((kbps_sum + n / 2) / n);
return {};
}
// ============================================================================
//  run_pipeline_core
// ============================================================================
std::expected<void, OptimizeError>
Mp3Optimizer::run_pipeline_core(
    ParsedStream&             stream,
    std::vector<FrameHeader>& headers,
    std::vector<u16>&         mdb,
    const BitrateAnalysis*    prescan_analysis,
    OptimizeStats&            stats) noexcept
{
    const bool force_cbr = (cfg_.output_mode == OutputMode::ForceCbr);

    // ---- 1. Output mode ---------------------------------------------
    if (prescan_analysis != nullptr && force_cbr) {
        std::vector<FrameMeasurement> chunk_meas;
        try {
            chunk_meas.reserve(stream.frames.size());
            for (const auto& df : stream.frames) {
                chunk_meas.push_back(detail::measure_frame(df));
            }
            headers.resize(chunk_meas.size());
            mdb.assign(chunk_meas.size(), 0);
        } catch (...) {
            return std::unexpected(OptimizeError::OutputTooLarge);
        }
        VbrToCbrConfig vcfg = cfg_.vbr_to_cbr;
        // Chunked conversion continues the padding phase where the previous
        // chunk stopped (stats.output_frames counts frames already emitted).
        vcfg.padding_frame_offset = stats.output_frames;
        VbrToCbrConverter conv{vcfg};
        auto rc = conv.convert_with_analysis(
            chunk_meas, *prescan_analysis,
            std::span<FrameHeader>{headers}, std::span<u16>{mdb});
        if (!rc.has_value())
            return std::unexpected(OptimizeError::VbrCbrConversionFailed);
    } else {
        auto rc = apply_output_mode(stream, headers, mdb, stats);
        if (!rc.has_value()) return rc;
    }

    // ---- 1b. Honour packer.force_no_padding before planning ---------
    //  pack_frame clears the bit unconditionally; planning against
    //  padded slots would make preencoded_audio exceed main_data_bytes().
    if (cfg_.packer.force_no_padding) {
        for (auto& h : headers) h.padding = false;
    }

    // ---- 1c. --streamable: every frame must be self-contained ----
    //  pack_frame() forces main_data_begin = 0, so a frame whose
    //  payload exceeds its OWN slot can never be packed. Raise its
    //  bitrate index until it fits (lossless: only the slot grows).
    //  Without this the failure surfaces as an opaque ReservoirSolveFailed.
    if (cfg_.packer.streamable) {
        for (usize i = 0;
             i < stream.frames.size() && i < headers.size(); ++i) {
            if (detail::raise_bitrate_to_fit(stream.frames[i],
                                           headers[i]))
                ++stats.frames_bitrate_raised;
        }
    }

    // ---- 1d. Per-frame bitrate lowering -------------------------
    // NOTE: per-frame byte alignment of main data is REQUIRED by ISO
    // (main_data_begin is byte-denominated); the <=7 trailing bits per
    // frame are format-inherent ancillary padding, not a packer loss.
    if (cfg_.output_mode == OutputMode::Preserve) {
        auto src = shrink_frame_bitrates(stream, headers, stats);
        if (!src.has_value()) return src;
    }
    // ---- 2. Bitrate control ------------------------------------------
    std::vector<FrameDirective> directives;
    {
        auto rc = apply_bitrate_control(stream, headers, directives, stats);
        if (!rc.has_value()) return rc;
    }

    // honour force_no_padding AFTER bitrate control re-adds padding.
    if (cfg_.packer.force_no_padding) {
        for (usize i = 0; i < stream.frames.size() && i < headers.size(); ++i) {
            headers[i].padding = false;
            if (detail::raise_bitrate_to_fit(stream.frames[i], headers[i]))
                ++stats.frames_bitrate_raised;
        }
    }

    // ---- 3. Fill-reservoir (optional, PushForward only) --------------
    //  Must run before reservoir_solve: fill rewrites bitrate_idx,
    //  and slot_bits seen by the solver must reflect the raised bitrate.
    if (cfg_.enable_fill_reservoir
        && cfg_.bitrate_ctrl.placement == PlacementPolicy::PushForward
        && cfg_.output_mode != OutputMode::RecompressOnly) {
        auto fill_rc = apply_fill_reservoir(stream, headers, stats);
        if (!fill_rc.has_value()) return std::unexpected(fill_rc.error());
    }

    // ---- 4. Reservoir ------------------------------------------------
    // Invalidate any plan left over from a previous chunk: when the
    // solver is skipped (converters pre-solved / RecompressOnly),
    // pack_all_frames() must fall back to the byte-domain walk instead
    // of replaying a stale plan of coincidentally equal length.
    last_solver_outputs_.clear();
    const bool reservoir_already_solved =
        (cfg_.output_mode == OutputMode::ForceCbr
         || cfg_.output_mode == OutputMode::ForceVbr)
        && directives.empty();
    if (cfg_.output_mode == OutputMode::RecompressOnly) {
    // Huffman-only: keep the ORIGINAL bitrate layout. The source
        // main_data_begin values are recorded for diagnostics only:
        // placement is recomputed policy-aware by pack_all_frames().
    try {
        mdb.resize(stream.frames.size());
        for (usize i = 0; i < stream.frames.size(); ++i) {
            mdb[i] = stream.frames[i].side_info.main_data_begin;
        }
    } catch (...) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }
} else if (cfg_.enable_reservoir_resolve && !reservoir_already_solved) {
    auto rc = solve_reservoir_stream(
        stream,
        std::span<const FrameHeader>{headers},
        std::span<const FrameDirective>{directives},
        mdb, stats);
    if (!rc.has_value()) return rc;
}
return {};
}

// ============================================================================
//  Stage 4: Reservoir solving
// ============================================================================

std::expected<void, OptimizeError>
Mp3Optimizer::solve_reservoir_stream(
    const ParsedStream&                stream,
    std::span<const FrameHeader>       headers,
    std::span<const FrameDirective>    directives,
    std::vector<u16>&                  out_mdb,
    OptimizeStats&                     stats) noexcept
{
    const usize n = stream.frames.size();
    if (headers.size() != n) {
        return std::unexpected(OptimizeError::InvalidConfiguration);
    }

    try {
        out_mdb.resize(n, 0);
    } catch (...) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }
    // Reset stale solver state from a previous run. If this
    // call returns early or is skipped (VBR/CBR path),
    // pack_all_frames() will observe an empty vector and leave
    // frame_records[].reservoir_after_bits at zero.
    last_solver_outputs_.clear();
last_reservoir_failure_ = ReservoirFailureInfo{};

    const auto t_start = Clock::now();

    std::vector<FrameInput> inputs;
    try {
        inputs.reserve(n);
    } catch (...) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }

    const usize flush_period = (cfg_.chunk_frames != 0)
        ? std::min<usize>(cfg_.chunk_frames, n) : n;
    for (usize i = 0; i < n; ++i) {
        i16 hint = 0;
        if (!directives.empty() && i < directives.size()) {
            // FrameInput::reservoir_hint is i16; FrameDirective::
            // reservoir_hint is i32. BitrateController clamps to
            // [-511, 511], so the narrowing is always safe.
            hint = static_cast<i16>(directives[i].reservoir_hint);
        }
        inputs.push_back(detail::make_frame_input(
            stream.frames[i], headers[i], flush_period, i, hint));
    }

    ReservoirConfig rcfg = detail::effective_reservoir_config(cfg_);
    rcfg.verify_round_trip = cfg_.verify_reservoir_invariants;
    rcfg.use_threads       = cfg_.threads > 1;

    BitReservoirSolver solver{rcfg};

    std::vector<FrameOutput> outputs;
    try {
        outputs.resize(n);
    } catch (...) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }

    // Cheap necessary-condition pre-check: false means solve()
    // will definitely fail. Reject before allocating output buffers.
    if (!solver.can_satisfy(std::span<const FrameInput>{inputs})) {
last_reservoir_failure_ = detail::find_reservoir_failure(
    stream, std::span<const FrameInput>{inputs},
    /*from_precheck=*/true,
    ReservoirError::ConstraintUnsatisfiable, rcfg);
report_reservoir_failure();
return std::unexpected(OptimizeError::ReservoirSolveFailed);
}
auto rc = solver.solve(
std::span<const FrameInput>{inputs},
std::span<FrameOutput>{outputs});
if (!rc.has_value()) {
last_reservoir_failure_ = detail::find_reservoir_failure(
    stream, std::span<const FrameInput>{inputs},
    /*from_precheck=*/false, rc.error(), rcfg);
// Policy-specific failures (streamable / hints) may leave no
// frame-level cause; keep the solver error either way.
last_reservoir_failure_.solver_error = rc.error();
report_reservoir_failure();
return std::unexpected(OptimizeError::ReservoirSolveFailed);
}

    for (usize i = 0; i < n; ++i) {
        const u32 bytes = (i == 0) ? 0u   // placement = previous carry
                    : outputs[i - 1].reservoir_after_bits.to_bytes_ceil();
        if (bytes > max_main_data_begin(headers[i].version)) {
            ReservoirFailureInfo fi{};
            fi.valid         = true;
            fi.frame_index   = i;
            fi.source_offset = stream.frames[i].source_offset;
            fi.need_bits     = inputs[i].main_data_bits.value;
            fi.slot_bits     = inputs[i].slot_bits.value;
            fi.borrow_bits   = bytes * 8u;
            fi.hard_limit_bits =
                max_main_data_begin(headers[i].version) * 8u;
            fi.solver_error  = ReservoirError::ConstraintUnsatisfiable;
            last_reservoir_failure_ = fi;
            report_reservoir_failure();
            return std::unexpected(OptimizeError::ReservoirSolveFailed);
        }
        out_mdb[i] = static_cast<u16>(bytes);
    }

    stats.reservoir_time += elapsed_us(t_start);

    // Preserve per-frame outputs so pack_all_frames() can fill
    // frame_records[].reservoir_after_bits with the solver's
    // canonical post-frame state.
    try {
        last_solver_outputs_ = std::move(outputs);
    } catch (...) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }

    return {};
}

// ============================================================================
//  Stage 5: Packing
// ============================================================================

std::expected<void, OptimizeError>
Mp3Optimizer::pack_all_frames(
    const ParsedStream&           stream,
    std::span<const FrameHeader>  headers,
    std::span<const u16>          main_data_begins,
    ByteVector&                   out,
    std::vector<FrameOutput>&     out_records,
    OptimizeStats&                stats) noexcept
{
const usize n = stream.frames.size();
if (headers.size() != n || main_data_begins.size() != n) {
return std::unexpected(OptimizeError::InvalidConfiguration);
}
// Placement is recomputed byte-exactly here; the solver plan is
// a feasibility gate (diagnostics via last_solver_outputs()).
try { out_records.resize(n); }
catch (...) { return std::unexpected(OptimizeError::OutputTooLarge); }
const auto t_start = Clock::now();
FramePacker packer{cfg_.packer};
const usize chunk_size = (cfg_.chunk_frames == 0)
? n : std::min<usize>(cfg_.chunk_frames, n);
if (chunk_size == 0) { stats.pack_time += elapsed_us(t_start); return {}; }
try {
const std::size_t estimated =
static_cast<std::size_t>(n) * static_cast<std::size_t>(kMaxFrameBytes) / 2u;
const std::size_t want = std::max<std::size_t>(estimated, 64u * 1024u);
if (out.capacity() < want) out.reserve(want);
} catch (...) { return std::unexpected(OptimizeError::OutputTooLarge); }
std::array<u8, kMaxFrameBytes> frame_buf{};
std::array<u8, kMaxFrameBytes> slot_buf{};
ByteVector chunk_audio;
std::vector<usize> audio_start;
std::vector<usize> audio_sizes;
for (usize chunk_start = 0; chunk_start < n; chunk_start += chunk_size) {
const usize chunk_end = std::min(chunk_start + chunk_size, n);
const usize chunk_len = chunk_end - chunk_start;
try {
chunk_audio.clear();
audio_start.assign(chunk_len, 0);
audio_sizes.assign(chunk_len, 0);
usize est = 0;
for (usize i = chunk_start; i < chunk_end; ++i) est += headers[i].main_data_bytes();
if (chunk_audio.capacity() < est) chunk_audio.reserve(est);
} catch (...) { return std::unexpected(OptimizeError::OutputTooLarge); }
// ---- Pass 1: encode chunk audio ------------------------------
for (usize ci = 0; ci < chunk_len; ++ci) {
const usize i = chunk_start + ci;
audio_start[ci] = chunk_audio.size();
auto audio_rc = packer.encode_frame_audio_into(
stream.frames[i], headers[i], chunk_audio);
if (!audio_rc.has_value()) return std::unexpected(OptimizeError::FramePackFailed);
audio_sizes[ci] = *audio_rc;
}
        // ---- Pass 2+3: policy-aware byte-slice packing --------------
        //  The chunk audio is one contiguous byte stream. Under Balanced /
        //  PushForward each slot carries a consecutive slice and the surplus
        //  is pushed into later frames (greedy carry). Under PushBackward
        //  (-r) and --streamable every frame is self-contained: the surplus
        //  becomes zero-fill instead of being carried, so main_data_begin
        //  is 0 on every frame (this is what -r / --streamable promise).
        //
        //  The carry is capped by the NEXT frame's main_data_begin field
        //  width AND by its own audio size via the shared
        //  detail::ByteReservoirPool::borrowable() helper. Without the
        //  audio-size cap, mdb could exceed a frame's own payload and point
        //  main_data_begin into a neighbouring frame's bytes.
        const bool flush_each_frame =
            cfg_.packer.streamable
            || cfg_.bitrate_ctrl.placement == PlacementPolicy::PushBackward
        || cfg_.reservoir.minimize_reservoir;
        // Replay the solver's canonical plan when one exists; the byte-domain
        // greedy walk is the fallback for converter output / RecompressOnly.
        const bool have_solver_plan =
            !flush_each_frame && last_solver_outputs_.size() == n;
        const usize soft_limit_bytes =
            (cfg_.reservoir.soft_reservoir_limit.value != 0)
                ? (cfg_.reservoir.soft_reservoir_limit.value / 8u)
                : static_cast<usize>(kMaxMainDataBegin);
        usize pos = audio_start[0];
        for (usize ci = 0; ci < chunk_len; ++ci) {
            const usize i = chunk_start + ci;
            const usize slot_bytes = headers[i].main_data_bytes();
            const usize a_begin = audio_start[ci];
            const usize a_end   = a_begin + audio_sizes[ci];
            if (flush_each_frame) pos = a_begin;
            if (pos < a_begin) pos = a_begin;
            const usize mdb   = pos - a_begin;
            const usize field = max_main_data_begin(headers[i].version);
            if (mdb > field || a_end > pos + slot_bytes) {
                ReservoirFailureInfo fi{};
                fi.valid         = true;
                fi.frame_index   = i;
                fi.source_offset = stream.frames[i].source_offset;
                fi.need_bits     = static_cast<u32>(audio_sizes[ci] * 8u);
                fi.slot_bits     = static_cast<u32>(slot_bytes * 8u);
                fi.borrow_bits   = static_cast<u32>(mdb * 8u);
                fi.deficit_bits  = (a_end > pos + slot_bytes)
                    ? static_cast<u32>((a_end - pos - slot_bytes) * 8u) : 0u;
                fi.hard_limit_bits = static_cast<u32>(field * 8u);
                fi.solver_error  = ReservoirError::InconsistentCapacity;
                last_reservoir_failure_ = fi;
                report_reservoir_failure();
                return std::unexpected(OptimizeError::ReservoirSolveFailed);
            }
            usize place_end = a_end;
            if (!flush_each_frame) {
                if (have_solver_plan) {
                    // The solver already accounted for hints, the soft limit and
                    // the next frame's caps: replay its post-frame occupancy.
                    place_end = a_end
                        + last_solver_outputs_[i].reservoir_after_bits.to_bytes_ceil();
                } else {
                    place_end = pos + slot_bytes;
                    if (ci + 1 < chunk_len) {
                        detail::ByteReservoirPool probe{};
                        probe.bytes = place_end - a_end;
                        const usize carry = probe.borrowable(
                            max_main_data_begin(
                                headers[chunk_start + ci + 1].version),
                            audio_sizes[ci + 1], soft_limit_bytes);
                        place_end = a_end + carry;
                    }
                }
            }
            if (place_end > chunk_audio.size()) place_end = chunk_audio.size();
            if (place_end < a_end) place_end = a_end;
            if ((i % cfg_.progress_interval) == 0) {
                if (!should_continue()) {
                    stats.was_cancelled = true;
                    return std::unexpected(OptimizeError::Cancelled);
                }
                ProgressInfo pi{};
                pi.frame_index = i;
                pi.frame_count = n;
                pi.elapsed     = elapsed_ms(start_time_);
                pi.stage       = "packing";
                pi.input_bytes_consumed = n > 0
                    ? (static_cast<std::uint64_t>(stats.input_bytes) * i) / n : 0;
                pi.output_bytes_produced = out.size();
                pi.compression_ratio = stats.input_bytes > 0
                    ? static_cast<f64>(out.size()) / static_cast<f64>(stats.input_bytes) : 1.0;
                if (!report_progress(pi)) {
                    stats.was_cancelled = true;
                    return std::unexpected(OptimizeError::Cancelled);
                }
            }
                        // Reservoir placement: padding MUST sit between the frame's own audio
            // tail and the borrowed head of the NEXT frame. Zero-fill at the END of
            // the region would land inside the next frame's main_data_begin window
            // and corrupt its big_values (self-test: mdb 0 -> non-zero mismatch).
            const usize own_tail = (a_end > pos) ? (a_end - pos) : 0;
            const usize head = (place_end > a_end) ? (place_end - a_end) : 0;
            const usize used = place_end - pos;
            // Defensive: solver-plan replay and the byte walk must agree on
            // used <= slot_bytes. Without this guard a future solver change
            // could underflow `pad` (usize) and overflow the slot memcpy.
            if (used > slot_bytes) {
                ReservoirFailureInfo fi{};
                fi.valid           = true;
                fi.frame_index     = i;
                fi.source_offset   = stream.frames[i].source_offset;
                fi.need_bits       = static_cast<u32>(audio_sizes[ci] * 8u);
                fi.slot_bits       = static_cast<u32>(slot_bytes * 8u);
                fi.borrow_bits     = static_cast<u32>(mdb * 8u);
                fi.deficit_bits    = static_cast<u32>((used - slot_bytes) * 8u);
                fi.hard_limit_bits = static_cast<u32>(field * 8u);
                fi.solver_error    = ReservoirError::InconsistentCapacity;
                last_reservoir_failure_ = fi;
                report_reservoir_failure();
                return std::unexpected(OptimizeError::ReservoirSolveFailed);
            }
            const usize pad = slot_bytes - used;
            std::fill(slot_buf.begin(),
                      slot_buf.begin() + static_cast<std::ptrdiff_t>(slot_bytes), u8{0});
            if (own_tail > 0) {
                std::memcpy(slot_buf.data(), chunk_audio.data() + pos, own_tail);
            }
            if (head > 0) {
                std::memcpy(slot_buf.data() + own_tail + pad,
                            chunk_audio.data() + a_end, head);
            }
            auto rc = packer.pack_frame(
                stream.frames[i], static_cast<u16>(mdb),
                std::span<u8>{frame_buf.data(), frame_buf.size()}, &headers[i],
                std::span<const u8>{slot_buf.data(), slot_bytes});
            if (!rc.has_value()) return std::unexpected(OptimizeError::FramePackFailed);
            const usize frame_size = *rc;
            if (cfg_.max_output_bytes != 0
                && out.size() + frame_size > cfg_.max_output_bytes) {
                return std::unexpected(OptimizeError::OutputTooLarge);
            }
            try { out.insert(out.end(), frame_buf.data(), frame_buf.data() + frame_size); }
            catch (...) { return std::unexpected(OptimizeError::OutputTooLarge); }
            FrameOutput& rec = out_records[i];
            u32 written_bits = 0;
            for (usize gr = 0; gr < headers[i].granules(); ++gr) {
                for (usize ch = 0; ch < headers[i].channels(); ++ch) {
                    written_bits += stream.frames[i].side_info.gr_ch[gr][ch].part2_3_length;
                }
            }
            rec.written_bits  = BitCount{written_bits};
            rec.borrowed_bits = BitCount{static_cast<u32>(mdb) * 8u};
            // Real unused fill bits inside main_data — NOT the MPEG slot padding bit.
            rec.padding_bits  = BitCount{static_cast<u32>(slot_bytes - used) * 8u};
            rec.reservoir_after_bits =
                BitCount{static_cast<u32>(place_end - a_end) * 8u};
            pos = place_end;
        }
    }

// Surface the packer's own counters so -vv can report CRC /
// main_data_begin / padding activity without a second walk.
{
    const FramePackerStats& ps = packer.stats();
    stats.crc_recomputed        += ps.crc_recomputed;
    stats.crc_fallback_computed += ps.crc_fallback_computed;
    stats.mdb_rewritten         += ps.main_data_begin_rewritten;
    stats.padding_bits_removed  += ps.padding_removed;
}
{
    usize borrowed_count = 0;
    BitCount peak{0};
for (const auto& rec : out_records) {
if (rec.borrowed_bits.value > 0) ++borrowed_count;
if (rec.reservoir_after_bits > peak) peak = rec.reservoir_after_bits;
}
stats.reservoir_frames_borrowed = borrowed_count;
stats.reservoir_peak_bits = peak;
}
stats.pack_time += elapsed_us(t_start);
return {};
}


// ============================================================================
//  Stage 6: XING / VBRI header writing
// ============================================================================
//
//  Emits a *dedicated* silent XING / VBRI frame before the audio stream
//  instead of overwriting the first audio frame (which would silently
//  discard that frame's audio content).
//
//  Both `write_xing_into_first_frame` and `write_vbri_into_first_frame`
//  themselves emit the 4-byte MPEG frame header and zero the side-info
//  block; the caller passes the full frame buffer.
//
std::expected<void, OptimizeError>
Mp3Optimizer::write_xing_header(
    ParsedStream&                stream,
    std::span<const FrameHeader> headers,
    ByteVector&                  out,
    OptimizeStats&               stats,
    std::optional<XingHeaderFull>* out_xing,
    std::optional<usize>         explicit_insert_offset,
bool slot_prereserved) noexcept
{
    // Feature toggles:
    //   * VBR/ABR output -> XING ("Xing" magic), controlled by
    //     `write_for_vbr`;
    //   * CBR output     -> Info ("Info" magic), controlled by
    //     `write_for_cbr`.
    // Any other output mode (Preserve, RecompressOnly) never gets a
    // metadata frame: the input's own header (if any) is already
    // preserved verbatim.
    if (!detail::should_write_vbr_header(stats, cfg_)) return {};
    const bool is_cbr = stats.is_cbr_output();
    if (!cfg_.regenerate_xing_header)            return {};
    if (out.empty() || headers.empty())          return {};
    if (cfg_.vbr_header_type == VbrHeaderType::None) return {};

    // Build the XING descriptor (byte_count filled in later).
    // CBR output uses the "Info" magic; VBR/ABR use "Xing".
    XingHeaderFull xing{};
    xing.is_info      = is_cbr;
    xing.has_frames   = cfg_.xing.include_frame_count;
    xing.has_bytes    = cfg_.xing.include_byte_count;
    xing.has_toc      = cfg_.xing.include_toc;
    xing.has_quality  = cfg_.xing.include_quality;
    // frame_count covers audio frames *plus* the synthetic
    // XING / VBRI metadata frame inserted by this function.
    xing.frame_count  = static_cast<u32>(stream.frames.size() + 1);
    xing.quality      = cfg_.xing.quality;

    // Metadata slot sizing — shared with plan_xing_slot(),
    // optimize_with_tags_impl() and optimize_streamed().
    const auto xing_slot = detail::select_xing_slot(cfg_, headers[0]);
    const usize xing_frame_size = xing_slot.first;
    const FrameHeader xing_hdr  = xing_slot.second;
    if (xing_frame_size == 0) {
        return std::unexpected(OptimizeError::XingWriteFailed);
    }
    const usize xing_body_size = detail::xing_slot_body_size(cfg_);
    const usize main_off = main_data_offset(xing_hdr);
    if (main_off + xing_body_size > xing_frame_size) {
        return std::unexpected(OptimizeError::XingWriteFailed);
    }

    // XING/LAME `byte_count` must describe the *audio* stream
    // (frames only), not the surrounding ID3v2 tag. Including the
    // tag skews LAME-tag music_length and some decoders' duration
    // estimates. The TOC below also builds against audio-only
    // offsets, so the two must agree.
    // The insertion offset IS the number of ID3v2 bytes actually copied
    // into `out` (assemble_output passes the copied size). Trusting the
    // descriptor alone under-counted byte_count in the two-phase pack()
    // path, where no source buffer exists and no tag was copied.
    const usize id3v2_bytes_in_out = explicit_insert_offset.has_value()
        ? *explicit_insert_offset
        : ((stream.id3v2.has_value() && cfg_.preserve_id3v2)
            ? stream.id3v2->total_size()
            : 0);
    const usize audio_bytes_in_out =
        (out.size() > id3v2_bytes_in_out)
            ? (out.size() - id3v2_bytes_in_out)
            : out.size();
    xing.byte_count = static_cast<u32>(
audio_bytes_in_out + (slot_prereserved ? 0u : xing_frame_size));

    // If a TOC was requested but computation is disabled, do not
    // advertise the TOC flag — writing has_toc=true with an all-
    // zero table would produce a XING header that decoders
    // happily trust, then seek to 0 on every lookup.
    if (xing.has_toc && !cfg_.xing.compute_toc) {
        xing.has_toc = false;
    }

    // Seek TOC (computed against the new byte_count).
    if (xing.has_toc) {
        SeekTableInput st{};
        st.sample_rate_hz    = sample_rate_hz(stream.stats.version,
                                              headers[0].samplerate_idx);
        st.samples_per_frame = (stream.stats.version == MpegVersion::Mpeg1)
            ? 1152u : 576u;
        st.frame_count       = stream.frames.size();
        st.byte_count        = xing.byte_count;

        try {
            // Reserve one extra slot for the terminal SeekPoint
            // that maps the last TOC entry to the true end of the
            // stream. Without the +1, the final push_back below
            // would trigger a reallocation inside a `noexcept`
            // function.
            st.points.reserve(stream.frames.size() + 1);
        } catch (...) {
            return std::unexpected(OptimizeError::OutputTooLarge);
        }

        u64 cumulative_bytes = xing_frame_size;
        u64 cumulative_samples = 0;
        const u32 spf = st.samples_per_frame;
        const u32 sr  = st.sample_rate_hz ? st.sample_rate_hz : 44100u;

        for (usize i = 0; i < stream.frames.size(); ++i) {
            // Record the position *before* this frame so that
            // build_xing_toc() maps toc[0] to the start of audio
            // (≈ 0) rather than to the end of the first frame.
            SeekPoint pt{};
            pt.timestamp_ms =
                static_cast<u32>((cumulative_samples * 1000ull) / sr);
            pt.byte_offset   = static_cast<u32>(cumulative_bytes);
            pt.sample_offset = cumulative_samples;
            st.points.push_back(pt);

            cumulative_samples += spf;
            cumulative_bytes   += headers[i].frame_bytes();
        }

        // Add a terminal SeekPoint so that build_xing_toc()
        // maps the last TOC entry to the true end of the
        // stream, not to the start of the final audio frame.
        // Without it, interpolation systematically undershoots.
        {
            SeekPoint pt{};
            pt.timestamp_ms =
                static_cast<u32>((cumulative_samples * 1000ull) / sr);
            pt.byte_offset   = static_cast<u32>(cumulative_bytes);
            pt.sample_offset = cumulative_samples;
            st.points.push_back(pt);
        }

        auto toc_rc = build_xing_toc(st);
        if (toc_rc.has_value()) xing.toc = *toc_rc;
    }
    // Function scope on purpose: make_lame_tag, preserve_source_lame_tag
    // AND the final write_*_into_first_frame() below all consume it.
    const XingWriterConfig xcfg = detail::effective_xing_config(
        cfg_, stats,
        stream.lame_tag.has_value() ? &*stream.lame_tag : nullptr);
    if (cfg_.xing.write_lame_tag) {
        // For ABR conversions, surface the real average bitrate
        // in the LAME tag; otherwise the field stays 0 (VBR) or
        // 128 (legacy ABR fallback).
        const u32 abr_kbps_for_tag =
            (stats.output_bitrate_avg_kbps != 0)
                ? stats.output_bitrate_avg_kbps
                : cfg_.vbr_to_cbr.explicit_target_kbps;
        xing.lame = make_lame_tag(xcfg, xing.frame_count,
                                  xing.byte_count, abr_kbps_for_tag);
                if (stream.lame_tag.has_value()) {
                    preserve_source_lame_tag(*xing.lame, *stream.lame_tag,
                                             xcfg);
                }
        }

    // Insertion point: caller can override via explicit_insert_offset
    // (used by the two-phase pack() path, which does not copy ID3v2).
    // Otherwise insert after a leading ID3v2 tag (if preserved).
    const usize insert_offset = explicit_insert_offset.has_value()
        ? *explicit_insert_offset
        : ((stream.id3v2.has_value() && cfg_.preserve_id3v2)
            ? stream.id3v2->total_size()
            : 0);
    if (insert_offset > out.size()) {
        return std::unexpected(OptimizeError::XingWriteFailed);
    }

    // Populate the LAME tag's MusicCRC field with the CRC-16 of the
    // audio stream (frames only), computed with the same polynomial
    // as the MP3 frame CRC. MusicCRC is optional per the LAME spec,
    // but a correct value lets verification tools validate the tag.
    if (xing.lame.has_value() && cfg_.xing.write_lame_tag) {
// MusicCRC covers the AUDIO frames only. With a pre-reserved slot
// the audio starts AFTER the slot; hashing from insert_offset would
// cover slot zeros and miss the tail (and disagree with the running
// CRC of optimize_streamed).
const usize audio_off = insert_offset
+ (slot_prereserved ? xing_frame_size : 0u);
const usize frames_len = out.size() - audio_off;
if (frames_len > 0) {
xing.lame->music_crc = compute_music_crc(
ByteView{out.data() + audio_off, frames_len});
finalize_lame_tag(*xing.lame);
}
}

    auto slot_rc = place_vbr_slot(
            out, insert_offset, xing_frame_size, xing_hdr, xing, xcfg,
            cfg_.vbr_header_type,
            stream.vbri.has_value() ? &*stream.vbri : nullptr,
            slot_prereserved);
        if (!slot_rc.has_value()) return std::unexpected(slot_rc.error());
        if (out_xing != nullptr) {
            if (cfg_.vbr_header_type == VbrHeaderType::Vbri) out_xing->reset();
            else *out_xing = xing;
        }
        return {};
}

// Structural round-trip verification lives in
// core/optimizer_verify.cpp (Mp3Optimizer::verify_round_trip).
std::expected<OptimizeResult, OptimizeError>
Mp3Optimizer::optimize(ByteView input) noexcept
{
// Auto-chunk huge inputs so peak memory stays bounded even when
// the caller did not request --chunk-frames. Verification and
// fill-reservoir keep the whole-stream path (look-ahead needed).
const usize saved_chunk_frames = cfg_.chunk_frames;
if (cfg_.chunk_frames == 0
&& cfg_.auto_chunk_threshold_bytes != 0
&& input.size() > cfg_.auto_chunk_threshold_bytes
&& !cfg_.verify_round_trip
&& !cfg_.enable_fill_reservoir) {
cfg_.chunk_frames = 1000;
}
struct ChunkFrameGuard {
OptimizerConfig* cfg; usize saved;
~ChunkFrameGuard() { cfg->chunk_frames = saved; }
} chunk_guard{&cfg_, saved_chunk_frames};
if (cfg_.chunk_frames > 0) {
        auto rc = optimize_streamed(input);
        if (rc.has_value()) return rc;
        if (rc.error() == OptimizeError::ReservoirSolveFailed
            || rc.error() == OptimizeError::InvalidConfiguration) {
            // ReservoirSolveFailed: chunked packing could not satisfy
            // a cross-chunk borrow.
            // InvalidConfiguration: fill_reservoir is enabled, but
            // it needs whole-stream look-ahead.
            // Both fall back to the non-streamed path: bounded memory
            // is sacrificed for correctness.
            const usize saved = cfg_.chunk_frames;
            cfg_.chunk_frames = 0;
            auto fallback = optimize_with_tags_impl(input);
            cfg_.chunk_frames = saved;
            if (fallback.has_value()) fallback->stats.chunked_fallback = true;
            return fallback;
        }
        return rc;
    }
    return optimize_with_tags_impl(input);
}

std::expected<OptimizeResult, OptimizeError>
Mp3Optimizer::optimize_streamed(ByteView input) noexcept
{
    // Fill-reservoir requires whole-stream look-ahead to identify
    // later frames with deficits. In chunked mode we do not have
    // that view, so refuse rather than silently ignore the flag.
    // optimize() falls back to the non-streamed path when it sees
    // InvalidConfiguration from this call.
    if (cfg_.enable_fill_reservoir) {
        return std::unexpected(OptimizeError::InvalidConfiguration);
    }

    if (cfg_.verify_round_trip) {
        // Full structural verification requires the
        // non-streamed pipeline: the chunked path only
        // performs a shallow per-chunk check, which is
        // insufficient for a lossless guarantee.
        auto rc = optimize_with_tags_impl(input);
        if (rc.has_value()) rc->stats.chunked_fallback = true;
        return rc;
    }
    start_time_ = Clock::now();
    last_solver_outputs_.clear();
last_reservoir_failure_ = ReservoirFailureInfo{};

    OptimizeResult result;
    OptimizeStats& stats = result.stats;
    stats.input_bytes = input.size();

    usize id3v2_size = 0;
    if (auto tag = read_id3v2_header(input)) {
        id3v2_size = tag->total_size();
    }

    ByteVector output;
    if (id3v2_size > 0 && cfg_.preserve_id3v2) {
        try {
            output.insert(output.end(), input.data(), input.data() + id3v2_size);
        } catch (...) {
            return std::unexpected(OptimizeError::OutputTooLarge);
        }
    }

    const usize chunk_size =
(cfg_.chunk_frames == 0) ? usize{1000} : cfg_.chunk_frames;

    const bool write_vbr_header_will_happen =
        cfg_.regenerate_xing_header
        && cfg_.vbr_header_type != VbrHeaderType::None;

    const bool need_prescan =
(cfg_.output_mode == OutputMode::ForceCbr) ||
(cfg_.output_mode == OutputMode::ForceVbr) ||
write_vbr_header_will_happen;
BitrateAnalysis prescan_analysis{};
if (need_prescan) {
BitrateAnalysisAccumulator pre_acc;
ParseConfig pre_cfg = cfg_.parse;
pre_cfg.decode_huffman      = false;
pre_cfg.lightweight         = true;
pre_cfg.decode_scalefactors = false;
pre_cfg.cancel_flag         = cfg_.cancel_flag;
Mp3Parser prescan_parser{pre_cfg};
bool prescan_abort = false;
auto prescan_rc = prescan_parser.parse_chunked(
input, chunk_size,
[&](std::vector<DecodedFrame>&& frames, bool,
const ParseStats&) -> bool {
if (cfg_.cancel_flag
&& cfg_.cancel_flag->load(std::memory_order_relaxed)) {
prescan_abort = true;
return false;
}
for (const auto& df : frames) pre_acc.add(detail::measure_frame(df));
return true;
});
if (prescan_abort) return std::unexpected(OptimizeError::Cancelled);
if (!prescan_rc.has_value()) {
if (prescan_rc.error() == ParseError::Cancelled) {
return std::unexpected(OptimizeError::Cancelled);
}
return std::unexpected(OptimizeError::ParseFailed);
}
auto pre_rc = pre_acc.finalize();
if (!pre_rc.has_value()) return std::unexpected(OptimizeError::ParseFailed);
prescan_analysis = *pre_rc;
// CBR input + shrink may reclassify to VBR and change the
// XING decision; fall back to the whole-stream path for byte-identity.
if (cfg_.output_mode == OutputMode::Preserve && cfg_.enable_frame_shrinking
    && prescan_analysis.is_cbr()
    && cfg_.regenerate_xing_header
    && cfg_.vbr_header_type != VbrHeaderType::None
        && (cfg_.xing.write_for_vbr != cfg_.xing.write_for_cbr)) {
        auto rc = optimize_with_tags_impl(input);
        if (rc.has_value()) rc->stats.chunked_fallback = true;
        return rc;
    }
}
BitrateMode actual_out_mode = stats.output_mode;
    if (cfg_.output_mode == OutputMode::ForceCbr) {
        actual_out_mode = (cfg_.vbr_to_cbr.target_mode
                           == VbrToCbrConfig::TargetMode::Abr)
            ? BitrateMode::ABR : BitrateMode::CBR;
    } else if (cfg_.output_mode == OutputMode::ForceVbr) {
        actual_out_mode = BitrateMode::VBR;
    } else {
        actual_out_mode = need_prescan
            ? prescan_analysis.mode : BitrateMode::Unknown;
    }
    stats.output_mode = actual_out_mode;

    const bool write_xing = cfg_.regenerate_xing_header
        && cfg_.vbr_header_type != VbrHeaderType::None
        && ((actual_out_mode == BitrateMode::VBR
             || actual_out_mode == BitrateMode::ABR)
            ? cfg_.xing.write_for_vbr
            : (actual_out_mode == BitrateMode::CBR && cfg_.xing.write_for_cbr));

    // Function-scope flags: both the XING-sizing block below and the
    // parse callback need them; keeping them at function scope avoids
    // duplicating the flag computations.
    const bool want_toc = cfg_.xing.include_toc && cfg_.xing.compute_toc;
    const bool want_lame = cfg_.xing.write_lame_tag
                        && cfg_.vbr_header_type != VbrHeaderType::Vbri;

    // BitrateAnalysisAccumulator: when need_prescan is
    // false (no XING/VBRI will be written), the main pass must
    // still produce honest input bitrate stats. Accumulate per
    // chunk and finalise after the parse callback returns.
    BitrateAnalysisAccumulator streaming_acc;

    const usize xing_slot_offset = output.size();
    usize xing_slot_size = 0;
    FrameHeader xing_hdr{};

    if (write_xing && need_prescan && prescan_analysis.frame_count > 0) {
        FrameHeader tmpl{};
        tmpl.version        = prescan_analysis.version;
        tmpl.layer          = MpegLayer::Layer3;
        tmpl.has_crc        = false;
        tmpl.samplerate_idx = mask_to<u8, 2>(
            mpeg_tables::samplerate_index(prescan_analysis.version,
                                          prescan_analysis.sample_rate_hz));
        tmpl.mode           = prescan_analysis.channel_mode;
        tmpl.padding        = false;
        tmpl.original       = true;
        tmpl.emphasis       = Emphasis::None;
        const auto slot = detail::select_xing_slot(cfg_, tmpl);
        if (slot.first != 0) {
            xing_hdr       = slot.second;
            xing_slot_size = slot.first;
            try {
                output.insert(output.end(), xing_slot_size, u8{0});
            } catch (...) {
                return std::unexpected(OptimizeError::OutputTooLarge);
            }
        }
    }

    const u32 spf = (prescan_analysis.version == MpegVersion::Mpeg1)
        ? 1152u : 576u;
    const u64 total_samples = prescan_analysis.frame_count > 0
        ? static_cast<u64>(prescan_analysis.frame_count) * spf : 0;

    // ONE TOC implementation, shared with the whole-stream path: collect
        // SeekPoints and call build_xing_toc(). The private loop that used to
        // live here rounded differently, so the same audio produced two XING
        // bodies (first differing byte 60 = TOC entry 8) and chunked output was
        // not idempotent: pass 1 took the whole-stream branch, pass 2 streamed.
        SeekTableInput stream_seek{};
        bool toc_collect = write_xing && want_toc && total_samples > 0;
        if (toc_collect) {
            stream_seek.sample_rate_hz    = prescan_analysis.sample_rate_hz;
            stream_seek.samples_per_frame = spf;
            stream_seek.frame_count       = prescan_analysis.frame_count;
            try {
                stream_seek.points.reserve(prescan_analysis.frame_count + 1);
            } catch (...) {
                toc_collect = false;   // OOM: emit no TOC rather than throw
            }
        }
    u64 cumulative_audio_bytes = 0;
    u64 cumulative_samples = 0;
    // Output bitrate accounting for ForceCbr / ForceVbr: the converters
    // run per chunk, so accumulate the realised per-frame bitrate here.
    u64   out_kbps_sum = 0;
    u64   theo_main_bits = 0;
    std::array<u32, 16> out_hist{};
    usize out_frames   = 0;
        u16   running_music_crc      = 0x0000u;  // LAME MusicCRC init = 0 (matches compute_music_crc)

    usize total_frames = 0;
    bool  seen_first = false;
    u8 first_idx = 0;
    bool  seen_non_matching = false;

    std::optional<OptimizeError> opt_err;

    std::vector<FrameHeader> chunk_headers;
    std::vector<u16> chunk_mdb;
    std::vector<RecompressionResult> chunk_recomp;
    ByteVector chunk_bytes;
    std::vector<FrameOutput> chunk_records;

    ParseConfig main_cfg = cfg_.parse;
    main_cfg.cancel_flag = cfg_.cancel_flag;
    Mp3Parser parser{main_cfg};


    auto parse_rc = parser.parse_chunked(
        input, chunk_size,
        [&](std::vector<DecodedFrame>&& frames, bool,
            const ParseStats&) -> bool {
            if (cfg_.cancel_flag
                && cfg_.cancel_flag->load(std::memory_order_relaxed)) {
                opt_err = OptimizeError::Cancelled;
                return false;
            }
            if (frames.empty()) return true;

            for (const auto& df : frames) {
                streaming_acc.add(detail::measure_frame(df));
                if (!seen_first) {
                    first_idx = df.header.bitrate_idx;
                    seen_first = true;
                } else if (df.header.bitrate_idx != first_idx) {
                    seen_non_matching = true;
                }
            }
            total_frames += frames.size();

            ParsedStream cs;
            cs.frames = std::move(frames);
            cs.stats.version        = cs.frames[0].header.version;
            cs.stats.channel_mode   = cs.frames[0].header.mode;
            cs.stats.sample_rate_hz = cs.frames[0].header.sample_rate_hz();
            cs.stats.frames_parsed  = cs.frames.size();

            if (cfg_.enable_huffman_recompression) {
                chunk_recomp.clear();
                auto rc = run_huffman_recompression(cs, chunk_recomp, stats);
                if (!rc.has_value()) { opt_err = rc.error(); return false; }
            }

            chunk_headers.clear();
            chunk_mdb.clear();
            // Padding-phase continuity for the per-chunk CBR/ABR converter.
            stats.output_frames = out_frames;

            // Per-chunk pipeline. Prescan (when available) selects
            // the analysis-aware CBR path so per-chunk target bitrate
            // matches the whole-stream target.
            {
                auto rc = run_pipeline_core(
                    cs, chunk_headers, chunk_mdb,
                    need_prescan ? &prescan_analysis : nullptr,
                    stats);
                if (!rc.has_value()) {
                    opt_err = rc.error();
                    return false;
                }
            }

            chunk_bytes.clear();
            chunk_records.clear();
            auto prc = pack_all_frames(
                cs, chunk_headers, chunk_mdb,
                chunk_bytes, chunk_records, stats);
            if (!prc.has_value()) { opt_err = prc.error(); return false; }
            for (usize hi = 0; hi < chunk_headers.size(); ++hi) {
                const auto& h = chunk_headers[hi];
                out_kbps_sum += h.bitrate_kbps();
                out_hist[h.bitrate_idx & 0x0Fu]++;
                theo_main_bits += total_main_data_bits(cs.frames[hi], h);
                ++out_frames;
            }


            // Full structural verification runs in the non-streamed path
            // (optimize_streamed delegates when verify_round_trip is set).

            // byte_count needs the running total even when no TOC is wanted;
                            // the old code accumulated only inside the TOC branch.
                            if (write_xing) {
                                for (usize fi = 0; fi < chunk_headers.size(); ++fi) {
                                    const u64 tb = chunk_headers[fi].frame_bytes();
                                    if (toc_collect
                                        && stream_seek.points.size()
                                           < stream_seek.points.capacity()) {
                                        SeekPoint pt{};
                                        pt.timestamp_ms = static_cast<u32>(
                                            (cumulative_samples * 1000ull)
                                            / (stream_seek.sample_rate_hz
                                               ? stream_seek.sample_rate_hz : 44100u));
                                        pt.byte_offset = static_cast<u32>(
                                            static_cast<u64>(xing_slot_size)
                                            + cumulative_audio_bytes);
                                        pt.sample_offset = cumulative_samples;
                                        stream_seek.points.push_back(pt);
                                    }
                                    cumulative_audio_bytes += tb;
                                    cumulative_samples     += spf;
                                }
                            }

            if (write_xing && want_lame && !chunk_bytes.empty()) {
                running_music_crc = crc16::update(
                    running_music_crc,
                    chunk_bytes.data(), chunk_bytes.size());
            }

            // max_output_bytes is a WHOLE-STREAM limit; pack_all_frames only
            // sees one chunk, so enforce the running total here as well.
            if (cfg_.max_output_bytes != 0
                && output.size() + chunk_bytes.size() > cfg_.max_output_bytes) {
                opt_err = OptimizeError::OutputTooLarge;
                return false;
            }
            try {
                output.insert(output.end(),
                              chunk_bytes.begin(), chunk_bytes.end());
                result.frame_records.insert(
                    result.frame_records.end(),
                    chunk_records.begin(), chunk_records.end());
            } catch (...) {
                opt_err = OptimizeError::OutputTooLarge;
                return false;
            }
            return true;
        });

    if (opt_err.has_value()) return std::unexpected(*opt_err);
    if (!parse_rc.has_value()) {
        if (parse_rc.error() == ParseError::Cancelled) {
            return std::unexpected(OptimizeError::Cancelled);
        }
        return std::unexpected(OptimizeError::ParseFailed);
    }
    if (total_frames == 0) {
        return std::unexpected(OptimizeError::ParseFailed);
    }

    const ParsedMetadata& meta = *parse_rc;
    // Realised output mode from the packed headers: shrink may
    // turn a CBR input into VBR, which changes the XING/Info magic.
    if ((cfg_.output_mode == OutputMode::Preserve
        || cfg_.output_mode == OutputMode::RecompressOnly)
        && out_frames > 0) {
        actual_out_mode = detail::classify_mode(out_hist, out_frames).mode;
        stats.output_mode = actual_out_mode;
    }
    // XING-decision consistency: the slot was reserved (or not) from the
    // PRESCAN mode, but shrink can reclassify afterwards. If the post-pack
    // decision differs, the chunked layout can never match the whole-stream
    // layout (which decides post-shrink in plan_xing_slot), and a second
    // pass over our output takes the other branch — i.e. non-idempotent
    // bytes. Fall back to the whole-stream path so both passes agree.
    {
        auto xing_decision = [this](BitrateMode m) noexcept {
            if (m == BitrateMode::VBR || m == BitrateMode::ABR)
                return cfg_.xing.write_for_vbr;
            if (m == BitrateMode::CBR) return cfg_.xing.write_for_cbr;
            return false;
        };
        const bool want_now = cfg_.regenerate_xing_header
            && cfg_.vbr_header_type != VbrHeaderType::None
            && xing_decision(actual_out_mode);
        if (!xing_decision_pinned_ && want_now != (xing_slot_size != 0)) {
            // Re-run the SAME streamed pass with the XING decision pinned to
            // the realised mode. Falling back to optimize_with_tags_impl()
            // would drop the per-chunk reservoir flushes (chunk_frames == 0
            // there), so a second pass over this output -- whose input mode
            // is now VBR -- would take the streamed branch again and emit
            // different bytes. Keeping the chunking identical is what makes
            // the transform idempotent.
            struct PinGuard {
                Mp3Optimizer* self; bool sv; bool sc;
                ~PinGuard() {
                    self->cfg_.xing.write_for_vbr = sv;
                    self->cfg_.xing.write_for_cbr = sc;
                    self->xing_decision_pinned_ = false;
                }
            } pin{this, cfg_.xing.write_for_vbr, cfg_.xing.write_for_cbr};
            cfg_.xing.write_for_vbr = want_now;
            cfg_.xing.write_for_cbr = want_now;
            xing_decision_pinned_ = true;
            return optimize_streamed(input);
        }
    }

    stats.parse_time = meta.stats.parse_time;

    if (write_xing && xing_slot_size != 0) {
        if (toc_collect
                    && stream_seek.points.size() < stream_seek.points.capacity()) {
                    SeekPoint pt{};
                    pt.timestamp_ms = static_cast<u32>(
                        (cumulative_samples * 1000ull)
                        / (stream_seek.sample_rate_hz
                           ? stream_seek.sample_rate_hz : 44100u));
                    pt.byte_offset = static_cast<u32>(
                        static_cast<u64>(xing_slot_size) + cumulative_audio_bytes);
                    pt.sample_offset = cumulative_samples;
                    stream_seek.points.push_back(pt);
                }
        const u64 total_xing_bytes =
            static_cast<u64>(xing_slot_size) + cumulative_audio_bytes;
        XingHeaderFull x{};
        x.is_info     = (actual_out_mode == BitrateMode::CBR);
        x.has_frames  = cfg_.xing.include_frame_count;
        x.has_bytes   = cfg_.xing.include_byte_count;
        x.has_toc     = want_toc;
        x.has_quality = cfg_.xing.include_quality;
        x.frame_count = static_cast<u32>(total_frames + 1);
        x.byte_count  = static_cast<u32>(total_xing_bytes);
        x.quality     = cfg_.xing.quality;

        if (x.has_toc) {
                    if (toc_collect && !stream_seek.points.empty()) {
                        stream_seek.byte_count = total_xing_bytes;
                        if (auto toc_rc = build_xing_toc(stream_seek);
                            toc_rc.has_value()) {
                            x.toc = *toc_rc;
                        } else {
                            x.has_toc = false;
                        }
                    } else {
                        x.has_toc = false;   // never advertise an all-zero TOC
                    }
                }
        // Function scope on purpose: the XING/VBRI serialization below
        // lives outside the want_lame block and needs the same config.
        const XingWriterConfig xcfg = detail::effective_xing_config(
            cfg_, stats,
            meta.lame_tag.has_value() ? &*meta.lame_tag : nullptr);
        if (want_lame) {
            const u32 abr_kbps_for_tag =
                (stats.output_bitrate_avg_kbps != 0)
                    ? stats.output_bitrate_avg_kbps
                    : cfg_.vbr_to_cbr.explicit_target_kbps;
            x.lame = make_lame_tag(
                xcfg,
                static_cast<u32>(total_frames + 1),
                static_cast<u32>(total_xing_bytes),
                abr_kbps_for_tag);
            if (meta.lame_tag.has_value()) {
                    preserve_source_lame_tag(*x.lame, *meta.lame_tag, xcfg);
                }
                x.lame->music_crc = running_music_crc;
                finalize_lame_tag(*x.lame);
        }

        auto slot_rc = place_vbr_slot(
                    output, xing_slot_offset, xing_slot_size, xing_hdr, x, xcfg,
                    cfg_.vbr_header_type,
                    meta.vbri.has_value() ? &*meta.vbri : nullptr,
                    /*slot_prereserved=*/true);
                if (!slot_rc.has_value()) return std::unexpected(slot_rc.error());
                        // Parity with the whole-stream path: written_xing must describe the
                        // header we actually emitted (the CLI reads it at -vv).
                        if (cfg_.vbr_header_type == VbrHeaderType::Vbri) {
                            result.written_xing.reset();
                        } else {
                            result.written_xing = x;
                        }
                        ++total_frames;
    }

    append_trailing_tags(output, meta, input, cfg_);

    const BitrateMode resolved_input_mode =
        need_prescan
            ? prescan_analysis.mode
            : (seen_non_matching ? BitrateMode::VBR : BitrateMode::CBR);
    if ((cfg_.output_mode == OutputMode::Preserve
         || cfg_.output_mode == OutputMode::RecompressOnly)
        && !need_prescan && out_frames == 0) {
        actual_out_mode = resolved_input_mode;
    }
    stats.output_mode = actual_out_mode;

    stats.input_frames  = total_frames - (xing_slot_size != 0 ? 1u : 0u);
    stats.output_frames = total_frames;
    stats.input_mode    = resolved_input_mode;
    if (need_prescan) {
        stats.input_bitrate_avg_kbps = prescan_analysis.avg_bitrate_kbps;
        stats.input_bitrate_min_kbps = prescan_analysis.min_bitrate_kbps;
        stats.input_bitrate_max_kbps = prescan_analysis.max_bitrate_kbps;
    } else if (auto sacc = streaming_acc.finalize(); sacc.has_value()) {
        // Prescan skipped: fill bitrate stats from the main-pass
        // accumulator. `resolved_input_mode` keeps the crude
        // heuristic above — changing it would touch downstream
        // XING/VBRI decisions.
        stats.input_bitrate_avg_kbps = sacc->avg_bitrate_kbps;
        stats.input_bitrate_min_kbps = sacc->min_bitrate_kbps;
        stats.input_bitrate_max_kbps = sacc->max_bitrate_kbps;
    }
    if (out_frames > 0) {
        stats.output_bitrate_avg_kbps = static_cast<u32>(
            (out_kbps_sum + out_frames / 2) / out_frames);
    }
        if (out_frames > 0) {
            stats.theoretical_min_bytes =
                static_cast<usize>(theoretical_minimum_bytes64_from_totals(
                    theo_main_bits, out_frames,
                    meta.stats.version, meta.stats.channel_mode));
        }
    stats.frames_skipped = meta.stats.frames_skipped;
    stats.warnings       = meta.stats.frames_skipped;
stats.granules_repaired = meta.stats.granules_repaired;
stats.granules_unrepairable = meta.stats.granules_unrepairable;
stats.frames_truncated = meta.stats.frames_truncated;
    stats.output_bytes   = output.size();
    detail::finalize_stats(stats);
    stats.total_time = elapsed_us(start_time_);
    result.output = std::move(output);
    return result;
}

std::expected<OptimizeResult, OptimizeError>
Mp3Optimizer::optimize(ParsedStream&& parsed) noexcept
{
    start_time_ = Clock::now();
    last_solver_outputs_.clear();
last_reservoir_failure_ = ReservoirFailureInfo{};

    Prepared prep;
    prep.parsed = std::move(parsed);

    auto measurements = measure_stream(prep.parsed);
    auto analysis_rc = analyze_bitrate(
        std::span<const FrameMeasurement>{measurements});
    if (!analysis_rc.has_value()) {
        return std::unexpected(OptimizeError::ParseFailed);
    }
    prep.analysis = std::move(*analysis_rc);

    // Huffman recompression is the primary source of savings; the
    // streaming entry point must run it regardless of whether the
    // caller has already parsed the stream.
    if (cfg_.enable_huffman_recompression) {
        std::vector<RecompressionResult> local_recompression;
        OptimizeStats recompress_stats;
        auto rc = run_huffman_recompression(
            prep.parsed, local_recompression, recompress_stats);
        if (!rc.has_value()) {
            return std::unexpected(rc.error());
        }
        prep.huffman_tables_switched = recompress_stats.huffman_tables_switched;
        prep.huffman_bits_saved      = recompress_stats.huffman_bits_saved;
        prep.recompress_time         = recompress_stats.recompress_time;
    }

    return pack(std::move(prep));
}

// ============================================================================
//  Stage 7: output assembly — ONE implementation
// ============================================================================
//
//  Shared by optimize_with_tags_impl() and pack(Prepared&&, ByteView):
//  tag copying, the reserved VBR slot, frame bytes and trailing tags are
//  assembled here exactly once.
//
std::expected<ByteVector, OptimizeError>
Mp3Optimizer::assemble_output(
    ParsedStream&                  stream,
    std::span<const FrameHeader>   headers,
    ByteView                       frames_bytes,
    ByteView                       original_input,
    OptimizeStats&                 stats,
    std::optional<XingHeaderFull>* out_xing,
    bool&                          out_inserted) noexcept
{
    out_inserted = false;

    // Tag descriptors were recorded against `original_input`. Without it
    // (two-phase pack) no tag can be copied — every tag path stays off.
    const bool have_source = !original_input.empty();
    const usize id3v2_size =
        (have_source && stream.id3v2.has_value() && cfg_.preserve_id3v2)
        ? stream.id3v2->total_size() : 0;
    if (id3v2_size > original_input.size()) {
        return std::unexpected(OptimizeError::InvalidConfiguration);
    }
    const usize trailing_size =
        (have_source && stream.trailing_tags_offset > 0
         && stream.trailing_tags_offset < original_input.size())
        ? (original_input.size() - stream.trailing_tags_offset) : 0;

    // plan_xing_slot() already returns 0 for an empty header span and for
    // VbrHeaderType::None, so no extra gate is needed here.
    const usize xing_slot_size =
        detail::plan_xing_slot(cfg_, stats, headers).first;

    ByteVector assembled;
    try {
        assembled.reserve(id3v2_size + xing_slot_size
                          + frames_bytes.size() + trailing_size);
        if (id3v2_size > 0) {
            assembled.insert(assembled.end(), original_input.data(),
                             original_input.data() + id3v2_size);
        }
        if (xing_slot_size > 0) {
            assembled.insert(assembled.end(), xing_slot_size, u8{0});
        }
        assembled.insert(assembled.end(),
                         frames_bytes.begin(), frames_bytes.end());
    } catch (...) {
        return std::unexpected(OptimizeError::OutputTooLarge);
    }

    if (detail::should_write_vbr_header(stats, cfg_)
        && cfg_.regenerate_xing_header
        && cfg_.vbr_header_type != VbrHeaderType::None)
    {
        auto xing_rc = write_xing_header(
            stream, headers, assembled, stats, out_xing,
            /*explicit_insert_offset=*/id3v2_size,
            /*slot_prereserved=*/(xing_slot_size > 0));
        if (!xing_rc.has_value()) return std::unexpected(xing_rc.error());
        out_inserted = true;
    }

    append_trailing_tags(assembled, stream, original_input, cfg_);

    stats.output_bytes  = assembled.size();
    stats.output_frames = stream.frames.size() + (out_inserted ? 1u : 0u);
    stats.theoretical_min_bytes =
        detail::theoretical_min_for_stream(stream, headers);
    detail::finalize_stats(stats);
    return assembled;
}

// ============================================================================
//  Internal: full pipeline with ID3 tag preservation
// ============================================================================

std::expected<OptimizeResult, OptimizeError>
Mp3Optimizer::optimize_with_tags_impl(ByteView input) noexcept
{
    start_time_ = Clock::now();
    last_solver_outputs_.clear();
last_reservoir_failure_ = ReservoirFailureInfo{};

    // ---- Stage 0: parse ---------------------------------------------------
    {
        ProgressInfo pi{};
        pi.stage   = "parsing";
        pi.elapsed = elapsed_ms(start_time_);
        if (!report_progress(pi)) {
            return std::unexpected(OptimizeError::Cancelled);
        }
    }

    const auto t_parse_start = Clock::now();
    ParseConfig parse_cfg = cfg_.parse;
    parse_cfg.cancel_flag = cfg_.cancel_flag;
    Mp3Parser parser{parse_cfg};
    auto parsed_rc = parser.parse(input);
    if (!parsed_rc.has_value()) {
        if (parsed_rc.error() == ParseError::Cancelled) {
            return std::unexpected(OptimizeError::Cancelled);
        }
        return std::unexpected(OptimizeError::ParseFailed);
    }
    const auto parse_duration = elapsed_us(t_parse_start);

    ParsedStream parsed = std::move(*parsed_rc);
    if (parsed.frames.empty()) {
        return std::unexpected(OptimizeError::ParseFailed);
    }

    OptimizeResult result;
    OptimizeStats& stats = result.stats;
    stats.parse_time = parse_duration;

    // ---- Stage 1: analyze -------------------------------------------------
    {
        auto measurements = measure_stream(parsed);
        if (measurements.size() != parsed.frames.size()) {
            return std::unexpected(OptimizeError::OutputTooLarge);
        }
        auto analysis_rc = analyze_bitrate(
            std::span<const FrameMeasurement>{measurements});
        if (!analysis_rc.has_value()) {
            return std::unexpected(OptimizeError::ParseFailed);
        }
        const BitrateAnalysis& a = *analysis_rc;

        stats.input_bytes             = input.size();
        stats.input_frames = parsed.frame_count();
        stats.frames_skipped          = parsed.stats.frames_skipped;
        // `frames_skipped` counts non-fatal anomalies during parse
        // (tolerated bad frames). Surface
        // the same count through `warnings` so callers that only read
        // the aggregated `OptimizeStats` still see the anomaly total.
        stats.warnings                = parsed.stats.frames_skipped;
stats.granules_repaired = parsed.stats.granules_repaired;
stats.granules_unrepairable = parsed.stats.granules_unrepairable;
stats.frames_truncated = parsed.stats.frames_truncated;
        stats.input_bitrate_avg_kbps  = a.avg_bitrate_kbps;
        stats.input_bitrate_min_kbps  = a.min_bitrate_kbps;
        stats.input_bitrate_max_kbps  = a.max_bitrate_kbps;
        stats.input_mode              = a.mode;
    }

    // ---- Stage 2: Huffman recompression ----------------------------------
    std::vector<RecompressionResult> recompression;
    if (cfg_.enable_huffman_recompression) {
        auto rc = run_huffman_recompression(parsed, recompression, stats);
        if (!rc.has_value()) {
            return std::unexpected(rc.error());
        }
    }

    // ---- Stages 3-5: output mode + bitrate ctrl + fill + reservoir ---
    // Delegated to run_pipeline_core(). See that helper for the exact
    // ordering constraints (fill must precede solve; reservoir must
    // not re-solve what the converter already solved).
    std::vector<FrameHeader> headers;
    std::vector<u16>         mdb;
    {
        auto rc = run_pipeline_core(parsed, headers, mdb,
                                     /*prescan_analysis=*/nullptr, stats);
        if (!rc.has_value()) {
            return std::unexpected(rc.error());
        }
    }

    // ---- Stage 6: pack frames --------------------------------------------
    ByteVector frames_bytes;
    {
        auto rc = pack_all_frames(
            parsed,
            std::span<const FrameHeader>{headers},
            std::span<const u16>{mdb},
            frames_bytes,
            result.frame_records,
            stats);
        if (!rc.has_value()) {
            return std::unexpected(rc.error());
        }
    }

    // ---- Stage 7: assemble (shared with pack(Prepared&&, ByteView)) ---
    bool inserted_vbr_header = false;
    auto assembled_rc = assemble_output(
        parsed, std::span<const FrameHeader>{headers},
        ByteView{frames_bytes}, input, stats,
        &result.written_xing, inserted_vbr_header);
    if (!assembled_rc.has_value()) {
        return std::unexpected(assembled_rc.error());
    }
    stats.total_time = elapsed_us(start_time_);
    
    if (cfg_.verify_round_trip) {
        auto vrc = verify_round_trip(parsed, ByteView{*assembled_rc});
        if (!vrc.has_value()) return std::unexpected(vrc.error());
    }
    result.output = std::move(*assembled_rc);
    return result;
}

// ============================================================================
//  Public API: two-phase
// ============================================================================

std::expected<Mp3Optimizer::Prepared, OptimizeError>
Mp3Optimizer::prepare(ByteView input) noexcept
{
    start_time_ = Clock::now();
    last_solver_outputs_.clear();
last_reservoir_failure_ = ReservoirFailureInfo{};

    Prepared prep;

    {
        ProgressInfo pi{};
        pi.stage   = "parsing";
        pi.elapsed = elapsed_ms(start_time_);
        if (!report_progress(pi)) {
            return std::unexpected(OptimizeError::Cancelled);
        }
    }

    ParseConfig prepare_cfg = cfg_.parse;
prepare_cfg.cancel_flag = cfg_.cancel_flag;
Mp3Parser parser{prepare_cfg};
    auto parse_rc = parser.parse(input);
    if (!parse_rc.has_value()) {
        return std::unexpected(OptimizeError::ParseFailed);
    }
    prep.parsed = std::move(*parse_rc);

    if (prep.parsed.frames.empty()) {
        return std::unexpected(OptimizeError::ParseFailed);
    }

    {
        auto measurements = measure_stream(prep.parsed);
        if (measurements.size() != prep.parsed.frames.size()) {
            return std::unexpected(OptimizeError::OutputTooLarge);
        }
        auto analysis_rc = analyze_bitrate(
            std::span<const FrameMeasurement>{measurements});
        if (!analysis_rc.has_value()) {
            return std::unexpected(OptimizeError::ParseFailed);
        }
        prep.analysis = std::move(*analysis_rc);
    }

    if (cfg_.enable_huffman_recompression) {
        std::vector<RecompressionResult> local_recompression;
        OptimizeStats recompress_stats;
        auto rc = run_huffman_recompression(
            prep.parsed, local_recompression, recompress_stats);
        if (!rc.has_value()) {
            return std::unexpected(rc.error());
        }
        prep.huffman_tables_switched = recompress_stats.huffman_tables_switched;
        prep.huffman_bits_saved      = recompress_stats.huffman_bits_saved;
        prep.recompress_time         = recompress_stats.recompress_time;
    }

    return prep;
}

std::expected<OptimizeResult, OptimizeError>
Mp3Optimizer::pack(Prepared&& prep) noexcept
{
    // Delegates to the tag-preserving overload. Empty ByteView{} means
    // "no ID3v2 / APE / Lyrics3 / ID3v1 to copy" — that overload
    // skips every tag path when original_input is empty.
    return pack(std::move(prep), ByteView{});
}

// ============================================================================
//  Analysis on a pre-parsed stream
// ============================================================================

// ============================================================================
//  Two-phase pack with tag preservation
//  ============================================================================
//
//  Same pipeline as pack(Prepared&&), but copies ID3v2 / APE / Lyrics3 /
//  ID3v1 verbatim from `original_input`. `original_input` MUST be the
//  buffer that produced `prep.parsed` — tag descriptors (id3v2, ape,
//  lyrics, has_id3v1, trailing_tags_offset) were recorded against it and
//  their offsets are read verbatim.
//
//  This realizes the two-phase API for callers that want full control:
//  `prepare()` → inspect/modify `prep.parsed` → `pack(prep, original_input)`
//  yields the same output as `optimize(ByteView)` but with the ability to
//  branch on ParsedStream contents first.
//
std::expected<OptimizeResult, OptimizeError>
Mp3Optimizer::pack(Prepared&& prep, ByteView original_input) noexcept
{
    OptimizeResult result;
    OptimizeStats& stats = result.stats;
    // Same denominator as optimize(ByteView): the whole source file when
    // available (tags included), otherwise the parsed frame bytes.
    stats.input_bytes             = original_input.empty()
        ? prep.analysis.total_bytes
        : original_input.size();
    stats.input_frames            = prep.analysis.frame_count;
    stats.input_bitrate_avg_kbps  = prep.analysis.avg_bitrate_kbps;
    stats.input_bitrate_min_kbps  = prep.analysis.min_bitrate_kbps;
    stats.input_bitrate_max_kbps  = prep.analysis.max_bitrate_kbps;
    stats.input_mode              = prep.analysis.mode;
    stats.huffman_tables_switched = prep.huffman_tables_switched;
    stats.huffman_bits_saved      = prep.huffman_bits_saved;
    stats.recompress_time         = prep.recompress_time;

    std::vector<FrameHeader> headers;
    std::vector<u16>         mdb;
    {
        // Shared with optimize() and optimize_streamed(): output mode ->
        // bitrate control -> optional fill-reservoir -> reservoir solve.
        auto rc = run_pipeline_core(prep.parsed, headers, mdb,
                                    /*prescan_analysis=*/nullptr, stats);
        if (!rc.has_value()) return std::unexpected(rc.error());
    }

    ByteVector frames_bytes;
    {
        auto rc = pack_all_frames(
            prep.parsed, headers, mdb,
            frames_bytes, result.frame_records, stats);
        if (!rc.has_value()) return std::unexpected(rc.error());
    }

    bool inserted_vbr_header = false;
    auto assembled_rc = assemble_output(
        prep.parsed, std::span<const FrameHeader>{headers},
        ByteView{frames_bytes}, original_input, stats,
        &result.written_xing, inserted_vbr_header);
    if (!assembled_rc.has_value()) {
        return std::unexpected(assembled_rc.error());
    }
    if (start_time_ == Clock::time_point{}) {
        start_time_ = Clock::now();
        last_solver_outputs_.clear();
        last_reservoir_failure_ = ReservoirFailureInfo{};
    }
    stats.total_time = elapsed_us(start_time_);
    if (cfg_.verify_round_trip) {
        auto vrc = verify_round_trip(prep.parsed, ByteView{*assembled_rc});
        if (!vrc.has_value()) return std::unexpected(vrc.error());
    }
    result.output = std::move(*assembled_rc);
    return result;
}

std::expected<OptimizeStats, OptimizeError>
Mp3Optimizer::analyze_parsed(ParsedStream& parsed,
                              usize         original_input_bytes) noexcept
{
    start_time_ = Clock::now();
    last_solver_outputs_.clear();
last_reservoir_failure_ = ReservoirFailureInfo{};

    if (parsed.frames.empty()) {
        return std::unexpected(OptimizeError::ParseFailed);
    }

    OptimizeStats stats;
    stats.input_bytes  = original_input_bytes;
    stats.input_frames = parsed.frames.size();
    // Use the shared CBR/ABR/VBR classifier (same heuristic as
    // analyze_bitrate()) so ABR streams are detected correctly —
    // parse.cpp only stores a coarse is_cbr flag.
    {
        std::array<u32, 16> bitrate_hist{};
        for (const auto& fr : parsed.frames) {
            bitrate_hist[fr.header.bitrate_idx & 0x0Fu]++;
        }
        const auto cls = detail::classify_mode(
            bitrate_hist, parsed.frames.size());
        stats.input_mode = cls.mode;
    }
    stats.input_bitrate_min_kbps = parsed.stats.min_bitrate_kbps;
    stats.input_bitrate_max_kbps = parsed.stats.max_bitrate_kbps;
    stats.frames_skipped = parsed.stats.frames_skipped;
    stats.warnings       = parsed.stats.frames_skipped;
stats.granules_repaired = parsed.stats.granules_repaired;
stats.granules_unrepairable = parsed.stats.granules_unrepairable;
stats.frames_truncated = parsed.stats.frames_truncated;

    {
        u64 sum_kbps = 0;
        for (const auto& fr : parsed.frames) {
            sum_kbps += fr.header.bitrate_kbps();
        }
        stats.input_bitrate_avg_kbps = parsed.frames.empty()
            ? 0u
            : static_cast<u32>(sum_kbps / parsed.frames.size());
    }

    std::vector<RecompressionResult> recompression;
    if (cfg_.enable_huffman_recompression) {
        auto rc = run_huffman_recompression(parsed, recompression, stats);
        if (!rc.has_value()) {
            return std::unexpected(rc.error());
        }
    }

    // huffman_bits_saved is already accumulated by
    // run_huffman_recompression() above; recomputing from
    // recompression[] would yield the same value.

    // ---- Output layout model ------------------------------------------
    //  Frame sizes change ONLY when bitrate_idx or padding changes.
    //  Huffman savings alone land in the slot's padding and must NEVER
    //  be reported as a size reduction (the --no-shrink over-promise).
    const bool shrink_requested =
        cfg_.enable_frame_shrinking
        && cfg_.output_mode == OutputMode::Preserve;
    // ONE layout model, shared with --optimize: base headers honour CRC
    // stripping and --no-padding, then the real shrink pass applies its
    // iterative conflict resolution (partial lowering is preserved).
    std::vector<FrameHeader> modeled;
    bool have_modeled = false;
    try {
        modeled.reserve(parsed.frames.size());
        for (const auto& df : parsed.frames) {
            FrameHeader h = df.header;
            if (cfg_.packer.strip_crc) h.has_crc = false;
            if (cfg_.packer.force_no_padding) h.padding = false;
            modeled.push_back(h);
        }
        have_modeled = true;
    } catch (...) {
        modeled.clear();
    }
    if (have_modeled) {
        // Mirror run_pipeline_core()'s Preserve path so --estimate /
        // --analyze report the layout --optimize would actually emit.
        // Reuse apply_bitrate_control(): ONE floor/padding implementation.
        if (cfg_.packer.streamable) {
            for (usize i = 0; i < parsed.frames.size(); ++i)
                (void)detail::raise_bitrate_to_fit(parsed.frames[i], modeled[i]);
        }
        if (shrink_requested) {
            OptimizeStats shrink_stats;
            (void)shrink_frame_bitrates(parsed, modeled, shrink_stats);
            stats.frames_bitrate_lowered += shrink_stats.frames_bitrate_lowered;
            stats.shrink_rolled_back = shrink_stats.shrink_rolled_back;
        }
        {
            std::vector<FrameDirective> dirs;
            OptimizeStats bc;
            if (apply_bitrate_control(parsed, modeled, dirs, bc).has_value()) {
                stats.frames_bitrate_raised   += bc.frames_bitrate_raised;
                stats.frames_padding_adjusted += bc.frames_padding_adjusted;
            }
        }
        if (cfg_.packer.force_no_padding) {
            for (usize i = 0; i < parsed.frames.size(); ++i) {
                modeled[i].padding = false;
                (void)detail::raise_bitrate_to_fit(parsed.frames[i], modeled[i]);
            }
        }
    }
    usize est_audio = 0;
    for (usize i = 0; i < parsed.frames.size(); ++i) {
        est_audio += have_modeled
            ? modeled[i].frame_bytes()
            : parsed.frames[i].header.frame_bytes();
    }
    // ---- Realised mode + metadata frame -------------------------------
    bool adds_xing = false;
    {
        const usize hn = have_modeled ? modeled.size() : parsed.frames.size();
        std::array<u32, 16> mh{};
        for (usize i = 0; i < hn; ++i) {
            const u8 bi = have_modeled
                ? modeled[i].bitrate_idx
                : parsed.frames[i].header.bitrate_idx;
            mh[bi & 0x0Fu]++;
        }
        OptimizeStats probe{};
        probe.output_mode = detail::classify_mode(mh, hn).mode;
        if (cfg_.output_mode == OutputMode::ForceCbr) {
            probe.output_mode =
                (cfg_.vbr_to_cbr.target_mode == VbrToCbrConfig::TargetMode::Abr)
                    ? BitrateMode::ABR : BitrateMode::CBR;
        } else if (cfg_.output_mode == OutputMode::ForceVbr) {
            probe.output_mode = BitrateMode::VBR;
        }
        stats.output_mode = probe.output_mode;
        if (cfg_.regenerate_xing_header
            && cfg_.vbr_header_type != VbrHeaderType::None
            && hn > 0
            && detail::should_write_vbr_header(probe, cfg_)) {
            const FrameHeader tmpl = have_modeled
                ? modeled[0] : parsed.frames[0].header;
            est_audio += detail::select_xing_slot(cfg_, tmpl).first;
            adds_xing = true;
        }
    }
    // ---- Tags: selective, matching append_trailing_tags() --------------
    usize est_tags = 0;
    if (parsed.id3v2.has_value() && cfg_.preserve_id3v2) {
        est_tags += parsed.id3v2->total_size();
    }
    if (parsed.ape.has_value() && cfg_.preserve_ape) {
        est_tags += parsed.ape->total_size();
    }
    if (parsed.lyrics.has_value() && cfg_.preserve_lyrics) {
        est_tags += parsed.lyrics->total_size;
    }
    if (parsed.has_id3v1 && cfg_.preserve_id3v1) {
        est_tags += kId3v1TagSize;
    }
    stats.output_bytes  = est_audio + est_tags;
    stats.output_frames = parsed.frames.size() + (adds_xing ? 1u : 0u);

    // Theoretical minimum: what a perfect lossless packer could
    // achieve. Uses post-recompression main_data_bits, so it is a
    // true lower bound for this pipeline.
    try {
        std::vector<FrameInput> ti;
        ti.reserve(parsed.frames.size());
        const usize fp = (cfg_.chunk_frames != 0)
            ? std::min<usize>(cfg_.chunk_frames, parsed.frames.size())
            : parsed.frames.size();
        const ReservoirConfig arc = detail::effective_reservoir_config(cfg_);
        for (usize i = 0; i < parsed.frames.size(); ++i) {
            const auto& df = parsed.frames[i];
            ti.push_back(detail::make_frame_input(df, df.header, fp, i));
        }
        stats.theoretical_min_bytes =
            static_cast<usize>(theoretical_minimum_bytes64(
                ti, parsed.stats.version, parsed.stats.channel_mode));
        // Feasibility of the INPUT layout: tells the user during
        // --analyze why a later --optimize would fail, instead of
        // discovering it only after a full recompress+pack pass.
        if (!BitReservoirSolver{arc}.can_satisfy(
            std::span<const FrameInput>{ti})) {
            last_reservoir_failure_ = detail::find_reservoir_failure(
                parsed, std::span<const FrameInput>{ti},
                /*from_precheck=*/true,
                ReservoirError::ConstraintUnsatisfiable, arc);
            report_reservoir_failure();
        }
    } catch (...) {
        // OOM — leave theoretical_min_bytes at 0.
    }
    detail::finalize_stats(stats);
    stats.total_time = elapsed_us(start_time_);

    return stats;
}

// ============================================================================
//  Free functions
// ============================================================================

std::expected<OptimizeStats, OptimizeError>
estimate_savings(ByteView input, OptimizerConfig cfg)
{
    cfg.max_output_bytes = 0;
    Mp3Optimizer opt{std::move(cfg)};

    Mp3Parser parser{opt.config().parse};
    auto parsed_rc = parser.parse(input);
    if (!parsed_rc.has_value()) {
        return std::unexpected(OptimizeError::ParseFailed);
    }

    return opt.analyze_parsed(*parsed_rc, input.size());
}


} // mp3packer::core

// Restore the diagnostic state pushed at the top of this TU.
MP3PACKER_WARN_CONVERSION_POP