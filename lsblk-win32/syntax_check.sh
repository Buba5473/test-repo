#!/usr/bin/env bash
# ============================================================================
#  syntax_check.sh — проверка синтаксиса исходников lsblk-win32 (GNU11, sh, xml).
#  ----------------------------------------------------------------------------
#  Обходит дерево проекта и диспетчеризует каждый файл в подходящую проверку:
#    *.c        -> gcc -fsyntax-only с ТОЧНЫМИ флагами CMakeLists.txt
#                  (forced -include compat/ul_port.h, все -D, порядок -I)
#    *.h        -> то же, как отдельная TU (-x c-header), по умолчанию ВКЛ.
#    *.sh       -> bash -n / sh -n по shebang
#    *.manifest / *.xml -> python3 (ElementTree) или xmllint
#    *.rc       -> windres (если найден)
#    *.py/*.yml -> ast / PyYAML (если есть python3)
#
#  Требуется сконфигурированный build-каталог (gen/config.h, gen/libsmartcols.h,
#  _deps/util_linux-src). Автопоиск: build-ucrt64 в корне проекта и в CWD.
#  Если его нет — запустите ./build-lsblk-msys2.sh один раз или --bootstrap
#  (bootstrap выполняет только cmake-configure; первая загрузка util-linux
#  требует сети).
#
#  Использование:
#    ./syntax_check.sh [опции]
#
#  Опции:
#    -r, --root DIR            Корень проекта (по умолчанию: текущий каталог)
#    -o, --out FILE            Файл отчёта (по умолчанию: syntax_check.log)
#    -b, --build DIR           Явный путь к сконфигурированному build-каталогу
#        --bootstrap           Если контекста нет — выполнить cmake-configure
#        --upstream            Дополнительно проверить libsmartcols+libcommon
#                              из _deps (bison/flex генерируются локально)
#        --debug               Паритет Debug-сборки (-DUL_W32_TRACE=1)
#        --no-wmi              Проверять без WITH_WMI (как -DWITH_WMI=OFF)
#        --no-headers          Не проверять заголовки как отдельные TU
#    -H, --headers             (совместимость) включить проверку заголовков
#        --exclude-header PAT  Пропустить заголовки, чей путь содержит PAT
#    -j, --jobs N              Параллельных проверок (по умолчанию: nproc, max 8)
#        --cmake               Дополнительно проверить configure CMake
#                              (переиспользует уже скачанный upstream, без сети)
#    -v, --verbose             Печатать статус каждого файла в stderr
#        --strict              -Werror для НАШЕГО кода (upstream всегда -w)
#    -h, --help                Показать справку
#
#  Коды возврата:
#    0 — все проверки прошли
#    1 — есть провалы
#    2 — ошибка конфигурации (аргументы, компилятор, нет C11/MinGW/PCRE2/контекста)
#
#  Примечания:
#    - -fsyntax-only не линкует: PCRE2-проба проверяет только заголовок,
#      статические .a и системные .dll здесь не нужны.
#    - Проект Windows-only: чекер требует MinGW-w64 (MSYS2 UCRT64).
#    - Upstream-файлы (_deps) по умолчанию НЕ проверяются: это чужой код,
#      он собирается с -w; режим --upstream повторяет именно эти флаги.
#    - Требуется bash 4+ (MSYS2 UCRT64 подходит).
# ============================================================================
set -uo pipefail

usage() {
  sed -n '/^#  syntax_check.sh/,/^# =\{12,\}$/p' "$0" | sed -e 's/^#//' -e '$d'
}
die2() { echo "error: $*" >&2; exit 2; }

# ---------------------------------------------------------------- args ----
ROOT="." OUT="syntax_check.log" CHECK_HEADERS=1 VERBOSE=0 STRICT=0
WITH_CMAKE=0 JOBS="" BUILD_ARG="" BOOTSTRAP=0 UPSTREAM=0 WITH_WMI=1 CHECK_DEBUG=0
EXCLUDE_HEADERS=()
need() { [[ $# -ge 2 && "$2" != -* ]] || die2 "$1 requires a value"; }
while [[ $# -gt 0 ]]; do case "$1" in
  -r|--root)        need "$@"; ROOT="$2"; shift 2 ;;
  -o|--out)         need "$@"; OUT="$2";  shift 2 ;;
  -b|--build)       need "$@"; BUILD_ARG="$2"; shift 2 ;;
  -j|--jobs)        need "$@"; JOBS="$2"; shift 2 ;;
  --exclude-header) need "$@"; EXCLUDE_HEADERS+=("$2"); shift 2 ;;
  --bootstrap)   BOOTSTRAP=1;    shift ;;
  --upstream)    UPSTREAM=1;     shift ;;
  --debug)       CHECK_DEBUG=1;  shift ;;
  --no-wmi)      WITH_WMI=0;     shift ;;
  --no-headers)  CHECK_HEADERS=0; shift ;;
  -H|--headers)  CHECK_HEADERS=1; shift ;;
  --cmake)       WITH_CMAKE=1;   shift ;;
  -v|--verbose)  VERBOSE=1;      shift ;;
  --strict)      STRICT=1;       shift ;;
  -h|--help)     usage; exit 0 ;;
  *) die2 "unknown argument: $1" ;;
esac; done

[[ -d "$ROOT" ]] || die2 "not a directory: $ROOT"
ROOT="$(cd "$ROOT" && pwd)"
[[ -f "$ROOT/CMakeLists.txt" ]] || die2 "$ROOT does not look like lsblk-win32 (no CMakeLists.txt)"
grep -q 'project(lsblk_win32' "$ROOT/CMakeLists.txt" ||
  die2 "$ROOT does not look like lsblk-win32 (project(lsblk_win32 not found)"
[[ -f "$ROOT/compat/ul_port.h" ]] || die2 "missing compat/ul_port.h under $ROOT"

if [[ -z "$JOBS" ]]; then
  JOBS=$( (command -v nproc >/dev/null && nproc) || echo 4 )
  (( JOBS > 8 )) && JOBS=8
fi
[[ "$JOBS" =~ ^[0-9]+$ ]] && (( JOBS >= 1 )) || die2 "bad --jobs value: $JOBS"

# ----------------------------------------------------------- compiler -----
if [[ -z "${CC:-}" ]]; then
  for c in gcc clang cc; do command -v "$c" >/dev/null 2>&1 && { CC="$c"; break; }; done
fi
[[ -n "${CC:-}" ]] || die2 "no C compiler found (pacman -S mingw-w64-ucrt-x86_64-gcc)"

IS_CLANG=0
case "$("$CC" --version 2>/dev/null | head -n1)" in *[Cc]lang*) IS_CLANG=1 ;; esac

# ---- гейт C11 ----
C_LANG=$(printf '' | "$CC" -std=c11 -x c -E -dM - 2>/dev/null |
  sed -nE 's/^#define __STDC_VERSION__ ([0-9]+L?)/\1/p')
C_LANG_NUM=${C_LANG%%[^0-9]*}
if [[ -z "$C_LANG_NUM" ]] || (( C_LANG_NUM < 201112 )); then
  die2 "$CC does not provide C11 (__STDC_VERSION__=${C_LANG:-unknown})"
fi

# ---- гейт платформы: проект Windows-only ----
TARGET=$("$CC" -dumpmachine 2>/dev/null)
case "$TARGET" in
  *mingw*|*windows-gnu*) ;;
  *) die2 "$CC targets '$TARGET'; проект собирается только в MSYS2 UCRT64/CLANG64 (MinGW-w64 ABI)" ;;
esac
UCRT_WARN=""
if [[ "${MSYSTEM:-}" != "UCRT64" && "${MSYSTEM:-}" != "CLANG64" ]]; then
  UCRT_WARN="MSYSTEM=${MSYSTEM:-<unset>} (целевые среды UCRT64/CLANG64; возможны отличия ABI/заголовков)"
  echo "warning: $UCRT_WARN" >&2
fi

# ---- проба PCRE2 POSIX (нужна для compat/include/regex.h) ----
printf '#include <pcre2posix.h>\n' | "$CC" -std=c11 -fsyntax-only -x c - >/dev/null 2>&1 ||
  die2 "pcre2posix.h не найден: pacman -S mingw-w64-ucrt-x86_64-pcre2"

HAS_PY=0; command -v python3 >/dev/null 2>&1 && HAS_PY=1

# ------------------------------------------------------------- tmp --------
TMPDIR_LOCAL=$(mktemp -d) || die2 "mktemp failed"
trap 'rm -rf "$TMPDIR_LOCAL"' EXIT INT TERM
mkdir -p "$TMPDIR_LOCAL/logs" "$TMPDIR_LOCAL/status"

# --------------------------------------------- build-контекст (gen/_deps) --
ctx_ok() { [[ -f "$1/gen/config.h" && -f "$1/gen/libsmartcols.h" ]]; }
find_build() {
  local d
  for d in "$ROOT/build-ucrt64" "$PWD/build-ucrt64" "$ROOT"/build*/ "$PWD"/build*/; do
    d="${d%/}"
    [[ -d "$d" ]] || continue
    ctx_ok "$d" && { echo "$d"; return 0; }
  done
  return 1
}
WMI_CMAKE=ON; (( WITH_WMI )) || WMI_CMAKE=OFF
bootstrap_into() {
  local bd="$1"
  command -v cmake >/dev/null 2>&1 || die2 "cmake not found (pacman -S mingw-w64-ucrt-x86_64-cmake)"
  command -v git   >/dev/null 2>&1 || die2 "git not found (pacman -S git)"
  echo "Bootstrap: cmake-configure в $bd (первый запуск скачивает util-linux)..." >&2
  local gen=()
  command -v ninja >/dev/null 2>&1 && gen=( -G Ninja )
  if ! cmake -S "$ROOT" -B "$bd" "${gen[@]}" -DCMAKE_BUILD_TYPE=Release \
       -DCMAKE_C_COMPILER="$CC" -DWITH_WMI="$WMI_CMAKE" \
       >"$TMPDIR_LOCAL/bootstrap.log" 2>&1; then
    sed 's/^/    | /' "$TMPDIR_LOCAL/bootstrap.log" >&2
    die2 "bootstrap configure failed"
  fi
}

BUILD_DIR=""
if [[ -n "$BUILD_ARG" ]]; then
  if ctx_ok "$BUILD_ARG"; then BUILD_DIR="$BUILD_ARG"
  elif (( BOOTSTRAP )); then
    bootstrap_into "$BUILD_ARG"
    ctx_ok "$BUILD_ARG" && BUILD_DIR="$BUILD_ARG"
  else
    die2 "в --build каталоге нет сгенерированного контекста: $BUILD_ARG (запустите сборку или добавьте --bootstrap)"
  fi
else
  BUILD_DIR=$(find_build || true)
  if [[ -z "$BUILD_DIR" ]] && (( BOOTSTRAP )); then
    bootstrap_into "$ROOT/build-ucrt64"
    ctx_ok "$ROOT/build-ucrt64" && BUILD_DIR="$ROOT/build-ucrt64"
  fi
fi
[[ -n "$BUILD_DIR" ]] ||
  die2 "не найден сконфигурированный build-каталог (gen/config.h + _deps/util_linux-src). Запустите ./build-lsblk-msys2.sh один раз либо добавьте --bootstrap"

GEN="$BUILD_DIR/gen"
# upstream живёт в персистентном кэше; legacy _deps поддержан
UL_CACHE=$(sed -nE 's/^UL_CACHE_DIR:PATH=(.*)$/\1/p' "$BUILD_DIR/CMakeCache.txt" 2>/dev/null | head -n1)
[[ -n "$UL_CACHE" ]] || UL_CACHE="$ROOT/.deps-cache"
UL_SRC="$UL_CACHE/util_linux-src"
[[ -f "$UL_SRC/include/c.h" ]] || UL_SRC="$BUILD_DIR/_deps/util_linux-src"
[[ -f "$UL_SRC/include/c.h" ]] ||
  die2 "исходники util-linux не найдены ($UL_CACHE/util_linux-src). Выполните полную сборку или --bootstrap"
SC="$UL_SRC/libsmartcols/src"
UL_VER=$(sed -nE 's/^#define PACKAGE_VERSION[[:space:]]+"([^"]*)"/\1/p' "$GEN/config.h" | head -n1)

# --------------------------------------------------------------- flags ----
# Точная реплика target_compile_definitions / target_include_directories /
# target_compile_options из CMakeLists.txt (таргет lsblk).
INCLUDES=( -I"$GEN" -I"$ROOT/compat/include" -I"$UL_SRC/include" -I"$SC" -I"$ROOT/src" )
DEFS=( -DHAVE_CONFIG_H -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX
       -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DPCRE2_STATIC -D__USE_MINGW_ANSI_STDIO=0 )
(( WITH_WMI )) && DEFS+=( -DWITH_WMI=1 )
(( CHECK_DEBUG )) && DEFS+=( -DUL_W32_TRACE=1 )
# E/C: повторяем определения, найденные CMake-пробами этого build-каталога
grep -q '^HAVE_LB_PROVISIONING:INTERNAL=1' "$BUILD_DIR/CMakeCache.txt" 2>/dev/null &&
  DEFS+=( -DHAVE_LB_PROVISIONING=1 )
if grep -q '^WITH_BLKID:BOOL=ON' "$BUILD_DIR/CMakeCache.txt" 2>/dev/null; then
  DEFS+=( -DWITH_BLKID=1 ); INCLUDES+=( -I"$UL_SRC/libblkid/src" )
fi
FORCE=( -include "$ROOT/compat/ul_port.h" )
BASE_C=( -std=gnu11 -Wno-unused-parameter )
EXTRA=( -Wall -Wextra -Wformat -Wformat-security )
(( IS_CLANG )) && EXTRA+=( -Wno-unknown-warning-option )
WERR="-Wno-error"; (( STRICT )) && WERR="-Werror"
UP_RELAX=( -Wno-implicit-function-declaration -Wno-int-conversion
           -Wno-incompatible-pointer-types )

c_syntax() {  # log file [flags...]
  local log="$1" file="$2"; shift 2
  "$CC" -fsyntax-only "$WERR" "${EXTRA[@]}" "${INCLUDES[@]}" "${DEFS[@]}" "${FORCE[@]}" \
        "$@" "$file" >"$log" 2>&1
}

# ------------------------------------------------- upstream (опционально) --
UPGEN=""
if (( UPSTREAM )); then
  command -v bison >/dev/null 2>&1 || die2 "bison not found (pacman -S bison)"
  command -v flex  >/dev/null 2>&1 || die2 "flex not found (pacman -S flex)"
  UPGEN="$TMPDIR_LOCAL/gen"; mkdir -p "$UPGEN"
  if ! bison -o "$UPGEN/filter-parser.c" --defines="$UPGEN/filter-parser.h" \
       "$SC/filter-parser.y" >"$TMPDIR_LOCAL/bison.log" 2>&1; then
    sed 's/^/    | /' "$TMPDIR_LOCAL/bison.log" >&2; die2 "bison failed on filter-parser.y"
  fi
  if ! flex --header-file="$UPGEN/filter-scanner.h" --outfile="$UPGEN/filter-scanner.c" \
       "$SC/filter-scanner.l" >"$TMPDIR_LOCAL/flex.log" 2>&1; then
    sed 's/^/    | /' "$TMPDIR_LOCAL/flex.log" >&2; die2 "flex failed on filter-scanner.l"
  fi
  INCLUDES=( -I"$UPGEN" "${INCLUDES[@]}" )
fi

is_upstream() {
  case "$1" in "$SC"/*|"$UL_SRC/lib/"*) return 0 ;; esac
  [[ -n "$UPGEN" && "$1" == "$UPGEN"/* ]]
}
rel_of() {
  local f="$1"
  if [[ -n "$UPGEN" && "$f" == "$UPGEN"/* ]]; then printf 'upstream/gen/%s' "${f#"$UPGEN"/}"
  elif [[ "$f" == "$UL_SRC"/* ]]; then printf 'upstream/%s' "${f#"$UL_SRC"/}"
  else printf '%s' "${f#"$ROOT"/}"; fi
}

# ------------------------------------------------------------- log init ---
if ! { : > "$OUT"; } 2>/dev/null; then die2 "cannot write report: $OUT"; fi
{
  echo "=== lsblk-win32 syntax check ==="
  echo "Date:    $(date -Iseconds 2>/dev/null || date)"
  echo "Root:    $ROOT"
  echo "CC:      $CC ($("$CC" --version 2>/dev/null | head -n1))"
  echo "C11:     __STDC_VERSION__=$C_LANG"
  echo "Arch:    $TARGET"
  echo "Env:     MSYSTEM=${MSYSTEM:-<host>}"
  [[ -n "$UCRT_WARN" ]] && echo "Warn:    $UCRT_WARN"
  echo "Build:   $BUILD_DIR"
  echo "UL:      $UL_SRC (version ${UL_VER:-unknown})"
  echo "WMI:     $WMI_CMAKE"
  echo "Flags:   ${BASE_C[*]} ${EXTRA[*]} $WERR + forced -include compat/ul_port.h"
  echo "Jobs:    $JOBS (mode: $( (( BASH_VERSINFO[0] > 4 || (BASH_VERSINFO[0] == 4 && BASH_VERSINFO[2] >= 3) )) && echo 'wait -n' || echo 'batch' ))"
  echo "Mode:    translation units$( ((CHECK_HEADERS)) && echo ' + headers' )$( ((UPSTREAM)) && echo ' + upstream' )"
  N_EXCL=${EXCLUDE_HEADERS[@]+${#EXCLUDE_HEADERS[@]}}
  (( ${N_EXCL:-0} )) && echo "Exclude headers: ${EXCLUDE_HEADERS[*]}"
  echo "==="
  echo
} >> "$OUT"

# ------------------------------------------------------------- classify ---
classify() {  # rel ext file -> kind | SKIP:reason
  local rel="$1" ext="$2" file="$3"
  if is_upstream "$file"; then echo "c-upstream"; return; fi
  case "$ext" in
    c)
grep -qE '^\s*//\s*syntax-check:\s*skip' "$file" 2>/dev/null &&
{ echo "SKIP:excluded-by-marker"; return; }
echo "c" ;;
    h)
      (( CHECK_HEADERS )) || { echo "SKIP:headers off"; return; }
      grep -qE '^\s*//\s*syntax-check:\s*skip' "$file" 2>/dev/null &&
        { echo "SKIP:header-excluded-by-marker"; return; }
      local pat
      for pat in ${EXCLUDE_HEADERS[@]+"${EXCLUDE_HEADERS[@]}"}; do
        case "$rel" in *"$pat"*) echo "SKIP:header-excluded-by-pattern"; return ;; esac
      done
      echo "c-header" ;;
    sh) echo "shell" ;;
    manifest|xml)
      if (( HAS_PY )); then echo "xml"
      elif command -v xmllint >/dev/null 2>&1; then echo "xml-lint"
      else echo "SKIP:no python3/xmllint"; fi ;;
    rc)
      command -v windres >/dev/null 2>&1 && echo "rc" || echo "SKIP:windres not found" ;;
    py)
      (( HAS_PY )) && echo "python" || echo "SKIP:python3 not found" ;;
    yml|yaml)
      (( HAS_PY )) && python3 -c 'import yaml' 2>/dev/null && echo "yaml" ||
        echo "SKIP:python3/PyYAML not found" ;;
    *)  echo "SKIP:unknown type" ;;
  esac
}

# ------------------------------------------------------------- run_check --
run_check() {  # kind file log -> rc
  local kind="$1" file="$2" log="$3"
  case "$kind" in
    c)          c_syntax "$log" "$file" "${BASE_C[@]}" ;;
    c-header)   c_syntax "$log" "$file" "${BASE_C[@]}" -Wno-pragma-once-outside-header -x c-header ;;
    c-upstream) "$CC" -fsyntax-only -w "${UP_RELAX[@]}" "${INCLUDES[@]}" "${DEFS[@]}" \
                      "${FORCE[@]}" "${BASE_C[@]}" "$file" >"$log" 2>&1 ;;
    shell)
      if head -n1 "$file" | grep -q 'bash'; then bash -n "$file" >"$log" 2>&1
      else sh -n "$file" >"$log" 2>&1; fi ;;
    python)  python3 -c 'import ast,sys; ast.parse(open(sys.argv[1],encoding="utf-8",errors="replace").read(), filename=sys.argv[1])' "$file" >"$log" 2>&1 ;;
    yaml)    python3 -c 'import sys,yaml; yaml.safe_load(open(sys.argv[1],encoding="utf-8"))' "$file" >"$log" 2>&1 ;;
    xml)     python3 -c 'import sys,xml.etree.ElementTree as E; E.parse(sys.argv[1])' "$file" >"$log" 2>&1 ;;
    xml-lint) xmllint --noout "$file" >"$log" 2>&1 ;;
    rc)      ( cd "$(dirname "$file")" &&
               windres --include-dir "$ROOT/res" -i "$(basename "$file")" -O res -o "$log.res" ) >"$log" 2>&1 ;;
  esac
}

# ------------------------------------------------------------- check_one --
check_one() {
  local idx="$1" file="$2"
  local rel; rel=$(rel_of "$file")
  local ext="${file##*.}"
  local tag; tag=$(printf '%05d' "$idx")
  local st="$TMPDIR_LOCAL/status/$tag" log="$TMPDIR_LOCAL/logs/$tag.log" kind
  kind=$(classify "$rel" "$ext" "$file")
  if [[ "$kind" == SKIP:* ]]; then
    printf 'SKIP\t%s\t%s\n' "${kind#SKIP:}" "$rel" > "$st"
    (( VERBOSE )) && printf 'SKIP %s (%s)\n' "$rel" "${kind#SKIP:}" >&2
    return 0
  fi
  : > "$log"
  if run_check "$kind" "$file" "$log"; then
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

SORT_Z=0
if printf 'b\0a\0' | sort -z >/dev/null 2>&1; then SORT_Z=1; fi
FIND_PATTERNS=( -name '*.c' -o -name '*.sh' -o -name '*.py'
                -o -name '*.yml' -o -name '*.yaml'
                -o -name '*.manifest' -o -name '*.xml' -o -name '*.rc' )
(( CHECK_HEADERS )) && FIND_PATTERNS+=( -o -name '*.h' )

FILES=()
while IFS= read -r -d '' f; do FILES+=("$f"); done < <(
  find -P "$ROOT" \
    \( -type d \( -name build -o -name 'build-*' -o -name '.git' -o -name '.vs' \
       -o -name 'CMakeFiles' -o -name '_deps' -o -name 'cmake-build-*' \
       -o -name 'third_party' -o -name 'dist' -o -name '.cache' -o -name '.deps-cache' \) -prune \) -o \
    \( -type f ! -type l \( "${FIND_PATTERNS[@]}" \) \
       ! -name 'patch_lsblk_win32*.py' ! -name '*.bak' ! -name '*.bak.*' ! -name '*.orig' ! -name '*.rej' \
       ! -name '*.patchtmp' -print0 \) | { if (( SORT_Z )); then sort -z; else cat; fi; } )

if (( SORT_Z == 0 )); then
  for (( si = 1; si < ${#FILES[@]}; si++ )); do
    key="${FILES[$si]}"; sj=$((si - 1))
    while (( sj >= 0 )) && [[ "${FILES[$sj]}" > "$key" ]]; do
      FILES[$((sj + 1))]="${FILES[$sj]}"; sj=$((sj - 1))
    done
    FILES[$((sj + 1))]="$key"
  done
fi

# Upstream-файлы добавляются явно (walk их вырезает через _deps):
# список 1:1 с SCOLS_SOURCES из CMakeLists.txt + сгенерированные parser/scanner.
if (( UPSTREAM )); then
  for f in "$SC"/{iter,symbols,cell,column,line,table,print,print-api,version,calculate,grouping,walk,init,filter,filter-param,filter-expr}.c \
           "$UPGEN/filter-parser.c" "$UPGEN/filter-scanner.c" \
           "$UL_SRC/lib/"{buffer,color-names,debug,encode,jsonwrt,mbsalign,strutils,c_strtod}.c; do
    if [[ -f "$f" ]]; then FILES+=("$f")
    else echo "warning: upstream file missing: $f" >&2; fi
  done
fi

TOTAL_FILES=${#FILES[@]}
(( TOTAL_FILES > 0 )) || die2 "no source files found under $ROOT"

# ============================================================ параллель ====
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
    rel=$(rel_of "${FILES[$k]}")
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
    cm_extra=( -DCMAKE_BUILD_TYPE=$( ((CHECK_DEBUG)) && echo Debug || echo Release )
               -DCMAKE_C_COMPILER="$CC" -DWITH_WMI="$WMI_CMAKE"
               -DWITH_TRACE:BOOL=$( ((CHECK_DEBUG)) && echo ON || echo OFF ) )
    # Переиспользуем уже скачанный upstream: без сети и без мутации рабочего build.
    cm_extra+=( -DFETCHCONTENT_SOURCE_DIR_UTIL_LINUX="$UL_SRC" -DFETCHCONTENT_FULLY_DISCONNECTED=ON )
    command -v ninja >/dev/null 2>&1 && cm_extra+=( -G Ninja )
    echo "Running CMake configure check ..." >&2
    if cmake -S "$ROOT" -B "$CM_TMP" "${cm_extra[@]}" > "$TMPDIR_LOCAL/cmake.log" 2>&1; then
      printf '[PASS] CMakeLists.txt (configure)\n' >> "$OUT"
      TOTAL=$((TOTAL + 1)); PASS=$((PASS + 1))
    else
      CMAKE_RC=1; TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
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
