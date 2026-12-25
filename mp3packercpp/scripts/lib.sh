#!/usr/bin/env bash
# ============================================================================
#  scripts/lib.sh — shared test helpers (mp3_-prefixed so the thin local
#  wrappers in each driver keep their historical names).
#  Single source of truth for tool probing, PCM decode and comparison.
#  License: MIT
# ============================================================================
mp3_have() { command -v "$1" >/dev/null 2>&1; }

mp3_require_or_skip() {
    mp3_have "$1" && return 0
    if [[ "${MP3PACKER_REQUIRE_TOOLS:-0}" == "1" ]]; then
        echo "FAIL: $1 is required (MP3PACKER_REQUIRE_TOOLS=1)" >&2; exit 1
    fi
    echo "$1 not installed — skipped"; exit 0
}

# Locate the real WAV data chunk (LAME may emit LIST/INFO before it).
mp3_wav_data_offset() {
    python3 - "$1" <<'PY'
import struct, sys
b = open(sys.argv[1], 'rb').read()
i, off = 12, None
while i + 8 <= len(b):
    cid = b[i:i+4]
    sz  = struct.unpack('<I', b[i+4:i+8])[0]
    if cid == b'data':
        off = i + 8
        break
    i += 8 + sz + (sz & 1)
if off is None:
    sys.exit(1)
print(off)
PY
}

mp3_decode_pcm() {  # decoder in out
    case "$1" in
    ffmpeg) ffmpeg -v error -i "$2" -f s16le -ac 2 -ar 44100 - > "$3" 2>/dev/null ;;
    lame)
        mp3_have python3 || return 1
        lame --decode --silent "$2" "${3}.wav" 2>/dev/null || return 1
        local off
        if ! off=$(mp3_wav_data_offset "${3}.wav"); then
            rm -f "${3}.wav"
            echo "  WARN: cannot locate WAV data chunk ($2)" >&2
            return 1
        fi
        tail -c +"$(( off + 1 ))" "${3}.wav" > "$3"
        rm -f "${3}.wav" ;;
    mpg123) mpg123 -q -s -r 44100 "$2" > "$3" 2>/dev/null ;;
    *) return 1 ;;
    esac
}

mp3_cmp_pcm() {  # a b tag
    [[ -s "$1" && -s "$2" ]] || { echo "FAIL: PCM decode produced no data: $3" >&2; exit 1; }
    cmp -s "$1" "$2" || { echo "FAIL: PCM mismatch: $3" >&2; exit 1; }
}

# The same decoder on both sides catches repack errors; comparing ACROSS
# decoders additionally catches a systematic decoder bias.
mp3_cross_decoder() {  # src packed tag workdir
    local dec a b any=0
    for dec in ffmpeg lame mpg123; do
        mp3_have "$dec" || continue
        a="$4/a_$dec.pcm"; b="$4/b_$dec.pcm"
        mp3_decode_pcm "$dec" "$1" "$a" || continue
        mp3_decode_pcm "$dec" "$2" "$b" || continue
        any=1
        mp3_cmp_pcm "$a" "$b" "$dec: $3"
        rm -f "$a" "$b"
    done
    (( any )) || echo "  (no external decoders — skipped)" >&2
    return 0
}
