// Flake++ — encode.hpp
// Кодирование WAV → FLAC.
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "core.hpp"
#include "lpc.hpp"
#include "partition.hpp"
#include "lossy.hpp"
#include "flakepp/abr.hpp"
#include "flakepp/metadata.hpp"
#include "flakepp/io/source.hpp"
#include <filesystem>
#include <fstream>
#include <iosfwd>
#include <functional>
#include <span>
#include <vector>

namespace flakepp::encode {

// ---------- Параметры кодирования ----------
struct EncoderConfig {
    // --- Container ---
    enum class Container { Native, Ogg };
    Container container = Container::Native;

    // --- Stereo mode ---
    enum class StereoMode { Auto, Independent, LeftSide, RightSide, MidSide };
    StereoMode stereo_mode = StereoMode::Auto;

    // Пользовательские метаданные (Vorbis Comment, Picture, CueSheet).
    // Если задано — encode_buffer допишет эти блоки после STREAMINFO.
    std::optional<metadata::MetadataChain> metadata;

    int compression_level = 5;   // 0..12

    // Legacy named profiles. Superseded by
    // flakepp::presets::apply_lossless(), which offers a wider
    // ladder (ultrafast .. paranoid) plus named lossy presets.
    // The CLI (--profile) uses presets; this enum + method stay
    // for source compatibility with external code that still
    // calls apply_profile() directly.
    enum class Profile { None, Fast, Normal, High, VeryHigh, Best };
    Profile profile = Profile::None;

    // apply_profile() delegates to presets::apply_lossless(); both
// entry points produce the same effective config for the same
// named profile.
    void apply_profile(Profile p);

    // --- Lossy pre-processing (lossyWAV-style, opt-in) ---
    // Default false => codec stays bit-exact lossless.
    bool lossy = false;
    int  lossy_quality = 5;      // 0..10

    enum class LossyMode { Auto, Fixed, White };
    LossyMode lossy_mode = LossyMode::Auto;
    int  lossy_bits = 2;         // for LossyMode::Fixed
    bool lossy_noise_shaping = true;
    int block_size        = 4096;
    bool variable_block   = false; // экспериментальный VBS
    bool verify           = false; // проверка после кодирования
    bool loose_stereo = false;
    // IEEE 1857.2-inspired PARCOR quantization for LPC coefficients.
    // Off by default; enable via --parcor to try a different
    // rounding strategy that can improve compression on harmonic
    // content. No effect on bitstream compatibility.
    bool use_parcor_quant = false;
    // Bonk-inspired tap-weighted LPC coefficient
    // quantization (sqrt(i+1) step). Off by default.
    bool use_tap_quant = false;

    // Progress callback: (bytes_done, samples_done, samples_total).
    // Called from encode_buffer() after each block is planned.
    std::function<void(u64, u64, u64)> progress;
    int  threads          = 0;     // 0 → авто

    // Adaptive effort control (see flakepp/abr.hpp). When enabled,
    // the encoder measures throughput after a short calibration
    // window and adjusts LPC order / candidates to hit a time
    // budget. Output remains bit-exact; only search depth changes.
    bool adaptive_effort = false;
    abr::Config abr{};

    // When true and both stereo channels are LPC-coded, both
    // channels share one partition order (chosen to minimize the
    // combined cost). Reduces decoder-side partition setup.
    // NOTE: this can only increase or equal file size, never
    // decrease it; enable only when decoder simplicity matters.
    bool joint_stereo_partitions = false;

    // Convenience accessors mirroring libFLAC 1.5.0's
    // FLAC__stream_encoder_{set,get}_num_threads().
    // set_num_threads(0) requests the auto-detected default.
    void set_num_threads(unsigned n) noexcept {
        threads = static_cast<int>(n);
    }
    [[nodiscard]] unsigned get_num_threads() const noexcept {
        return threads > 0 ? static_cast<unsigned>(threads)
                           : flakepp::global_threads();
    }
    bool write_padding    = true;
    std::size_t padding_size = 8192;

    // Maximum allowed residual bits per sample. 0 = no limit.
    // When > 0, LPC candidates whose estimated bits exceed
    // max_residual_bits * block_size are rejected by find_best_lpc,
    // forcing verbatim/constant subframes.
    int  max_residual_bits = 0;

    // automatic SEEKTABLE emission.
    bool write_seektable = true;
    int  seektable_points = 32;   // 0 disables emission

    // Lossy A-weighting (opt-in). Mirrors lossy::Config's
    // use_a_weighting / a_weight_strength.
    bool   lossy_a_weighting = false;
    double lossy_a_weight_strength = 0.5;

    // LHDC V5-inspired SNS spectral weighting for lossy
    // preprocessing (opt-in). See lossy::Config for the algorithm.
    bool   lossy_spectral_weighting = false;
    double lossy_spectral_strength = 0.5;
    bool   lossy_exhaustive_k = false;

    // dcaenc-inspired SMR safety cap for the lossy path (opt-in).
    bool   lossy_psychoacoustic = false;
    // EnCodec-inspired multi-scale psychoacoustic cap. Only
    // takes effect with lossy_psychoacoustic=true.
    bool   lossy_psychoacoustic_multiscale = false;
    // LayaCodec-inspired 3-band LSB allocation (opt-in).
    bool   lossy_banded_lsb = false;
// Haar (S-transform) band split for --banded-lsb. Opt-in, lossy only.
bool   lossy_haar_bands = false;
    // libhca-inspired MDCT-based PSD for the psychoacoustic
    // cap. Only takes effect with lossy_psychoacoustic=true.
    bool   lossy_mdct_psycho = false;
    // libhca-inspired MDCT-based VAD features (opt-in; only
    // takes effect with lossy_vad_gate=true).
    bool   lossy_mdct_vad = false;
    // libldac-inspired gradient LSB (opt-in). Reduces k on
    // high-frequency-rich content using LPC spectral tilt. See
    // lossy::Config::use_gradient_lsb.
    bool   lossy_gradient_lsb = false;
    // IEEE 1857.2-inspired PARCOR noise floor (on by default,
    // matching lossy::Config). Estimates safe LSB zeroing depth
    // from reflection coefficients.
    bool   lossy_parcor_noise_floor = true;
    // Bonk-inspired fast energy heuristic for lossy
    // quantization (~10x cheaper than psychoacoustic
    // SMR cap). Off by default.
    bool   lossy_fast_energy = false;
    // X-Codec-inspired VAD gate (opt-in). See lossy::Config.
    bool   lossy_vad_gate = false;

    // Target compression ratio for lossy mode (output/input).
    // If > 0, overrides lossy_quality via a heuristic.
    double lossy_target_ratio = 0.0;

    // Streaming: base for frame numbers written in headers.
    // For non-streaming, 0 (frames numbered 0..N-1). For
    // streaming, each per-block mini-FLAC receives its global
    // index (or sample offset for variable_block).
    u64 frame_number_offset = 0;

    // WavPack-inspired hybrid correction sidecar.
    // Empty = disabled. Requires cfg.lossy == true.
    std::filesystem::path hybrid_correction_path;

    // Per-block lossless fallback target for the hybrid sidecar
    // (LC3plus-inspired). 0 = disabled. Requires lossy + correction.
    std::size_t hybrid_target_block_bytes = 0;

    // Cap on the number of blocks planned per parallel window.
    // Smaller values reduce peak working memory during planning;
    // 0 = plan all blocks in one window.
    // NOTE: this limits the number of concurrently planned blocks,
    // not the total size of the output frame buffer, which stays
    // O(block_count).
    std::size_t planning_queue_size = 0;
    
    // Persistent lossy noise-shaping state carried across encode_buffer()
    // calls (StreamingEncoder). One entry per channel; empty = fresh state.
    // Lossless path ignores it. Lets the streaming encoder keep the
    // [2,-1] error-feedback envelope continuous across block boundaries.
    std::vector<::flakepp::lossy::ShapingState>* external_shaping_state = nullptr;
// Zhao-2007 A2: two-stage DP (0 = off, K = full LPC on best K).
int  dp_prefilter = 0;
// Zhao-2007 A4: cheap pre-filter for the VBS merge search.
bool vbs_cheap_prefilter = false;

    lpc::SearchConfig lpc{};
    partition::PartitionConfig partition{};
};

// ---------- Результат ----------
struct EncodeStats {
    u64 input_samples = 0;
    u64 output_bytes = 0;
    u64 correction_bytes = 0;
    double compression_ratio = 0.0;
    double elapsed_seconds = 0.0;
    std::string md5;
};

// ---------- Входные данные ----------
struct AudioBuffer {
    std::vector<i32> samples;      // чередование каналов
    int channels = 2;
    int bits_per_sample = 16;
    int sample_rate = 44100;
    u64 total_frames = 0;

    // Original WAV non-PCM bytes: leading (before data)
    // and trailing (after data). Populated by read_wav();
    // written to an APPLICATION block, restored on decode.
    std::vector<u8> wave_head;
    std::vector<u8> wave_tail;

    // WAVEFORMATEXTENSIBLE channel mask. 0 means "unspecified"
    // (mono/stereo legacy layout). Intermediate decoders that
    // know the speaker layout set this field; encoder-side
    // callers may ignore it.
    u32 channel_mask = 0;
};

// Planar audio buffer: one std::vector<i32> per channel. Some
// container demuxers (WavPack multichannel, ALAC CPE, TTA stereo,
// DSD multichannel) naturally produce per-channel data and would
// otherwise interleave into AudioBuffer.samples only to be
// re-interleaved at the encode boundary. Keeping the data planar
// until that boundary eliminates one full pass over the audio.
//
// Symphonia parallel: AudioBufferRef { Interleaved, Planar }
// with an explicit make_interleaved() at the consumer.
struct PlanarAudioBuffer {
    std::vector<std::vector<i32>> planes;   // one per channel
    int bits_per_sample = 16;
    int sample_rate     = 44100;
    u64 total_frames    = 0;                // min(plane.size())
    u32 channel_mask    = 0;

    [[nodiscard]] int channels() const noexcept {
        return static_cast<int>(planes.size());
    }
    [[nodiscard]] bool empty() const noexcept {
        return planes.empty();
    }
};

// Interleave `p` into an AudioBuffer. total_frames = min plane
// length; shorter planes are effectively clipped (matches
// multichannel::assemble() semantics). One pass; planes are
// released as they are consumed.
[[nodiscard]] AudioBuffer planar_to_interleaved(PlanarAudioBuffer&& p);

// ---------- WAV ----------
AudioBuffer read_wav(const std::filesystem::path& path);

// span-based WAV reader for streaming I/O.
// Parses WAV from an in-memory buffer without touching the
// filesystem. The path-based overload delegates to this one.
AudioBuffer read_wav(std::span<const u8> data);

// ---------- PCM auto-detect ----------
// Detect WAV (RIFF/RF64/BW64) vs AIFF/AIFC from magic bytes.
AudioBuffer read_pcm(const std::filesystem::path& path);
AudioBuffer read_pcm(std::span<const u8> data);

// the source into memory first (peak memory O(file size));
// use pcm::open(Source&) for chunked streaming.
AudioBuffer read_pcm(flakepp::io::Source& src);

// -----------------------------------------------------------------
// Header-only PCM probe (audiojs/decode pattern).
//
// Reads only the container header. For WAV/AIFF/CAF this avoids
// touching the sample data at all; intermediate (ALAC/WavPack/APE)
// formats currently fall back to a full decode because their
// probe() path is not yet implemented.
//
// Use this in --dry-run and info paths instead of read_pcm();
// read_pcm() decodes every sample and is O(file size).
// -----------------------------------------------------------------
struct PcmProbeInfo {
    enum class Container { Wav, Aiff, Caf, Au, Wave64, Intermediate };
    Container container = Container::Wav;
    int  channels        = 0;
    int  bits_per_sample = 0;
    int  sample_rate     = 0;
    u64  total_frames    = 0;
    bool is_intermediate = false;
    // Cast of flakepp::intermediate::Format; kept as int so the
    // public header does not pull in the intermediate headers.
    int  intermediate_format = 0;
};

[[nodiscard]] PcmProbeInfo probe_pcm(
    const std::filesystem::path& path);
[[nodiscard]] PcmProbeInfo probe_pcm(std::span<const u8> data);
[[nodiscard]] PcmProbeInfo probe_pcm(flakepp::io::Source& src);

// Hint overloads. `hint` is normally the file extension
// (with or without the leading dot). Used only when magic
// detection is inconclusive — see intermediate::detect().
[[nodiscard]] PcmProbeInfo probe_pcm(
    std::span<const u8> data, std::string_view hint);

// read_pcm hint overloads. Same semantics as probe_pcm.
[[nodiscard]] AudioBuffer read_pcm(
    std::span<const u8> data, std::string_view hint);
[[nodiscard]] AudioBuffer read_pcm(
    const std::filesystem::path& path, std::string_view hint);

// ---------- Кодирование ----------
// Основная точка входа: читает WAV, пишет FLAC.
EncodeStats encode_file(const std::filesystem::path& input,
                        const std::filesystem::path& output,
                        const EncoderConfig& cfg);

// Кодирование из уже загруженного буфера в память.
std::vector<u8> encode_buffer(const AudioBuffer& audio,
                              const EncoderConfig& cfg);

// Encode an already-decoded buffer straight to a file (atomic write,
// optional verification, stats). encode_file() is a thin wrapper over
// this; callers that already hold the PCM (e.g. after ReplayGain
// analysis) avoid a second full decode of the input.
EncodeStats encode_buffer_to_file(const AudioBuffer& audio,
const std::filesystem::path& output,
const EncoderConfig& cfg);

// Streaming entry point: encodes to any std::ostream.
// The implementation currently buffers the whole FLAC in memory
// before writing (encode_buffer() is not incremental yet), so the
// streaming benefit today is limited to callers that want an
// std::ostream sink rather than a file. Real incremental encoding
// is planned for a future release.
void encode_stream(const AudioBuffer& audio,
                   const EncoderConfig& cfg,
                   std::ostream& out);

// Streaming encode alias. encode_buffer() computes
// min/max frame size, total_samples and the audio MD5 in a single
// pass, so no seek-back is needed and the stream is written
// sequentially. Not called by the codec; retained for API
// symmetry and for future incremental encoders that emit
// placeholder STREAMINFO fields and patch them in place.
// FUTURE-API: seekable-stream entry; not called by the CLI today.
void encode_stream_seekable(const AudioBuffer& audio,
                            const EncoderConfig& cfg,
                            std::ostream& out);


// ---------------------------------------------------------------------------
// Streaming encoder (opt-in)
// ---------------------------------------------------------------------------
//
// Processes blocks incrementally and writes each finished FLAC frame to
// the sink as soon as it is available. Peak memory is O(block_size *
// channels * 4 bytes) instead of O(total_samples * channels * 4 bytes).
//
// Usage:
//   std::ofstream out("out.flac", std::ios::binary);
//   StreamingEncoder enc(out, cfg);
//   enc.begin(2, 16, 44100);
//   while (read_chunk(chunk)) enc.push(chunk);
//   enc.finish();
//
// Limitations vs encode_buffer():
//   * Fixed block size only (cfg.variable_block is ignored).
//   * No SEEKTABLE.
//   * MD5 / total_samples / min-max frame size are patched into
//     STREAMINFO at finish() only if the ostream is seekable;
//     otherwise these fields remain 0 ("unknown", RFC 9639 §8.2).
//   * Lossy shaping state IS carried across blocks: the Impl owns a
//     per-channel state vector threaded through
//     EncoderConfig::external_shaping_state.
class StreamingEncoder {
public:
    StreamingEncoder(std::ostream& out, const EncoderConfig& cfg);
    ~StreamingEncoder();

    StreamingEncoder(const StreamingEncoder&) = delete;
    StreamingEncoder& operator=(const StreamingEncoder&) = delete;

    void begin(int channels, int bits_per_sample, int sample_rate);
    // LPAC-inspired overload: caller supplies the expected
    // frame count so progress() can be computed. 0 = unknown.
    void begin(int channels, int bits_per_sample, int sample_rate,
               u64 total_frames_expected);
    // AudioDec-inspired low-latency hint. Must be called before
    // begin(). Caps the effective per-frame size at `frames`,
    // so each FLAC frame is emitted sooner at the cost of
    // slightly worse per-frame compression. 0 = no cap (use
    // cfg.block_size). Values < 16 are clamped to 16
    // (RFC 9639 minimum).
    void set_target_latency_frames(int frames);
    void push(std::span<const i32> interleaved);
    void push(const AudioBuffer& audio);
    void finish();
    // Encode any buffered samples as one shorter block without
    // finalising the stream; subsequent pushes create new blocks.
    // the internal buffer periodically (backpressure, file flush).
    void flush_partial();
    // True when the internal sample buffer is empty. Combine with
    // push() in a bounded producer/consumer loop.
    [[nodiscard]] bool drained() const;

    [[nodiscard]] std::size_t bytes_written() const;
    [[nodiscard]] std::string md5_hex() const;
    // Legacy alias: returns SAMPLES written (kept for API stability).
    [[nodiscard]] std::size_t frames_written() const noexcept;
    [[nodiscard]] u64 samples_written() const noexcept;
    [[nodiscard]] std::size_t frames_emitted() const noexcept;
    [[nodiscard]] u64 total_frames() const noexcept;   // 0 = unknown
    [[nodiscard]] double progress() const noexcept;    // 0..1, or -1

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Convenience wrapper around StreamingEncoder for a full AudioBuffer.
EncodeStats encode_streaming(std::ostream& out, const AudioBuffer& audio,
                              const EncoderConfig& cfg);

// Encode a WAV file to FLAC using the streaming encoder.
EncodeStats encode_file_streaming(const std::filesystem::path& input,
                                  const std::filesystem::path& output,
                                  const EncoderConfig& cfg);

// ---------- Верификация ----------
bool verify_flac(const std::filesystem::path& path);

} // namespace flakepp::encode