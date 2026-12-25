#!/usr/bin/env bash
# Random MPEG corpus with reproducible seed.
# SEED=N_CASES: defaults seed=now, cases=20.
set -euo pipefail
MP3_LIB="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/lib.sh"
source "$MP3_LIB"

MP3PACKER="${MP3PACKER:-./build/bin/mp3packer}"
SEED="${SEED:-42}"
N_CASES="${N_CASES:-20}"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "${TMP_DIR}"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

have lame   || { echo "lame not installed — skipped"; exit 0; }
have python3 || { echo "python3 not installed — skipped"; exit 0; }

python3 - "$SEED" "$N_CASES" <<'PY' > "${TMP_DIR}/cases.txt"
import random, sys
seed = int(sys.argv[1])
n = int(sys.argv[2])
rng = random.Random(seed)
# 8/11.025/12 kHz are MPEG-2.5 (rejected); 16/22.05/24 kHz are valid MPEG-2.
srs = [16000, 22050, 24000, 32000, 44100, 48000]
modes = ['s', 'j', 'm', 'd']
brs = [32, 48, 64, 96, 128, 160, 192, 224, 256, 320]
for _ in range(n):
    print(rng.choice(srs), rng.choice(modes), rng.choice(brs))
PY

count=0
skipped=0
while read -r sr mode br; do
    name="sr${sr}_${mode}_${br}_s${SEED}"
    src="${TMP_DIR}/${name}.mp3"
    raw="${TMP_DIR}/noise.raw"
    # lame -r defaults to 2-channel 16-bit input, so sr*4 bytes ≈ 1 second
    # (sr*2 was only ~0.5 s of stereo).
    head -c $(( sr * 4 )) /dev/urandom > "$raw" 2>/dev/null || { skipped=$((skipped + 1)); continue; }
    sr_khz="$(awk -v s="$sr" 'BEGIN{printf "%g", s/1000}')"
    lame --silent -r -s "$sr_khz" -m "$mode" -b "$br" \
        "$raw" "$src" 2>/dev/null || continue
    [[ -s "$src" ]] || continue
    out="${TMP_DIR}/${name}.opt.mp3"
    "$MP3PACKER" --optimize -f "$src" -o "$out" >/dev/null \
        || fail "pack failed: $name"
    if have ffmpeg || have mpg123 || have lame; then
        mp3_cross_decoder "$src" "$out" "$name" "$TMP_DIR"
    fi
    count=$((count + 1))
    echo "OK: $name"
done < "${TMP_DIR}/cases.txt"

(( count )) || { echo "no cases generated"; exit 1; }
echo "Random tests passed ($count cases, skipped=$skipped, seed=$SEED)."