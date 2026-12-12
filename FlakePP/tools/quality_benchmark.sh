#!/usr/bin/env bash
# quality_benchmark.sh — Flake++ quality comparison harness.
#
# Encodes one WAV through flac --best (bit-exact baseline), flakepp
# lossless, and flakepp --lossy N at each requested quality; decodes
# every result back to WAV via `flac -d`; then compares against the
# original in quality_report.py (SNR + bitrate + spectrogram grid).
#
# Usage:
#     ./tools/quality_benchmark.sh <input.wav> [--lossy-q N ...] [--keep-tmp]
set -uo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${FLAKEPP_BUILD_DIR:-$REPO_ROOT/build}"
OUT_DIR="${FLAKEPP_BENCH_OUT:-$PWD}"
FLAKEPP_BIN="$BUILD_DIR/flakepp"

SOURCE=""
LOSSY_Q=("3" "5" "8")
KEEP_TMP=0
PY_EXTRA=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --keep-tmp) KEEP_TMP=1; shift ;;
        --lossy-q)
            LOSSY_Q=(); shift
            while [[ $# -gt 0 && "$1" != --* ]]; do LOSSY_Q+=("$1"); shift; done ;;
        --shift-*)  PY_EXTRA+=("$1" "$2"); shift 2 ;;
        -h|--help)  sed -n '2,10p' "${BASH_SOURCE[0]}"; exit 0 ;;
        -*)         echo "unknown option: $1" >&2; exit 1 ;;
        *)          SOURCE="$1"; shift ;;
    esac
done

if [[ -z "$SOURCE" || ! -f "$SOURCE" ]]; then
    echo "usage: $0 <input.wav> [--lossy-q N ...] [--keep-tmp]" >&2
    exit 1
fi

have() { command -v "$1" >/dev/null 2>&1; }

PY=""
for cand in "${FLAKEPP_PY:-}" "$REPO_ROOT/.venv-bench/bin/python" python3; do
    [[ -z "$cand" ]] && continue
    if command -v "$cand" >/dev/null 2>&1 && "$cand" -c 'import numpy' 2>/dev/null; then
        PY="$cand"; break
    fi
done
[[ -z "$PY" ]]        && { echo "python3 + numpy required"; exit 1; }
have flac             || { echo "flac required"; exit 1; }
have sox              || { echo "sox required"; exit 1; }
[[ -x "$FLAKEPP_BIN" ]] || { echo "$FLAKEPP_BIN not built (see scripts/build.sh)"; exit 1; }

TMP="$(mktemp -d "${TMPDIR:-/tmp}/flakepp-bench.XXXXXX")"
cleanup() { [[ $KEEP_TMP -eq 1 ]] && echo "temp kept: $TMP" || rm -rf "$TMP"; }
trap cleanup EXIT

fsize() { stat -c %s "$1" 2>/dev/null || echo 0; }

DURATION=$(soxi -D "$SOURCE")
REF_FRAMES=$(soxi -s "$SOURCE")
REF_RATE=$(soxi -r "$SOURCE")
REF_CH=$(soxi -c "$SOURCE")
REF_BITS=$(soxi -b "$SOURCE")
RAW_BYTES=$(( REF_FRAMES * REF_CH * REF_BITS / 8 ))

echo "== Source: $SOURCE"
echo "   $REF_RATE Hz, $REF_CH ch, $REF_BITS-bit, ${DURATION}s, $RAW_BYTES raw bytes"

ENTRIES=()
SKIPPED=()

emit_entry() {
    local key="$1" label="$2" flac_path="$3" dec_wav="$4"
    local bytes kbps encode_time_ms
    bytes=$(fsize "$flac_path")
    # Optional 5th argument: encode time in milliseconds.
    encode_time_ms="${5:-0}"
    if [[ "$bytes" -le 0 || ! -s "$dec_wav" ]]; then
        SKIPPED+=("{\"label\":\"$label\",\"reason\":\"encode/decode produced no usable output\"}")
        echo "  !! $label: empty output, skipped"
        return 1
    fi
    kbps=$("$PY" -c "print(f'{$bytes*8/$DURATION/1000:.1f}')")
    local enc_s
    enc_s=$("$PY" -c "print(f'{$encode_time_ms/1000:.6f}')")
    ENTRIES+=("{\"key\":\"$key\",\"label\":\"$label\",\"bytes\":$bytes,\"bitrate_kbps\":$kbps,\"encode_time_s\":$enc_s,\"decoded\":\"$dec_wav\"}")
    echo "  $label: $bytes bytes, $kbps kbps"
    return 0
}

# ---- 1. FLAC baseline ------------------------------------------------------
t0=""
t1=""
enc_ms=0
t0=$(date +%s%N)
flac --best --silent -f -o "$TMP/ref.flac" "$SOURCE" 2>/dev/null
t1=$(date +%s%N)
enc_ms=$(( (t1 - t0) / 1000000 ))
if [[ -s "$TMP/ref.flac" ]] \
   && flac -d --silent -f -o "$TMP/ref_dec.wav" "$TMP/ref.flac" 2>/dev/null; then
    emit_entry flac "FLAC (--best)" "$TMP/ref.flac" "$TMP/ref_dec.wav" "$enc_ms"
else
    SKIPPED+=("{\"label\":\"FLAC (--best)\",\"reason\":\"flac --best failed\"}")
fi

# ---- 2. Flake++ lossless ---------------------------------------------------
t0=$(date +%s%N)
"$FLAKEPP_BIN" encode "$SOURCE" "$TMP/fl.flac" -e 8 -q 2>"$TMP/fl.log"
t1=$(date +%s%N)
enc_ms=$(( (t1 - t0) / 1000000 ))
if [[ -s "$TMP/fl.flac" ]] \
   && flac -d --silent -f -o "$TMP/fl_dec.wav" "$TMP/fl.flac" 2>/dev/null; then
    emit_entry flakepp_lossless "Flake++ (lossless -e 8)" "$TMP/fl.flac" "$TMP/fl_dec.wav" "$enc_ms"
else
    SKIPPED+=("{\"label\":\"Flake++ (lossless)\",\"reason\":\"flakepp encode failed\"}")
    sed 's/^/     /' "$TMP/fl.log" >&2
fi

# ---- 3. WaxFlow FLAC (optional, if the tool is installed) -----------------
# WaxFlow (colespringer/waxflow) ships its own FLAC encoder. Adding
# it to the comparison gives an independent baseline for the lossless
# path, complementing the reference `flac` at the top of the script.
if have waxflow; then
    t0=$(date +%s%N)
    waxflow flac -o "$TMP/wax.flac" "$SOURCE" 2>"$TMP/wax.log" || true
    t1=$(date +%s%N)
    enc_ms=$(( (t1 - t0) / 1000000 ))
    if [[ -s "$TMP/wax.flac" ]] \
       && flac -d --silent -f -o "$TMP/wax_dec.wav" "$TMP/wax.flac" 2>/dev/null; then
        emit_entry waxflow "WaxFlow (FLAC)" "$TMP/wax.flac" "$TMP/wax_dec.wav" "$enc_ms"
    else
        SKIPPED+=("{\"label\":\"WaxFlow (FLAC)\",\"reason\":\"waxflow flac failed\"}")
        sed 's/^/     /' "$TMP/wax.log" >&2
    fi
fi

# ---- 4. Flake++ lossy at each requested quality ----------------------------
for q in "${LOSSY_Q[@]}"; do
    key="flakepp_lossy_$q"
    t0=$(date +%s%N)
    "$FLAKEPP_BIN" encode "$SOURCE" "$TMP/$key.flac" -e 8 --lossy "$q" -q \
        2>"$TMP/l$q.log"
    t1=$(date +%s%N)
    enc_ms=$(( (t1 - t0) / 1000000 ))
    if [[ -s "$TMP/$key.flac" ]] \
       && flac -d --silent -f -o "$TMP/${key}_dec.wav" "$TMP/$key.flac" 2>/dev/null; then
        emit_entry "$key" "Flake++ (--lossy $q)" "$TMP/$key.flac" "$TMP/${key}_dec.wav" "$enc_ms"
    else
        SKIPPED+=("{\"label\":\"Flake++ (--lossy $q)\",\"reason\":\"flakepp --lossy $q failed\"}")
        sed 's/^/     /' "$TMP/l$q.log" >&2
    fi
done

if [[ ${#ENTRIES[@]} -eq 0 ]]; then
    echo "No codec produced output — nothing to report." >&2
    exit 1
fi

MANIFEST="$TMP/manifest.json"
{
    echo "{"
    echo "  \"source\": \"$SOURCE\","
    echo "  \"reference\": \"$SOURCE\","
    echo "  \"rate\": $REF_RATE, \"bits\": $REF_BITS, \"channels\": $REF_CH,"
    echo "  \"duration_s\": $DURATION,"
    echo "  \"raw_ref_bytes\": $RAW_BYTES,"
    echo "  \"codecs\": [$(IFS=,; echo "${ENTRIES[*]}")],"
    echo "  \"skipped\": [$(IFS=,; echo "${SKIPPED[*]:-}")]"
    echo "}"
} > "$MANIFEST"

"$PY" "$REPO_ROOT/tools/quality_report.py" "$MANIFEST" \
      --out-dir "$OUT_DIR" "${PY_EXTRA[@]+"${PY_EXTRA[@]}"}"
