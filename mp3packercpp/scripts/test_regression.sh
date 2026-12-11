#!/usr/bin/env bash
# Cross-decoder PCM verification + mp3val + idempotency.
# Adapted from Snesnopic/mp3packercpp's test_regression.sh.
# Requires: lame, ffmpeg (any decoder optional; skipped if absent).
set -euo pipefail

MP3PACKER="${MP3PACKER:-./build/bin/mp3packer}"
CORPUS_DIR="${CORPUS_DIR:-testdata}"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "${TMP_DIR}"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }
pass() { echo "PASS: $*"; }
have() { command -v "$1" >/dev/null 2>&1; }

check_mp3val() {
    have mp3val || { echo "  (mp3val not installed — skipped)"; return 0; }
    local f="$1"
    local out
    out=$(mp3val "$f" 2>&1 || true)
    if echo "$out" | grep -E 'WARNING|ERROR' \
        | grep -v 'No supported tags' >/dev/null; then
        fail "mp3val: $out"
    fi
}

decode_pcm() {
    local dec="$1" in="$2" out="$3"
    case "$dec" in
        ffmpeg)
            ffmpeg -v error -i "$in" -f s16le -ac 2 -ar 44100 - \
                > "$out" 2>/dev/null ;;
        lame)
            lame --decode --silent "$in" "${out}.wav" 2>/dev/null
            tail -c +45 "${out}.wav" > "$out"
            rm -f "${out}.wav" ;;
        mpg123)
            mpg123 -q -s -r 44100 "$in" > "$out" 2>/dev/null ;;
        *) return 1 ;;
    esac
}

compare_pcm_across_decoders() {
    local source="$1" packed="$2"
    local any=0
    for dec in ffmpeg lame mpg123; do
        have "$dec" || continue
        any=1
        local a="${TMP_DIR}/a_${dec}.pcm" b="${TMP_DIR}/b_${dec}.pcm"
        decode_pcm "$dec" "$source" "$a" || continue
        decode_pcm "$dec" "$packed" "$b" || continue
        cmp -s "$a" "$b" || fail "PCM mismatch ($dec): $(basename "$source")"
    done
    (( any )) || echo "  (no external decoders — skipped)"
}

check_idempotency() {
    local source="$1"
    local once="${TMP_DIR}/once.mp3" twice="${TMP_DIR}/twice.mp3"
    "$MP3PACKER" --optimize -f "$source" -o "$once"  >/dev/null 2>&1 \
        || return 1
    "$MP3PACKER" --optimize -f "$once"   -o "$twice" >/dev/null 2>&1 \
        || return 1
    local s1 s2
    s1=$(stat -c %s "$once" 2>/dev/null || stat -f %z "$once")
    s2=$(stat -c %s "$twice" 2>/dev/null || stat -f %z "$twice")
    (( s2 > s1 )) && fail "non-idempotent: $(basename "$source") $s1->$s2"
    # True idempotency = byte-identical output on the second pass.
    # Reported as a warning by default; set IDEMPOTENCY_BYTES=1 to
    # make it a hard failure once the corpus is known to be stable.
    if ! cmp -s "$once" "$twice"; then
        if [[ "${IDEMPOTENCY_BYTES:-0}" == "1" ]]; then
            fail "non-idempotent bytes: $(basename "$source")"
        fi
        echo "  WARN: non-idempotent bytes: $(basename "$source")"
    fi
}

main() {
    [[ -x "$MP3PACKER" ]] || fail "missing $MP3PACKER (build first)"
    [[ -d "$CORPUS_DIR" ]] || { echo "missing $CORPUS_DIR — skipped"; return 0; }
    local count=0
    for f in "$CORPUS_DIR"/*.mp3; do
        [[ -f "$f" ]] || continue
        count=$((count + 1))
        echo ">> $(basename "$f")"
        local packed="${TMP_DIR}/$(basename "$f")"
        "$MP3PACKER" --optimize -f "$f" -o "$packed" >/dev/null \
            || fail "pack failed: $(basename "$f")"
        check_mp3val "$packed"
        compare_pcm_across_decoders "$f" "$packed"
        check_idempotency "$f"
        pass "$(basename "$f")"
    done
    (( count )) || { echo "(no *.mp3 in $CORPUS_DIR)"; return 0; }
    echo "All regression checks passed ($count files)."
}

main "$@"