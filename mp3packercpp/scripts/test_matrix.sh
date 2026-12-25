#!/usr/bin/env bash
# Combinatorial MPEG matrix + determinism + PCM verify.
#   MATRIX_DEPTH: quick (4 cases) | default (32) | full (216)
#   MATRIX_JOBS:  parallel cases (default min(nproc,8); 1 = serial)
#   MP3PACKER_REQUIRE_TOOLS=1: missing lame/ffmpeg is a failure, not a skip
#
# Every case owns a private working directory: the previous version wrote
# o.mp3 / a.pcm / b.pcm / s1.mp3 / s4.mp3 into ONE shared TMP_DIR, which
# makes any parallel execution corrupt its own fixtures.
set -euo pipefail
MP3_LIB="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/lib.sh"
source "$MP3_LIB"

MP3PACKER="${MP3PACKER:-./build/bin/mp3packer}"
DEPTH="${MATRIX_DEPTH:-quick}"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "${TMP_DIR}"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

require_or_skip() {
    have "$1" && return 0
    if [[ "${MP3PACKER_REQUIRE_TOOLS:-0}" == "1" ]]; then
        fail "$1 is required (MP3PACKER_REQUIRE_TOOLS=1)"
    fi
    echo "$1 not installed — skipped"; exit 0
}
require_or_skip lame
require_or_skip ffmpeg

case "$MP3PACKER" in /*) ;; *) MP3PACKER="$PWD/$MP3PACKER" ;; esac
[[ -x "$MP3PACKER" ]] || fail "missing $MP3PACKER (build first)"

JOBS="${MATRIX_JOBS:-}"
if [[ -z "$JOBS" ]]; then
    JOBS="$( (have nproc && nproc) || echo 4 )"
    (( JOBS > 8 )) && JOBS=8
fi
case "$JOBS" in ''|*[!0-9]*) fail "bad MATRIX_JOBS=$JOBS" ;; esac
(( JOBS >= 1 )) || fail "bad MATRIX_JOBS=$JOBS"

case "$DEPTH" in
quick)   SRS="44100";           MODES="s j";     BRS="128";         CRCS="off on"; SIGS="steady" ;;
default) SRS="44100 48000";     MODES="s j";     BRS="128 320";     CRCS="off on"; SIGS="steady noise" ;;
full)    SRS="32000 44100 48000"; MODES="s j m d"; BRS="128 192 320"; CRCS="off on"; SIGS="steady transient noise" ;;
*) fail "bad MATRIX_DEPTH=$DEPTH" ;;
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
        -c:a libmp3lame -b:a "${br}k" $m $c -y "$out" >"${out}.gen.log" 2>&1 || { tail -n 3 "${out}.gen.log" >&2; return 1; }
}

verify_one() {
    local src="$1" name="$2" crc="$3" wd="$4"
    local out="${wd}/o.mp3"
    "$MP3PACKER" --optimize -f "$src" -o "$out" >/dev/null \
        || fail "pack failed: $name"
    if [[ "$crc" == "on" ]]; then
        "$MP3PACKER" --analyze --verify-crc "$src" >/dev/null 2>&1 \
            || fail "CRC interop (lame -p): $name"
        "$MP3PACKER" --analyze --verify-crc "$out" >/dev/null 2>&1 \
            || fail "CRC interop (packed): $name"
    fi
    local a="${wd}/a.pcm" b="${wd}/b.pcm"
    ffmpeg -v error -i "$src" -f s16le - 2>/dev/null > "$a"
    ffmpeg -v error -i "$out" -f s16le - 2>/dev/null > "$b"
    # cmp on two EMPTY files returns 0: a silent ffmpeg failure would
    # otherwise be reported as a passing PCM check.
    [[ -s "$a" && -s "$b" ]] || fail "PCM decode produced no data: $name"
    cmp -s "$a" "$b" || fail "PCM mismatch: $name"
    # ffmpeg on both sides cannot catch a systematic decoder bias.
    mp3_cross_decoder "$src" "$out" "$name" "$wd"
    local s1="${wd}/s1.mp3" s4="${wd}/s4.mp3"
    "$MP3PACKER" --optimize -f --serial "$src" -o "$s1" >/dev/null
    "$MP3PACKER" --optimize -f --jobs 4 "$src" -o "$s4" >/dev/null
    cmp -s "$s1" "$s4" || fail "non-deterministic: $name"
    rm -f "$a" "$b" "$s1" "$s4" "$out"
}

run_one() {
    local sr="$1" mode="$2" br="$3" crc="$4" sig="$5"
    local name="sr${sr}_${mode}_${br}_crc${crc}_${sig}"
    local wd="${TMP_DIR}/${name}"
    mkdir -p "$wd"
    local f="${wd}/src.mp3"
    if ! gen_case "$f" "$sr" "$mode" "$br" "$crc" "$sig" || [[ ! -s "$f" ]]; then
        printf 'SKIP\t%s\tffmpeg generation failed\n' "$name" > "${wd}/status"
        return 0
    fi
    if ( verify_one "$f" "$name" "$crc" "$wd" ) >"${wd}/log" 2>&1; then
        printf 'OK\t%s\t-\n' "$name" > "${wd}/status"
    else
        printf 'FAIL\t%s\t%s\n' "$name" \
            "$(tail -n 1 "${wd}/log" 2>/dev/null)" > "${wd}/status"
    fi
    rm -f "$f"
}

# xargs hands one whitespace-separated record per invocation.
run_one_line() {
    source "$MP3_LIB"
    set -- $1
    [[ $# == 5 ]] || fail "malformed case record: $1"
    run_one "$@"
}

verify_fill() {
    local src="$1" name="$2" wd="$3"
    local out="${wd}/o_fill.mp3"
    "$MP3PACKER" --optimize -R --fill-reservoir --verify -f \
        "$src" -o "$out" >/dev/null || fail "fill pack failed: $name"
    local a="${wd}/a_fill.pcm" b="${wd}/b_fill.pcm"
    ffmpeg -v error -i "$src" -f s16le - 2>/dev/null > "$a"
    ffmpeg -v error -i "$out" -f s16le - 2>/dev/null > "$b"
    [[ -s "$a" && -s "$b" ]] || fail "PCM decode produced no data (fill): $name"
    cmp -s "$a" "$b" || fail "PCM mismatch (fill): $name"
    rm -f "$a" "$b" "$out"
}

main() {
    local cases=()
    local sr mode br crc sig
    for sr in $SRS; do for mode in $MODES; do for br in $BRS; do
        for crc in $CRCS; do for sig in $SIGS; do
            cases+=("$sr $mode $br $crc $sig")
        done; done; done; done; done

    echo "Matrix: ${#cases[@]} cases, depth=$DEPTH, jobs=$JOBS"

    if (( JOBS > 1 )); then
        export MP3PACKER TMP_DIR MP3_LIB
        export -f fail have gen_case verify_one run_one run_one_line
        printf '%s\n' "${cases[@]}" \
            | xargs -P "$JOBS" -I{} \
              bash -c 'set -euo pipefail; run_one_line "$1"' _ {}
    else
        local line
        for line in "${cases[@]}"; do run_one_line "$line"; done
    fi

    local count=0 skipped=0 failed=0
    local d st name msg
    for d in "$TMP_DIR"/sr*; do
        [[ -f "$d/status" ]] || continue
        IFS=$'\t' read -r st name msg < "$d/status"
        case "$st" in
            OK)   count=$((count + 1));   echo "OK: $name" ;;
            SKIP) skipped=$((skipped + 1)); echo "SKIP: $name ($msg)" >&2 ;;
            FAIL) failed=$((failed + 1));   echo "FAIL: $name ($msg)" >&2 ;;
        esac
    done

    local fill_count=0 conv_count=0
    if [[ "$DEPTH" == "full" ]]; then
        echo "Running fill-reservoir + converter coverage..."
        local name wd f
        for br in 32 48 64; do for sig in transient noise; do
            name="fill_br${br}_${sig}"; wd="${TMP_DIR}/${name}"
            mkdir -p "$wd"; f="${wd}/src.mp3"
            if ! gen_case "$f" 44100 j "$br" off "$sig" || [[ ! -s "$f" ]]; then
                echo "SKIP (fill): $name — ffmpeg generation failed" >&2
                skipped=$((skipped + 1)); continue
            fi
            if ( verify_fill "$f" "$name" "$wd" ) >"${wd}/log" 2>&1; then
                fill_count=$((fill_count + 1)); echo "OK (fill): $name"
            else
                failed=$((failed + 1))
                echo "FAIL (fill): $name ($(tail -n 1 "${wd}/log"))" >&2
            fi
            rm -f "$f"
        done; done

        for sr in 32000 48000; do for modeflag in --recompress --vbr; do for sig in steady noise; do
            name="conv_${modeflag#--}_${sr}_${sig}"; wd="${TMP_DIR}/${name}"
            mkdir -p "$wd"; f="${wd}/src.mp3"
            if ! gen_case "$f" "$sr" j 128 off "$sig" || [[ ! -s "$f" ]]; then
                echo "SKIP (conv): $name — ffmpeg generation failed" >&2
                skipped=$((skipped + 1)); continue
            fi
            if (
                out="${wd}/o.mp3"
                "$MP3PACKER" "$modeflag" --verify -f "$f" -o "$out" >/dev/null \
                    || fail "converter pack failed: $name"
                ffmpeg -v error -i "$f"   -f s16le - 2>/dev/null > "${wd}/a.pcm"
                ffmpeg -v error -i "$out" -f s16le - 2>/dev/null > "${wd}/b.pcm"
                [[ -s "${wd}/a.pcm" && -s "${wd}/b.pcm" ]] \
                    || fail "converter PCM empty: $name"
                cmp -s "${wd}/a.pcm" "${wd}/b.pcm" \
                    || fail "converter PCM mismatch: $name"
            ) >"${wd}/log" 2>&1; then
                conv_count=$((conv_count + 1)); echo "OK (conv): $name"
            else
                failed=$((failed + 1))
                echo "FAIL (conv): $name ($(tail -n 1 "${wd}/log"))" >&2
            fi
            rm -f "$f"
        done; done; done
    fi

    echo "Matrix summary: ok=$count fail=$failed skip=$skipped fill=$fill_count conv=$conv_count depth=$DEPTH jobs=$JOBS"
    (( failed == 0 )) || exit 1
    if (( count == 0 )); then
        if (( skipped > 0 )) && [[ "${MP3PACKER_REQUIRE_TOOLS:-0}" != "1" ]]; then
            echo "all cases skipped ($skipped) — nothing to verify" >&2; exit 0
        fi
        echo "no cases generated" >&2; exit 1
    fi
    echo "Matrix tests passed."
}

main "$@"