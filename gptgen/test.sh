#!/bin/sh
#******************************************************************************#
# gptgen integration tests                                                     #
# Usage: test.sh [path-to-gptgen] [expected-version]   (defaults: ./gptgen, any x.y.z)
# Copyright (c) 2026, Karl Lenz <xorangekiller@gmail.com>  — ISC license        #
#******************************************************************************#
set -e
GPTGEN=${1:-./gptgen}
HEXDUMP_DISK=${HEXDUMP_DISK:-0}
SKIP_CLEANUP=${SKIP_CLEANUP:-0}
IMAGES="disk.img primary.img secondary.img mbr.img reg.img tiny.img zero.img \
cyc.img kn4.img det1.img det2.img backup.img first.img drybak.img min67.img \
min68.img twoext.img ovf.img ver.txt plan.txt q.img big.img outdir.img \
audit.log write.log audit_plan.txt audit_bad.txt \
gptgen_unit_tmp.img gptgen_unit_bak.img gptgen_unit_bound.img \
gptgen_unit_audit.log gptgen_unit_verify.img gptgen_unit_image_p.img gptgen_unit_image_s.img api.img keepmbr.img keepmbr.txt quiet.img quiet.txt loud.txt force.img force2.img nodir.img dur.img gptgen_unit_keep.img od1.img"
DIRS="imgout nodir"

cleanup() {
    rc="$?"
    if [ "$SKIP_CLEANUP" = "1" ]; then
        echo "[test] SKIP_CLEANUP=1 - leaving images for inspection"
    else
        echo "[test] Cleaning up..."
rm -f $IMAGES
rm -rf $DIRS
    fi
    [ "$rc" = 0 ] || echo "[test] Error: test failed, last command returned $rc"
}
trap cleanup EXIT INT TERM QUIT

hash_of() { if command -v md5sum >/dev/null 2>&1; then md5sum "$1" | awk '{print $1}'; else md5 -q "$1"; fi; }
hash_stdin() { if command -v md5sum >/dev/null 2>&1; then md5sum | awk '{print $1}'; else md5 -q; fi; }
size_of() { wc -c < "$1" | tr -d '[:space:]'; }
need() { [ -n "$2" ] || { echo "[test] Error: $1 produced no output" >&2; exit 123; }; }
ok() { if ! "$@"; then echo "[test] FAIL: $*" >&2; exit 1; fi; }
hash_file() { h="$(hash_of "$1")"; need "hash_of $1" "$h"; echo "$h"; }
byte_at() { dd if="$1" bs=1 skip="$2" count=1 2>/dev/null | od -An -tu1 | tr -d '[:space:]'; }
mkimg() { dd if=/dev/zero of="$1" bs=1024 count="$2" 2>/dev/null; }
put() { printf '%b' "$3" | dd of="$1" bs=1 seek="$2" conv=notrunc 2>/dev/null; }

SIG='\0125\0252'
E_NORMAL='\0000\0000\0002\0000\0203\0377\0377\0377\0000\0010\0000\0000\0000\0230\0000\0000'
E_NORMAL2='\0000\0000\0002\0000\0203\0377\0377\0377\0000\0020\0000\0000\0040\0116\0000\0000'
E_ZERO='\0000\0000\0002\0000\0203\0377\0377\0377\0000\0010\0000\0000\0000\0000\0000\0000'
E_EXT='\0000\0000\0002\0000\0017\0377\0377\0377\0000\0010\0000\0000\0100\0234\0000\0000'
E_LOG='\0000\0000\0002\0000\0203\0377\0377\0377\0001\0000\0000\0000\0350\0003\0000\0000'
E_LINK='\0000\0000\0002\0000\0005\0377\0377\0377\0000\0000\0000\0000\0000\0234\0000\0000'
E_4KN='\0000\0000\0002\0000\0203\0377\0377\0377\0000\0002\0000\0000\0050\0043\0000\0000'
E_OVERLAY='\0200\0000\0002\0000\0124\0377\0377\0377\0000\0010\0000\0000\0000\0230\0000\0000'

for path in /usr/local/sbin /usr/sbin /sbin; do
    if [ -d "$path" ] && ! echo "$PATH" | grep -Eqs "(^|:)${path}(:|$)"; then
        export PATH="${PATH}:${path}"
    fi
done
[ -x "$GPTGEN" ] || { echo "[test] Error: gptgen not found at $GPTGEN"; exit 123; }
for util in dd wc tr awk od grep; do
    command -v "$util" >/dev/null 2>&1 || { echo "[test] Error: \"$util\" not found"; exit 123; }
done
# Checked at top level: an exit inside $(...) would be swallowed.
command -v md5sum >/dev/null 2>&1 || command -v md5 >/dev/null 2>&1 || {
    echo "[test] Error: neither md5sum nor md5 is available"; exit 123; }

echo "[test] Help and version..."
"$GPTGEN" --help >/dev/null
"$GPTGEN" --version > ver.txt
if [ -n "$2" ]; then grep -Fqx "$2" ver.txt; else grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' ver.txt; fi
rm -f ver.txt

if command -v parted >/dev/null 2>&1; then
echo "[test] Creating an MSDOS disk image with primary + extended/logical partitions..."
dd if=/dev/zero of=disk.img bs=1M count=64 2>/dev/null
parted -s disk.img -- mktable msdos
parted -s disk.img -- mkpart primary 1MiB 20MiB
parted -s disk.img -- mkpart extended 21MiB 62MiB
parted -s disk.img -- mkpart logical 22MiB 33MiB
parted -s disk.img -- mkpart logical 34MiB 62MiB
parted -s disk.img -- set 1 boot on
parted -s disk.img -- type 1 0x0c || echo "[test] parted too old for 'type'; skipping"
parted -s disk.img -- type 5 0x07 || echo "[test] parted too old for 'type'; skipping"
parted -s disk.img -- type 6 0x83 || echo "[test] parted too old for 'type'; skipping"
original_hash="$(hash_file disk.img)"
original_size="$(size_of disk.img)"; need "size_of disk.img" "$original_size"
if [ "$HEXDUMP_DISK" = "1" ]; then
    command -v xxd >/dev/null 2>&1 || { echo "[test] Error: xxd not found"; exit 123; }
    xxd -a disk.img
fi

echo "[test] Non-destructive conversion..."
"$GPTGEN" --block-size 512 -k disk.img >/dev/null
test "$original_hash" = "$(hash_file disk.img)"
test -f primary.img && test -f secondary.img
rm -f primary.img secondary.img

echo "[test] In-place conversion (-w) with an MBR backup..."
"$GPTGEN" --block-size 512 -k -w -b mbr.img disk.img >/dev/null
test "$original_hash" != "$(hash_file disk.img)"
test "$original_size" = "$(size_of disk.img)"
test ! -e primary.img && test ! -e secondary.img && test -e mbr.img
info="$(parted -s disk.img -- print 2>&1)"
echo "$info"
echo "$info" | grep -Fqs 'Error' && exit 1
echo "$info" | grep -Eqs 'Partition Table: gpt'
for n in 1 2 3; do echo "$info" | grep -Eqs "^[[:space:]]*${n}[[:space:]]"; done
for n in 4 5 6; do echo "$info" | grep -Eqs "^[[:space:]]*${n}[[:space:]]" && exit 1; done
rm -f mbr.img

echo "[test] Dry-run (-n) writes nothing, and validates the backup destination..."
rm -f disk.img primary.img secondary.img drybak.img
dd if=/dev/zero of=disk.img bs=1M count=64 2>/dev/null
parted -s disk.img -- mktable msdos
parted -s disk.img -- mkpart primary 1MiB 20MiB
dry_hash="$(hash_file disk.img)"
"$GPTGEN" --block-size 512 -k -n -b drybak.img disk.img >/dev/null
test "$dry_hash" = "$(hash_file disk.img)"
ok test ! -e primary.img; ok test ! -e secondary.img; ok test ! -e drybak.img
if "$GPTGEN" --block-size 512 -n -b disk.img disk.img >/dev/null 2>&1; then exit 1; fi
if "$GPTGEN" --block-size 512 -n -b ./primary.img disk.img >/dev/null 2>&1; then exit 1; fi

echo "[test] Non-multiple entry count (-c 33)..."
"$GPTGEN" --block-size 512 -k -c 33 disk.img >/dev/null
test "$(size_of primary.img)" = "5632"
test "$(size_of secondary.img)" = "5120"
test "$(dd if=secondary.img bs=1 skip=4608 count=8 2>/dev/null)" = "EFI PART"
rm -f primary.img secondary.img

echo "[test] keepmbr (-m) preserves sector 0 (also checked by gptgen)..."
mbr_hash="$(dd if=disk.img bs=512 count=1 2>/dev/null | hash_stdin)"; need "mbr hash" "$mbr_hash"
"$GPTGEN" --block-size 512 -k -m -w disk.img >/dev/null
test "$mbr_hash" = "$(dd if=disk.img bs=512 count=1 2>/dev/null | hash_stdin)"
test "$(dd if=disk.img bs=1 skip=512 count=8 2>/dev/null)" = "EFI PART"
else
    echo "[test] parted not found - skipping the parted-based scenarios"
fi

echo "[test] Invalid arguments are rejected..."
for bad in "--progress --no-progress" "--verify-only -b mbr.img" "--verify-only -w" "--output-dir imgout -w"; do
    if "$GPTGEN" $bad reg.img >/dev/null 2>&1; then exit 1; fi
done
for bad in "-c 0" "-c 99999" "--count=0" "--write=yes" "--block-size 1000" "--block-size 513"; do
    if "$GPTGEN" $bad disk.img >/dev/null 2>&1; then exit 1; fi
done
if "$GPTGEN" /nonexistent-gptgen-test-device </dev/null >/dev/null 2>&1; then exit 1; fi
if "$GPTGEN" </dev/null >/dev/null 2>&1; then exit 1; fi

echo "[test] Regression suite (dd-built images, no parted needed)..."
mkimg reg.img 65536
put reg.img 446 "$E_NORMAL"
put reg.img 510 "$SIG"
"$GPTGEN" --block-size 512 --capacity 131072 -n reg.img </dev/null >/dev/null
"$GPTGEN" --block-size=512 --capacity=131072 --dry-run reg.img </dev/null >/dev/null

echo "[test] Minimum size boundary: 67 rejected, 68 accepted, usable range valid..."
dd if=/dev/zero of=min67.img bs=512 count=67 2>/dev/null
put min67.img 510 "$SIG"
if "$GPTGEN" --block-size 512 -n min67.img </dev/null >/dev/null 2>&1; then exit 1; fi
mkimg min68.img 34
put min68.img 510 "$SIG"
"$GPTGEN" --block-size 512 --capacity 68 -w -k min68.img </dev/null >/dev/null
test "$(byte_at min68.img 552)" = "34"
test "$(byte_at min68.img 560)" = "34"

echo "[test] Zero-length partition is rejected..."
mkimg zero.img 65536
put zero.img 446 "$E_ZERO"; put zero.img 510 "$SIG"
if "$GPTGEN" --block-size 512 -n zero.img </dev/null >/dev/null 2>&1; then exit 1; fi

echo "[test] Two extended entries in one table are rejected..."
mkimg twoext.img 65536
put twoext.img 446 "$E_EXT"; put twoext.img 462 "$E_LINK"; put twoext.img 510 "$SIG"
if "$GPTGEN" --block-size 512 -n twoext.img </dev/null >/dev/null 2>&1; then exit 1; fi

echo "[test] EBR cycle is rejected (entries at +446/+462, not +0/+16)..."
mkimg cyc.img 65536
put cyc.img 446 "$E_EXT"; put cyc.img 510 "$SIG"
put cyc.img 1049022 "$E_LOG"
put cyc.img 1049038 "$E_LINK"
put cyc.img 1049086 "$SIG"
if "$GPTGEN" --block-size 512 -n cyc.img </dev/null >/dev/null 2>&1; then exit 1; fi

echo "[test] Backup may not target the source or the output images..."
reg_before="$(hash_file reg.img)"
if "$GPTGEN" --block-size 512 -b reg.img reg.img </dev/null >/dev/null 2>&1; then exit 1; fi
test "$reg_before" = "$(hash_file reg.img)"
for p in primary.img ./primary.img sub/../primary.img secondary.img; do
    if "$GPTGEN" --block-size 512 -b "$p" reg.img </dev/null >/dev/null 2>&1; then exit 1; fi
done
test ! -e primary.img && test ! -e secondary.img

echo "[test] Existing backup needs --force..."
put backup.img 0 '\0000'
if "$GPTGEN" --block-size 512 -b backup.img reg.img </dev/null >/dev/null 2>&1; then exit 1; fi
"$GPTGEN" --block-size 512 --force -b backup.img reg.img </dev/null >/dev/null
dd if=reg.img of=first.img bs=512 count=1 2>/dev/null
test "$(hash_file backup.img)" = "$(hash_file first.img)"
rm -f primary.img secondary.img

echo "[test] --capacity must agree with the medium size..."
for cap in 4096 1000000 36028797018964068; do
    if "$GPTGEN" --block-size 512 --capacity "$cap" -w -k reg.img </dev/null >/dev/null 2>&1; then exit 1; fi
done
test "$reg_before" = "$(hash_file reg.img)"

echo "[test] --disk-guid: round trip, strict syntax, zero GUID rejected..."
"$GPTGEN" --block-size 512 --disk-guid EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 \
    -n reg.img </dev/null | grep -Fqs 'EBD0A0A2-B9E5-4433-87C0-68B6B72699C7'
for bad in bogus 'EBD0A0A2-B9E5-4433-87C0-68B6B72699C7X' ' EBD0A0A2-B9E5-4433-87C0-68B6B72699C' \
           'EBD0A0A2- B9E5-4433-87C0-68B6B72699C' 00000000-0000-0000-0000-000000000000; do
    if "$GPTGEN" --block-size 512 --disk-guid "$bad" -n reg.img </dev/null >/dev/null 2>&1; then exit 1; fi
done

echo "[test] 4Kn conversion + read-back verification..."
mkimg kn4.img 65536
put kn4.img 446 "$E_4KN"; put kn4.img 510 "$SIG"
"$GPTGEN" --block-size 4096 --capacity 16384 -w -k kn4.img </dev/null >/dev/null
test "$(dd if=kn4.img bs=1 skip=4096 count=8 2>/dev/null)" = "EFI PART"
"$GPTGEN" --block-size 4096 --capacity 16384 --verify-only kn4.img </dev/null >/dev/null
if "$GPTGEN" --block-size 512 --verify-only reg.img </dev/null >/dev/null 2>&1; then exit 1; fi

echo "[test] Deterministic GUIDs: identical images reproduce byte-for-byte..."
mkimg det1.img 65536
put det1.img 446 "$E_NORMAL"; put det1.img 510 "$SIG"
"$GPTGEN" --block-size 512 -D det1.img </dev/null >/dev/null
det_a="$(hash_file primary.img)"
rm -f primary.img secondary.img
mkimg det2.img 65536
put det2.img 446 "$E_NORMAL"; put det2.img 510 "$SIG"
"$GPTGEN" --block-size 512 -D det2.img </dev/null >/dev/null
test "$det_a" = "$(hash_file primary.img)"
rm -f primary.img secondary.img
put det2.img 446 "$E_NORMAL2"
"$GPTGEN" --block-size 512 -D det2.img </dev/null >/dev/null
test "$det_a" != "$(hash_file primary.img)"
rm -f primary.img secondary.img

echo "[test] Random GUIDs differ between runs..."
"$GPTGEN" --block-size 512 det1.img </dev/null >/dev/null
rnd1="$(hash_file primary.img)"
rm -f primary.img secondary.img
"$GPTGEN" --block-size 512 det1.img </dev/null >/dev/null
test "$rnd1" != "$(hash_file primary.img)"
rm -f primary.img secondary.img

echo "[test] -D with --disk-guid is reproducible and honours the given GUID..."
"$GPTGEN" --block-size 512 -D --disk-guid EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 \
    -n det1.img </dev/null > plan.txt
grep -Fqs 'EBD0A0A2-B9E5-4433-87C0-68B6B72699C7' plan.txt
rm -f plan.txt
"$GPTGEN" --block-size 512 -D --disk-guid EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 \
  det1.img </dev/null >/dev/null
mix="$(hash_file primary.img)"
rm -f primary.img secondary.img plan.txt
"$GPTGEN" --block-size 512 -D --disk-guid EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 \
    det1.img </dev/null >/dev/null
test "$mix" = "$(hash_file primary.img)"
rm -f primary.img secondary.img

echo "[test] Overlay type warns and requires confirmation..."
mkimg ovf.img 65536
put ovf.img 446 "$E_OVERLAY"; put ovf.img 510 "$SIG"
"$GPTGEN" --block-size 512 -n ovf.img </dev/null 2>&1 | grep -Fqs 'disk overlay'
rm -f primary.img secondary.img

echo "[test] --linux-guid and --no-verify are accepted..."
"$GPTGEN" --block-size 512 --linux-guid -n reg.img </dev/null >/dev/null
"$GPTGEN" --block-size 512 --no-verify -w -k reg.img </dev/null >/dev/null
# verify-only audits the table written with --no-verify
"$GPTGEN" --block-size 512 --verify-only reg.img </dev/null >/dev/null
echo "[test] Image mode writes the MBR backup too..."
mkimg api.img 65536
put api.img 446 "$E_NORMAL"; put api.img 510 "$SIG"
"$GPTGEN" --block-size 512 -k -b mbr.img api.img </dev/null >/dev/null
ok test -f mbr.img
ok test -f primary.img
rm -f mbr.img primary.img secondary.img
echo "[test] --disk-guid without -D keeps partition GUIDs random..."
"$GPTGEN" --block-size 512 --disk-guid EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 api.img </dev/null >/dev/null
g_a="$(hash_file primary.img)"
rm -f primary.img secondary.img
"$GPTGEN" --block-size 512 --disk-guid EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 api.img </dev/null >/dev/null
test "$g_a" != "$(hash_file primary.img)"
rm -f primary.img secondary.img api.img

rm -f $IMAGES
echo "[test] --quiet, --disk-guid=-X, capacity --force, 64KiB blocks..."
mkimg q.img 65536
put q.img 446 "$E_NORMAL"; put q.img 510 "$SIG"
"$GPTGEN" --block-size 512 --quiet -n q.img </dev/null >/dev/null
if "$GPTGEN" --block-size 512 --disk-guid=-X -n q.img </dev/null >/dev/null 2>&1; then exit 1; fi
if "$GPTGEN" --block-size 512 --capacity 131071 -w -k q.img </dev/null >/dev/null 2>&1; then exit 1; fi
"$GPTGEN" --block-size 512 --capacity 131071 --force -w -k q.img </dev/null >/dev/null
"$GPTGEN" --block-size 512 --verify-only --capacity 131071 q.img </dev/null >/dev/null
mkimg big.img 65536
put big.img 510 "$SIG"
"$GPTGEN" --block-size 65536 --capacity 1024 -n big.img </dev/null >/dev/null
rm -f q.img big.img primary.img secondary.img

echo "[test] --output-dir, --log-file, progress, staged verify..."
mkimg outdir.img 65536
put outdir.img 446 "$E_NORMAL"; put outdir.img 510 "$SIG"
rm -rf imgout
"$GPTGEN" --block-size 512 --no-progress --output-dir imgout --log-file audit.log outdir.img </dev/null >/dev/null
ok test -f imgout/primary.img
ok test -f imgout/secondary.img
ok test ! -e primary.img
ok grep -Fqs 'verify primary header: ok' audit.log
ok grep -Fqs 'verify boot sector: ok' audit.log
if "$GPTGEN" --block-size 512 -w --output-dir imgout outdir.img </dev/null >/dev/null 2>&1; then exit 1; fi
if "$GPTGEN" --block-size 512 --verify-only --output-dir imgout outdir.img </dev/null >/dev/null 2>&1; then exit 1; fi
"$GPTGEN" --block-size 512 --no-progress -w -k --log-file write.log outdir.img </dev/null >/dev/null
"$GPTGEN" --block-size 512 --verify-only outdir.img </dev/null > audit_plan.txt
ok grep -Fqs '[ok]   primary header' audit_plan.txt
ok grep -Fqs '[ok]   boot sector' audit_plan.txt
ok grep -Fqs 'verify disk GUID: ok' write.log
# corrupt the backup header CRC field on the medium: LBA 131071, byte 16
printf '\377' | dd of=outdir.img bs=1 seek=$((131071 * 512 + 16)) conv=notrunc 2>/dev/null
if "$GPTGEN" --block-size 512 --verify-only outdir.img </dev/null > audit_bad.txt 2>&1; then exit 1; fi
ok grep -Fqs 'backup header' audit_bad.txt
rm -rf imgout
rm -f outdir.img audit.log write.log audit_plan.txt audit_bad.txt primary.img secondary.img

echo "[test] Destination guards, skip stages and quiet parsing..."
mkimg keepmbr.img 34
put keepmbr.img 510 "$SIG"
mkdir -p imgout
if "$GPTGEN" --block-size 512 --capacity 68 -b imgout keepmbr.img </dev/null >/dev/null 2>&1; then exit 1; fi
if "$GPTGEN" --block-size 512 --capacity 68 --log-file imgout -n keepmbr.img </dev/null >/dev/null 2>&1; then exit 1; fi
rm -rf imgout
"$GPTGEN" --block-size 512 --capacity 68 -m -k keepmbr.img </dev/null > keepmbr.txt
ok grep -Fqs '[skip] boot sector' keepmbr.txt
rm -f primary.img secondary.img
"$GPTGEN" --block-size 512 --capacity 68 -m -w -k keepmbr.img </dev/null >/dev/null
"$GPTGEN" --block-size 512 --verify-only keepmbr.img </dev/null > keepmbr.txt
ok grep -Fqs '[skip] boot sector' keepmbr.txt
mkimg quiet.img 65536
put quiet.img 446 "$E_NORMAL"; put quiet.img 510 "$SIG"
"$GPTGEN" --block-size 512 --quiet -c 128 -c 128 -n quiet.img </dev/null 2> quiet.txt >/dev/null
ok test ! -s quiet.txt
"$GPTGEN" --block-size 512 -c 128 -c 128 -n quiet.img </dev/null 2> loud.txt >/dev/null
ok grep -Fqs 'given more than once' loud.txt
rm -f keepmbr.img keepmbr.txt quiet.img quiet.txt loud.txt primary.img secondary.img
echo "[test] Durable images, --force backup overwrite, dry-run output dir..."
mkimg dur.img 65536
put dur.img 446 "$E_NORMAL"; put dur.img 510 "$SIG"
"$GPTGEN" --block-size 512 -k dur.img </dev/null >/dev/null
ok test -f primary.img
ok test ! -e primary.img."$$".tmp
ok test ! -e secondary.img."$$".tmp
rm -f primary.img secondary.img
"$GPTGEN" --block-size 512 -k -b force.img dur.img </dev/null >/dev/null
rm -f primary.img secondary.img
put force.img 0 '\0377'
"$GPTGEN" --block-size 512 --force -k -b force.img dur.img </dev/null >/dev/null
dd if=dur.img of=force2.img bs=512 count=1 2>/dev/null
ok test "$(hash_file force.img)" = "$(hash_file force2.img)"
rm -f primary.img secondary.img force.img force2.img
rm -rf nodir
"$GPTGEN" --block-size 512 -n --output-dir nodir dur.img </dev/null >/dev/null
ok test ! -e nodir
rm -f dur.img
echo "[test] -D --disk-guid reproducibility through --output-dir..."
mkimg od1.img 65536
put od1.img 446 "$E_NORMAL"; put od1.img 510 "$SIG"
rm -rf imgout
"$GPTGEN" --block-size 512 -k -D --disk-guid EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 --output-dir imgout od1.img </dev/null >/dev/null
h1="$(hash_file imgout/primary.img)"; h2s="$(hash_file imgout/secondary.img)"
rm -rf imgout
"$GPTGEN" --block-size 512 -k -D --disk-guid EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 --output-dir imgout od1.img </dev/null >/dev/null
test "$h1" = "$(hash_file imgout/primary.img)"
test "$h2s" = "$(hash_file imgout/secondary.img)"
rm -rf imgout; rm -f od1.img
echo "[test] Success! All tests passed."
