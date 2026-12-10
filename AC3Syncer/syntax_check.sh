#!/usr/bin/env bash
# syntax_check.sh — syntax check for AC3Syncer sources.
#
# Walks the project tree, dispatches each source file to an appropriate
# syntax check, and writes a detailed report to a log file.
#
# Usage:
#   ./syntax_check.sh [options]
#
# Options:
#   -r, --root DIR     Project root directory (default: current dir)
#   -o, --out FILE     Output log file (default: syntax_check.log)
#   -H, --headers      Also check standalone header files
#   -v, --verbose      Print per-file status to stderr as we go
#   -h, --help         Show this help
#
# Exit code:
#   0 — all checks passed
#   1 — at least one check failed
#   2 — configuration error (bad args, missing compiler)

set -uo pipefail

# ---------------------------------------------------------------- args ----

ROOT="."
OUT="syntax_check.log"
CHECK_HEADERS=0
VERBOSE=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        -r|--root)    ROOT="$2"; shift 2 ;;
        -o|--out)     OUT="$2"; shift 2 ;;
        -H|--headers) CHECK_HEADERS=1; shift ;;
        -v|--verbose) VERBOSE=1; shift ;;
        -h|--help)    sed -n '2,20p' "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

[[ -d "$ROOT" ]] || { echo "error: not a directory: $ROOT" >&2; exit 2; }

# ----------------------------------------------------------- compilers ----

if [[ -z "${CC:-}" ]]; then
    for c in gcc cc clang; do
        if command -v "$c" >/dev/null 2>&1; then CC="$c"; break; fi
    done
fi
if [[ -z "${CXX:-}" ]]; then
    for c in g++ c++ clang++; do
        if command -v "$c" >/dev/null 2>&1; then CXX="$c"; break; fi
    done
fi
[[ -n "${CC:-}"  ]] || { echo "error: no C compiler found"  >&2; exit 2; }
[[ -n "${CXX:-}" ]] || { echo "error: no C++ compiler found" >&2; exit 2; }

HAS_PY=0
command -v python3 >/dev/null 2>&1 && HAS_PY=1

# --------------------------------------------------------------- flags ----
INCLUDES=(
    "-I${ROOT}/src"
    "-I${ROOT}/third_party/libaften"
    "-I${ROOT}/third_party/libaften/pcm"
)
# Общие макросы: единый источник для C и C++ (раньше дублировались).
BASE_COMMON=( -DAFTEN_STATIC -DMAX_NUM_THREADS=32 )
BASE_CXX=( "${BASE_COMMON[@]}" -std=c++23 -DAC3SYNCER_VERSION='"0"' )
BASE_C=( "${BASE_COMMON[@]}" -std=c99 -DHAVE_INTTYPES_H )

# Конфигурация ОБЯЗАНА совпадать в C и C++ TU: layout A52Context зависит
# от HAVE_*_THREADS, прототипы SIMD — от HAVE_MMX/SSE/AVX. Копим в одном
# массиве и применяем к обоим, чтобы списки не разъезжались.
BASE_BOTH=()
case "$("${CC}" -dumpmachine 2>/dev/null)" in
    *x86_64*|*amd64*|*i[3-6]86*|*x86*)
        BASE_BOTH+=( -DHAVE_MMX -DHAVE_SSE -DHAVE_SSE2 -DHAVE_SSE3 -DHAVE_AVX )
        SIMD_X86=1 ;;
    *) SIMD_X86=0 ;;
esac
case "$(uname -s 2>/dev/null)" in
    MINGW*|MSYS*|CYGWIN*|Windows_NT)
        BASE_BOTH+=( -DHAVE_WINDOWS_THREADS ) ;;
    *)
        BASE_BOTH+=( -DHAVE_POSIX_THREADS )
        BASE_C+=( -D_POSIX_C_SOURCE=200112L ) ;;
esac
if (( ${#BASE_BOTH[@]} )); then
    BASE_C+=( "${BASE_BOTH[@]}" )
    BASE_CXX+=( "${BASE_BOTH[@]}" )
fi
# ------------------------------------------------------------- log init ---

: > "$OUT"
{
    echo "=== AC3Syncer syntax check ==="
    echo "Date:  $(date -Iseconds 2>/dev/null || date)"
    echo "Root:  $(cd "$ROOT" && pwd)"
    echo "CC:    $CC ($($CC   --version 2>/dev/null | head -n1))"
    echo "CXX:   $CXX ($($CXX --version 2>/dev/null | head -n1))"
    echo "Mode:  translation units$( [[ $CHECK_HEADERS -eq 1 ]] && echo ' + headers' )"
    echo "==="
    echo
} >> "$OUT"

# ------------------------------------------------------------- helpers ----

TOTAL=0; PASS=0; FAIL=0; SKIP=0

TMPDIR_LOCAL=$(mktemp -d) || { echo "error: mktemp failed" >&2; exit 2; }
trap '[[ -n "${TMPDIR_LOCAL:-}" ]] && rm -rf "$TMPDIR_LOCAL"' EXIT

# run_check FILE LOG REL
run_check() {
    local file="$1" log="$2" rel="$3"
    local ext="${file##*.}"
    local extra=()
    [[ "$rel" == third_party/* ]] || extra=( -Wall -Wextra )
    if [[ "${SIMD_X86:-0}" -eq 1 ]]; then
        case "$rel" in
            */sse3_mdct.c) extra+=( -msse2 -msse3 ) ;;
            */sse_*.c)     extra+=( -msse2 ) ;;
            */avx_*.c)     extra+=( -mavx ) ;;
        esac
    fi

    case "$ext" in
        cpp|cc|cxx)
            "${CXX}" -fsyntax-only -Wno-error "${extra[@]}" \
                "${INCLUDES[@]}" "${BASE_CXX[@]}" \
                "$file" >"$log" 2>&1
            ;;
        c)
            "${CC}" -fsyntax-only -Wno-error "${extra[@]}" \
                "${INCLUDES[@]}" "${BASE_C[@]}" \
                "$file" >"$log" 2>&1
            ;;
        hpp)
            "${CXX}" -fsyntax-only -Wno-error "${extra[@]}" \
                "${INCLUDES[@]}" "${BASE_CXX[@]}" -Wno-pragma-once-outside-header -x c++-header \
                "$file" >"$log" 2>&1
            ;;
        h)
            "${CC}" -fsyntax-only -Wno-error "${extra[@]}" \
                "${INCLUDES[@]}" "${BASE_C[@]}" -x c-header \
                "$file" >"$log" 2>&1
            if [[ $? -ne 0 ]]; then
                "${CXX}" -fsyntax-only -Wno-error "${extra[@]}" \
                    "${INCLUDES[@]}" "${BASE_CXX[@]}" -Wno-pragma-once-outside-header -x c++-header \
                    "$file" >"$log" 2>&1
            fi
            ;;
        sh)
            bash -n "$file" >"$log" 2>&1
            ;;
        py)
            python3 -c \
                'import ast,sys; ast.parse(open(sys.argv[1],encoding="utf-8",errors="replace").read())' \
                "$file" >"$log" 2>&1
            ;;
    esac
}

# check_one FILE
check_one() {
    local file="$1"
    local rel="${file#"$ROOT"/}"
    local ext="${file##*.}"
    local log="$TMPDIR_LOCAL/$(printf '%s' "$rel" | tr '/: ' '___').log"
    local kind

    case "$ext" in
        cpp|cc|cxx) kind="c++" ;;
        c)          kind="c" ;;
        hpp)
            [[ $CHECK_HEADERS -eq 1 ]] && kind="c++-header" \
                || { SKIP=$((SKIP+1)); return; } ;;
        h)
            [[ $CHECK_HEADERS -eq 1 ]] && kind="c-header" \
                || { SKIP=$((SKIP+1)); return; } ;;
        sh)         kind="bash" ;;
        py)
            [[ $HAS_PY -eq 1 ]] && kind="python" \
                || { SKIP=$((SKIP+1)); return; } ;;
        *)          SKIP=$((SKIP+1)); return ;;
    esac

    run_check "$file" "$log" "$rel"
    local rc=$?

    TOTAL=$((TOTAL+1))
    if [[ $rc -eq 0 ]]; then
        PASS=$((PASS+1))
        printf '[PASS] %s (%s)\n' "$rel" "$kind" >> "$OUT"
        [[ $VERBOSE -eq 1 ]] && printf 'PASS %s (%s)\n' "$rel" "$kind" >&2
        return 0
    fi

    FAIL=$((FAIL+1))
    {
        printf '[FAIL] %s (%s)\n' "$rel" "$kind"
        [[ -s "$log" ]] && sed 's/^/    | /' "$log"
        echo
    } >> "$OUT"
    [[ $VERBOSE -eq 1 ]] && printf 'FAIL %s (%s)\n' "$rel" "$kind" >&2
    return 1
}

# --------------------------------------------------------------- walk -----

echo "Scanning $ROOT ..." >&2
echo "Log:      $OUT"    >&2

FIND_PATTERNS=(
    -name '*.cpp' -o -name '*.cc'  -o -name '*.cxx'
    -o -name '*.c'
    -o -name '*.sh'
    -o -name '*.py'
)
if [[ $CHECK_HEADERS -eq 1 ]]; then
    FIND_PATTERNS+=( -o -name '*.h' -o -name '*.hpp' )
fi

while IFS= read -r -d '' f; do
    check_one "$f"
done < <(
    find "$ROOT" -type f \( "${FIND_PATTERNS[@]}" \) \
        -not -name '*.bak' \
        -not -path '*/build/*' \
        -not -path '*/build-*/*' \
        -not -path '*/.ac3syncer_backups/*' \
        -not -path '*/.git/*' \
        -not -path '*/.vs/*' \
        -not -path '*/CMakeFiles/*' \
        -not -path '*/_deps/*' \
        -not -path '*/cmake-build-*/*' \
        -print0
)

# ------------------------------------------------------------- summary ----

{
    echo
    echo "=== Summary ==="
    printf 'Checked: %d\n' "$TOTAL"
    printf '  PASS:  %d\n' "$PASS"
    printf '  FAIL:  %d\n' "$FAIL"
    [[ $SKIP -gt 0 ]] && printf '  SKIP:  %d\n' "$SKIP"
} >> "$OUT"

{
    printf '\nChecked: %d  PASS: %d  FAIL: %d' "$TOTAL" "$PASS" "$FAIL"
    [[ $SKIP -gt 0 ]] && printf '  SKIP: %d' "$SKIP"
    printf '\nLog: %s\n' "$OUT"
} >&2

[[ $FAIL -eq 0 ]]