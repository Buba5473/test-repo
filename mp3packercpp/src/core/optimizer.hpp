// ============================================================================
//  mp3packercpp — High-level optimizer orchestration
//  ---------------------------------------------------------------------------
//  This header defines the top-level `Mp3Optimizer` class, which ties
//  together all the individual stages of the lossless MP3 optimization
//  pipeline:
//
//      ┌───────────────────────────────────────────────────────────────┐
//      │  Input bytes  ───►  Mp3Parser  ───►  ParsedStream             │
//      └───────────────────────────────────────────────────────────────┘
//                                    │
//                                    ▼
//      ┌───────────────────────────────────────────────────────────────┐
//      │  HuffmanRecompressor  (per frame, optional)                   │
//      │    └──► re-encode big_values + count1 with optimal tables     │
//      └───────────────────────────────────────────────────────────────┘
//                                    │
//                                    ▼
//      ┌───────────────────────────────────────────────────────────────┐
//      │  VbrToCbrConverter / CbrToVbrConverter  (optional)            │
//      │    └──► rewrite bitrate indices + padding pattern             │
//      └───────────────────────────────────────────────────────────────┘
//                                    │
//                                    ▼
//      ┌───────────────────────────────────────────────────────────────┐
//      │  BitrateController  (optional)                                │
//      │    └──► apply -b (floor), -r / -R (placement policy)          │
//      └───────────────────────────────────────────────────────────────┘
//                                    │
//                                    ▼
//      ┌───────────────────────────────────────────────────────────────┐
//      │  BitReservoirSolver                                           │
//      │    └──► compute main_data_begin[] for every frame             │
//      └───────────────────────────────────────────────────────────────┘
//                                    │
//                                    ▼
//      ┌───────────────────────────────────────────────────────────────┐
//      │  FramePacker  (per frame)                                     │
//      │    └──► emit valid MP3 bytes                                  │
//      └───────────────────────────────────────────────────────────────┘
//                                    │
//                                    ▼
//      ┌───────────────────────────────────────────────────────────────┐
//      │  Output assembly                                              │
//      │    ├──► preserve ID3v2 (verbatim)                             │
//      │    ├──► write XING/LAME header (if VBR output)                │
//      │    ├──► frame stream                                          │
//      │    └──► preserve ID3v1 (verbatim)                             │
//      └───────────────────────────────────────────────────────────────┘
//
//  The optimizer is designed to be:
//
//    * Lossless — the decoded PCM of the output is bit-identical to the
//      input. This is enforced by the parser (which preserves scalefactor
//      bits verbatim) and by the packer (which copies them unchanged).
//
//    * Cancellable — a `ProgressCallback` can request early termination
//      at any frame boundary.
//
//    * Observable — a `ProgressCallback` receives per-frame updates with
//      statistics and estimated time remaining.
//
//    * Memory-bounded at the packing stage — pack_all_frames()
//      processes frames in chunks of OptimizerConfig::chunk_frames
//      (when > 0), bounding the packing buffer to
//      O(chunk_frames * kMaxFrameBytes). The parser and the
//      Huffman recompressor still hold the entire ParsedStream
//      in memory for optimize(ByteView); optimize_streamed() uses
//      parse_chunked() and bounds it to one chunk.
//
//  Implementation split
//  --------------------
//  The following members are defined *inline* in this header:
//
//      Mp3Optimizer(OptimizerConfig)         [constructor]
//      Mp3Optimizer::config()                [accessor]
//      Mp3Optimizer::set_config()            [accessor]
//      Mp3Optimizer::set_progress_callback() [accessor]
//      Mp3Optimizer::should_continue()          [trivial]
//      to_string(OutputMode)                 [formatter]
//      to_string(OptimizeError)              [formatter]
//      optimize_mp3()                        [one-shot wrapper]
//      estimate_savings()                    [two-phase wrapper]
//
//  The following members are declared here and defined in
//  `src/core/optimizer.cpp`:
//
//      Mp3Optimizer::report_progress()       [private]
//      Mp3Optimizer::run_huffman_recompression()
//      Mp3Optimizer::apply_output_mode()
//      Mp3Optimizer::apply_bitrate_control()
//      Mp3Optimizer::solve_reservoir_stream()
//      Mp3Optimizer::pack_all_frames()
//      Mp3Optimizer::write_xing_header()
//      Mp3Optimizer::optimize_with_tags_impl() [private]
//      Mp3Optimizer::optimize(ByteView)
//      Mp3Optimizer::optimize(ParsedStream&&)
//      Mp3Optimizer::prepare(ByteView)
//      Mp3Optimizer::pack(Prepared&&)
//
//  References
//  ----------
//    - See individual modules for their respective references.
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_CORE_OPTIMIZER_HPP
#define MP3PACKER_CORE_OPTIMIZER_HPP

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
//  Project headers
// ---------------------------------------------------------------------------
#include "core/bit_reservoir.hpp"
#include "core/bitrate_ctrl.hpp"
#include "core/frame_packer.hpp"
#include "core/huffman.hpp"
#include "core/lame_header.hpp"
#include "core/parse.hpp"
#include "core/types.hpp"
#include "core/vbr_cbr.hpp"

namespace mp3packer::core {

// ============================================================================
//  Error type
// ============================================================================

enum class OptimizeError : u8 {
    Ok = 0,
    ParseFailed,
    HuffmanRecompressFailed,
    ReservoirSolveFailed,
    FramePackFailed,
    VbrCbrConversionFailed,
    BitrateCtrlFailed,
    OutputTooLarge,
    Cancelled,
    InvalidConfiguration,
    XingWriteFailed,
    VerificationFailed,
};

[[nodiscard]] constexpr std::string_view
to_string(OptimizeError e) noexcept
{
    switch (e) {
        case OptimizeError::Ok:                       return "ok";
        case OptimizeError::ParseFailed:              return "parse failed";
        case OptimizeError::HuffmanRecompressFailed:  return "Huffman recompression failed";
        case OptimizeError::ReservoirSolveFailed:     return "reservoir solve failed";
        case OptimizeError::FramePackFailed:          return "frame packing failed";
        case OptimizeError::VbrCbrConversionFailed:   return "VBR/CBR conversion failed";
        case OptimizeError::BitrateCtrlFailed:        return "bitrate control failed";
        case OptimizeError::OutputTooLarge:           return "output exceeds address space";
        case OptimizeError::Cancelled:                return "operation cancelled";
        case OptimizeError::InvalidConfiguration:     return "invalid optimizer configuration";
        case OptimizeError::XingWriteFailed:          return "XING header write failed";
        case OptimizeError::VerificationFailed:          return "round-trip verification failed";
    }
    return "unknown";
}

// ============================================================================
//  Output mode
// ============================================================================

/// Which VBR metadata header to write into the first frame.
enum class VbrHeaderType : u8 {
    Xing = 0,   ///< XING / Info (LAME convention, most compatible)
    Vbri = 1,   ///< VBRI (Fraunhofer convention, minimal but standard)
    None = 2,   ///< Do not write any VBR header
};

[[nodiscard]] constexpr std::string_view
to_string(VbrHeaderType t) noexcept
{
    switch (t) {
        case VbrHeaderType::Xing: return "XING";
        case VbrHeaderType::Vbri: return "VBRI";
        case VbrHeaderType::None: return "none";
    }
    return "?";
}

// ============================================================================
//  Reservoir failure diagnostics
// ============================================================================
//
//  OptimizeError::ReservoirSolveFailed carries no payload. This record
//  pins the first frame that cannot be served, with exact bit accounting.
//  Retrieved via Mp3Optimizer::last_reservoir_failure() after a failed
//  optimize() / analyze_parsed() call.
struct ReservoirFailureInfo {
    bool  valid{false};          ///< false = no frame-level cause found
    usize frame_index{0};
    u64   source_offset{0};      ///< byte offset in the source buffer
    u32   need_bits{0};          ///< main_data_bits of that frame
    u32   slot_bits{0};          ///< its own main-data capacity
    u32   pool_bits{0};          ///< reservoir available before it
    u32   borrow_bits{0};        ///< byte-aligned borrow it demanded
    u32   deficit_bits{0};       ///< need - slot (before rounding)
    u32   hard_limit_bits{0};    ///< 511*8 (MPEG-1) / 255*8 (LSF)
    bool  from_precheck{false};  ///< true = can_satisfy() rejected it
    ReservoirError solver_error{ReservoirError::Ok};
};
static_assert(std::is_trivially_copyable_v<ReservoirFailureInfo>);

enum class OutputMode : u8 {
    /// Preserve the input's bitrate layout (CBR stays CBR, VBR stays VBR).
    Preserve = 0,

    /// Force the output to CBR at a target bitrate.
    ForceCbr = 1,

    /// Force the output to VBR.
    ForceVbr = 2,

    /// Recompress Huffman data but keep bitrate indices from the input.
    RecompressOnly = 3,
};

[[nodiscard]] constexpr std::string_view
to_string(OutputMode m) noexcept
{
    switch (m) {
        case OutputMode::Preserve:       return "preserve";
        case OutputMode::ForceCbr:       return "force-cbr";
        case OutputMode::ForceVbr:       return "force-vbr";
        case OutputMode::RecompressOnly: return "recompress-only";
    }
    return "?";
}

// ============================================================================
//  Optimizer configuration
// ============================================================================

struct OptimizerConfig {
    // -------------------------------------------------------------------
    //  High-level mode
    // -------------------------------------------------------------------
    OutputMode output_mode{OutputMode::Preserve};

    // -------------------------------------------------------------------
    //  Per-stage configuration
    // -------------------------------------------------------------------
    ParseConfig         parse{};
    RecompressionConfig huffman{};
    ReservoirConfig     reservoir{};
    FramePackerConfig   packer{};
    VbrToCbrConfig      vbr_to_cbr{};
    CbrToVbrConfig      cbr_to_vbr{};
    BitrateCtrlConfig   bitrate_ctrl{};
    XingWriterConfig    xing{};

    // -------------------------------------------------------------------
    //  Feature toggles
    // -------------------------------------------------------------------
    /// If true, run Huffman recompression.
    bool enable_huffman_recompression{true};

    /// Lower each frame's bitrate index to the smallest value that still
    /// holds its payload (the size reduction of OutputMode::Preserve).
    bool enable_frame_shrinking{true};
    /// If true, re-solve the bit reservoir after recompression.
    bool enable_reservoir_resolve{true};

    /// If true and placement == PushForward, run the two-pass
    /// fill-reservoir transform (Mp3Optimizer::apply_fill_reservoir)
    /// before solving. For frames that would otherwise fail to
    /// borrow enough bits from the reservoir, this raises the bitrate
    /// index of *earlier* frames so their main_data_bytes() grows and
    /// the silent->complex transition becomes feasible.
    ///
    /// Trade-off: raising a frame's bitrate enlarges that frame.
    /// Fill-reservoir only fires when the solver would otherwise
    /// fail; it never fires on streams that already fit. Off by
    /// default — the -R path remains "smallest possible file".
    /// Enabled via the CLI flag `--fill-reservoir`.
    bool enable_fill_reservoir{false};

    /// Upper bound on how many bitrate steps any single donor
    /// frame may be raised by apply_fill_reservoir(). The ceiling
    /// is `original_bitrate_idx + fill_reservoir_max_raise`,
    /// clamped to kBitrateIdxMax. Computed from the ORIGINAL index
    /// (captured at the start of the pass), not the current
    /// mutated one — otherwise repeated deficits could ratchet
    /// one frame all the way to 320 kbps.
    ///
    /// Default 2 (e.g. 128 -> 160 -> 192). 0 disables raising
    /// entirely (fill-reservoir becomes a no-op).
    /// CLI: --fill-reservoir-max-raise N.
    u8 fill_reservoir_max_raise{2};

    /// If true, preserve a leading ID3v2 tag verbatim in the output.
    bool preserve_id3v2{true};

    /// If true, preserve a trailing ID3v1 tag verbatim in the output.
    bool preserve_id3v1{true};

    /// If true, preserve an APE tag (APEv1 / APEv2) at the end of
    /// the stream. The tag is copied verbatim, byte for byte.
    bool preserve_ape{true};

    /// If true, preserve a Lyrics3 tag at the end of the stream.
    /// The tag is copied verbatim, byte for byte.
    bool preserve_lyrics{true};

    /// If true, drop any XING/VBRI header from the input before processing
    /// and write a fresh one (matching the output's actual layout).
    bool regenerate_xing_header{true};

    /// Which VBR header flavour to write. Only consulted when
    /// `regenerate_xing_header` is true and the output is VBR.
    VbrHeaderType vbr_header_type{VbrHeaderType::Xing};

    // -------------------------------------------------------------------
    //  Safety / resource limits
    // -------------------------------------------------------------------
    /// Maximum size of the output in bytes. 0 = unlimited.
    usize max_output_bytes{0};

    /// Upper bound on the number of frames processed in a single
    /// optimize() call. 0 = unlimited. Propagated to ParseConfig::max_frames
    /// during config normalization.
    usize max_frames{0};

    //  Число рабочих потоков для Huffman-рекомпрессии. Портировано
    //  из go-mp3packer (-j N на уровне одного файла).
    //  0 = auto (min(hardware_concurrency, 8)); 1 = serial.
    u32 threads{0};

    /// If true, enable ReservoirConfig::verify_round_trip: the
    /// reservoir solver re-derives its internal state from the
    /// output it just produced and asserts the invariants hold.
    /// This is *not* a full PCM round-trip: the structural check lives
    /// in verify_round_trip, and sample-exact PCM verification is done
    /// by the golden tests through core/decoder.hpp (minimp3).
    bool verify_reservoir_invariants{false};

    /// If true, after the pipeline completes, re-parse the
    /// produced byte stream and compare it frame-by-frame
    /// against the input's decoded representation. Any
    /// divergence returns `VerificationFailed` — this is a
    /// structural (not PCM) round-trip check.
    bool verify_round_trip{false};

    // -------------------------------------------------------------------
    //  Cancellation / progress
    // -------------------------------------------------------------------
    /// Optional atomic flag for cancellation. If non-null, the optimizer
    /// polls it at every frame boundary — including inside the parser
    /// (via ParseConfig::cancel_flag), inside the Huffman recompressor
    /// (per frame) and inside pack_all_frames (per frame).
    std::atomic<bool>* cancel_flag{nullptr};

    /// Number of frames between progress callbacks.
    usize progress_interval{64};

    /// Chunked packing: process this many frames per internal
    /// audio buffer. 0 = disabled (single buffer for the whole
    /// stream). When enabled, peak memory of the packing stage
    /// is O(chunk_frames * frame_size) instead of O(n * frame_size).
    /// Each chunk boundary forces a bit-reservoir flush
    /// (main_data_begin = 0), which costs a small amount of
    /// compression (typically <0.5% with chunk_frames >= 500).
    /// Set via --chunk-frames N on the CLI. API extension over
    /// the original mp3packer.
    ///
    /// XING TOC, LAME MusicCRC and VBRI TOC are computed in
    /// streaming mode with O(1) extra memory (100 u64 slots +
    /// one u16 running CRC); they are patched into the reserved
    /// VBR-header slot after the main pass. VBRI omits the LAME
    /// extension (XING-only convention).
    usize chunk_frames{0};
/// Auto-streaming threshold: when chunk_frames == 0 and the input
/// exceeds this many bytes, optimize() transparently switches to
/// optimize_streamed() with 1000-frame chunks (same fallbacks as
/// explicit chunking: --verify / --fill-reservoir keep whole-stream).
/// 0 disables auto-switching. Bounds peak memory on huge files.
usize auto_chunk_threshold_bytes{256u * 1024u * 1024u};
};

// ============================================================================
//  Progress reporting
// ============================================================================

/// A snapshot of optimizer progress, delivered to a `ProgressCallback`.
struct ProgressInfo {
    usize frame_index{0};
    usize frame_count{0};
    // `input_bytes_consumed` and `eta` are populated by the
    // recompress/pack stages (optimizer.cpp) and by BatchProgress
    // (dir_processor.cpp). Stages that cannot estimate them leave
    // the defaults.
    /// IN-TREE: ProgressPrinter renders these byte counters at -vv on the
/// non-TTY path; external progress UIs consume the same fields.
    usize input_bytes_consumed{0};
    usize output_bytes_produced{0};
    f64   compression_ratio{1.0};
    std::chrono::milliseconds elapsed{0};
    std::optional<std::chrono::milliseconds> eta;
    std::string_view stage{"parsing"};
};

/// Called periodically during optimization. Return `false` to request
/// early termination.
using ProgressCallback = std::function<bool(const ProgressInfo&)>;

// ============================================================================
//  Result
// ============================================================================

struct OptimizeStats {
    // ---- Input -------------------------------------------------------------
    usize       input_bytes{0};
    usize       input_frames{0};
    u32         input_bitrate_avg_kbps{0};
    u32         input_bitrate_min_kbps{0};
    u32         input_bitrate_max_kbps{0};
    BitrateMode input_mode{BitrateMode::Unknown};

    // ---- Output ------------------------------------------------------------
    usize       output_bytes{0};
    usize       output_frames{0};
    u32         output_bitrate_avg_kbps{0};
    BitrateMode output_mode{BitrateMode::Unknown};

    // ---- Savings -----------------------------------------------------------
    /// Theoretical lower bound for the output size (perfect packer).
    /// 0 when not computed (parse-only paths, errors).
    usize theoretical_min_bytes{0};
    isize bytes_saved{0};          // positive = output smaller
    f64   compression_ratio{1.0};  // output / input
    f64   percent_saved{0.0};      // 100 * bytes_saved / input_bytes

    // ---- Huffman recompression --------------------------------------------
    /// Number of FRAMES whose Huffman recompression yielded any
    /// savings (>= 1 table substituted somewhere in the frame).
    /// Counts frames, not individual table swaps.
    usize huffman_tables_switched{0};
    usize huffman_bits_saved{0};

    // ---- Bitrate control ---------------------------------------------------
    usize frames_bitrate_raised{0};
    /// Frames whose bitrate index was lowered by shrink_frame_bitrates().
    usize frames_bitrate_lowered{0};
    usize frames_padding_adjusted{0};

    // ---- Fill-reservoir ----------------------------------------------------
    /// Number of DISTINCT frames whose bitrate_idx was raised by
    /// apply_fill_reservoir() to make a downstream silent->complex
    /// transition feasible. Zero unless enable_fill_reservoir is set.
    usize frames_fill_reservoir_enlarged{0};
    /// Total bytes added by apply_fill_reservoir(). Sum of
    /// (new_frame_bytes - old_frame_bytes) over every raised frame.
    /// Non-negative: raising bitrate always enlarges the slot.
    usize fill_reservoir_bytes_added{0};

    // ---- Packer (FramePackerStats, surfaced at -vv) ------------------------
    usize crc_recomputed{0};
    usize crc_fallback_computed{0};
    usize mdb_rewritten{0};
    usize padding_bits_removed{0};
    // ---- Reservoir ---------------------------------------------------------
    usize    reservoir_frames_borrowed{0};
    BitCount reservoir_peak_bits{0};

    // ---- Timing ------------------------------------------------------------
    std::chrono::microseconds parse_time{0};
    std::chrono::microseconds recompress_time{0};
    std::chrono::microseconds reservoir_time{0};
    std::chrono::microseconds pack_time{0};
    std::chrono::microseconds total_time{0};

    // ---- Diagnostics -------------------------------------------------------
    usize frames_skipped{0};
    /// Number of non-fatal anomalies encountered during the run.
    /// Mirrors `frames_skipped` from the parser (tolerated bad frames). A separate field so that future
    /// non-parse warnings can be surfaced without overloading the
    /// parser's skip counter.
    /// Granule-channels whose part2_3_length was re-derived by
    /// --repair. Zero unless ParseConfig::repair_part2_3 is set.
    usize granules_repaired{0};
    /// Mirrors ParseStats: overruns repair could not represent
    /// in the 12-bit part2_3_length field.
    usize granules_unrepairable{0};
    /// Mirrors ParseStats: frames lost to genuine truncation.
    usize frames_truncated{0};
    /// API extension (external use only): mirrors frames_skipped for external consumers; not read in-tree.
    usize warnings{0};
    bool  was_cancelled{false};
    /// --chunk-frames was requested but the pipeline fell back to the
    /// whole-stream path (fill look-ahead, --verify, or a CBR->VBR
    /// reclassification). Peak memory is then O(n), not O(chunk_frames).
    bool chunked_fallback{false};
    /// shrink_frame_bitrates() found no feasible lowered layout and kept
    /// the input bitrate layout.
    bool shrink_rolled_back{false};
    /// apply_fill_reservoir() exhausted its donors or iteration budget
    /// before the reservoir preflight passed.
    bool fill_reservoir_incomplete{false};
    // Convenience: VBR family includes both VBR and ABR.
    [[nodiscard]] constexpr bool is_vbr_family() const noexcept {
        return output_mode == BitrateMode::VBR
            || output_mode == BitrateMode::ABR;
    }
    [[nodiscard]] constexpr bool is_cbr_output() const noexcept {
        return output_mode == BitrateMode::CBR;
    }
};

// ============================================================================
//  Result bundle
// ============================================================================

struct OptimizeResult {
    /// The complete output stream (ID3v2 + frames + ID3v1).
    ByteVector output;

    /// Aggregate statistics.
    OptimizeStats stats;

    /// Per-frame output records (borrowed bits, padding, etc.).
    std::vector<FrameOutput> frame_records;

    /// XING header written to the output, if any.
    std::optional<XingHeaderFull> written_xing;

    [[nodiscard]] MP3PACKER_API_EXTENSION constexpr bool empty() const noexcept {
            return output.empty();
        }
};

// ============================================================================
//  The optimizer
// ============================================================================
//
//  Usage:
//
//      OptimizerConfig cfg;
//      cfg.output_mode = OutputMode::Preserve;
//      cfg.huffman.brute_force = true;
//
//      Mp3Optimizer opt{cfg};
//      auto result = opt.optimize(input_bytes);
//      if (!result) {
//          std::print(stderr, "error: {}\n", to_string(result.error()));
//      } else {
//          write_file("output.mp3", result->output);
//          std::print("saved {} bytes ({:.2f}%)\n",
//              result->stats.bytes_saved,
//              result->stats.percent_saved);
//      }
//
class Mp3Optimizer {
public:
    // -------------------------------------------------------------------
    //  Construction
    // -------------------------------------------------------------------
    explicit Mp3Optimizer(OptimizerConfig cfg = {}) noexcept
        : cfg_(normalize_config(std::move(cfg))) {}

    Mp3Optimizer(const Mp3Optimizer&)                 = delete;
    Mp3Optimizer& operator=(const Mp3Optimizer&)     = delete;
    Mp3Optimizer(Mp3Optimizer&&) noexcept            = default;
    Mp3Optimizer& operator=(Mp3Optimizer&&) noexcept = default;
    ~Mp3Optimizer()                                  = default;

    // -------------------------------------------------------------------
    //  Full pipeline: bytes in → bytes out
    // -------------------------------------------------------------------
    //
    //  Runs the complete optimization pipeline on `input`. The result
    //  contains the output stream plus statistics.
    //
    //  Preserves ID3v2 / ID3v1 tags by reading them verbatim from `input`.
    //  For tag-less processing or when the input buffer is not available,
    //  use the two-phase API (`prepare` + `pack`).
    //
    [[nodiscard]] std::expected<OptimizeResult, OptimizeError>
    optimize(ByteView input) noexcept;

    // -------------------------------------------------------------------
    //  Streaming pipeline: bounded-memory when chunk_frames > 0
    // -------------------------------------------------------------------
    //
    //  Wired automatically by optimize() when chunk_frames > 0.
    //  ForceCbr/ForceVbr run a lightweight prescan (headers only) to
    //  select the whole-stream target, then convert per chunk.
    //  fill_reservoir and verify_round_trip fall back to the
    //  non-streamed path (whole-stream look-ahead / verification).
    //
    //  Peak memory: O(chunk_frames * kMaxFrameBytes) for the packing
    //  stage, plus O(chunk_frames * sizeof(DecodedFrame)) for the
    //  chunk currently in flight. Not the full stream.
    //
    //  Chunk boundaries force main_data_begin = 0 on the first frame
    //  of every non-initial chunk. Typically costs <0.5% compression
    //  for chunk_frames >= 500; each output chunk is self-contained
    //  and re-parsable. cfg_.verify_round_trip delegates to the
    //  non-streamed pipeline (full structural verification).
    //
    [[nodiscard]] std::expected<OptimizeResult, OptimizeError>
    optimize_streamed(ByteView input) noexcept;

    // -------------------------------------------------------------------
    //  Streaming pipeline: parsed stream in → bytes out
    // -------------------------------------------------------------------
    //
    //  Useful when the caller has already parsed the input (e.g., to
    //  inspect it, or to analyze bitrate before deciding on a mode).
    //
    //  Note: this overload cannot preserve ID3v2 / ID3v1 tags because
    //  the original input buffer is not available — the tags are only
    //  referenced by descriptor in `ParsedStream`, not by value.
    //
    [[nodiscard]] MP3PACKER_API_EXTENSION std::expected<OptimizeResult, OptimizeError>
optimize(ParsedStream&& parsed) noexcept;

    // -------------------------------------------------------------------
    //  Two-phase API
    // -------------------------------------------------------------------
    //
    //  Phase 1: parse + analyze + recompress. Produces an intermediate
    //  representation that can be inspected before committing to a mode.
    //
    struct Prepared {
        ParsedStream    parsed;
        BitrateAnalysis analysis;

        // Recompression stats accumulated during the Huffman pass.
        // `pack()` copies these into OptimizeStats so that the
        // two-phase API reports the same recompression breakdown
        // as the one-shot `optimize()` path.
        usize huffman_tables_switched{0};
        usize huffman_bits_saved{0};
        std::chrono::microseconds recompress_time{0};
    };

    [[nodiscard]] MP3PACKER_API_EXTENSION std::expected<Prepared, OptimizeError>
prepare(ByteView input) noexcept;

    // Phase 2: pack a prepared stream into bytes.
    // Does NOT preserve ID3v2 / ID3v1 — see `optimize(ByteView)` for that.
    //
    // Public API (external use only): this two-phase entry point is intended
    // for callers that already have the parsed stream and do
    // not need tag preservation. When tags are present in the
    // source file, prefer optimize(ByteView) which copies
    // them verbatim.
    [[nodiscard]] MP3PACKER_API_EXTENSION std::expected<OptimizeResult, OptimizeError>
pack(Prepared&& prepared) noexcept;

    // Tag-preserving overload: same as pack(Prepared&&), but copies
    // ID3v2 / APE / Lyrics3 / ID3v1 verbatim from `original_input`.
    // `original_input` MUST be the buffer that produced `prepared.parsed`;
    // tag descriptors were recorded against it and offsets are read
    // from them.
    [[nodiscard]] std::expected<OptimizeResult, OptimizeError>
    pack(Prepared&& prepared, ByteView original_input) noexcept;

    // -------------------------------------------------------------------
    //  Analysis-only entry point
    // -------------------------------------------------------------------
    //
    //  Runs the parse-free portion of `estimate_savings()` on a
    //  stream the caller has already parsed. Useful when the
    //  caller needs the `ParsedStream` for other purposes (e.g.
    //  to dump stream info) and wants to avoid a second full
    //  parse of the same buffer.
    //
    //  `original_input_bytes` is the on-disk size of the source
    //  buffer (which may differ from the sum of frame sizes if
    //  the stream carries ID3 tags — those are preserved
    //  verbatim and are not counted in `ParsedStream::frames`).
    //
    //  ВАЖНО: функция МУТИРУЕТ `parsed`. Внутри она вызывает
    //  `run_huffman_recompression()`, которая переписывает
    //  `table_select` и `part2_3_length` в каждом
    //  `DecodedFrame`. Если тот же объект `ParsedStream`
    //  затем передаётся в `pack()` / `optimize(...)`, итог
    //  может отличаться от «чистого» прогона. Если нужно
    //  сохранить исходное представление — сделайте глубокую
    //  копию `ParsedStream` до вызова.
    //
    [[nodiscard]] std::expected<OptimizeStats, OptimizeError>
    analyze_parsed(ParsedStream& parsed,
                   usize         original_input_bytes) noexcept;

    // -------------------------------------------------------------------
    //  Callbacks
    // -------------------------------------------------------------------
    void set_progress_callback(ProgressCallback cb) noexcept {
        progress_cb_ = std::move(cb);
    }

    // -------------------------------------------------------------------
    //  Configuration accessors
    // -------------------------------------------------------------------
    [[nodiscard]] const OptimizerConfig& config() const noexcept {
        return cfg_;
    }

/// Diagnostics for the most recent ReservoirSolveFailed.
/// `valid == false` means no frame-level cause was identified
/// (policy-specific solver failure); `solver_error` still carries
/// the underlying ReservoirError in that case.
[[nodiscard]] const ReservoirFailureInfo&
last_reservoir_failure() const noexcept {
return last_reservoir_failure_;
}
/// Per-frame solver records from the most recent solve_reservoir_stream().
/// pack_all_frames() replays them when the sizes match; the byte-domain
/// greedy walk is the fallback. Exposed for external diagnostics.
[[nodiscard]] MP3PACKER_API_EXTENSION std::span<const FrameOutput>
last_solver_outputs() const noexcept {
return last_solver_outputs_;
}
    /// API extension (external use only): reconfigure between runs.
    void set_config(OptimizerConfig cfg) noexcept {
        cfg_ = normalize_config(std::move(cfg));
    }

private:
    // -------------------------------------------------------------------
    //  Internal helpers — defined in optimizer.cpp
    // -------------------------------------------------------------------

    /// Emit a progress update if the callback is set.
    [[nodiscard]] bool report_progress(const ProgressInfo& info) noexcept;

    /// Возвращает true, пока конвейер должен продолжать работу.
    /// Возвращает false, когда выставлен cfg_.cancel_flag.
    [[nodiscard]] bool should_continue() noexcept;
    /// Emit [reservoir] diagnostics to stderr when
    /// cfg_.parse.debug_parse is set. No-op otherwise.
    void report_reservoir_failure() noexcept;

    /// Run Huffman recompression on all frames.
    [[nodiscard]] std::expected<void, OptimizeError>
    run_huffman_recompression(ParsedStream&                     stream,
                              std::vector<RecompressionResult>& out_recompression,
                              OptimizeStats&                    stats) noexcept;

    /// Determine the output mode (CBR / VBR) and rewrite frame headers.
    [[nodiscard]] std::expected<void, OptimizeError>
    apply_output_mode(ParsedStream&             stream,
                      std::vector<FrameHeader>& out_headers,
                      std::vector<u16>&         out_mdb,
                      OptimizeStats&            stats) noexcept;

    /// Apply the `-b` / `-r` / `-R` bitrate control directives.
    [[nodiscard]] std::expected<void, OptimizeError>
    apply_bitrate_control(const ParsedStream&          stream,
                          std::vector<FrameHeader>&    headers,
                          std::vector<FrameDirective>& out_directives,
                          OptimizeStats&               stats) noexcept;

    /// Per-frame bitrate lowering.
    [[nodiscard]] std::expected<void, OptimizeError>
    shrink_frame_bitrates(ParsedStream& stream,
                          std::vector<FrameHeader>& headers,
                          OptimizeStats& stats) noexcept;
    /// Two-pass fill-reservoir transform. Raises `bitrate_idx` on
    /// earlier frames so their main_data_bytes() grows, creating
    /// surplus that the reservoir solver can lend to a later frame
    /// with a deficit. Without this, silent->complex transitions can
    /// trigger ReservoirError::ConstraintUnsatisfiable on the -R path.
    ///
    /// Only fires when `cfg_.enable_fill_reservoir == true` AND the
    /// placement policy is PushForward; otherwise it is a no-op.
    /// Modifies `headers` in place.
    [[nodiscard]] std::expected<void, OptimizeError>
    apply_fill_reservoir(ParsedStream&             stream,
                         std::vector<FrameHeader>& headers,
                         OptimizeStats&            stats) noexcept;

    /// Shared core pipeline: output_mode → bitrate_control →
    /// [fill_reservoir] → reservoir_solve. Used by
    /// optimize_with_tags_impl, optimize_streamed (per chunk), and
    /// pack(Prepared&&, ByteView).
    ///
    /// `prescan_analysis != nullptr` selects the analysis-aware
    /// CBR conversion (convert_with_analysis) so per-chunk targets
    /// match the whole-stream target instead of the chunk's own
    /// dominant bitrate. Pass nullptr for the standard dispatch.
    [[nodiscard]] std::expected<void, OptimizeError>
    run_pipeline_core(ParsedStream&                stream,
                      std::vector<FrameHeader>&    headers,
                      std::vector<u16>&            mdb,
                      const BitrateAnalysis*       prescan_analysis,
                      OptimizeStats&               stats) noexcept;

    /// Solve the bit reservoir over the whole stream.
    [[nodiscard]] std::expected<void, OptimizeError>
    solve_reservoir_stream(const ParsedStream&             stream,
                           std::span<const FrameHeader>    headers,
                           std::span<const FrameDirective> directives,
                           std::vector<u16>&               out_mdb,
                           OptimizeStats&                  stats) noexcept;

    /// Pack all frames into the output buffer.
    [[nodiscard]] std::expected<void, OptimizeError>
    pack_all_frames(const ParsedStream&             stream,
                    std::span<const FrameHeader>    headers,
                    std::span<const u16>            main_data_begins,
                    ByteVector&                     out,
                    std::vector<FrameOutput>&       out_records,
                    OptimizeStats&                  stats) noexcept;

    /// Write a fresh XING header into the first frame's main data.
    /// If `out_xing` is non-null, the written descriptor is
    /// copied there so the caller can surface it via
    /// `OptimizeResult::written_xing`.
    [[nodiscard]] std::expected<void, OptimizeError>
    write_xing_header(ParsedStream&                stream,
                      std::span<const FrameHeader> headers,
                      ByteVector&                  out,
                      OptimizeStats&               stats,
                      std::optional<XingHeaderFull>* out_xing = nullptr,
                      std::optional<usize>         explicit_insert_offset = std::nullopt,
bool                         slot_prereserved = false) noexcept;

    /// Stage 7 (shared): ID3v2 + reserved VBR slot + frames + XING/VBRI
    /// + trailing tags. ONE implementation for optimize_with_tags_impl()
    /// and pack(Prepared&&, ByteView). `original_input` may be empty
    /// (two-phase pack without the source buffer): no tags are copied.
    /// Fills output_bytes / output_frames / theoretical_min_bytes,
    /// finalises the derived stats and sets `out_inserted`.
    [[nodiscard]] std::expected<ByteVector, OptimizeError>
    assemble_output(ParsedStream&                  stream,
                    std::span<const FrameHeader>   headers,
                    ByteView                       frames_bytes,
                    ByteView                       original_input,
                    OptimizeStats&                 stats,
                    std::optional<XingHeaderFull>* out_xing,
                    bool&                          out_inserted) noexcept;
    
    /// Full one-shot pipeline with ID3 tag preservation.
    /// Called by `optimize(ByteView)`; has access to the original input
    /// buffer so it can copy tags verbatim.
    [[nodiscard]] std::expected<OptimizeResult, OptimizeError>
    optimize_with_tags_impl(ByteView input) noexcept;

    /// Re-parse the output and structurally compare it with
    /// `original`. Used when `cfg_.verify_round_trip` is set.
    [[nodiscard]] std::expected<void, OptimizeError>
    verify_round_trip(const ParsedStream& original,
                      ByteView            output) noexcept;

    // -------------------------------------------------------------------
    //  Config normalization
    // -------------------------------------------------------------------
    //  Clamp fields that would otherwise cause UB in the hot loop
    //  (e.g. `progress_interval == 0` → modulo-by-zero).
    //
    [[nodiscard]] static OptimizerConfig
    normalize_config(OptimizerConfig cfg) noexcept
    {
        if (cfg.progress_interval == 0) cfg.progress_interval = 1;

        // Chunked packing upper bound. 65536 frames
        // (~1.5 h @ 44.1 kHz) is large enough that no real
        // stream is affected, and small enough that the
        // per-chunk allocator pressure stays bounded.
        if (cfg.chunk_frames > 65536) cfg.chunk_frames = 65536;

        if (cfg.max_frames > 0 && cfg.parse.max_frames == 0) {
            cfg.parse.max_frames = cfg.max_frames;
        }
        return cfg;
    }

    // -------------------------------------------------------------------
    //  Data members
    // -------------------------------------------------------------------
    OptimizerConfig  cfg_;
    ProgressCallback progress_cb_;

    // Per-run state (reset at the start of each `optimize()` / `prepare()`).
    std::chrono::steady_clock::time_point start_time_{};

    // Per-frame records from the most recent solve_reservoir_stream()
// call. pack_all_frames() REPLAYS this plan when its length matches the
// frame count and no per-frame flush is requested; otherwise it falls
// back to the byte-domain greedy walk. Cleared at the start of every
// chunk so a stale plan of coincidentally equal length is never replayed.
    std::vector<FrameOutput> last_solver_outputs_;
    // Reset at the start of every run, alongside last_solver_outputs_.
    ReservoirFailureInfo last_reservoir_failure_{};

    // Set while optimize_streamed() re-runs itself with the XING decision
    // pinned to the realised output mode. Guarantees the retry happens at
    // most once (the pinned decision always agrees with the reserved slot).
    bool xing_decision_pinned_{false};
};

// ============================================================================
//  Convenience free functions
// ============================================================================

/// One-shot optimization: parse, recompress, re-solve reservoir, pack.
///
/// Public API (external use only): not called by the in-tree pipeline (which
/// constructs Mp3Optimizer directly to set a progress callback
/// and a cancellation flag). Exposed for callers that want the
/// simplest possible entry point.
[[nodiscard]] MP3PACKER_API_EXTENSION inline std::expected<OptimizeResult, OptimizeError>
optimize_mp3(ByteView input, OptimizerConfig cfg = {})
{
    Mp3Optimizer opt{std::move(cfg)};
    return opt.optimize(input);
}

/// Quick estimate of the achievable savings on `input` without writing
/// the output. Runs the pipeline in "dry-run" mode (no packing).
///
/// NOTE: only *parse* failures are collapsed into
/// OptimizeError::ParseFailed; errors from analyze_parsed() are
/// propagated unchanged. Callers that need the
/// actual ParseError (to distinguish "not an MP3" from
/// "MPEG-2.5" from "corrupt Huffman") should parse explicitly:
///
///     Mp3Parser parser{cfg.parse};
///     auto parsed = parser.parse(input);
///     if (!parsed) { /* real ParseError */ }
///     Mp3Optimizer opt{cfg};
///     auto stats = opt.analyze_parsed(*parsed, input.size());
///
/// That is exactly what the CLI's --estimate / --dry-run path
/// does internally (see cli/main.cpp::run_estimate).
[[nodiscard]] std::expected<OptimizeStats, OptimizeError>
estimate_savings(ByteView input, OptimizerConfig cfg = {});

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(std::is_trivially_copyable_v<ProgressInfo>);
static_assert(std::is_trivially_copyable_v<OptimizerConfig>);
static_assert(std::is_trivially_copyable_v<OptimizeStats>);
static_assert(std::is_trivially_copyable_v<OutputMode>);
static_assert(std::is_trivially_copyable_v<OptimizeError>);

static_assert(sizeof(ProgressInfo) <= 128,
    "ProgressInfo should fit in two cache lines for efficient "
    "callback delivery");

// ============================================================================
//  Shared helpers (detail::)
// ============================================================================
//
//  measure_frame() converts a DecodedFrame into the flat
//  FrameMeasurement view consumed by analyze_bitrate(),
//  BitrateController, VbrToCbrConverter, and CbrToVbrConverter.
//
MP3PACKER_WARN_CONVERSION_PUSH
namespace detail {
/// Byte-domain reservoir pool: caps the carry into the next frame
/// by its main_data_begin field width and its own audio size.
struct ByteReservoirPool {
    usize bytes{0};
    /// Cap the carry by the next frame's main_data_begin field width,
    /// its own audio size AND the configured soft reservoir limit, so
    /// packer and solver honour soft_reservoir_limit identically.
    [[nodiscard]] constexpr usize
    borrowable(u16 field_bytes, usize next_audio_bytes,
               usize soft_limit_bytes = kMaxMainDataBegin) const noexcept {
        usize r = bytes;
        if (r > static_cast<usize>(field_bytes)) r = field_bytes;
        if (r > next_audio_bytes) r = next_audio_bytes;
        if (r > soft_limit_bytes) r = soft_limit_bytes;
        return r;
    }
};
/// ONE derivation of the effective reservoir policy from OptimizerConfig.
/// Shared by solve_reservoir_stream(), shrink_frame_bitrates(),
/// apply_fill_reservoir() and analyze_parsed().
[[nodiscard]] inline ReservoirConfig
effective_reservoir_config(const OptimizerConfig& cfg) noexcept {
    ReservoirConfig rc = cfg.reservoir;
    if (cfg.bitrate_ctrl.adjust_reservoir_config) {
        const ReservoirConfig d =
            make_reservoir_config(cfg.bitrate_ctrl.placement);
        rc.maximize_carryover     = d.maximize_carryover;
        rc.prefer_immediate_flush = d.prefer_immediate_flush;
    }
    if (cfg.packer.streamable) rc.prefer_immediate_flush = true;
    if (cfg.reservoir.minimize_reservoir) rc.minimize_reservoir = true;
    return rc;
}

/// Effective soft reservoir ceiling in bits (0 = hard MPEG limit).
[[nodiscard]] inline u32
soft_limit_bits_of(const ReservoirConfig& rc) noexcept {
    return rc.soft_reservoir_limit.value != 0
        ? rc.soft_reservoir_limit.value : kMaxReservoirBits;
}

/// Locate the first frame that cannot be served from the reservoir.
///
/// Mirrors BitReservoirSolver::can_satisfy() accounting exactly
/// (canonical reservoir_step accounting: clamp + next-frame caps) so the
/// reported numbers match what the solver actually computed.
/// Shared by solve_reservoir_stream() and analyze_parsed() — one
/// implementation, no duplicated pool arithmetic.
[[nodiscard]] inline ReservoirFailureInfo
find_reservoir_failure(const ParsedStream&         stream,
                     std::span<const FrameInput> inputs,
                     bool                        from_precheck,
                     ReservoirError              solver_error,
                     const ReservoirConfig&      rc = {}) noexcept
{
ReservoirFailureInfo fi{};
fi.from_precheck   = from_precheck;
fi.solver_error    = solver_error;
fi.hard_limit_bits = kMaxReservoirBits;
const auto pf = detail::reservoir_preflight(
    inputs, soft_limit_bits_of(rc),
    rc.maximize_carryover, rc.prefer_immediate_flush,
    rc.minimize_reservoir);
if (pf.ok || inputs.empty()) return fi;
fi.valid         = true;
fi.frame_index   = pf.frame_index;
fi.need_bits     = pf.need_bits;
fi.slot_bits     = pf.slot_bits;
fi.pool_bits     = pf.pool_bits;
fi.borrow_bits   = pf.borrow_bits;
fi.deficit_bits  = pf.deficit_bits;
fi.hard_limit_bits = pf.hard_limit_bits;
if (pf.frame_index < stream.frames.size()) {
    fi.source_offset = stream.frames[pf.frame_index].source_offset;
}
return fi;
}

/// Finalise derived savings fields (single implementation).
inline void finalize_stats(OptimizeStats& s) noexcept {
    s.bytes_saved = static_cast<isize>(s.input_bytes)
                  - static_cast<isize>(s.output_bytes);
    s.compression_ratio = s.input_bytes > 0
        ? static_cast<f64>(s.output_bytes) / static_cast<f64>(s.input_bytes)
        : 1.0;
    s.percent_saved = s.input_bytes > 0
        ? 100.0 * static_cast<f64>(s.bytes_saved)
          / static_cast<f64>(s.input_bytes)
        : 0.0;
}

/// Single source of truth for the XING/Info emission decision.
/// Shared by optimize_with_tags_impl(), pack(Prepared&&, ByteView)
/// and write_xing_header() — do not open-code the mode comparison.
[[nodiscard]] inline bool
should_write_vbr_header(const OptimizeStats& s,
                        const OptimizerConfig& cfg) noexcept {
    return (s.is_vbr_family() && cfg.xing.write_for_vbr)
        || (s.is_cbr_output() && cfg.xing.write_for_cbr);
}

/// Effective XING writer config: derive the LAME VBR method from the
/// REALISED output mode instead of blindly trusting the cfg default.
/// Preserves the source method for layout-preserving VBR passes (an ABR
/// source must not be re-labelled as VBR by --optimize).
/// Shared by write_xing_header() and optimize_streamed().
[[nodiscard]] inline XingWriterConfig
effective_xing_config(const OptimizerConfig& cfg,
                      const OptimizeStats&   stats,
                      const LameTag*         source) noexcept {
    XingWriterConfig x = cfg.xing;
    if (stats.output_mode == BitrateMode::ABR) {
        x.vbr_method = LameVbrMethod::Abr;
    } else if (stats.output_mode == BitrateMode::CBR) {
        x.vbr_method = LameVbrMethod::Cbr;
    } else if (stats.output_mode == BitrateMode::VBR
               && source != nullptr
               && x.preserve_source_lame_tag
               && (cfg.output_mode == OutputMode::Preserve
                   || cfg.output_mode == OutputMode::RecompressOnly)
               && source->vbr_method != LameVbrMethod::Unknown) {
        x.vbr_method = source->vbr_method;
    }
    return x;
}
// ---------------------------------------------------------------------------
//  XING / VBRI metadata slot — ONE sizing implementation
// ---------------------------------------------------------------------------
//  Every XING/VBRI slot sizing path goes through here, so a non-default
//  reserve_strategy cannot make the writer overflow the reserved slot.
// ---------------------------------------------------------------------------

/// Bytes the metadata body will occupy inside the slot.
[[nodiscard]] inline usize
xing_slot_body_size(const OptimizerConfig& cfg) noexcept {
    if (cfg.vbr_header_type == VbrHeaderType::Vbri) {
        return kVbriMainDataOffset + kVbriHeaderMinSize + kXingTocSize * 2u;
    }
    return xing_reserve_size(cfg.xing);
}

/// Smallest bitrate index whose slot holds the metadata body.
/// Returns {0, FrameHeader{}} when no legal index fits.
[[nodiscard]] inline std::pair<usize, FrameHeader>
select_xing_slot(const OptimizerConfig& cfg, FrameHeader tmpl) noexcept {
    tmpl.padding  = false;
    tmpl.has_crc  = false;
    tmpl.original = true;
    const usize body = xing_slot_body_size(cfg);
    for (u8 idx = kBitrateIdxMin; idx <= kBitrateIdxMax; ++idx) {
        tmpl.bitrate_idx = mask_to<u8, 4>(idx);
        if (tmpl.main_data_bytes() >= body) return {tmpl.frame_bytes(), tmpl};
    }
    return {0, FrameHeader{}};
}

// ---------------------------------------------------------------------------
/// raise a frame's index until its slot fits its payload.
[[nodiscard]] inline bool
raise_bitrate_to_fit(const DecodedFrame& df, FrameHeader& h) noexcept {
    const u32 bits = total_main_data_bits(df, h);
    const usize need = (bits + 7u) / 8u;
    bool raised = false;
    while (h.main_data_bytes() < need && h.bitrate_idx < kBitrateIdxMax) {
        h.bitrate_idx = mask_to<u8, 4>(h.bitrate_idx + 1u);
        raised = true;
    }
    return raised;
}

//  FrameInput construction — ONE implementation for the frame domain
// ---------------------------------------------------------------------------
//  solve_reservoir_stream(), shrink_frame_bitrates(), the theoretical-min
//  block and the --estimate feasibility guard all built this by hand.
//  detail::build_reservoir_inputs() (vbr_cbr.hpp) stays separate: it works
//  from FrameMeasurement, not from a DecodedFrame.
// ---------------------------------------------------------------------------
[[nodiscard]] inline FrameInput
make_frame_input(const DecodedFrame& df, const FrameHeader& h,
usize flush_period, usize index, i16 hint = 0) noexcept {
// delegate to the single raw builder in bit_reservoir.hpp.
return detail::make_frame_input_raw(
    total_main_data_bits(df, h), h.main_data_bytes(),
    max_main_data_begin(h.version),
    (flush_period != 0 && ((index + 1) % flush_period) == 0),
    df.side_info.main_data_begin, hint);
}

/// O(1)-allocation theoretical minimum for a packed layout: sums the
/// post-recompression main-data bits and delegates to the shared
/// geometry-aware bound (single source of truth with analyze_parsed).
[[nodiscard]] inline usize
theoretical_min_for_stream(const ParsedStream& s,
                           std::span<const FrameHeader> hs) noexcept {
    std::uint64_t bits = 0;
    const usize n = std::min(s.frames.size(), hs.size());
    for (usize i = 0; i < n; ++i)
        bits += total_main_data_bits(s.frames[i], hs[i]);
    return static_cast<usize>(theoretical_minimum_bytes64_from_totals(
        bits, n, s.stats.version, s.stats.channel_mode));
}
[[nodiscard]] inline std::pair<usize, FrameHeader>
plan_xing_slot(const OptimizerConfig& cfg, const OptimizeStats& stats,
               std::span<const FrameHeader> headers) noexcept {
    if (!should_write_vbr_header(stats, cfg) || !cfg.regenerate_xing_header
        || cfg.vbr_header_type == VbrHeaderType::None || headers.empty()) {
        return {0, FrameHeader{}};
    }
    return select_xing_slot(cfg, headers[0]);
}
[[nodiscard]] inline FrameMeasurement
measure_frame(const DecodedFrame& df) noexcept
{
    FrameMeasurement m{};
    m.original_bitrate_idx     = df.header.bitrate_idx;
    m.original_frame_bytes     = static_cast<u16>(df.header.frame_bytes());
    m.original_main_data_begin = df.side_info.main_data_begin;
    m.has_crc                  = df.header.has_crc;
    m.original_padding         = df.header.padding;
    m.version                  = df.header.version;
    m.channel_mode             = df.header.mode;
    m.mode_ext                 = df.header.mode_ext;
    m.emphasis                 = df.header.emphasis;
    m.copyright                = df.header.copyright;
    m.original                 = df.header.original;
    m.is_private               = df.header.is_private;
    m.sample_rate_hz           = df.header.sample_rate_hz();

    const u32 total_bits = total_main_data_bits(df);
    m.payload_bytes  = static_cast<u16>((total_bits + 7u) >> 3u);
    m.main_data_bits = total_bits;
    return m;
}

} // namespace detail
MP3PACKER_WARN_CONVERSION_POP


} // namespace mp3packer::core

#endif // MP3PACKER_CORE_OPTIMIZER_HPP