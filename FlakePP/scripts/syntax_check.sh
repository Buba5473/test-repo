#!/usr/bin/env bash
# syntax_check.sh — syntax check for Flake++ sources.
#
# Walks the project tree, dispatches each source file to an appropriate
# syntax check (compiler -fsyntax-only / bash -n / python ast.parse) and
# writes a detailed report to a log file.  Checks run in a bounded pool
# of background jobs (see --jobs); per-file results travel back through
# .status/.report files, and the final log is concatenated in sorted
# order, so it is deterministic regardless of job scheduling.
#
# Requirements:
#   bash >= 4.4 (wait -n, empty "${arr[@]}" under set -u, BASHPID).
#   GCC or Clang only: -fsyntax-only and the -m* ISA flags are GNU/Clang
#   options, MSVC (cl.exe) is NOT supported.
#
# Usage:
#   ./syntax_check.sh [options]
#
# Options:
#   -r, --root DIR     Project root directory (default: current dir)
#   -o, --out FILE     Output log file (default: syntax_check.log)
#   -j, --jobs N       Parallel check jobs (default: number of CPUs)
#   -H, --headers      Also check standalone header files
#   -v, --verbose      Print per-file status (and FAIL dumps) to stderr
#   -h, --help         Show this help
#
# Exit code:
#   0 — all checks passed
#   1 — at least one check failed
#   2 — configuration error (bad args, missing compiler, bash too old)
#
# Notes:
#   * find runs without -L: symlinked directories are not descended into
#     (no cycles); symlinked files are type 'l' and are not checked.
#   * Uppercase extensions .C / .H are honoured (GCC convention: C++).
set -uo pipefail   # no -e on purpose: one failing check must not kill the run

# Fail fast with a clear message instead of dying later with
# "unbound variable" on e.g. macOS /bin/bash 3.2.
if (( BASH_VERSINFO[0] < 4 || ( BASH_VERSINFO[0] == 4 && BASH_VERSINFO[1] < 4 ) )); then
    echo "error: bash >= 4.4 required (running $BASH_VERSION)" >&2
    exit 2
fi

usage() {
    cat <<'EOF'
Usage: syntax_check.sh [options]

Options:
  -r, --root DIR     Project root directory (default: current dir)
  -o, --out FILE     Output log file (default: syntax_check.log)
  -j, --jobs N       Parallel check jobs (default: number of CPUs)
  -H, --headers      Also check standalone header files
  -v, --verbose      Print per-file status (and FAIL dumps) to stderr
  -h, --help         Show this help

Exit code:
  0 — all checks passed
  1 — at least one check failed
  2 — configuration error (bad args, missing compiler, bash too old)
EOF
}

# ---------------------------------------------------------------- args ----
ROOT="."
OUT="syntax_check.log"
CHECK_HEADERS=0
VERBOSE=0
JOBS="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"

need_arg() {   # need_arg OPTION REST... — OPTION must carry a value
    [[ $# -ge 2 ]] || { echo "error: $1 requires an argument" >&2; exit 2; }
}
while [[ $# -gt 0 ]]; do
    case "$1" in
        -r|--root)    need_arg "$@"; ROOT="$2"; shift 2 ;;
        -o|--out)     need_arg "$@"; OUT="$2";  shift 2 ;;
        -j|--jobs)    need_arg "$@"; JOBS="$2"; shift 2 ;;
        -H|--headers) CHECK_HEADERS=1; shift ;;
        -v|--verbose) VERBOSE=1; shift ;;
        -h|--help)    usage; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] \
    || { echo "error: --jobs expects a positive integer, got: $JOBS" >&2; exit 2; }

# A trailing slash would break the "${file#"$ROOT"/}" prefix strip below
# (the "/path//" pattern never matches), silently disabling the per-file
# SIMD flags; normalise it away.
ROOT="${ROOT%/}"
[[ -n "$ROOT" ]] || ROOT="/"
[[ -d "$ROOT" ]] || { echo "error: not a directory: $ROOT" >&2; exit 2; }

# Fail early if the log cannot be created (missing dir, permissions).
OUT_DIR="$(dirname "$OUT")"
[[ -d "$OUT_DIR" ]] || mkdir -p "$OUT_DIR" 2>/dev/null \
    || { echo "error: cannot create log directory: $OUT_DIR" >&2; exit 2; }
: > "$OUT" 2>/dev/null || { echo "error: cannot write log file: $OUT" >&2; exit 2; }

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
[[ -n "${CC:-}"  ]] || { echo "error: no C compiler found (set \$CC)"   >&2; exit 2; }
[[ -n "${CXX:-}" ]] || { echo "error: no C++ compiler found (set \$CXX)" >&2; exit 2; }
# Split once so CC="gcc -m32"-style values (compiler + built-in args)
# work everywhere; the word splitting here is intentional.
# shellcheck disable=SC2206
CC_CMD=( $CC )
# shellcheck disable=SC2206
CXX_CMD=( $CXX )
HAS_PY=0
command -v python3 >/dev/null 2>&1 && HAS_PY=1

# --------------------------------------------------------------- flags ----
# Public headers live in include/ and are included as "flakepp/x.hpp";
# same-directory includes (e.g. wma_lossless_common.hpp, test_util.hpp)
# resolve implicitly via the quoting rule.
INCLUDES=( "-I${ROOT}/include" )

# Single source of truth within this script; cross-checked against CMake
# below.
SCRIPT_CXX_STD=23
SCRIPT_C_STD=11

# Build-metadata macros are string literals in CMake
# (add_compile_definitions(FLAKEPP_GIT_HASH="...")); quote them here too
# so the #ifdef paths in build_info.cpp get exercised.
BASE_COMMON=(
    -DFLAKEPP_GIT_HASH='"abc1234"'
    -DFLAKEPP_BUILD_DATE='"1970-01-01"'
)
# Intermediate decoders: mirror the default CMake options (all ON).
# FLAKEPP_USE_MIMALLOC / FLAKEPP_HAVE_UCHARDET are deliberately NOT
# defined: those #if branches include <mimalloc.h> / <uchardet.h>,
# which may be absent on a syntax-check-only machine.
BASE_COMMON+=(
    -DFLAKEPP_HAVE_ALAC -DFLAKEPP_HAVE_WAVPACK -DFLAKEPP_HAVE_MONKEY
    -DFLAKEPP_HAVE_WMA -DFLAKEPP_HAVE_TTA -DFLAKEPP_HAVE_DSD
    -DFLAKEPP_HAVE_SHORTEN -DFLAKEPP_HAVE_TAK -DFLAKEPP_HAVE_BONK
)
BASE_CXX=( "${BASE_COMMON[@]}" "-std=c++${SCRIPT_CXX_STD}" )
BASE_C=(   "${BASE_COMMON[@]}" "-std=c${SCRIPT_C_STD}" )
BASE_BOTH=()

# Mirror CMake's check_c_source_compiles: define only what this compiler
# actually accepts, so the pre-check validates the SAME configuration the
# real build uses (SimdDispatch.cmake gates dispatch.cpp on these macros).
simd_probe() {   # $1 = -m flag(s), $2 = header, $3 = probe body
    # $1 is intentionally unquoted: multiple -m flags must word-split.
    # shellcheck disable=SC2086
    printf '#include <%s>\nint main(void){%s;return 0;}\n' "$2" "$3" \
        | "${CC_CMD[@]}" $1 -fsyntax-only -x c - >/dev/null 2>&1
}
case "$("${CC_CMD[@]}" -dumpmachine 2>/dev/null)" in
    *x86_64*|*amd64*|*i[3-6]86*|*x86*)
        SIMD_X86=1
        if simd_probe "-msse4.1" smmintrin.h \
            '__m128i x=_mm_setzero_si128();(void)x'; then
            BASE_BOTH+=( -DFLAKEPP_HAVE_sse41 )
        fi
        if simd_probe "-mavx2 -mfma" immintrin.h \
            '__m256i x=_mm256_setzero_si256();(void)x'; then
            BASE_BOTH+=( -DFLAKEPP_HAVE_avx2 )
        fi
        if simd_probe "-mavx512f -mavx512bw -mavx512vl" immintrin.h \
            '__m512i x=_mm512_setzero_si512();(void)x'; then
            BASE_BOTH+=( -DFLAKEPP_HAVE_avx512 )
        fi ;;
    *) SIMD_X86=0 ;;
esac
# FLAKEPP_HAVE_SIMD is defined only when at least one ISA probe passed —
# the same rule SimdDispatch.cmake uses — so dispatch.cpp is pre-checked
# in the configuration the real build would actually use.
if (( ${#BASE_BOTH[@]} )); then
    BASE_BOTH=( -DFLAKEPP_HAVE_SIMD "${BASE_BOTH[@]}" )
    BASE_C+=(   "${BASE_BOTH[@]}" )
    BASE_CXX+=( "${BASE_BOTH[@]}" )
fi

# -Wno-pragma-once-outside-header is only useful if the compiler knows it.
# Unknown -Wno-* options are normally ignored silently (and -Wno-error
# guards the rest), but some versions report them once another diagnostic
# appears; probe with a forced #warning so such noise is detected and the
# flag dropped instead of polluting logs.
HDR_WARN_FLAG=()
_probe_out="$(printf '#warning probe\nint main(void){return 0;}\n' \
    | "${CXX_CMD[@]}" -fsyntax-only -Wall -Wno-pragma-once-outside-header \
        -x c++ - 2>&1)"
if [[ "$_probe_out" != *"unknown warning option"* \
   && "$_probe_out" != *"unrecognized command-line option"* \
   && "$_probe_out" != *"unknown argument"* ]]; then
    HDR_WARN_FLAG=( -Wno-pragma-once-outside-header )
fi

# --------------------------------------------------- config cross-check ---
# This script hardcodes the standards CMake passes to the real build.
# Verify the two agree instead of trusting a comment: a drift here makes
# the cheap pre-check validate a different language mode than ships.
# awk picks the value field, so digits in a trailing comment
# ("set(CMAKE_CXX_STANDARD 23) # since 2320") cannot corrupt the number.
if [[ -f "$ROOT/CMakeLists.txt" ]]; then
    _cmake_cxx_std="$(grep -m1 -E '^[[:space:]]*set\(CMAKE_CXX_STANDARD[[:space:]]' \
        "$ROOT/CMakeLists.txt" | awk '{print $2}' | tr -cd '0-9')"
    if [[ -n "$_cmake_cxx_std" && "$_cmake_cxx_std" != "$SCRIPT_CXX_STD" ]]; then
        echo "error: CMAKE_CXX_STANDARD=$_cmake_cxx_std but syntax_check uses c++$SCRIPT_CXX_STD" >&2
        exit 2
    fi
    _cmake_c_std="$(grep -m1 -E '^[[:space:]]*set\(CMAKE_C_STANDARD[[:space:]]' \
        "$ROOT/CMakeLists.txt" | awk '{print $2}' | tr -cd '0-9')"
    if [[ -n "$_cmake_c_std" && "$_cmake_c_std" != "$SCRIPT_C_STD" ]]; then
        echo "error: CMAKE_C_STANDARD=$_cmake_c_std but syntax_check uses c$SCRIPT_C_STD" >&2
        exit 2
    fi
fi

# ------------------------------------------------------------- log init ---
{
    echo "=== Flake++ syntax check ==="
    echo "Date:  $(date -Iseconds 2>/dev/null || date)"
    echo "Root:  $(cd "$ROOT" && pwd)"
    echo "CC:    ${CC_CMD[*]} ($("${CC_CMD[@]}"   --version 2>/dev/null | head -n1))"
    echo "CXX:   ${CXX_CMD[*]} ($("${CXX_CMD[@]}" --version 2>/dev/null | head -n1))"
    echo "Mode:  translation units$( [[ $CHECK_HEADERS -eq 1 ]] && echo ' + headers' ), jobs=$JOBS"
    echo "Note:  FLAKEPP_USE_MIMALLOC / FLAKEPP_HAVE_UCHARDET intentionally undefined"
    echo "==="
    echo
} >> "$OUT"

# ------------------------------------------------------------- helpers ----
TMPDIR_LOCAL=$(mktemp -d "${TMPDIR:-/tmp}/flakepp-syntax-check.XXXXXX") \
    || { echo "error: mktemp failed" >&2; exit 2; }
trap '[[ -n "${TMPDIR_LOCAL:-}" ]] && rm -rf "$TMPDIR_LOCAL"' EXIT

# NUL-safe sort when available (GNU/BSD); plain order otherwise.
SORT_Z=( cat )
sort -z </dev/null >/dev/null 2>&1 && SORT_Z=( sort -z )

# run_check FILE LOG REL — returns 0 when the file parses cleanly.
run_check() {
    local file="$1" log="$2" rel="$3"
    local ext="${file##*.}"
    local extra=()
    # Per-ISA flags exactly as cmake/SimdDispatch.cmake sets them.
    if [[ "${SIMD_X86:-0}" -eq 1 ]]; then
        case "$rel" in
            src/simd/sse41.cpp)  extra+=( -msse4.1 ) ;;
            src/simd/avx2.cpp)   extra+=( -mavx2 -mfma -mbmi -mbmi2 ) ;;
            src/simd/avx512.cpp) extra+=( -mavx512f -mavx512bw -mavx512vl
                                           -mavx512dq -mavx512cd
                                           -mfma -mbmi -mbmi2 ) ;;
            src/simd/scalar.cpp)
                # -fno-tree-vectorize is the GCC spelling; clang accepts it
                # and additionally gets its native pair.  Mirrors CMake.
                extra+=( -fno-tree-vectorize )
                if [[ "$CXX" == *clang* ]]; then
                    extra+=( -fno-vectorize -fno-slp-vectorize )
                fi ;;
        esac
    fi
    case "$ext" in
        cpp|cc|cxx|C)
            "${CXX_CMD[@]}" -fsyntax-only -Wno-error "${extra[@]}" \
                "${INCLUDES[@]}" "${BASE_CXX[@]}" \
                "$file" >"$log" 2>&1
            return $?
            ;;
        c)
            "${CC_CMD[@]}" -fsyntax-only -Wno-error "${extra[@]}" \
                "${INCLUDES[@]}" "${BASE_C[@]}" \
                "$file" >"$log" 2>&1
            return $?
            ;;
        hpp|H)
            "${CXX_CMD[@]}" -fsyntax-only -Wno-error "${extra[@]}" \
                "${INCLUDES[@]}" "${BASE_CXX[@]}" "${HDR_WARN_FLAG[@]}" \
                -x c++-header "$file" >"$log" 2>&1
            return $?
            ;;
        h)
            # Try C first; on failure keep its diagnostics and retry as
            # C++, appending the second attempt so BOTH are visible when
            # the header ultimately fails.
            if "${CC_CMD[@]}" -fsyntax-only -Wno-error "${extra[@]}" \
                "${INCLUDES[@]}" "${BASE_C[@]}" \
                -x c-header "$file" >"$log" 2>&1; then
                return 0
            fi
            local cxx_log="$log.cxx"
            if "${CXX_CMD[@]}" -fsyntax-only -Wno-error "${extra[@]}" \
                "${INCLUDES[@]}" "${BASE_CXX[@]}" "${HDR_WARN_FLAG[@]}" \
                -x c++-header "$file" >"$cxx_log" 2>&1; then
                : > "$log"      # C++ view passed: discard the C noise
                return 0
            fi
            { echo; echo "=== retry as C++ (c++-header) ==="; cat "$cxx_log"; } >> "$log"
            return 1
            ;;
        sh)
            bash -n "$file" >"$log" 2>&1
            return $?
            ;;
        py)
            python3 -c \
                'import ast,sys; ast.parse(open(sys.argv[1],encoding="utf-8",errors="replace").read())' \
                "$file" >"$log" 2>&1
            return $?
            ;;
        *)
            # Defensive: check_one filters extensions, but a future
            # FIND_PATTERNS addition must never produce a silent PASS.
            echo "unsupported extension: .$ext" >"$log"
            return 1
            ;;
    esac
}

# check_one FILE — runs in a background subshell; results travel back via
# .status (one word) and .report (ready-made log block) files, because
# counters cannot cross a fork.
check_one() {
    local file="$1"
    local rel="${file#"$ROOT"/}"
    local ext="${file##*.}"
    # BASHPID+$RANDOM suffix: unique per worker AND immune both to
    # tr('/: '->'___') collisions and to PID recycling.
    local safe
    safe="$(printf '%s' "$rel" | tr '/: ' '___')-$BASHPID-$RANDOM"
    local raw_log="$TMPDIR_LOCAL/$safe.raw"
    local report="$TMPDIR_LOCAL/$safe.report"
    local status="$TMPDIR_LOCAL/$safe.status"
    local kind
    case "$ext" in
        cpp|cc|cxx|C) kind="c++" ;;
        c)            kind="c" ;;
        hpp|H)
            [[ $CHECK_HEADERS -eq 1 ]] && kind="c++-header" \
                || { echo "SKIP" > "$status"; return 0; } ;;
        h)
            [[ $CHECK_HEADERS -eq 1 ]] && kind="c-header" \
                || { echo "SKIP" > "$status"; return 0; } ;;
        sh)           kind="bash" ;;
        py)
            [[ $HAS_PY -eq 1 ]] && kind="python" \
                || { echo "SKIP" > "$status"; return 0; } ;;
        *)            echo "SKIP" > "$status"; return 0 ;;
    esac

    if run_check "$file" "$raw_log" "$rel"; then
        echo "PASS" > "$status"
        printf '[PASS] %s (%s)\n' "$rel" "$kind" > "$report"
        [[ $VERBOSE -eq 1 ]] && printf 'PASS %s (%s)\n' "$rel" "$kind" >&2
    else
        echo "FAIL" > "$status"
        {
            printf '[FAIL] %s (%s)\n' "$rel" "$kind"
            [[ -s "$raw_log" ]] && sed 's/^/    | /' "$raw_log"
            echo
        } > "$report"
        if [[ $VERBOSE -eq 1 ]]; then
            printf 'FAIL %s (%s)\n' "$rel" "$kind" >&2
            [[ -s "$raw_log" ]] && sed 's/^/    | /' "$raw_log" >&2
        fi
    fi
    return 0
}

# --------------------------------------------------------------- walk -----
echo "Scanning $ROOT (jobs: $JOBS) ..." >&2
echo "Log:      $OUT"                      >&2

FIND_PATTERNS=(
    -name '*.cpp' -o -name '*.cc'  -o -name '*.cxx' -o -name '*.C'
    -o -name '*.c'
    -o -name '*.sh'
    -o -name '*.py'
)
if [[ $CHECK_HEADERS -eq 1 ]]; then
    FIND_PATTERNS+=( -o -name '*.h' -o -name '*.hpp' -o -name '*.H' )
fi

FILE_LIST="$TMPDIR_LOCAL/files.list"
FIND_ERR="$TMPDIR_LOCAL/find.err"
# Materialise the list so a failing find (permissions, vanished dirs) is
# reported instead of silently producing an empty check run.
find "$ROOT" -type f \( "${FIND_PATTERNS[@]}" \) \
    -not -name '*.bak'    -not -name '*.bak.*' \
    -not -name '*.orig'   -not -name '*.rej' \
    -not -name '*.moc' \
    -not -path '*/build/*' \
    -not -path '*/build-*/*' \
    -not -path '*/.git/*' \
    -not -path '*/.vs/*' \
    -not -path '*/CMakeFiles/*' \
    -not -path '*/_deps/*' \
    -not -path '*/cmake-build-*/*' \
    -not -path '*/node_modules/*' \
    -print0 > "$FILE_LIST" 2> "$FIND_ERR"
if [[ -s "$FIND_ERR" ]]; then
    echo "warning: find reported problems:" >&2
    sed 's/^/    | /' "$FIND_ERR" >&2
fi
if [[ ! -s "$FILE_LIST" ]]; then
    echo "warning: no source files found under $ROOT" >&2
fi

# Bounded worker pool on wait -n (bash >= 4.3).  Unlike an xargs -P pool
# this needs no exporting of functions/variables (arrays cannot be
# exported at all): workers are forked subshells inheriting everything.
running=0
while IFS= read -r -d '' f; do
    check_one "$f" </dev/null &
    running=$(( running + 1 ))
    if (( running >= JOBS )); then
        wait -n 2>/dev/null || true
        running=$(( running - 1 ))
    fi
done < <(LC_ALL=C "${SORT_Z[@]}" < "$FILE_LIST")
wait   # drain the pool

# ---------------------------------------------------------- aggregate ----
# Concatenate per-file reports in sorted order: the log is deterministic
# no matter how the jobs were scheduled.
while IFS= read -r -d '' rep; do
    cat "$rep" >> "$OUT"
done < <(find "$TMPDIR_LOCAL" -maxdepth 1 -name '*.report' -print0 \
          | LC_ALL=C "${SORT_Z[@]}")

TOTAL=0; PASS=0; FAIL=0; SKIP=0
for st in "$TMPDIR_LOCAL"/*.status; do
    [[ -e "$st" ]] || continue
    case "$(cat "$st")" in
        PASS) PASS=$(( PASS + 1 )) ;;
        FAIL) FAIL=$(( FAIL + 1 )) ;;
        SKIP) SKIP=$(( SKIP + 1 )) ;;
    esac
done
TOTAL=$(( PASS + FAIL ))

# ------------------------------------------------------------- summary ----
{
    echo
    echo "=== Summary ==="
    printf 'Checked: %d\n' "$TOTAL"
    printf '  PASS:  %d\n' "$PASS"
    printf '  FAIL:  %d\n' "$FAIL"
    [[ $SKIP -gt 0 ]] && printf '  SKIP:  %d\n' "$SKIP"
    true
} >> "$OUT"
{
    printf '\nChecked: %d  PASS: %d  FAIL: %d' "$TOTAL" "$PASS" "$FAIL"
    [[ $SKIP -gt 0 ]] && printf '  SKIP: %d' "$SKIP"
    printf '\nLog: %s\n' "$OUT"
    true
} >&2
[[ $FAIL -eq 0 ]]
