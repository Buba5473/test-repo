#!/usr/bin/env bash
# ============================================================================
#  syntax_check.sh — проверка синтаксиса исходников gptgen (C++23, sh, py).
#  ----------------------------------------------------------------------------
#  Обходит дерево проекта, диспетчеризует каждый файл в подходящую проверку
#  (-fsyntax-only для C++, sh -n / bash -n для оболочек, ast для Python)
#  и пишет подробный отчёт в лог.
#
#  Использование:
#    ./syntax_check.sh [опции]
#
#  Опции:
#    -r, --root DIR            Корень проекта (по умолчанию: текущий каталог)
#    -o, --out FILE            Файл отчёта (по умолчанию: syntax_check.log)
#    -H, --headers             Также проверять заголовки как отдельные TU
#    -j, --jobs N              Параллельных проверок (по умолчанию: nproc, max 8)
#        --cmake               Дополнительно проверить configure CMake
#        --exclude-header PAT  Пропустить заголовки, чей путь содержит PAT
#                              (можно указывать несколько раз)
#    -v, --verbose             Печатать статус каждого файла в stderr
#        --strict              -Werror вместо "$werr" (паритет с GPTGEN_WERROR)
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
#    - Платформенные ветви (#if defined(_WIN32) / __APPLE__ / Linux) проверяются
#      только для хоста: для полного покрытия запускайте чекер в MSYS2 UCRT64
#      или CLANG64 и на Linux-хосте (или в CI-матрице).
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
STRICT=0
WITH_CMAKE=0 JOBS=""
EXCLUDE_HEADERS=()
need() { [[ $# -ge 2 && "$2" != -* ]] || { echo "error: $1 requires a value" >&2; exit 2; }; }
while [[ $# -gt 0 ]]; do case "$1" in
  -r|--root)        need "$@"; ROOT="$2"; shift 2 ;;
  -o|--out)         need "$@"; OUT="$2";  shift 2 ;;
  -j|--jobs)        need "$@"; JOBS="$2"; shift 2 ;;
  --exclude-header) need "$@"; EXCLUDE_HEADERS+=("$2"); shift 2 ;;
  -H|--headers)  CHECK_HEADERS=1; shift ;;
  --cmake)       WITH_CMAKE=1;   shift ;;
  -v|--verbose)  VERBOSE=1;      shift ;;
  --strict)      STRICT=1;      shift ;;
  -h|--help)     usage; exit 0 ;;
  *) echo "unknown argument: $1" >&2; exit 2 ;;
esac; done

[[ -d "$ROOT" ]] || { echo "error: not a directory: $ROOT" >&2; exit 2; }
ROOT="$(cd "$ROOT" && pwd)"
[[ -f "$ROOT/CMakeLists.txt" ]] || {
  echo "error: $ROOT does not look like gptgen (no CMakeLists.txt)" >&2; exit 2; }
grep -q 'project(gptgen' "$ROOT/CMakeLists.txt" || {
  echo "error: $ROOT does not look like gptgen (project(gptgen not found)" >&2; exit 2; }

if [[ -z "$JOBS" ]]; then
  JOBS=$( (command -v nproc >/dev/null && nproc) || echo 4 )
  (( JOBS > 8 )) && JOBS=8
fi
[[ "$JOBS" =~ ^[0-9]+$ ]] && (( JOBS >= 1 )) || {
  echo "error: bad --jobs value: $JOBS" >&2; exit 2; }

# ----------------------------------------------------------- compilers ----
# MSYS2-aware: в CLANG64 предпочитаем clang++, в UCRT64/MINGW64/Linux — GCC 14+.
if [[ -z "${CXX:-}" ]]; then
  if [[ "${MSYSTEM:-}" == CLANG64 ]]; then
    cand="clang++ clang++-19 clang++-18 g++ c++"
  else
    cand="g++-16 g++-15 g++-14 g++ clang++-19 clang++-18 clang++ c++"
  fi
  for c in $cand; do command -v "$c" >/dev/null 2>&1 && { CXX="$c"; break; }; done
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
  echo "       gptgen requires GCC 14+ / Clang 18+ (libc++ 18)." >&2
  echo "       Set CXX=<compiler> or install a newer toolchain." >&2
  exit 2
fi

# --------------------------------------------------------------- flags ----
INCLUDES=( "-I${ROOT}" )          # заголовки gptgen лежат в корне проекта
PROJ_VER=$(sed -nE '/^project\(gptgen/{s/.*VERSION[[:space:]]+([0-9.]+).*/\1/p;q;}' \
  "$ROOT/CMakeLists.txt" 2>/dev/null)
[[ -n "$PROJ_VER" ]] || PROJ_VER="0"
BASE_C=( -std=c99 )
BASE_CXX=( -std=c++23 -DGPTGEN_VERSION="\"$PROJ_VER\"" )

# ------------------------------------------------------------- log init ---
if ! { : > "$OUT"; } 2>/dev/null; then
  echo "error: cannot write report: $OUT" >&2; exit 2
fi
{
  echo "=== gptgen syntax check ==="
  echo "Date:   $(date -Iseconds 2>/dev/null || date)"
  echo "Root:   $ROOT"
  echo "CXX:    $CXX ($("$CXX" --version 2>/dev/null | head -n1))"
  (( HAS_CC )) && echo "CC:     $CC ($("$CC" --version 2>/dev/null | head -n1))"
  echo "C++23:  __cplusplus=$CXX_LANG"
  echo "Arch:   $("$CXX" -dumpmachine 2>/dev/null)"
  echo "Env:    MSYSTEM=${MSYSTEM:-<host>}"
  echo "Define: GPTGEN_VERSION=$PROJ_VER"
  echo "Jobs:   $JOBS (mode: $( (( BASH_VERSINFO[0] > 4 || (BASH_VERSINFO[0] == 4 && BASH_VERSINFO[2] >= 3) )) && echo 'wait -n' || echo 'batch' ))"
  echo "Mode:   translation units$( ((CHECK_HEADERS)) && echo ' + headers' )"
  N_EXCL=${EXCLUDE_HEADERS[@]+${#EXCLUDE_HEADERS[@]}}
(( ${N_EXCL:-0} )) && echo "Exclude headers: ${EXCLUDE_HEADERS[*]}"
  echo "==="
  echo
} >> "$OUT"

# ------------------------------------------------------------- helpers ----
TMPDIR_LOCAL=$(mktemp -d) || { echo "error: mktemp failed" >&2; exit 2; }
trap 'rm -rf "$TMPDIR_LOCAL"' EXIT INT TERM
mkdir -p "$TMPDIR_LOCAL/logs" "$TMPDIR_LOCAL/status"
# GCC warns about '#pragma once' in a main file too: the strict log tags the
# diagnostic -Werror=pragma-once-outside-header. Compiling a header as its own
# TU is a deliberate mode of this checker, so the suppression is not Clang-only.
WNO_ONCE="-Wno-pragma-once-outside-header"
# One flag list and one compile line: six branches used to repeat both, so
# every new flag (like --strict) had to be added six times.
EXTRA=( -Wall -Wextra )
(( IS_CLANG )) && EXTRA+=( -Wno-unknown-warning-option )
WERR="-Wno-error"; (( ${STRICT:-0} )) && WERR="-Werror"
cxx_syntax() {  # compiler log file [flags...]
local cc="${1}" log="${2}" file="${3}"; shift 3
"$cc" -fsyntax-only "$WERR" "${EXTRA[@]}" "${INCLUDES[@]}" "$@" "$file" >"$log" 2>&1
}

# ================================================ вспомогательные проверки ==
aux_kind() {  # rel ext -> kind | SKIP:reason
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
  case "$ext" in
    cpp|cc|cxx) echo "c++" ;;
    c)          echo "c" ;;
    hpp|hh|hxx|h)
      (( CHECK_HEADERS )) || { echo "SKIP:headers off"; return; }
      grep -qE '^\s*//\s*syntax-check:\s*skip' "$file" 2>/dev/null \
        && { echo "SKIP:header-excluded-by-marker"; return; }
      local pat
      for pat in ${EXCLUDE_HEADERS[@]+"${EXCLUDE_HEADERS[@]}"}; do
        case "$rel" in *"$pat"*) echo "SKIP:header-excluded-by-pattern"; return ;; esac
      done
      [[ "$ext" == h ]] && echo "c-header" || echo "c++-header" ;;
    sh) echo "shell" ;;
    *)  echo "SKIP:unknown type" ;;
  esac
}

# ------------------------------------------------------------- run_check --
run_check() {  # file log rel ext -> rc
local file="${1}" log="${2}" rel="${3}" ext="${4}" rc=0
case "$ext" in
cpp|cc|cxx)
cxx_syntax "$CXX" "$log" "$file" "${BASE_CXX[@]}" ;;
c)
if (( HAS_CC )); then cxx_syntax "$CC" "$log" "$file" "${BASE_C[@]}"
else cxx_syntax "$CXX" "$log" "$file" "${BASE_CXX[@]}" -x c++ ; fi ;;
hpp|hh|hxx)
cxx_syntax "$CXX" "$log" "$file" "${BASE_CXX[@]}" $WNO_ONCE -x c++-header ;;
h)
if (( HAS_CC )); then
if cxx_syntax "$CC" "${log}.c" "$file" "${BASE_C[@]}" -x c-header; then return 0; fi
cat "${log}.c" >> "$log" 2>/dev/null; rm -f "${log}.c"
fi
cxx_syntax "$CXX" "${log}.cxx" "$file" "${BASE_CXX[@]}" $WNO_ONCE -x c++-header
rc=$?; cat "${log}.cxx" >> "$log" 2>/dev/null; rm -f "${log}.cxx"; return $rc ;;
sh)
# test.sh объявлен как POSIX sh, build-*.sh — bash: проверяем тем, чем объявлено
if head -n1 "$file" | grep -q 'bash'; then
bash -n "$file" >"$log" 2>&1
else
sh -n "$file" >"$log" 2>&1
fi ;;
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
       -o -name 'third_party' -o -name '.gptgen_patch_backups' -o -name 'dist' \) -prune \) -o \
    \( -type f ! -type l \( "${FIND_PATTERNS[@]}" \) \
       ! -name '*.bak' ! -name '*.bak.*' ! -name '*.orig' ! -name '*.rej' \
       ! -name '*.patchtmp' -print0 \) | sort -z )
TOTAL_FILES=${FILES[@]+${#FILES[@]}}; TOTAL_FILES=${TOTAL_FILES:-0}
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
       -DCMAKE_CXX_COMPILER="$CXX" -DBUILD_TESTING=OFF > "$TMPDIR_LOCAL/cmake.log" 2>&1; then
      printf '[PASS] CMakeLists.txt (configure)\n' >> "$OUT"
      TOTAL=$((TOTAL + 1)); PASS=$((PASS + 1))
    else
      CMAKE_RC=1
TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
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
