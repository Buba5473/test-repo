#!/usr/bin/env bash
# Combinatorial MPEG matrix + determinism + PCM verify.
# MATRIX_DEPTH: quick (4 cases) | default (32) | full (216).
set -euo pipefail

MP3PACKER="${MP3PACKER:-./build/bin/mp3packer}"
DEPTH="${MATRIX_DEPTH:-quick}"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "${TMP_DIR}"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

have lame   || { echo "lame not installed — skipped"; exit 0; }
have ffmpeg || { echo "ffmpeg not installed — skipped"; exit 0; }

case "$DEPTH" in
    quick)   SRS="44100";         MODES="s j";   BRS="128";     CRCS="off on"; SIGS="steady" ;;
    default) SRS="44100 48000";   MODES="s j";   BRS="128 320"; CRCS="off on"; SIGS="steady noise" ;;
    full)    SRS="32000 44100 48000"; MODES="s j m d"; BRS="128 192 320"; CRCS="off on"; SIGS="steady transient noise" ;;
    *) echo "bad MATRIX_DEPTH=$DEPTH" >&2; exit 1 ;;
esac

gen_case() {
    local out="$1" sr="$2" mode="$3" br="$4" crc="$5" sig="$6"
    local m="" c="" s=""
    case "$mode" in
        s) m="-m s" ;; j) m="-m j" ;; m) m="-m m" ;; d) m="-m d" ;;
    esac
    [[ "$crc" == "on" ]] && c=" -p"
    case "$sig" in
        steady)    s="sine=frequency=440:duration=1.0" ;;
        transient) s="sine=frequency=440:duration=1.0,volume='if(lt(mod(t,0.5),0.25),1,0.1)':eval=frame" ;;
        noise)     s="anoisesrc=duration=1.0:color=white" ;;
    esac
    ffmpeg -v error -f lavfi -i "$s" -ar "$sr" -ac 2 \
        -c:a libmp3lame -b:a "${br}k" $m $c -y "$out" >/dev/null 2>&1 || return 1
}

verify_one() {
    local src="$1" name="$2" crc="$3"
    local out="${TMP_DIR}/o.mp3"
    "$MP3PACKER" --optimize -f "$src" -o "$out" >/dev/null \
        || fail "pack failed: $name"
    # CRC interop: only meaningful for lame -p streams; also verify
    # that the packed output carries a valid recomputed CRC.
    if [[ "$crc" == "on" ]]; then
        "$MP3PACKER" --analyze --verify-crc "$src" >/dev/null 2>&1 \
            || fail "CRC interop (lame -p): $name"
        "$MP3PACKER" --analyze --verify-crc "$out" >/dev/null 2>&1 \
            || fail "CRC interop (packed): $name"
    fi
    local a="${TMP_DIR}/a.pcm" b="${TMP_DIR}/b.pcm"
    ffmpeg -v error -i "$src" -f s16le -ac 2 -ar 44100 - 2>/dev/null > "$a"
    ffmpeg -v error -i "$out" -f s16le -ac 2 -ar 44100 - 2>/dev/null > "$b"
    cmp -s "$a" "$b" || fail "PCM mismatch: $name"

    # Determinism: --serial vs --jobs 4 must be byte-identical.
    local s1="${TMP_DIR}/s1.mp3" s4="${TMP_DIR}/s4.mp3"
    "$MP3PACKER" --optimize -f --serial  "$src" -o "$s1" >/dev/null
    "$MP3PACKER" --optimize -f --jobs 4  "$src" -o "$s4" >/dev/null
    cmp -s "$s1" "$s4" || fail "non-deterministic: $name"
}

# Regression: --fill-reservoir + -R on low-bitrate complex signals.
# Raises bitrate_idx on earlier frames so silent->complex transitions
# can borrow enough from the reservoir. The pass may enlarge the
# output; what it must NOT do is break PCM identity or round-trip
# verification. We deliberately do not assert that fill *fires* —
# LAME's VBR planner often avoids the situation, and the shell test
# is a safety net, not a positive-path coverage test (that lives in
# tests/unit/test_fill_reservoir.cpp).
verify_one_fill_reservoir() {
    local src="$1" name="$2"
    local out="${TMP_DIR}/o_fill.mp3"
    "$MP3PACKER" --optimize -R --fill-reservoir --verify -f \
        "$src" -o "$out" >/dev/null \
        || fail "fill pack failed: $name"
    local a="${TMP_DIR}/a_fill.pcm" b="${TMP_DIR}/b_fill.pcm"
    ffmpeg -v error -i "$src" -f s16le -ac 2 -ar 44100 - 2>/dev/null > "$a"
    ffmpeg -v error -i "$out" -f s16le -ac 2 -ar 44100 - 2>/dev/null > "$b"
    cmp -s "$a" "$b" || fail "PCM mismatch (fill): $name"
}

main() {
    [[ -x "$MP3PACKER" ]] || fail "missing $MP3PACKER"
    local count=0
    for sr in $SRS; do
    for mode in $MODES; do
    for br in $BRS; do
    for crc in $CRCS; do
    for sig in $SIGS; do
        local name="sr${sr}_${mode}_${br}_crc${crc}_${sig}"
        local f="${TMP_DIR}/${name}.mp3"
        gen_case "$f" "$sr" "$mode" "$br" "$crc" "$sig" || continue
        [[ -s "$f" ]] || continue
verify_one "$f" "$name" "$crc"
        count=$((count + 1))
        echo "OK: $name"
    done; done; done; done; done

    # ---- Fill-reservoir regression (full depth only) ---------------
    # Low bitrates (32/48/64) + transient/noise signals are the most
    # likely to overflow a frame's slot and need reservoir borrowing,
    # which is exactly the situation --fill-reservoir exists for.
    if [[ "$DEPTH" == "full" ]]; then
        echo "Running fill-reservoir regression..."
        local fill_count=0
        for br in 32 48 64; do
        for sig in transient noise; do
            local name="fill_br${br}_${sig}"
            local f="${TMP_DIR}/${name}.mp3"
            gen_case "$f" 44100 j "$br" off "$sig" || continue
            [[ -s "$f" ]] || continue
            verify_one_fill_reservoir "$f" "$name"
            fill_count=$((fill_count + 1))
            echo "OK (fill): $name"
        done; done
        (( fill_count )) || fail "fill-reservoir: no cases generated"
    fi

    (( count )) || { echo "no cases generated"; exit 1; }
    echo "Matrix tests passed ($count cases, depth=$DEPTH)."
}

main "$@"