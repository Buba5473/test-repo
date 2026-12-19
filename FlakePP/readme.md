# Flake++

Fast FLAC encoder / recompressor in C++23, with LPC analysis,
dynamic-programming block partitioning, runtime SIMD dispatch and a strict
RFC 9639 bitstream contract.

**Status: 0.1.0.** The FLAC core is conformance-tested against an independent
reference decoder and against the `flac` CLI. Some native *input* decoders are
experimental — see [Input formats](#input-formats).

---

## Table of contents

- [Highlights](#highlights)
- [Build](#build)
- [Usage](#usage)
- [Compression](#compression)
- [Lossy mode (opt-in)](#lossy-mode-opt-in)
- [Input formats](#input-formats)
- [Metadata](#metadata)
- [ReplayGain](#replaygain)
- [Architecture](#architecture)
- [SIMD](#simd)
- [Testing](#testing)
- [Known limitations](#known-limitations)
- [Repository layout](#repository-layout)
- [Contributing](#contributing)
- [License](#license)

---

## Highlights

- **Bit-exact at every effort level.** `-e 0..12` changes only search depth,
  never the decoded audio.
- **Deterministic output.** Encoder decisions use `detmath`
  (platform-independent transcendentals) and a fixed autocorrelation summation
  order, so the same input yields byte-identical FLAC across machines, thread
  counts and SIMD levels.
- **Native input decoders.** ALAC, WavPack, Monkey's Audio, WMA Lossless, TTA,
  DSD, Shorten, TAK, Bonk — no external codec libraries.
- **Containers.** WAV/RF64/BW64, AIFF/AIFC, CAF, AU, Wave64 in; native FLAC and
  Ogg-FLAC out; WAV/AIFF/CAF on decode.
- **Library tooling.** CUE splitting, recursive recompression, metadata editing,
  ReplayGain 2.0, SEEKTABLE remapping, auCDtect integration.
- **Safety.** Atomic writes, undo journal, directory locks, disk-space
  pre-checks, cooperative SIGINT cancellation.

---

## Build

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DFLAKEPP_BUILD_TESTS=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Requirements:

| Component | Minimum |
|---|---|
| CMake | 3.25 |
| GCC | 13 |
| Clang | 17 |
| MSVC | 19.35 (VS 2022 17.5) |

Optional dependencies: `mimalloc` (auto-detected; faster batch encodes),
`uchardet` (CUE charset detection), `flac` and `ffmpeg` (external cross-check
tests — those tests skip cleanly when the tools are absent).

### Build options

| Option | Default | Effect |
|---|---|---|
| `FLAKEPP_BUILD_TESTS` | `ON` | unit + integration tests |
| `FLAKEPP_BUILD_BENCHMARKS` | `OFF` | `flakepp_bench` microbenchmarks |
| `FLAKEPP_BUILD_TOOLS` | `ON` | `flakepp_cpudump`, `flakepp_flacdiff` |
| `FLAKEPP_BUILD_FUZZERS` | `OFF` | libFuzzer targets (Clang only) |
| `FLAKEPP_BUILD_SHARED` | `OFF` | shared instead of static library |
| `FLAKEPP_WERROR` | `OFF` | warnings as errors (CI default) |
| `FLAKEPP_NATIVE` | `OFF` | `-march=native` (non-portable binaries) |
| `FLAKEPP_ENABLE_AVX512` | `ON` | compile the AVX-512 codepath |
| `FLAKEPP_USE_MIMALLOC` | `ON` | link mimalloc when found |
| `FLAKEPP_FETCH_MIMALLOC` | `OFF` | fetch mimalloc if not installed |
| `FLAKEPP_EMSCRIPTEN` | `OFF` | WASM build (scalar path only) |
| `FLAKEPP_INTERMEDIATE_*` | `ON` | per-format input decoders (below) |
| `FLAKEPP_ENABLE_EXTREME_BLOCKSIZE` | `OFF` | Zhao-2007 interval-DP breakpoint search (hours per minute of audio) |

`FLAKEPP_INTERMEDIATE_ALAC`, `_WAVPACK`, `_MONKEY`, `_WMA`, `_TTA`, `_DSD` can
each be turned `OFF` to drop that decoder from the build. Shorten, TAK and
Bonk are always compiled.

### Helper scripts

```sh
./scripts/build.sh                 # Release into ./build
./scripts/build.sh debug           # Debug
./scripts/build.sh release native  # Release + -march=native
./scripts/build.sh asan            # ASan + UBSan
./scripts/build.sh no-avx512 werror
./scripts/run_tests.sh             # build if needed, then ctest
./scripts/run_tests.sh valgrind    # memcheck
./scripts/syntax_check.sh -H       # fast per-TU syntax pass, writes a log
```

---

## Usage

```sh
flakepp encode  in.wav  out.flac -e 8 --verify
flakepp encode  in.wav  out.oga  --ogg --picture cover.jpg
flakepp encode  ./music --recursive -o ./flac -j 8
flakepp encode  in.wav  out.flac --stream            # O(block) memory
flakepp decode  in.flac out.wav
flakepp decode  in.flac out.wav --decode-range 44100:88200
flakepp decode  in.flac out.wav --max-decode-mem 67108864   # cap decoder allocation
flakepp decode  in.flac out.aiff --format aiff
flakepp recompress in.flac out.flac -e 12
flakepp recompress ./music --recursive --in-place -j 8
flakepp split   image.flac --cue image.cue -o tracks/
flakepp library ./music --verify --replaygain album -j 8
flakepp info    in.flac --info-properties
flakepp info    in.flac --info-incremental
flakepp info    in.ape  --ape-tags --ape-verify
flakepp verify  in.flac --details
flakepp meta    in.flac --action show
flakepp meta    in.flac --action set --tag TITLE="New title"
flakepp ogg     in.flac --action wrap   -o out.oga
flakepp ogg     in.oga  --action unwrap -o out.flac
flakepp cue     image.cue --action validate
flakepp apply-correction lossy.flac --with-correction fix.fcor -o restored.wav
flakepp simd            # dispatch levels + supported input formats
flakepp cpu             # detected CPU features
flakepp self-test       # built-in regression suite
```

Every command supports `--dry-run`, `--quiet`, `--force` and `--config FILE`;
`info`, `split` and `library` also support `--json`.

### Help and presets

Help is bilingual (English / Russian) and is the authoritative reference for
the flag surface:

```sh
flakepp --help                 # overview
flakepp --help=encode          # per-command
flakepp --help=--abr           # per-argument
flakepp --help=preset:best     # per-preset, full effective config
flakepp --help-list            # index of every topic
flakepp --lang=ru --help=encode
flakepp --list-presets --verbose
flakepp --dump-config -e 10 --windows
```

Lossless presets, fastest to slowest: `ultrafast`, `superfast`, `fast`,
`quick`, `normal`, `high`, `veryhigh`, `best`, `insane`, `paranoid`.

Lossy presets, aggressive to near-transparent: `voice`, `speech`,
`music-low`, `music`, `music-high`, `transparent`, `near-lossless`.

---

## Compression

Effort `-e 0..12` controls LPC order, candidate count and partition search
depth. **Output is bit-exact at every level.**

| Flag | Purpose |
|---|---|
| `--windows`, `--lpc-window none\|tukey50\|hann\|sin\|all` | apodization windows for LPC autocorrelation |
| `--lpc-order`, `--min-lpc-order`, `--lpc-candidates`, `--lpc-precision` | manual LPC bounds (QLP precision 5..15) |
| `--parcor`, `--tap-quant`, `--stochastic-lpc` | alternative coefficient quantization |
| `--dds`, `--dds-iterations`, `--dds-seed`, `--ridge` | DDS search and Levinson-Durbin regularization |
| `--variable-block`, `--vbs-strategy`, `--vbs-merge`, `--vbs-tweak` | variable block size (`dp`, `greedy`, `peakset`, `gasc`, `gset`, `chunk`, `extreme`) |
| `--multiscale`, `--lookahead` | change-point splitting and lookahead |
| `--joint-partitions` | one partition order for both stereo channels (decoder-friendly; never smaller) |
| `--rice-estimator fast\|histogram\|adaptive\|skewed\|recursive\|variance` | Rice parameter search trade-off |
| `--abr`, `--abr-target S` | adaptive effort to hit a time budget (bit-exact) |
| `--stereo`, `--loose-stereo` | forced stereo mode / cheap covariance prefilter |
| `--block-size N\|auto`, `--padding-size`, `--no-seektable` | container tuning |
| `--max-residual-bits N` | reject candidates whose residual exceeds the cap |
| `--model-changepoints` | Zhao-2007 Method-1 change-point detector: one LPC model on block A, error on B (implies `--multiscale`) |
| `--dp-prefilter K` | two-stage DP: cheap variance ranking, full LPC on the best K candidates (0 = off) |
| `--vbs-cheap-prefilter` | gate the VBS merge search behind the cheap frame-size estimate |
| `--extreme-blocksize` | globally-optimal breakpoint search (interval DP); requires `-DFLAKEPP_ENABLE_EXTREME_BLOCKSIZE=ON` |

`--block-size auto` derives ~30 ms from the sample rate, clamped to 256..8192.

---

## Lossy mode (opt-in)

The default path is bit-exact lossless. Lossy is enabled explicitly:

```sh
flakepp encode in.wav out.flac --lossy 5
flakepp encode in.wav out.flac --lossy-profile transparent
flakepp encode in.wav out.flac --lossy --lossy-mode fixed --lossy-bits 3
```

Optional perceptual models: `--psychoacoustic`, `--multiscale-psycho`,
`--mdct-psycho`, `--mdct-vad`, `--vad-gate`, `--banded-lsb`, `--a-weighting`,
`--spectral-weighting`, `--use-gradient-lsb`, `--lossy-exhaustive-k`,
`--lossy-fast`, `--lossy-target-ratio`, `--no-noise-shaping`,
`--no-parcor-noise-floor`, `--haar-bands` (S-transform band split for LSB allocation).

### Hybrid correction

```sh
flakepp encode in.wav lossy.flac --lossy 6 --with-correction fix.fcor
flakepp apply-correction lossy.flac --with-correction fix.fcor -o restored.wav
```

`--with-correction` writes a WavPack-style lossless sidecar (Rice-coded
deltas). `--hybrid-target-bytes N` keeps an individual block lossless when its
sidecar would exceed `N` bytes. `encode --verify` checks that
lossy + correction reproduces the original exactly.

> Lossy output is **not** bit-exact by definition and is not guaranteed to be
> byte-identical across platforms.

---

## Input formats

| Format | State |
|---|---|
| WAV / RF64 / BW64, AIFF / AIFC, CAF, AU, Wave64 | supported |
| native FLAC, Ogg-FLAC (incl. chained) | supported |
| ALAC (MP4/M4A), WavPack | supported, ffmpeg cross-checked |
| DSD (DSF / DFF) | 1-bit → PCM decimation (filtered projection, not a bit-exact PCM copy) |
| Monkey's Audio (APE), TTA, TAK, WMA Lossless, Shorten, Bonk | **experimental** |

Experimental decoders may diverge from the reference on real files.
`flakepp simd` marks them `(experimental)` and `encode` prints a one-time
warning. Verify before relying on them:

```sh
./tools/verify_intermediate.sh /path/to/reference/files
```

The harness decodes each file twice (ffmpeg vs. Flake++) and reports the first
mismatching sample index. A decoder may drop its experimental marker only
after zero mismatches across a representative corpus.

Output containers: native FLAC and Ogg-FLAC (`--ogg`). Ogg packets may span
multiple pages (RFC 3533), so large cover art and large frames are supported.
Decoding writes WAV, AIFF or CAF (`--format`).

---

## Metadata

Vorbis Comments, `PICTURE` (cover art), `CUESHEET`, `SEEKTABLE`, `PADDING` and
`APPLICATION` blocks are read and written. ID3v2 prefixes are skipped on
input; APEv2 tags are parsed for APE inputs (`info --ape-tags`).

```sh
flakepp encode in.wav out.flac --tag ARTIST="..." --tag TITLE="..." \
                               --picture cover.jpg --cuesheet image.cue
flakepp meta in.flac --action set --tag TITLE="New title"
flakepp meta in.flac --action remove --tag COMMENT
flakepp meta in.flac --action padding --padding-size 8192
flakepp meta in.flac --action copy -o other.flac
```

Original non-PCM WAV chunks are preserved across encode/decode in an
`APPLICATION` block and restored by `decode --preserve-wave` (default on).
Multichannel layouts are carried through the standard
`WAVEFORMATEXTENSIBLE_CHANNEL_MASK` Vorbis Comment.

---

## ReplayGain

`--replaygain track|album` computes ReplayGain 2.0 tags with an
ITU-R BS.1770-4 analysis:

- K-weighting (shelving + RLB high-pass), rescaled to the actual sample rate;
- 400 ms gating blocks advanced by 100 ms (75 % overlap), absolute gate at
  −70 LUFS and relative gate 10 dB below the ungated mean;
- true peak measured on a 4× oversampled signal, not on the sample grid;
- album gain integrated from gated energy across tracks, not averaged in dB.

All transcendentals go through `detmath`, so the rendered tags are identical
across platforms.

---

## Architecture

```
cli → encode / decode / recompress / split / library
      ├── lpc           autocorrelation → Levinson-Durbin → candidates / DDS
      ├── partition     DP / greedy / peakset / gasc / gset / chunk + VBS merge
      ├── lossy         bit reduction, MDCT (FFT), psychoacoustics, VAD, hybrid
      ├── intermediate  detect → registry → demuxer / packet decoder
      ├── metadata      FLAC blocks, ID3v2, APEv2, SEEKTABLE, WAV chunk preserve
      └── core          bitstream, CRC/MD5, detmath, entropy, SIMD, threads, IO
```

Notable design points:

- **One frame parser.** `frame::find_frame_end()` fully parses the header and
  subframes, checks the header CRC-8 and the frame CRC-16; the encoder,
  recompressor, verifier and streaming decoder all share it, so they cannot
  disagree about boundaries.
- **Coding-efficiency diagnostics.** `flakepp_flacdiff` reports the empirical
  entropy floor of the first-order residual, the coded bits/sample, and the
  code efficiency / redundancy (Zhao-2007 §2.1) per file.
- **Demuxer / PacketDecoder split.** Streaming formats yield one packet per
  coded unit; eager formats fall back to a single-shot adapter.
- **Planar buffers** are kept until the encode boundary, so multichannel
  decoders do not interleave and re-interleave.
- **Residual safety.** Fixed and LPC candidates whose residual would overflow
  the 32-bit field fall back to verbatim, so no frame is emitted that a
  conforming decoder cannot reconstruct.
- **Escape partitions.** The residual planner sweeps every legal partition
  order and picks Rice-or-escape per partition (RFC 9639 §9.2.7): all-zero
  partitions cost 9 bits, and heavy-tailed partitions use raw bits instead of
  long unary prefixes. All three decoders already parse escape codes.
- **MDCT via FFT.** The lossy analyser folds a 512-sample Hann-windowed MDCT
  into a 256-point DCT-IV evaluated with a 512-point FFT; an equivalence test
  locks it against the direct O(N²) definition.

---

## SIMD

Runtime dispatch across `scalar`, `sse41`, `avx2`, `avx512` (x86) and `neon`
(AArch64). Force a level with `--simd=<level>`; unsupported levels fall back
to scalar with a warning.

`compute_residual` and autocorrelation are lag-vectorized on SIMD levels;
autocorrelation preserves the per-lag summation order, so results are
bit-identical to the scalar reference. Material whose 32-bit accumulation
would overflow uses 64-bit widening kernels instead of falling back to scalar.

---

## Testing

Around 40 test binaries, all plain C++ (no gtest/Catch2 dependency):

- **Conformance matrix** — bit depth × block size × signal shape × encoder
  config, checked against RFC 9639 field rules, CRCs and frame numbering.
- **Independent reference decoder** (`tests/reference_flac_decoder.hpp`)
  shares no code with the production decoder, catching "wrong together" bugs.
- **Property-based round-trips**, parser fuzzers and libFuzzer targets.
- **External cross-checks** against `flac --test` and ffmpeg (skipped when the
  tools are missing).
- **CI**: Linux (gcc/clang), macOS, Windows (MSVC + MinGW/UCRT64), sanitizers,
  ThreadSanitizer, coverage, no-AVX512, and a fuzzer smoke job.

```sh
ctest --test-dir build --output-on-failure
ctest --test-dir build -R "conformance|reference|property|reanim|roadmap"
cmake -S . -B build -DFLAKEPP_BUILD_BENCHMARKS=ON && ./build/flakepp_bench --list
./tools/quality_benchmark.sh input.wav     # SNR + spectrogram report
./tools/corpus_benchmark.sh /path/to/wavs  # aggregate report over a corpus (Zhao-2007 test-set harness)
```

---

## Known limitations

- APE / TTA / TAK / WMA Lossless / Shorten / Bonk decoders are experimental and
not yet validated bit-exact against a reference corpus. Their predictor
adaptation constants are unpublished; run `tools/verify_intermediate.sh`.
- WavPack hybrid: the fixed-bitrate error-limit profile is implemented; the
adaptive `HYBRID_BITRATE` profile (slow_level model) and the WVX float
extension stream are not, and are reported at runtime.
- `Mp4Demuxer` still buffers the file at open(); only the ALAC one-shot
`probe_file()` path is O(moov).
- Chained (multi-link) Ogg-FLAC can be decoded and unwrapped, but `split` and
  `recompress` refuse multi-link inputs; unwrap first.
- Streaming encode (`--stream`) supports fixed block size only and writes no
SEEKTABLE. Lossy shaping state IS carried across blocks: the streaming
encoder threads a per-channel state through
`EncoderConfig::external_shaping_state`.
- `flush_partial()` keeps samples buffered when fewer than 16 frames are
  pending: RFC 9639 permits only the final frame to be shorter than
  `min_block_size`.
- 32-bit input is coded as verbatim subframes: fixed/LPC residuals can exceed
  the 32-bit residual field at full depth.
- Unicode NFC normalization covers Latin-1 / Latin Extended-A; other code
  points pass through unchanged.
- `recompress --in-place` refuses to rewrite symlinks.
- `--extreme-blocksize` (Zhao-2007 interval DP) is compiled only with
  `-DFLAKEPP_ENABLE_EXTREME_BLOCKSIZE=ON`; the default build rejects it before
  reading the input. It is a research tool (hours of CPU per minute of audio).

---

## Repository layout

```
include/flakepp/   public headers
src/               core, lpc, partition, encode, decode, lossy,
                   intermediate, metadata, ogg, cue, split, recompress,
                   simd, cli
tests/             unit, conformance, property, fuzz targets
benchmarks/        flakepp_bench
tools/             cpudump, flacdiff, quality harness, verify_intermediate
scripts/           build / test / syntax-check helpers
cmake/             SIMD dispatch, fuzzers, package config
resources/         Windows manifest + version resource
```

---

## Contributing

- Style: `.clang-format` (LLVM base, 4-space indent, 80 columns, C++23).
- Before submitting: `./scripts/syntax_check.sh -H`, then a full `ctest` run,
  ideally also an ASan/UBSan build.
- New CLI flags must be registered in `src/core/i18n.cpp` (`kArgs`, both
  languages). `test_cli_spec` cross-checks the parser against that registry
  and fails if a flag is invisible to `--help`.
- Encoder changes must keep `test_flac_conformance` and
  `test_reference_decoder` green: the bitstream contract is not negotiable.
- Ported or adapted code must be recorded in `NOTICE` with its upstream
  license and a compatibility note.

---

## License

GPL-3.0-or-later.

- `COPYING` — the full GNU General Public License version 3 text.
- `LICENSE` — the project's copyright and license notice.
- `NOTICE` — third-party attributions and license-compatibility notes for
  ported or adapted code.
