#!/usr/bin/env bash
# syntax_check.sh — syntax check for Flake++ sources.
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
# Public headers live in include/ and are included as "flakepp/x.hpp";
# same-directory includes (e.g. wma_lossless_common.hpp, test_util.hpp)
# resolve implicitly via the quoting rule.
INCLUDES=(
  "-I${ROOT}/include"
)
# Single source within this script; cross-checked against CMake below.
SCRIPT_CXX_STD=23

# Build-metadata macros are string literals in CMake
# (add_compile_definitions(FLAKEPP_GIT_HASH="...")); quote them here too
# so the #ifdef paths in build_info.cpp get exercised.
BASE_COMMON=(
  -DFLAKEPP_GIT_HASH='"abc1234"'
  -DFLAKEPP_BUILD_DATE='"1970-01-01"'
  -DFLAKEPP_HAVE_SIMD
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
BASE_C=( "${BASE_COMMON[@]}" -std=c11 )
BASE_BOTH=()

# Mirror CMake's check_c_source_compiles: define only what this compiler
# actually accepts, so the pre-check validates the SAME configuration the
# real build uses (SimdDispatch.cmake gates dispatch.cpp on these macros).
simd_probe() {   # $1 = -m flag(s), $2 = header, $3 = probe body
  # shellcheck disable=SC2086
  printf '#include <%s>\nint main(void){%s;return 0;}\n' "$2" "$3" \
    | "${CC}" $1 -fsyntax-only -x c - >/dev/null 2>&1
}
case "$("${CC}" -dumpmachine 2>/dev/null)" in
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
if (( ${#BASE_BOTH[@]} )); then
  BASE_C+=( "${BASE_BOTH[@]}" )
  BASE_CXX+=( "${BASE_BOTH[@]}" )
fi

# --------------------------------------------------- config cross-check ---
# This script hardcodes the standard CMake passes to the real build.
# Verify the two agree instead of trusting a comment: a drift here makes
# the cheap pre-check validate a different language mode than ships.
if [[ -f "$ROOT/CMakeLists.txt" ]]; then
  _cmake_cxx_std="$(grep -m1 -E '^[[:space:]]*set\(CMAKE_CXX_STANDARD[[:space:]]' \
    "$ROOT/CMakeLists.txt" | tr -cd '0-9')"
  if [[ -n "$_cmake_cxx_std" && "$_cmake_cxx_std" != "$SCRIPT_CXX_STD" ]]; then
    echo "error: CMAKE_CXX_STANDARD=$_cmake_cxx_std but syntax_check uses c++$SCRIPT_CXX_STD" >&2
    exit 2
  fi
fi

# ------------------------------------------------------------- log init ---
: > "$OUT"
{
  echo "=== Flake++ syntax check ==="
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
  # Per-ISA flags exactly as cmake/SimdDispatch.cmake sets them.
  if [[ "${SIMD_X86:-0}" -eq 1 ]]; then
    case "$rel" in
      src/simd/sse41.cpp)  extra+=( -msse4.1 ) ;;
      src/simd/avx2.cpp)   extra+=( -mavx2 -mfma -mbmi -mbmi2 ) ;;
      src/simd/avx512.cpp) extra+=( -mavx512f -mavx512bw -mavx512vl
                                    -mavx512dq -mavx512cd
                                    -mfma -mbmi -mbmi2 ) ;;
      src/simd/scalar.cpp)
        extra+=( -fno-tree-vectorize )
        if [[ "$CXX" == *clang* ]]; then
          extra+=( -fno-vectorize -fno-slp-vectorize )
        fi ;;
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
        "${INCLUDES[@]}" "${BASE_CXX[@]}" -Wno-pragma-once-outside-header \
        -x c++-header "$file" >"$log" 2>&1
      ;;
    h)
      "${CC}" -fsyntax-only -Wno-error "${extra[@]}" \
        "${INCLUDES[@]}" "${BASE_C[@]}" -x c-header "$file" >"$log" 2>&1
      if [[ $? -ne 0 ]]; then
        "${CXX}" -fsyntax-only -Wno-error "${extra[@]}" \
          "${INCLUDES[@]}" "${BASE_CXX[@]}" -Wno-pragma-once-outside-header \
          -x c++-header "$file" >"$log" 2>&1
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
    -not -name '*.bak'    -not -name '*.bak.*' \
    -not -name '*.orig'   -not -name '*.rej' \
    -not -path '*/build/*' \
    -not -path '*/build-*/*' \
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
