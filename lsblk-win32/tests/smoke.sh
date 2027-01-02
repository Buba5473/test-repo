#!/usr/bin/env bash
# Регрессия lsblk-win32. Использование: ./tests/smoke.sh ./build-ucrt64-debug/lsblk.exe
# Падение на старте (P0-класс) видно сразу: t() печатает exit-код и hex.
set -uo pipefail
LSBLK="${1:?usage: smoke.sh /path/to/lsblk.exe}"
FAIL=0; T=25
t() { local name="$1"; shift
    local rc=0
    timeout "$T" "$LSBLK" "$@" >/dev/null 2>&1 || rc=$?
    if (( rc == 0 )); then echo "[PASS] $name"
    elif (( rc == 124 )); then echo "[FAIL] $name (HANG, timeout ${T}s)"; FAIL=1
    else echo "[FAIL] $name (exit=$rc hex=0x$(printf %x $rc))"; FAIL=1; fi; }
t "tree default (P0)"
t "merge -M (P0)" -M
t "inverse -s (P0)" -s
t "nodeps -d" -d
t "list -l" -l
t "json -J" -J
t "pairs -P" -P
t "raw -r" -r
t "fs -f" -f
t "topology -t" -t
t "discards -D" -D
t "output-all -O" -O
t "ascii -i" -i
t "sort SIZE" -l -x SIZE
t "sort PARTN" -l -x PARTN
t "sort MAJ" -l -x MAJ
t "filter SIZE" -l --filter 'SIZE > 1024'
t "filter PARTN" -l --filter 'PARTN > 1'
t "exclude minor" -l -e 0
t "exclude maj:min" -l -e 7:0
t "exclude range" -l -e 0-3
t "discard cols" -l -o NAME,DISC-GRAN,DISC-MAX,DISC-ZERO
t "fs cols" -l -o NAME,FSTYPE,FSVER,LABEL,UUID
t "parttype names" -l -o NAME,PARTTYPE,PARTTYPENAME
t "security cols" -l -o NAME,OWNER,GROUP,MODE,WWN
N=$(timeout "$T" "$LSBLK" -l -n 2>/dev/null | wc -l)
if (( N > 0 && N < 10000 )); then echo "[PASS] line count sane ($N)"; else echo "[FAIL] line count: $N"; FAIL=1; fi
if command -v python3 >/dev/null 2>&1; then
    if timeout "$T" "$LSBLK" -J 2>/dev/null | python3 -c 'import json,sys; json.load(sys.stdin)' 2>/dev/null; then
        echo "[PASS] JSON parses"; else echo "[FAIL] JSON invalid"; FAIL=1; fi
    if timeout "$T" "$LSBLK" -J -o NAME,MOUNTPOINTS 2>/dev/null | python3 -c '
import json,sys
d=json.load(sys.stdin)
def walk(ns):
    for b in ns:
        mp=b.get("mountpoints")
        assert mp is None or isinstance(mp,list), mp
        walk(b.get("children",[]) or [])
walk(d.get("blockdevices",[]))
' 2>/dev/null; then echo "[PASS] MOUNTPOINTS is array"; else echo "[FAIL] MOUNTPOINTS not array"; FAIL=1; fi
fi
F=$(timeout "$T" "$LSBLK" -l -n -o FSTYPE 2>/dev/null | grep -c '[^[:space:]]')
if (( F > 0 )); then echo "[PASS] FSTYPE populated ($F)"; else echo "[FAIL] no FSTYPE"; FAIL=1; fi
A=$(timeout "$T" "$LSBLK" -l -n -o NAME,PARTN 2>/dev/null | wc -l)
B=$(timeout "$T" "$LSBLK" -l -n -o NAME,PARTN --filter 'PARTN > 0' 2>/dev/null | wc -l)
if (( B > 0 && B <= A )); then echo "[PASS] PARTN filter keeps rows ($B/$A)"; else echo "[FAIL] PARTN filter $B/$A"; FAIL=1; fi
(( FAIL == 0 )) && echo "=== ALL PASS ===" || echo "=== FAILURES ==="
exit "$FAIL"
