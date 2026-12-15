#!/usr/bin/env bash
# ============================================================================
#  syntax_check.sh — проверка синтаксиса исходников mp3packercpp.
#  ---------------------------------------------------------------------------
#  Обходит дерево проекта, диспетчеризует каждый файл в подходящую проверку
#  и пишет подробный отчёт в лог.
#
#  Использование:
#    ./syntax_check.sh [опции]
#
#  Опции:
#    -r, --root DIR    Корень проекта (по умолчанию: текущий каталог)
#    -o, --out FILE    Файл отчёта (по умолчанию: syntax_check.log)
#    -H, --headers     Также проверять заголовки как отдельные TU
#    -j, --jobs N      Параллельных проверок (по умолчанию: nproc, max 8)
#        --scalar      Конфигурация без SIMD (аналог CI scalar-only)
#        --no-tests    Пропустить tests/ bench/ (только src/)
#        --cmake       Дополнительно проверить configure CMake во временном каталоге
#    -v, --verbose     Печатать статус каждого файла в stderr
#    -h, --help        Показать справку
#
#  Коды возврата:
#    0 — все проверки прошли
#    1 — есть провалы
#    2 — ошибка конфигурации (аргументы, компилятор, отсутствие C++23)
#
#  Примечание: -fsyntax-only не линкует, поэтому libstdc++exp (нужная для
#  std::print при реальной сборке с GCC 14+) здесь НЕ требуется.
# ============================================================================
set -uo pipefail

# ---------------------------------------------------------------- args ----
ROOT="."
OUT="syntax_check.log"
CHECK_HEADERS=0
VERBOSE=0
SCALAR_ONLY=0
WITH_TESTS=1
WITH_CMAKE=0
JOBS=""

usage() { sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'; }

need_val() { [[ $# -ge 2 ]] || { echo "error: $1 requires a value" >&2; exit 2; }; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    -r|--root)  need_val "$@"; ROOT="$2"; shift 2 ;;
    -o|--out)   need_val "$@"; OUT="$2";  shift 2 ;;
    -j|--jobs)  need_val "$@"; JOBS="$2"; shift 2 ;;
    -H|--headers)  CHECK_HEADERS=1; shift ;;
    --scalar)      SCALAR_ONLY=1;   shift ;;
    --no-tests)    WITH_TESTS=0;    shift ;;
    --cmake)       WITH_CMAKE=1;    shift ;;
    -v|--verbose)  VERBOSE=1;       shift ;;
    -h|--help)     usage; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

[[ -d "$ROOT" ]] || { echo "error: not a directory: $ROOT" >&2; exit 2; }
ROOT="$(cd "$ROOT" && pwd)"
[[ -f "$ROOT/CMakeLists.txt" ]] || {
  echo "error: $ROOT does not look like mp3packercpp (no CMakeLists.txt)" >&2
  exit 2; }

if [[ -z "$JOBS" ]]; then
  JOBS=$( (command -v nproc >/dev/null && nproc) || echo 4 )
  (( JOBS > 8 )) && JOBS=8
fi
[[ "$JOBS" =~ ^[0-9]+$ ]] && (( JOBS >= 1 )) || {
  echo "error: bad --jobs value: $JOBS" >&2; exit 2; }

# ----------------------------------------------------------- compilers ----
# Проект требует C++23: GCC 14+ / Clang 18+ / MSVC 19.36+. Пробуем
# версионные имена первыми — на Debian/Ubuntu g++ может быть 13-м.
if [[ -z "${CXX:-}" ]]; then
  for c in g++-16 g++-15 g++-14 clang++-19 clang++-18 clang++ g++ c++; do
    if command -v "$c" >/dev/null 2>&1; then CXX="$c"; break; fi
  done
fi
[[ -n "${CXX:-}" ]] || { echo "error: no C++ compiler found" >&2; exit 2; }

# C нужен только для huffman_tables.h (публичный C ABI). Не обязателен.
if [[ -z "${CC:-}" ]]; then
  for c in gcc cc clang; do
    if command -v "$c" >/dev/null 2>&1; then CC="$c"; break; fi
  done
fi
HAS_CC=0; [[ -n "${CC:-}" ]] && HAS_CC=1

HAS_PY=0; command -v python3 >/dev/null 2>&1 && HAS_PY=1

# ---- Гейт C++23: types.hpp содержит static_assert(__cplusplus >= 202302L).
# Проверяем фактическое значение макроса, а не версию компилятора: это
# работает одинаково для GCC/Clang и ловит GCC 13 (202100L) сразу.
CXX_LANG=$(printf '' | "$CXX" -std=c++23 -x c++ -E -dM - 2>/dev/null \
    | awk '$2=="__cplusplus"{print $3}')
# __cplusplus expands to a C++ long literal ("202302L"). Bash arithmetic
# cannot parse the suffix: (( 202302L < 202302 )) aborts the comparison
# with "value too great for base", and the failing (( )) returned
# non-zero, i.e. "new enough" — silently DISABLING this gate for every
# compiler, including GCC 13 (202100L). Compare the decimal digits only.
CXX_LANG_NUM=${CXX_LANG%%[^0-9]*}
if [[ -z "$CXX_LANG_NUM" ]] || (( CXX_LANG_NUM < 202302 )); then
  echo "error: $CXX does not provide C++23 (__cplusplus=${CXX_LANG:-unknown})" >&2
  echo "       mp3packercpp requires GCC 14+ / Clang 18+." >&2
  echo "       Set CXX=<compiler> or install a newer toolchain." >&2
  exit 2
fi

# --------------------------------------------------------------- flags ----
INCLUDES=( "-I${ROOT}/src" )

# Версия проекта — единый источник с CMakeLists.txt (fallback "0").
PROJ_VER=$(awk '/^project\(mp3packercpp/{f=1}
                f && /^[[:space:]]*VERSION/{print $2; exit}' \
               "$ROOT/CMakeLists.txt" 2>/dev/null)
[[ -n "$PROJ_VER" ]] || PROJ_VER="0"

BASE_CXX=( -std=c++23 -DMP3PACKER_VERSION="\"${PROJ_VER}\"" )
BASE_C=( -std=c99 )

# Конфигурация ОБЯЗАНА совпадать между TU и заголовками: MP3PACKER_ENABLE_*
# управляет MP3PACKER_HAS_*_KERNELS, а от него зависит, объявлены ли
# SIMD-ядра или скалярные шимы. Копим в одном массиве и применяем везде,
# чтобы списки не разъезжались (как BASE_BOTH в исходном скрипте).
BASE_BOTH=()
SIMD_X86=0
case "$("$CXX" -dumpmachine 2>/dev/null)" in
  *x86_64*|*amd64*|*i[3-6]86*|*x86*) SIMD_X86=1 ;;
esac

if (( SIMD_X86 )) && (( ! SCALAR_ONLY )); then
  BASE_BOTH+=( -DMP3PACKER_ENABLE_SSE41=1
               -DMP3PACKER_ENABLE_AVX2=1
               -DMP3PACKER_ENABLE_AVX512=1 )
  BASE_CXX+=( -m64 -march=x86-64-v2 -mtune=generic )
fi

# ---- Опциональные зависимости: без них соответствующие TU пропускаем.
find_dep_inc() {  # find_dep_inc <header-rel> <subdir-glob...>
  local hdr="$1"; shift
  local d
  for d in "$@"; do
    [[ -f "$d/$hdr" ]] && { printf '%s' "$d"; return 0; }
  done
  return 1
}

GTEST_INC=""
if GTEST_INC=$(find_dep_inc "gtest/gtest.h" \
      "$ROOT"/build*/_deps/googletest-src/googletest/include \
      /usr/include /usr/local/include /opt/homebrew/include); then
  INCLUDES+=( "-I${GTEST_INC}" )
else
  GTEST_INC=""
fi

BENCH_INC=""
if BENCH_INC=$(find_dep_inc "benchmark/benchmark.h" \
      "$ROOT"/build*/_deps/benchmark-src/include \
      /usr/include /usr/local/include /opt/homebrew/include); then
  INCLUDES+=( "-I${BENCH_INC}" )
else
  BENCH_INC=""
fi

MINIMP3_INC=""
if MINIMP3_INC=$(find_dep_inc "minimp3.h" \
      "$ROOT/third_party/minimp3" "$ROOT"/build*/_deps/minimp3-src); then
  INCLUDES+=( "-I${MINIMP3_INC}" )
  BASE_BOTH+=( -DMP3PACKER_HAVE_MINIMP3=1 )
else
  MINIMP3_INC=""
fi

if (( ${#BASE_BOTH[@]} )); then
  BASE_C+=( "${BASE_BOTH[@]}" )
  BASE_CXX+=( "${BASE_BOTH[@]}" )
fi

# ------------------------------------------------------------- log init ---
: > "$OUT"
{
  echo "=== mp3packercpp syntax check ==="
  echo "Date:   $(date -Iseconds 2>/dev/null || date)"
  echo "Root:   $ROOT"
  echo "CXX:    $CXX ($("$CXX" --version 2>/dev/null | head -n1))"
  (( HAS_CC )) && echo "CC:     $CC ($("$CC" --version 2>/dev/null | head -n1))"
  echo "C++23:  __cplusplus=$CXX_LANG"
  echo "Arch:   $("$CXX" -dumpmachine 2>/dev/null)"
  echo "Config: $( ((SCALAR_ONLY)) && echo scalar-only || echo "SIMD x86=$SIMD_X86" )"
  echo "Jobs:   $JOBS"
  echo "Deps:   gtest=${GTEST_INC:-none} benchmark=${BENCH_INC:-none} minimp3=${MINIMP3_INC:-none}"
  echo "Mode:   translation units$( ((CHECK_HEADERS)) && echo ' + headers' )$( ((WITH_TESTS)) || echo ' (src only)' )"
  echo "==="
  echo
} >> "$OUT"

# ------------------------------------------------------------- helpers ----
TMPDIR_LOCAL=$(mktemp -d) || { echo "error: mktemp failed" >&2; exit 2; }
trap 'rm -rf "$TMPDIR_LOCAL"' EXIT
mkdir -p "$TMPDIR_LOCAL/logs" "$TMPDIR_LOCAL/status"

# run_check FILE LOG REL -> rc
run_check() {
  local file="$1" log="$2" rel="$3"
  local ext="${file##*.}"
  local extra=( -Wall -Wextra )

  # Per-file SIMD-флаги: ТОЧНО как set_source_files_properties в CMakeLists.
  if (( SIMD_X86 )) && (( ! SCALAR_ONLY )); then
    case "$rel" in
      src/simd/huffman_sse41.cpp)  extra+=( -msse4.1 -mno-avx ) ;;
      src/simd/huffman_avx2.cpp)   extra+=( -mavx2 -mfma -mno-avx512f ) ;;
      src/simd/huffman_avx512.cpp) extra+=( -mavx512f -mavx512dq
                                            -mavx512bw -mavx512vl -mfma ) ;;
    esac
  fi

  case "$ext" in
    cpp|cc|cxx)
      "$CXX" -fsyntax-only -Wno-error "${extra[@]}" \
        "${INCLUDES[@]}" "${BASE_CXX[@]}" "$file" >"$log" 2>&1
      ;;
    c)
      if (( HAS_CC )); then
        "$CC" -fsyntax-only -Wno-error "${extra[@]}" \
          "${INCLUDES[@]}" "${BASE_C[@]}" "$file" >"$log" 2>&1
      else
        "$CXX" -fsyntax-only -Wno-error "${extra[@]}" \
          "${INCLUDES[@]}" "${BASE_CXX[@]}" -x c++ "$file" >"$log" 2>&1
      fi
      ;;
    hpp|hh|hxx)
      "$CXX" -fsyntax-only -Wno-error "${extra[@]}" \
        "${INCLUDES[@]}" "${BASE_CXX[@]}" \
        -Wno-pragma-once-outside-header -x c++-header "$file" >"$log" 2>&1
      ;;
    h)
      # huffman_tables.h — публичный C ABI (C99). Пробуем C, затем C++.
      if (( HAS_CC )); then
        if "$CC" -fsyntax-only -Wno-error "${extra[@]}" \
             "${INCLUDES[@]}" "${BASE_C[@]}" -x c-header "$file" >"$log" 2>&1
        then return 0; fi
      fi
      "$CXX" -fsyntax-only -Wno-error "${extra[@]}" \
        "${INCLUDES[@]}" "${BASE_CXX[@]}" \
        -Wno-pragma-once-outside-header -x c++-header "$file" >"$log" 2>&1
      ;;
    sh)  bash -n "$file" >"$log" 2>&1 ;;
    py)  python3 -c 'import ast,sys; ast.parse(open(sys.argv[1],encoding="utf-8",errors="replace").read(), filename=sys.argv[1])' \
           "$file" >"$log" 2>&1 ;;
    yml|yaml)
      python3 -c 'import sys,yaml; yaml.safe_load(open(sys.argv[1],encoding="utf-8"))' \
        "$file" >"$log" 2>&1
      ;;
    manifest|xml)
      python3 -c 'import sys,xml.etree.ElementTree as E; E.parse(sys.argv[1])' \
        "$file" >"$log" 2>&1
      ;;
    *) return 99 ;;
  esac
}

# classify REL EXT -> "kind" | "SKIP:reason"
classify() {
  local rel="$1" ext="$2"
  case "$rel" in
    tests/*|bench/*) (( WITH_TESTS )) || { echo "SKIP:--no-tests"; return; } ;;
  esac
  case "$rel" in
    # Ядра требуют target-атрибутов и -DMP3PACKER_ENABLE_*: в scalar-режиме
    # или на не-x86 они #error'ятся по контракту — это не дефект.
    src/simd/huffman_sse41.cpp|src/simd/huffman_avx2.cpp|src/simd/huffman_avx512.cpp)
      if (( ! SIMD_X86 )); then echo "SKIP:non-x86"; return; fi
      if (( SCALAR_ONLY )); then echo "SKIP:scalar-only"; return; fi ;;
  esac
  case "$ext" in
    cpp|cc|cxx)
      case "$rel" in
        tests/*) [[ -n "$GTEST_INC" ]] || { echo "SKIP:gtest not found"; return; }
                 echo "c++/gtest" ;;
        bench/*) [[ -n "$BENCH_INC" ]] || { echo "SKIP:benchmark not found"; return; }
                 echo "c++/bench" ;;
        *) echo "c++" ;;
      esac ;;
    c)   echo "c" ;;
    hpp|hh|hxx)
      (( CHECK_HEADERS )) && echo "c++-header" || echo "SKIP:headers off" ;;
    h)   (( CHECK_HEADERS )) && echo "c-header"   || echo "SKIP:headers off" ;;
    sh)  echo "bash" ;;
    py)  (( HAS_PY )) && echo "python" || echo "SKIP:python3 not found" ;;
    yml|yaml)
      (( HAS_PY )) || { echo "SKIP:python3 not found"; return; }
      python3 -c 'import yaml' 2>/dev/null \
        && echo "yaml" || echo "SKIP:PyYAML not found" ;;
    manifest|xml)
      (( HAS_PY )) && echo "xml" || echo "SKIP:python3 not found" ;;
    *) echo "SKIP:unknown type" ;;
  esac
}

# check_one IDX FILE — пишет status-файл (счётчики в подпроцессах не общие).
check_one() {
  local idx="$1" file="$2"
  local rel="${file#"$ROOT"/}"
  local ext="${file##*.}"
  local tag; tag=$(printf '%05d' "$idx")
  local st="$TMPDIR_LOCAL/status/$tag"
  local log="$TMPDIR_LOCAL/logs/$tag.log"
  local kind; kind=$(classify "$rel" "$ext")

  if [[ "$kind" == SKIP:* ]]; then
    printf 'SKIP\t%s\t%s\n' "${kind#SKIP:}" "$rel" > "$st"
    [[ $VERBOSE -eq 1 ]] && printf 'SKIP %s (%s)\n' "$rel" "${kind#SKIP:}" >&2
    return 0
  fi

  : > "$log"
  if run_check "$file" "$log" "$rel"; then
    printf 'PASS\t%s\t%s\n' "$kind" "$rel" > "$st"
    [[ $VERBOSE -eq 1 ]] && printf 'PASS %s (%s)\n' "$rel" "$kind" >&2
  else
    printf 'FAIL\t%s\t%s\n' "$kind" "$rel" > "$st"
    [[ $VERBOSE -eq 1 ]] && printf 'FAIL %s (%s)\n' "$rel" "$kind" >&2
  fi
  return 0
}

# --------------------------------------------------------------- walk -----
echo "Scanning $ROOT ..." >&2
echo "Log:      $OUT"    >&2

FIND_PATTERNS=( -name '*.cpp' -o -name '*.cc' -o -name '*.cxx'
                -o -name '*.c'   -o -name '*.sh' -o -name '*.py'
                -o -name '*.yml' -o -name '*.yaml'
                -o -name '*.manifest' )
(( CHECK_HEADERS )) && FIND_PATTERNS+=( -o -name '*.h' -o -name '*.hpp' )

FILES=()
while IFS= read -r -d '' f; do FILES+=("$f"); done < <(
  find "$ROOT" -type f \( "${FIND_PATTERNS[@]}" \) \
    -not -name '*.bak' -not -name '*.bak.*' \
    -not -path '*/build/*'      -not -path '*/build-*/*' \
    -not -path '*/.git/*'       -not -path '*/.vs/*' \
    -not -path '*/CMakeFiles/*' -not -path '*/_deps/*' \
    -not -path '*/cmake-build-*/*' \
    -not -path '*/third_party/*' \
    -not -path '*/.mp3packer_backups/*' \
    -print0 | sort -z
)

TOTAL_FILES=${#FILES[@]}
if (( TOTAL_FILES == 0 )); then
  echo "error: no source files found under $ROOT" >&2; exit 2
fi

# Батчами по JOBS: `wait -n` нет в bash 3.2 (macOS), поэтому ждём пачку
# целиком. Проще и переносимо, потеря утилизации невелика.
i=0
running=0
while (( i < TOTAL_FILES )); do
  check_one "$i" "${FILES[$i]}" &
  i=$((i + 1)); running=$((running + 1))
  if (( running >= JOBS )); then wait; running=0; fi
done
wait

# ------------------------------------------------------------- report ----
TOTAL=0; PASS=0; FAIL=0; SKIP=0
for (( k=0; k<TOTAL_FILES; k++ )); do
  tag=$(printf '%05d' "$k")
  st="$TMPDIR_LOCAL/status/$tag"
  log="$TMPDIR_LOCAL/logs/$tag.log"
  [[ -f "$st" ]] || continue
  IFS=$'\t' read -r verdict kind rel < "$st"
  case "$verdict" in
    SKIP) SKIP=$((SKIP + 1))
          printf '[SKIP] %s (%s)\n' "$rel" "$kind" >> "$OUT" ;;
    PASS) TOTAL=$((TOTAL + 1)); PASS=$((PASS + 1))
          printf '[PASS] %s (%s)\n' "$rel" "$kind" >> "$OUT" ;;
    FAIL) TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
          { printf '[FAIL] %s (%s)\n' "$rel" "$kind"
            [[ -s "$log" ]] && sed 's/^/    | /' "$log"
            echo; } >> "$OUT" ;;
  esac
done

# ------------------------------------------------- optional cmake check ---
CMAKE_RC=0
if (( WITH_CMAKE )); then
  if command -v cmake >/dev/null 2>&1; then
    CM_TMP="$TMPDIR_LOCAL/cmake-build"
    echo "Running CMake configure check ..." >&2
    if cmake -S "$ROOT" -B "$CM_TMP" \
         -DCMAKE_BUILD_TYPE=Release \
         -DCMAKE_CXX_COMPILER="$CXX" \
         -DMP3PACKER_BUILD_TESTS=OFF \
         -DMP3PACKER_BUILD_BENCHMARKS=OFF \
         > "$TMPDIR_LOCAL/cmake.log" 2>&1; then
      printf '[PASS] CMakeLists.txt (configure)\n' >> "$OUT"
    else
      CMAKE_RC=1
      { printf '[FAIL] CMakeLists.txt (configure)\n'
        sed 's/^/    | /' "$TMPDIR_LOCAL/cmake.log"; echo; } >> "$OUT"
    fi
  else
    printf '[SKIP] CMakeLists.txt (cmake not found)\n' >> "$OUT"
  fi
fi

# ------------------------------------------------------------- summary ----
{
  echo
  echo "=== Summary ==="
  printf 'Checked: %d\n' "$TOTAL"
  printf '  PASS:  %d\n' "$PASS"
  printf '  FAIL:  %d\n' "$FAIL"
  (( SKIP > 0 )) && printf '  SKIP:  %d\n' "$SKIP"
} >> "$OUT"

{
  printf '\nChecked: %d  PASS: %d  FAIL: %d' "$TOTAL" "$PASS" "$FAIL"
  (( SKIP > 0 )) && printf '  SKIP: %d' "$SKIP"
  printf '\nLog: %s\n' "$OUT"
} >&2

[[ $FAIL -eq 0 && $CMAKE_RC -eq 0 ]]
