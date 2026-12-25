#!/usr/bin/env bash
# ============================================================================
#  syntax_check.sh — проверка синтаксиса исходников mp3packercpp.
#  ----------------------------------------------------------------------------
#  Обходит дерево проекта, диспетчеризует каждый файл в подходящую проверку
#  и пишет подробный отчёт в лог. Вспомогательные проверки (py / yaml / xml)
#  вынесены в отдельную ветку aux_kind / aux_run.
#
#  Использование:
#    ./syntax_check.sh [опции]
#
#  Опции:
#    -r, --root DIR            Корень проекта (по умолчанию: текущий каталог)
#    -o, --out FILE            Файл отчёта (по умолчанию: syntax_check.log)
#    -H, --headers             Также проверять заголовки как отдельные TU
#    -j, --jobs N              Параллельных проверок (по умолчанию: nproc, max 8)
#        --scalar              Конфигурация без SIMD (аналог CI scalar-only)
#        --trace               Проверять и trace-ветки (SELFTEST_TRACE=1)
#        --no-tests            Пропустить tests/ bench/ (только src/)
#        --cmake               Дополнительно проверить configure CMake
#        --exclude-header PAT  Пропустить заголовки, чей путь содержит PAT
#                              (можно указывать несколько раз)
#    -v, --verbose             Печатать статус каждого файла в stderr
#    -h, --help                Показать справку
#
#  Коды возврата:
#    0 — все проверки прошли
#    1 — есть провалы
#    2 — ошибка конфигурации (аргументы, компилятор, отсутствие C++23)
#
#  Примечания:
#    - -fsyntax-only не линкует, поэтому libstdc++exp (нужная для std::print
#      при реальной сборке с GCC 14+) здесь НЕ требуется.
#    - CXX должен быть именем исполняемого файла без аргументов (ccache g++
#      не сработает; используйте wrapper-скрипт или настройте PATH).
#    - MSVC не поддерживается (требует /Zc:__cplusplus для C++23).
#    - На macOS (bash 3.2) используется batch-параллелизм; на bash 4.3+ —
#      wait -n для максимальной утилизации CPU.
# ============================================================================
set -uo pipefail

usage() {
  sed -n '/^#  syntax_check.sh/,/^# =\{12,\}$/p' "$0" | sed -e 's/^#//' -e '$d'
}

# ---------------------------------------------------------------- args ----
ROOT="." OUT="syntax_check.log" CHECK_HEADERS=0 VERBOSE=0
SCALAR_ONLY=0 WITH_TESTS=1 WITH_CMAKE=0 WITH_TRACE=0 JOBS=""
EXCLUDE_HEADERS=()

need() { [[ $# -ge 2 && "$2" != -* ]] || { echo "error: $1 requires a value" >&2; exit 2; }; }

while [[ $# -gt 0 ]]; do case "$1" in
-r|--root)        need "$@"; ROOT="$2"; shift 2 ;;
-o|--out)         need "$@"; OUT="$2";  shift 2 ;;
-j|--jobs)        need "$@"; JOBS="$2"; shift 2 ;;
--exclude-header) need "$@"; EXCLUDE_HEADERS+=("$2"); shift 2 ;;
-H|--headers)  CHECK_HEADERS=1; shift ;;
--scalar)      SCALAR_ONLY=1;   shift ;;
    --trace)       WITH_TRACE=1;    shift ;;
--no-tests)    WITH_TESTS=0;    shift ;;
--cmake)       WITH_CMAKE=1;    shift ;;
-v|--verbose)  VERBOSE=1;       shift ;;
-h|--help)     usage; exit 0 ;;
*) echo "unknown argument: $1" >&2; exit 2 ;;
esac; done

[[ -d "$ROOT" ]] || { echo "error: not a directory: $ROOT" >&2; exit 2; }
ROOT="$(cd "$ROOT" && pwd)"
[[ -f "$ROOT/CMakeLists.txt" ]] || {
  echo "error: $ROOT does not look like mp3packercpp (no CMakeLists.txt)" >&2; exit 2; }

if [[ -z "$JOBS" ]]; then
  JOBS=$( (command -v nproc >/dev/null && nproc) || echo 4 )
  (( JOBS > 8 )) && JOBS=8
fi
[[ "$JOBS" =~ ^[0-9]+$ ]] && (( JOBS >= 1 )) || {
  echo "error: bad --jobs value: $JOBS" >&2; exit 2; }

# ----------------------------------------------------------- compilers ----
if [[ -z "${CXX:-}" ]]; then
  for c in $( [[ "${MSYSTEM:-}" == CLANG64 ]] \
&& echo "clang++-19 clang++-18 clang++ g++ c++" \
|| echo "g++-16 g++-15 g++-14 clang++-19 clang++-18 clang++ g++ c++" ); do
    command -v "$c" >/dev/null 2>&1 && { CXX="$c"; break; }
  done
fi
[[ -n "${CXX:-}" ]] || { echo "error: no C++ compiler found" >&2; exit 2; }

if [[ -z "${CC:-}" ]]; then
  for c in gcc cc clang; do command -v "$c" >/dev/null 2>&1 && { CC="$c"; break; }; done
fi
HAS_CC=0; [[ -n "${CC:-}" ]] && HAS_CC=1
HAS_PY=0; command -v python3 >/dev/null 2>&1 && HAS_PY=1

IS_CLANG=0
case "$("$CXX" --version 2>/dev/null | head -n1)" in *[Cc]lang*) IS_CLANG=1 ;; esac

# ---- Гейт C++23 (sed -nE — портируемо, работает и на BSD sed) ----
CXX_LANG=$(printf '' | "$CXX" -std=c++23 -x c++ -E -dM - 2>/dev/null \
  | sed -nE 's/^#define __cplusplus ([0-9]+L?)/\1/p')
CXX_LANG_NUM=${CXX_LANG%%[^0-9]*}
if [[ -z "$CXX_LANG_NUM" ]] || (( CXX_LANG_NUM < 202302 )); then
  echo "error: $CXX does not provide C++23 (__cplusplus=${CXX_LANG:-unknown})" >&2
  echo "       mp3packercpp requires GCC 14+ / Clang 18+." >&2
  echo "       Set CXX=<compiler> or install a newer toolchain." >&2
  exit 2
fi

# --------------------------------------------------------------- flags ----
INCLUDES=( "-I${ROOT}/src" )

PROJ_VER=$(sed -nE '/^project\(mp3packercpp/{s/.*VERSION[[:space:]]+([0-9.]+).*/\1/p;q;}' \
  "$ROOT/CMakeLists.txt" 2>/dev/null)
[[ -n "$PROJ_VER" ]] || PROJ_VER="0"

BASE_C=( -std=c99 ); BASE_CXX=( -std=c++23 )

SIMD_X86=0
case "$("$CXX" -dumpmachine 2>/dev/null)" in
*x86_64*|*amd64*|*i[3-6]86*|*x86*) SIMD_X86=1 ;;
esac

SIMD_CXX_DEFS=()
if (( SIMD_X86 )) && (( ! SCALAR_ONLY )); then
  SIMD_CXX_DEFS=( -DMP3PACKER_ENABLE_SSE41=1 -DMP3PACKER_ENABLE_AVX2=1 -DMP3PACKER_ENABLE_AVX512=1 )
  BASE_CXX+=( -m64 -march=x86-64-v2 -mtune=generic )
fi

# Per-file SIMD-флаги (сюда попадают только файлы, прошедшие гейты SIMD_X86/SCALAR_ONLY)
simd_flags() {
  (( SIMD_X86 && ! SCALAR_ONLY )) || return
  case "$1" in
  src/simd/huffman_sse41.cpp)  echo "-msse4.1 -mno-avx" ;;
  src/simd/huffman_avx2.cpp)   echo "-mavx2 -mfma -mno-avx512f" ;;
  src/simd/huffman_avx512.cpp) echo "-mavx512f -mavx512dq -mavx512bw -mavx512vl -mfma" ;;
  esac
}

# ---- Опциональные зависимости ----
find_dep_inc() {
  local h="$1"; shift; local d
  for d in "$@"; do [[ -f "$d/$h" ]] && { printf '%s' "$d"; return 0; }; done
  return 1
}

GTEST_INC=$(find_dep_inc gtest/gtest.h \
  "$ROOT"/build*/_deps/googletest-src/googletest/include \
  /usr/include /usr/local/include /opt/homebrew/include)
BENCH_INC=$(find_dep_inc benchmark/benchmark.h \
  "$ROOT"/build*/_deps/benchmark-src/include \
  /usr/include /usr/local/include /opt/homebrew/include)
MINIMP3_INC=$(find_dep_inc minimp3.h "$ROOT/third_party/minimp3" "$ROOT"/build*/_deps/minimp3-src)

[[ -n "$GTEST_INC" ]]  && INCLUDES+=( "-I$GTEST_INC" )
[[ -n "$BENCH_INC" ]] && INCLUDES+=( "-I$BENCH_INC" )

BASE_C+=( -DMP3PACKER_VERSION="\"$PROJ_VER\"" )
BASE_CXX+=( -DMP3PACKER_VERSION="\"$PROJ_VER\"" "${SIMD_CXX_DEFS[@]+"${SIMD_CXX_DEFS[@]}"}" )
# Trace-gated code (ptrace / self_test trace) is otherwise never checked.
(( WITH_TRACE )) && BASE_CXX+=( -DMP3PACKER_SELFTEST_TRACE=1 )
# macOS: CoreFoundation backs normalization / case folding; without the
# define those branches are compiled out and never syntax-checked.
if [[ "$(uname -s 2>/dev/null)" == Darwin ]]; then
    BASE_CXX+=( -DMP3PACKER_HAVE_COREFOUNDATION=1 )
fi

if [[ -n "$MINIMP3_INC" ]]; then
  INCLUDES+=( "-I$MINIMP3_INC" )
  BASE_C+=( -DMP3PACKER_HAVE_MINIMP3=1 ); BASE_CXX+=( -DMP3PACKER_HAVE_MINIMP3=1 )
fi

# ------------------------------------------------------------- log init ---
if ! { : > "$OUT"; } 2>/dev/null; then
  echo "error: cannot write report: $OUT" >&2; exit 2
fi
{
echo "=== mp3packercpp syntax check ==="
echo "Date:   $(date -Iseconds 2>/dev/null || date)"
echo "Root:   $ROOT"
echo "CXX:    $CXX ($("$CXX" --version 2>/dev/null | head -n1))"
(( HAS_CC )) && echo "CC:     $CC ($("$CC" --version 2>/dev/null | head -n1))"
echo "C++23:  __cplusplus=$CXX_LANG"
echo "Arch:   $("$CXX" -dumpmachine 2>/dev/null)"
echo "Config: $( ((SCALAR_ONLY)) && echo scalar-only || echo "SIMD x86=$SIMD_X86" )"
echo "Jobs:   $JOBS (mode: $( (( BASH_VERSINFO[0] > 4 || (BASH_VERSINFO[0] == 4 && BASH_VERSINFO[2] >= 3) )) && echo 'wait -n' || echo 'batch' ))"
echo "Deps:   gtest=${GTEST_INC:-none} benchmark=${BENCH_INC:-none} minimp3=${MINIMP3_INC:-none}"
echo "Mode:   translation units$( ((CHECK_HEADERS)) && echo ' + headers' )$( ((WITH_TESTS)) || echo ' (src only)' )"
(( ${#EXCLUDE_HEADERS[@]} )) && echo "Exclude headers: ${EXCLUDE_HEADERS[*]}"
echo "==="
echo
} >> "$OUT"

# ------------------------------------------------------------- helpers ----
TMPDIR_LOCAL=$(mktemp -d) || { echo "error: mktemp failed" >&2; exit 2; }
trap 'rm -rf "$TMPDIR_LOCAL"' EXIT INT TERM
mkdir -p "$TMPDIR_LOCAL/logs" "$TMPDIR_LOCAL/status"

WNO_ONCE=""; (( IS_CLANG )) && WNO_ONCE="-Wno-pragma-once-outside-header"

# ============================================================
# ОТДЕЛЬНАЯ ВЕТКА: вспомогательные проверки (py / yaml / xml).
# Все интерпретируемые форматы идут единым путём: один вход в диспетчер,
# одна обработка «python3 not found», один набор case-веток.
# ============================================================
aux_kind() {  # rel ext -> kind | SKIP:reason
  case "$1" in tests/*|bench/*) (( WITH_TESTS )) || { echo "SKIP:--no-tests"; return; } ;; esac
  (( HAS_PY )) || { echo "SKIP:python3 not found"; return; }
  case "$2" in
  py)           echo "python" ;;
  yml|yaml)     python3 -c 'import yaml' 2>/dev/null && echo "yaml" || echo "SKIP:PyYAML not found" ;;
  manifest|xml) echo "xml" ;;
  esac
}

aux_run() {  # file log ext -> rc
  case "$3" in
  py)           python3 -c 'import ast,sys; ast.parse(open(sys.argv[1],encoding="utf-8",errors="replace").read(), filename=sys.argv[1])' "$1" >"$2" 2>&1 ;;
  yml|yaml)     python3 -c 'import sys,yaml; yaml.safe_load(open(sys.argv[1],encoding="utf-8"))' "$1" >"$2" 2>&1 ;;
  manifest|xml) python3 -c 'import sys,xml.etree.ElementTree as E; E.parse(sys.argv[1])' "$1" >"$2" 2>&1 ;;
  esac
}

# ------------------------------------------------------------- classify ---
classify() {  # rel ext file -> kind | SKIP:reason
  local rel="$1" ext="$2" file="$3"
  case "$rel" in tests/*|bench/*) (( WITH_TESTS )) || { echo "SKIP:--no-tests"; return; } ;; esac
  case "$rel" in
  src/simd/huffman_sse41.cpp|src/simd/huffman_avx2.cpp|src/simd/huffman_avx512.cpp)
    (( SIMD_X86 ))   || { echo "SKIP:non-x86"; return; }
    (( SCALAR_ONLY )) && { echo "SKIP:scalar-only"; return; } ;;
  esac
  case "$ext" in
  cpp|cc|cxx)
    case "$rel" in
    tests/*) [[ -n "$GTEST_INC" ]]  || { echo "SKIP:gtest not found"; return; }; echo "c++/gtest" ;;
    bench/*) [[ -n "$BENCH_INC" ]] || { echo "SKIP:benchmark not found"; return; }; echo "c++/bench" ;;
    *)       echo "c++" ;;
    esac ;;
  c) echo "c" ;;
  hpp|hh|hxx|h)
    (( CHECK_HEADERS )) || { echo "SKIP:headers off"; return; }
    grep -qE '^\s*//\s*syntax-check:\s*skip' "$file" 2>/dev/null \
      && { echo "SKIP:header-excluded-by-marker"; return; }
    local pat
    for pat in ${EXCLUDE_HEADERS[@]+"${EXCLUDE_HEADERS[@]}"}; do
      case "$rel" in *"$pat"*) echo "SKIP:header-excluded-by-pattern"; return ;; esac
    done
    [[ "$ext" == h ]] && echo "c-header" || echo "c++-header" ;;
  sh) echo "bash" ;;
  *)  echo "SKIP:unknown type" ;;
  esac
}

# ------------------------------------------------------------- run_check --
run_check() {  # file log rel ext -> rc
  local file="$1" log="$2" rel="$3" ext="$4"
  local -a extra=( -Wall -Wextra )
(( IS_CLANG )) && extra+=( -Wno-unknown-warning-option )
  local sf; sf=$(simd_flags "$rel")
  [[ -n "$sf" ]] && extra+=( $sf )

  case "$ext" in
  cpp|cc|cxx)
    "$CXX" -fsyntax-only -Wno-error "${extra[@]}" "${INCLUDES[@]}" \
      "${BASE_CXX[@]}" "$file" >"$log" 2>&1 ;;
  c)
    if (( HAS_CC )); then
      "$CC" -fsyntax-only -Wno-error "${extra[@]}" "${INCLUDES[@]}" \
        "${BASE_C[@]}" "$file" >"$log" 2>&1
    else
      # Фолбэк C→C++: помечаем в отчёте
      "$CXX" -fsyntax-only -Wno-error "${extra[@]}" "${INCLUDES[@]}" \
        "${BASE_CXX[@]}" -x c++ "$file" >"$log" 2>&1
    fi ;;
  hpp|hh|hxx)
    "$CXX" -fsyntax-only -Wno-error "${extra[@]}" "${INCLUDES[@]}" "${BASE_CXX[@]}" \
      $WNO_ONCE -x c++-header "$file" >"$log" 2>&1 ;;
  h)
    # huffman_tables.h — публичный C ABI (C99). Пробуем C, затем C++.
    if (( HAS_CC )); then
      "$CC" -fsyntax-only -Wno-error "${extra[@]}" "${INCLUDES[@]}" "${BASE_C[@]}" \
        -x c-header "$file" >"${log}.c" 2>&1 && return 0
      cat "${log}.c" >> "$log" 2>/dev/null; rm -f "${log}.c"
    fi
    "$CXX" -fsyntax-only -Wno-error "${extra[@]}" "${INCLUDES[@]}" "${BASE_CXX[@]}" \
      $WNO_ONCE -x c++-header "$file" >>"$log" 2>&1 ;;
  sh) bash -n "$file" >"$log" 2>&1 ;;
  esac
}

# ------------------------------------------------------------- check_one --
check_one() {
  local idx="$1" file="$2"
  local rel="${file#"$ROOT"/}" ext="${file##*.}"
  local tag; tag=$(printf '%05d' "$idx")
  local st="$TMPDIR_LOCAL/status/$tag" log="$TMPDIR_LOCAL/logs/$tag.log" kind

  case "$ext" in
  py|yml|yaml|manifest|xml) kind=$(aux_kind "$rel" "$ext") ;;
  *)                        kind=$(classify "$rel" "$ext" "$file") ;;
  esac
  if [[ "$kind" == SKIP:* ]]; then
    printf 'SKIP\t%s\t%s\n' "${kind#SKIP:}" "$rel" > "$st"
    (( VERBOSE )) && printf 'SKIP %s (%s)\n' "$rel" "${kind#SKIP:}" >&2
    return 0
  fi
  : > "$log"
  if case "$ext" in
     py|yml|yaml|manifest|xml) aux_run   "$file" "$log" "$ext" ;;
     *)                        run_check "$file" "$log" "$rel" "$ext" ;;
     esac
  then
    printf 'PASS\t%s\t%s\n' "$kind" "$rel" > "$st"
    (( VERBOSE )) && printf 'PASS %s (%s)\n' "$rel" "$kind" >&2
  else
    printf 'FAIL\t%s\t%s\n' "$kind" "$rel" > "$st"
    (( VERBOSE )) && printf 'FAIL %s (%s)\n' "$rel" "$kind" >&2
  fi
  return 0
}

# --------------------------------------------------------------- walk -----
echo "Scanning $ROOT ..." >&2
echo "Log:      $OUT"    >&2

FIND_PATTERNS=( -name '*.cpp' -o -name '*.cc' -o -name '*.cxx'
  -o -name '*.c'   -o -name '*.sh' -o -name '*.py'
  -o -name '*.yml' -o -name '*.yaml'
  -o -name '*.manifest' -o -name '*.xml' )
(( CHECK_HEADERS )) && FIND_PATTERNS+=( -o -name '*.h' -o -name '*.hpp' -o -name '*.hh' -o -name '*.hxx' )

FILES=()
while IFS= read -r -d '' f; do FILES+=("$f"); done < <(
  find -P "$ROOT" \
    \( -type d \( -name build -o -name 'build-*' -o -name '.git' -o -name '.vs' \
                  -o -name 'CMakeFiles' -o -name '_deps' -o -name 'cmake-build-*' \
                  -o -name 'third_party' \) -prune \) -o \
    \( -type f ! -type l \( "${FIND_PATTERNS[@]}" \) \
       ! -name '*.bak' ! -name '*.bak.*' -print0 \) | sort -z )

TOTAL_FILES=${#FILES[@]}
if (( TOTAL_FILES == 0 )); then
  echo "error: no source files found under $ROOT" >&2; exit 2
fi

# ============================================================
# Параллельный запуск: wait -n (bash 4.3+) или батчи (bash 3.2)
# ============================================================
USE_WAIT_N=0
(( BASH_VERSINFO[0] > 4 || (BASH_VERSINFO[0] == 4 && BASH_VERSINFO[2] >= 3) )) && USE_WAIT_N=1

i=0; running=0
while (( i < TOTAL_FILES )); do
  check_one "$i" "${FILES[$i]}" &
  i=$((i + 1)); running=$((running + 1))
  if (( running >= JOBS )); then
    if (( USE_WAIT_N )); then wait -n 2>/dev/null || true; running=$((running - 1))
    else wait; running=0; fi
  fi
done
if (( USE_WAIT_N )); then
  while (( running > 0 )); do wait -n 2>/dev/null || true; running=$((running - 1)); done
else
  wait
fi

# ------------------------------------------------------------- report ----
TOTAL=0; PASS=0; FAIL=0; SKIP=0
for (( k=0; k<TOTAL_FILES; k++ )); do
  tag=$(printf '%05d' "$k")
  st="$TMPDIR_LOCAL/status/$tag" log="$TMPDIR_LOCAL/logs/$tag.log"
  if [[ ! -f "$st" ]]; then
    rel="${FILES[$k]#"$ROOT"/}"
    printf '[FAIL] %s (status missing)\n' "$rel" >> "$OUT"
    FAIL=$((FAIL + 1)); TOTAL=$((TOTAL + 1)); continue
  fi
  IFS=$'\t' read -r verdict kind rel < "$st"
  case "$verdict" in
  SKIP) SKIP=$((SKIP + 1)); printf '[SKIP] %s (%s)\n' "$rel" "$kind" >> "$OUT" ;;
  PASS) TOTAL=$((TOTAL + 1)); PASS=$((PASS + 1))
        printf '[PASS] %s (%s)\n' "$rel" "$kind" >> "$OUT" ;;
  FAIL) TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
        { printf '[FAIL] %s (%s)\n' "$rel" "$kind"
          [[ -s "$log" ]] && sed 's/^/    | /' "$log"; echo; } >> "$OUT" ;;
  esac
done

# ------------------------------------------------- optional cmake check ---
CMAKE_RC=0
if (( WITH_CMAKE )); then
  if command -v cmake >/dev/null 2>&1; then
    CM_TMP="$TMPDIR_LOCAL/cmake-build"
    echo "Running CMake configure check ..." >&2
    if cmake -S "$ROOT" -B "$CM_TMP" -DCMAKE_BUILD_TYPE=Release \
         -DCMAKE_CXX_COMPILER="$CXX" -DMP3PACKER_BUILD_TESTS=OFF \
         -DMP3PACKER_BUILD_BENCHMARKS=OFF > "$TMPDIR_LOCAL/cmake.log" 2>&1; then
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

if (( FAIL == 0 && CMAKE_RC == 0 )); then exit 0; else exit 1; fi