#!/usr/bin/env bash
# ============================================================================
#  build-lsblk-msys2.sh — сборка lsblk-win32 в MSYS2 (UCRT64 или CLANG64).
#  Окружение определяется АВТОМАТИЧЕСКИ по $MSYSTEM:
#    UCRT64  -> gcc,   каталог build-ucrt64[-debug]
#    CLANG64 -> clang, каталог build-clang64[-debug]
#  Санитайзеры (--ubsan/--asan) доступны ТОЛЬКО в CLANG64 (compiler-rt);
#  в UCRT64 они отвергаются до начала сборки.
# ============================================================================
set -Eeuo pipefail
trap 'echo "[ОШИБКА] строка $LINENO: команда завершилась с кодом $?" >&2' ERR

SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

UL_REF="v2.42.4"
CPU_ARCH="x86-64-v2"                     # generic | x86-64-v2 | x86-64-v3 | native
JOBS="$(nproc)"
ASSUME_YES=0; NO_INSTALL=0; KEEP_BUILD=0; WITH_WMI=ON; RUN_AFTER=0; WITH_BLKID=OFF
# WITH_* flags hold CMake strings ON/OFF. Never test them with (( )):
# under `set -u` bash evaluates the value as a variable name and dies
# with "OFF: unbound variable". Use [[ "$FLAG" == ON ]] instead.
DEBUG=0; BUILD_TYPE=Release; WITH_UBSAN=OFF; WITH_ASAN=OFF

# ============================================================ ОБЩИЙ БЛОК ====
# Конвейер не зависит от окружения; параметры среды задаёт detect_environment().

usage() {
  cat <<EOF
Использование: $0 [опции]
Среда сборки определяется автоматически по \$MSYSTEM (UCRT64=gcc, CLANG64=clang).
Санитайзеры (--ubsan/--asan) поддерживаются ТОЛЬКО в CLANG64.

  --ref=TAG        тег/ветка util-linux (по умолчанию ${UL_REF})
  --arch=TARGET    generic|x86-64|x86-64-v2|x86-64-v3|x86-64-v4|native
                   generic = baseline x86-64; v2+ (default ${CPU_ARCH}) requires SSE4.2/POPCNT CPU
  --jobs=N         параллелизм сборки (по умолчанию ${JOBS})
  --no-wmi         отключить опрос Storage Spaces через WMI
--blkid          EXPERIMENTAL: upstream libblkid as second probe stage
  --yes            установить недостающие пакеты без вопроса
  --no-install     только проверить компоненты и выйти при их отсутствии
  --keep-build     не очищать каталог сборки (инкрементальная сборка)
  --debug          отладочная сборка (Debug, -g3, трассировка, без strip;
                   отдельный каталог build-<env>-debug)
  --ubsan          debug + UndefinedBehaviorSanitizer (только CLANG64)
  --asan           debug + AddressSanitizer (только CLANG64)
  --run            запустить lsblk.exe после сборки
  -h, --help       эта справка
EOF
}

print_debug_usage() {
  cat <<HELPEOF

============================================================
 Использование debug-сборки
============================================================
Бинарник: $OUT
  Debug: -O0 -g3, frame pointers, stack-protector, без strip.
  Среда: ${MSYSTEM} (${CC_BIN}).

Трассировка: LSBLK_DEBUG=all|cli,scan,vol,probe,wmi|<mask>
  категории: cli=1 scan=2 vol=4 probe=8 wmi=16  (0x6 = scan,vol)

  LSBLK_DEBUG=all       "$OUT" -f
  LSBLK_DEBUG=scan,vol  "$OUT" -s C:
  LSBLK_DEBUG=probe     "$OUT" -f
  LSBLK_DEBUG=wmi       "$OUT"
  LSBLK_DEBUG=0x6       "$OUT"

Отладка upstream-рендера (работает и в release):
  LIBSMARTCOLS_DEBUG=all        "$OUT" -J
  LIBSMARTCOLS_DEBUG=help       "$OUT"
  LIBSMARTCOLS_DEBUG_PADDING=1  "$OUT"

Отладчик (символы на месте):
  $DBG_INSTALL
  $DBG_CMD
============================================================
HELPEOF
}

print_release_debug_info() {
  cat <<HELPEOF

------------------------------------------------------------
 Отладка в release-сборке (что работает без --debug)
------------------------------------------------------------
Бинарник: $OUT (stripped, -O3/LTO), среда ${MSYSTEM}.

Работает всегда — debug-маски upstream libsmartcols вкомпилированы:
  LIBSMARTCOLS_DEBUG=all        "$OUT" -J
  LIBSMARTCOLS_DEBUG=help       "$OUT"
  LIBSMARTCOLS_DEBUG_PADDING=1  "$OUT"

НЕ работает в release:
  LSBLK_DEBUG=...  — нативная трассировка TR() скомпилирована как if (0)
  gdb/lldb по символам — бинарник stripped

Санитайзеры: только в CLANG64 (--ubsan/--asan); в UCRT64 отвергаются.
Полная отладка:
  ./build-lsblk-msys2.sh --debug
------------------------------------------------------------
HELPEOF
}

check_components() {
  local cc_pkg="${PKG_PREFIX}-gcc"
  [[ "$CC_BIN" == clang ]] && cc_pkg="${PKG_PREFIX}-clang"
  declare -A TOOLS=(
    ["$CC_BIN"]="$cc_pkg"
    [cmake]="${PKG_PREFIX}-cmake"
    [ninja]="${PKG_PREFIX}-ninja"
    [windres]="${PKG_PREFIX}-binutils"
    [strip]="${PKG_PREFIX}-binutils"
    [objdump]="${PKG_PREFIX}-binutils"
    [git]=git [bison]=bison [flex]=flex
  )
  local MISSING_PKGS=() MISSING_BINS=() bin pkg lib
  for bin in "${!TOOLS[@]}"; do
    if ! command -v "$bin" >/dev/null 2>&1; then
      MISSING_BINS+=("$bin"); pkg="${TOOLS[$bin]}"
      [[ " ${MISSING_PKGS[*]:-} " == *" $pkg "* ]] || MISSING_PKGS+=("$pkg")
    fi
  done
  for lib in libpcre2-posix.a libpcre2-8.a; do
    if [[ ! -f "${MSYSTEM_PREFIX}/lib/${lib}" ]]; then
      pkg="${PKG_PREFIX}-pcre2"
      [[ " ${MISSING_PKGS[*]:-} " == *" $pkg "* ]] || MISSING_PKGS+=("$pkg")
      MISSING_BINS+=("$lib")
    fi
  done
  if [[ "$WITH_UBSAN" == ON || "$WITH_ASAN" == ON ]]; then
    pkg="${PKG_PREFIX}-compiler-rt"
    pacman -Qq "$pkg" >/dev/null 2>&1 || { MISSING_PKGS+=("$pkg"); MISSING_BINS+=("compiler-rt"); }
  fi

  if ((${#MISSING_PKGS[@]})); then
    echo "[ВНИМАНИЕ] Отсутствуют компоненты: ${MISSING_BINS[*]}"
    echo "           Требуемые пакеты: ${MISSING_PKGS[*]}"
    if ((NO_INSTALL)); then
      echo "Установите вручную: pacman -S --needed ${MISSING_PKGS[*]}"; exit 1
    fi
    if ((!ASSUME_YES)); then
      read -r -p "Установить недостающие пакеты через pacman? [Y/n] " ans
      case "${ans:-Y}" in [YyДд]*|"") ;; *) echo "Отказано. Выход."; exit 1 ;; esac
    fi
    pacman -S --needed --noconfirm "${MISSING_PKGS[@]}"
  else
    echo "[OK] Все компоненты сборки на месте."
  fi
}

prepare_build_dir() {
  if ((KEEP_BUILD==0)); then
    case "$BUILD_DIR" in
      "$PWD"/build-ucrt64|"$PWD"/build-ucrt64-debug|"$PWD"/build-clang64|"$PWD"/build-clang64-debug)
        rm -rf -- "$BUILD_DIR" ;;
      *) echo "[ОШИБКА] Небезопасный путь сборки: $BUILD_DIR" >&2; exit 1 ;;
    esac
  fi
  mkdir -p -- "$BUILD_DIR"
}

configure_and_build() {
  echo "[INFO] Конфигурация (${BUILD_TYPE}, ${MSYSTEM}/${CC_BIN}, util-linux ${UL_REF}, -march=${CPU_ARCH}, trace=${WITH_TRACE}, ubsan=${WITH_UBSAN}, asan=${WITH_ASAN})…"
  cmake -S "$SRC_DIR" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
    -DCMAKE_C_COMPILER="$CC_BIN" \
    -DUL_REF="$UL_REF" \
    -DCPU_ARCH="$CPU_ARCH" \
    -DWITH_WMI:BOOL=${WITH_WMI} \
    -DWITH_BLKID:BOOL=${WITH_BLKID} \
    -DWITH_TRACE:BOOL=${WITH_TRACE} \
    -DWITH_UBSAN:BOOL=${WITH_UBSAN} \
    -DWITH_ASAN:BOOL=${WITH_ASAN}
  echo "[INFO] Компиляция…"
  cmake --build "$BUILD_DIR" -j "$JOBS"
}

strip_binary() {
  SZ_BEFORE=$(stat -c %s "$OUT")
  if ((DEBUG)); then
    echo "[INFO] Debug-сборка: символы сохранены, strip пропущен."
    SZ_AFTER=$SZ_BEFORE
  else
    strip --strip-all \
          --remove-section=.comment \
          --remove-section=.note \
          --remove-section=.gnu_debuglink \
          "$OUT" 2>/dev/null || strip --strip-all "$OUT"
    SZ_AFTER=$(stat -c %s "$OUT")
  fi
}

audit_imports() {
  echo "============================================================"
  echo "[INFO] Бинарник: $OUT"
  printf "[INFO] Размер: %s -> %s байт (-%s%%)\n" "$SZ_BEFORE" "$SZ_AFTER" \
         "$(( (SZ_BEFORE-SZ_AFTER)*100 / (SZ_BEFORE?SZ_BEFORE:1) ))"
  echo "[INFO] Таблица импорта DLL:"
  mapfile -t DLLS < <(objdump -p "$OUT" | awk '/DLL Name:/ {print $3}')
  printf '         %s\n' "${DLLS[@]}"
  # dbghelp.dll — нативная DLL, нужна символизатору ASan (CLANG64).
  # UCRT (ucrtbase.dll и api-ms-win-crt-*) — системный CRT Windows 10+:
  # API-sets форвардятся загрузчиком в ucrtbase.dll, -static их не убирает.
  # CFGMGR32.dll — реальное имя импорта CfgMgr32 (в старом whitelist опечатка).
  local WHITELIST='^(KERNEL32\.dll|ADVAPI32\.dll|ole32\.dll|OLEAUT32\.dll|CFGMGR32\.dll|SETUPAPI\.dll|USER32\.dll|GDI32\.dll|SHELL32\.dll|WS2_32\.dll|bcrypt\.dll|VERSION\.dll|wbemuuid\.dll|ntdll\.dll|DBGHELP\.dll|ucrtbase\.dll|api-ms-win-(crt|core)-[a-z0-9-]+\.dll)$'
  local BAD=0 d
  for d in "${DLLS[@]}"; do
    if grep -Eqi '^msvcrt\.dll$' <<<"$d"; then
      echo "[ПРЕДУПРЕЖДЕНИЕ] legacy CRT-импорт $d при -static (ожидался UCRT: api-ms-win-crt-*/ucrtbase)"
    elif ! grep -Eqi "$WHITELIST" <<<"$d"; then
      echo "[НАРУШЕНИЕ] Не-нативная зависимость: $d"; BAD=1
    fi
  done
  echo "============================================================"
  if ((BAD)); then
    echo "[ОШИБКА] Обнаружены сторонние DLL (MinGW/MSYS2 runtime)." >&2; exit 1
  fi
  echo "[OK] Только нативные компоненты Windows 10+. Бинарник автономен."
}

# ==================================================== ОПРЕДЕЛЕНИЕ ОКРУЖЕНИЯ ==
detect_environment() {
  case "${MSYSTEM:-}" in
    UCRT64)  ENV_TAG="ucrt64";  PKG_PREFIX="mingw-w64-ucrt-x86_64";  CC_BIN="gcc" ;;
    CLANG64) ENV_TAG="clang64"; PKG_PREFIX="mingw-w64-clang-x86_64"; CC_BIN="clang" ;;
    *)
      echo "[ОШИБКА] Поддерживаются только оболочки MSYS2 UCRT64 и CLANG64 (сейчас MSYSTEM=${MSYSTEM:-не задано})." >&2
      exit 2 ;;
  esac
  if [[ "$WITH_UBSAN" == ON || "$WITH_ASAN" == ON ]] && [[ "$ENV_TAG" != "clang64" ]]; then
    echo "[ОШИБКА] Сборка с санитайзерами (--ubsan/--asan) поддерживается только в CLANG64." >&2
    echo "         В UCRT64 (GCC/MinGW) sanitizer runtime недоступен/ненадёжен." >&2
    echo "         Откройте оболочку MSYS2 CLANG64 и повторите." >&2
    exit 2
  fi
  case "$(uname -m)" in x86_64) ;; *) echo "[ОШИБКА] Требуется x86_64." >&2; exit 2 ;; esac

  case "$ENV_TAG:$DEBUG" in
    ucrt64:0)  BUILD_DIR="${PWD}/build-ucrt64" ;;
    ucrt64:1)  BUILD_DIR="${PWD}/build-ucrt64-debug" ;;
    clang64:0) BUILD_DIR="${PWD}/build-clang64" ;;
    clang64:1) BUILD_DIR="${PWD}/build-clang64-debug" ;;
  esac
  OUT="${BUILD_DIR}/lsblk.exe"
  WITH_TRACE=OFF; ((DEBUG)) && WITH_TRACE=ON

  if [[ "$ENV_TAG" == clang64 ]]; then
    DBG_INSTALL="pacman -S --needed mingw-w64-clang-x86_64-lldb"
    DBG_CMD="lldb \"$OUT\" -o 'breakpoint set -n scan_volumes' -o run"
  else
    DBG_INSTALL="pacman -S --needed mingw-w64-ucrt-x86_64-gdb"
    DBG_CMD="gdb \"$OUT\" -ex 'break scan_volumes' -ex run"
  fi
  echo "[INFO] Окружение: MSYSTEM=$MSYSTEM, компилятор=$CC_BIN, prefix=${MSYSTEM_PREFIX}, arch=$(uname -m)"
}

# ---------------------------------------------------------------- args ----
for a in "$@"; do
  case "$a" in
    --ref=*)        UL_REF="${a#*=}" ;;
    --arch=*)       CPU_ARCH="${a#*=}" ;;
    --jobs=*)       JOBS="${a#*=}" ;;
    --no-wmi)       WITH_WMI=OFF ;;
--blkid)        WITH_BLKID=ON ;;
    --yes|-y)       ASSUME_YES=1 ;;
    --no-install)   NO_INSTALL=1 ;;
    --keep-build)   KEEP_BUILD=1 ;;
    --run)          RUN_AFTER=1 ;;
    --debug)        DEBUG=1; BUILD_TYPE=Debug ;;
    --ubsan)        DEBUG=1; BUILD_TYPE=Debug; WITH_UBSAN=ON ;;
    --asan)         DEBUG=1; BUILD_TYPE=Debug; WITH_ASAN=ON ;;
    -h|--help)      usage; exit 0 ;;
    *) echo "Неизвестная опция: $a" >&2; usage; exit 2 ;;
  esac
done

case "$CPU_ARCH" in
  generic|x86-64|x86-64-v2|x86-64-v3|x86-64-v4|native) ;;
  *) echo "[ОШИБКА] --arch: допустимо generic|x86-64|x86-64-v2|x86-64-v3|x86-64-v4|native" >&2; exit 2 ;;
esac
detect_environment
check_components
prepare_build_dir
configure_and_build
strip_binary
audit_imports
if ((DEBUG)); then print_debug_usage; else print_release_debug_info; fi
if [[ "$WITH_UBSAN" == ON || "$WITH_ASAN" == ON ]]; then
  echo "[INFO] Санитайзеры активны: UBSAN=${WITH_UBSAN} ASAN=${WITH_ASAN} (только CLANG64)."
fi
((RUN_AFTER)) && "$OUT" -f || true
