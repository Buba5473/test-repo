#!/usr/bin/env bash
#******************************************************************************#
# gptgen — сборка в MSYS2: UCRT64 (GCC) или CLANG64 (Clang/LLVM).              #
# Среда определяется автоматически. Цель: amd64, Windows 10+.                  #
# Релиз: максимум оптимизации, статические зависимости, глубокий стриппинг.    #
# --asan: только CLANG64, диагностическая сборка (не static, не stripped).     #
#******************************************************************************#
set -Eeuo pipefail

PROJECT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
cd "$PROJECT_DIR"

#=============================================================================#
#                             ОБЩИЙ БЛОК                                      #
#   Всё, что не зависит от среды. Профили ниже задают только переменные.      #
#=============================================================================#

C_RED=$'\033[31m'; C_GRN=$'\033[32m'; C_YEL=$'\033[33m'; C_CYN=$'\033[36m'; C_OFF=$'\033[0m'
say()  { printf '%s==>%s %s\n' "$C_CYN" "$C_OFF" "$*"; }
ok()   { printf '%s  ok%s %s\n' "$C_GRN" "$C_OFF" "$*"; }
warn() { printf '%swarn%s %s\n' "$C_YEL" "$C_OFF" "$*" >&2; }
die()  { printf '%sFAIL%s %s\n' "$C_RED" "$C_OFF" "$*" >&2; exit 1; }
trap 'rc=$?; printf "%sFAIL%s строка %s: %s (код %s)\n" "$C_RED" "$C_OFF" "$LINENO" "$BASH_COMMAND" "$rc" >&2' ERR

relaunch_hint() {
  printf '  C:\\msys64\\msys2_shell.cmd -%s -defterm -here -no-start -c "./%s%s"\n' \
         "$1" "$(basename -- "${BASH_SOURCE[0]}")" "${2:-}"
}

usage() {
  cat <<EOF
Использование: ./$(basename -- "${BASH_SOURCE[0]}") [опции]

Среда (UCRT64 / CLANG64) определяется автоматически по MSYSTEM.

  --asan                        AddressSanitizer (ТОЛЬКО CLANG64). Форсирует:
                                BUILD_STATIC=OFF, LTO off, без стриппинга, тесты on
  --arch v2|v3|native|baseline  набор инструкций (по умолчанию v2 — безопасно для Win10+)
  --tune CPU                    -mtune (generic, skylake, znver3, ...)
  --jobs N                      параллелизм сборки
  --build-dir NAME              каталог сборки внутри проекта
  --no-clean                    не очищать каталог сборки
  --no-lto                      выключить LTO
--no-strip                    не стриппить (диагностика загрузчика/отладка)
--no-static                   динамический runtime (диагностика зависимостей)
--no-gc                       без --gc-sections/-ffunction-sections (диагностика старта)
--no-aslr                     без --dynamicbase/--high-entropy-va (диагностика старта)
--pe-version-fields           вернуть поля версии OS/subsystem в PE (диагностика загрузчика)
  --no-native-io                не заменять _isatty/_commit на нативный WinAPI
  --hardening                   +fstack-protector-strong / _FORTIFY_SOURCE=2
  --tests                       собрать и прогнать unit_tests
  --vcpkg-root DIR              подключить vcpkg toolchain (внешних зависимостей сейчас нет)
  --yes                         ставить недостающие пакеты без вопроса
  --no-install                  не предлагать установку, только сообщить
  -h, --help                    справка
EOF
}

parse_args() {
  ARCH="x86-64-v2"; TUNE="generic"
  JOBS="$(nproc 2>/dev/null || echo 4)"
  BUILD_DIR_NAME=""
  ASSUME_YES=0; ALLOW_INSTALL=1
  DO_CLEAN=1; DO_LTO=1; DO_NATIVE_IO=1; DO_TESTS=0; HARDENING=0; DO_ASAN=0
NO_STRIP=0; NO_STATIC=0; NO_GC=0; NO_ASLR=0
PE_VERSION_FIELDS=0
  VCPKG_ROOT=""
  while (($#)); do
    case "$1" in
      --asan) DO_ASAN=1; shift;;
      --arch) case "${2:-}" in
                v2) ARCH="x86-64-v2";; v3) ARCH="x86-64-v3";;
                native) ARCH="native"; TUNE="native";;
                baseline) ARCH="x86-64";;
                *) die "--arch ожидает v2|v3|native|baseline";;
              esac; shift 2;;
      --tune) [[ -n "${2:-}" && "${2:-}" != -* ]] || die "--tune ожидает значение"; TUNE="${2}"; shift 2;;
      --jobs) [[ -n "${2:-}" && "${2:-}" != -* ]] || die "--jobs ожидает значение"; JOBS="${2}"
      [[ "$JOBS" =~ ^[0-9]+$ ]] && ((JOBS >= 1)) || die "--jobs ожидает целое >= 1"; shift 2;;
      --build-dir) [[ -n "${2:-}" && "${2:-}" != -* ]] || die "--build-dir ожидает значение"; BUILD_DIR_NAME="${2}"; shift 2;;
      --vcpkg-root) [[ -n "${2:-}" && "${2:-}" != -* ]] || die "--vcpkg-root ожидает значение"; VCPKG_ROOT="${2}"; shift 2;;
      --no-clean) DO_CLEAN=0; shift;;
      --no-lto) DO_LTO=0; shift;;
--no-strip) NO_STRIP=1; shift;;
--no-static) NO_STATIC=1; shift;;
--no-gc) NO_GC=1; shift;;
--no-aslr) NO_ASLR=1; shift;;
--pe-version-fields) PE_VERSION_FIELDS=1; shift;;
      --no-native-io) DO_NATIVE_IO=0; shift;;
      --hardening) HARDENING=1; shift;;
      --tests) DO_TESTS=1; shift;;
      --yes|-y) ASSUME_YES=1; shift;;
      --no-install) ALLOW_INSTALL=0; shift;;
      -h|--help) usage; exit 0;;
      *) die "неизвестная опция: $1 (см. --help)";;
    esac
  done
if [[ "$ARCH" == "x86-64-v3" || "$ARCH" == "native" ]]; then
warn "ARCH=$ARCH: бинарник не запустится на CPU без AVX2 (часть машин с Windows 10)"
fi
}

detect_env() {
  local s="${MSYSTEM:-}"
  if [[ -z "$s" && -n "${MINGW_PREFIX:-}" ]]; then
    case "$MINGW_PREFIX" in
      /ucrt64)  s=UCRT64;;
      /clang64) s=CLANG64;;
    esac
  fi
  case "${s^^}" in
    UCRT64)  profile_ucrt64;;
    CLANG64) profile_clang64;;
    "") die "не удалось определить среду (MSYSTEM пуст). Запустите скрипт в shell UCRT64 или CLANG64:
$(relaunch_hint ucrt64)
$(relaunch_hint clang64)";;
    *) die "среда '$s' не поддерживается (нужны UCRT64 или CLANG64). Перезапустите:
$(relaunch_hint ucrt64)
$(relaunch_hint clang64)";;
  esac
}

# Политика ASan — единая точка принятия решения.
asan_policy() {
  ((DO_ASAN)) || return 0
  if ((CAN_ASAN == 0)); then
    die "--asan недоступен в ${ENV_NAME^^}: MinGW-w64 GCC не поставляет libasan для цели
     x86_64-w64-mingw32. AddressSanitizer собирается только в CLANG64:
$(relaunch_hint clang64 ' --asan')"
  fi
  PKGS+=("${ASAN_PKGS[@]}")
  DO_LTO=0; DO_STRIP=0; DO_TESTS=1; BUILD_STATIC=OFF
  BUILD_TYPE="Asan"
  warn "ASan-сборка диагностическая: не статическая, не stripped, LTO выключен"
  ((HARDENING)) && warn "--hardening вместе с ASan может давать ложные срабатывания FORTIFY"
  return 0
}

check_packages() {
  say "Проверка пакетов (${ENV_NAME^^})"
  command -v pacman >/dev/null 2>&1 || die "pacman не найден — запускайте скрипт в shell MSYS2"
  local p missing=()
  for p in "${PKGS[@]}"; do
    if pacman -Q "$p" >/dev/null 2>&1; then ok "$p"; else missing+=("$p"); warn "отсутствует: $p"; fi
  done
  ((${#missing[@]})) || return 0

  printf '\n%sНедостающие пакеты:%s\n' "$C_YEL" "$C_OFF"
  printf '  %s\n' "${missing[@]}"
  local cmd="pacman -S --needed ${missing[*]}"
  printf '\nКоманда установки: %s%s%s\n' "$C_CYN" "$cmd" "$C_OFF"
  ((ALLOW_INSTALL)) || die "установка запрещена (--no-install); выполните команду выше вручную"

  local do_install=0 ans
  if ((ASSUME_YES)); then do_install=1
  elif [[ -t 0 ]]; then
    read -r -p "Установить сейчас? [y/N] " ans
    [[ "$ans" =~ ^[YyДд] ]] && do_install=1
  else
    warn "stdin не терминал — интерактивный запрос невозможен (используйте --yes)"
  fi
  ((do_install)) || die "отказ от установки; выполните: $cmd"
  say "Установка пакетов"
  pacman -S --needed --noconfirm "${missing[@]}"
}

resolve_tools() {
  say "Проверка тулчейна"
  [[ -d "$PREFIX/bin" ]] || die "не найден $PREFIX/bin"
  export PATH="$PREFIX/bin:$PATH"
  CXX="$PREFIX/bin/$CXX_NAME"
  AR="$PREFIX/bin/$AR_NAME";   RANLIB="$PREFIX/bin/$RANLIB_NAME"
  STRIP="$PREFIX/bin/$STRIP_NAME"; OBJDUMP="$PREFIX/bin/$OBJDUMP_NAME"; NM="$PREFIX/bin/$NM_NAME"
  CMAKE="$PREFIX/bin/cmake.exe"; NINJA="$PREFIX/bin/ninja.exe"
  # cmake/ninja допускаются и из PATH: системная установка — обычный случай.
  [[ -x "$CMAKE" ]] || CMAKE="$(command -v cmake || true)"
  [[ -x "$NINJA" ]] || NINJA="$(command -v ninja || true)"
  local t
  for t in "$CXX" "$AR" "$RANLIB" "$STRIP" "$OBJDUMP" "$NM" "$CMAKE" "$NINJA"; do
    [[ -x "$t" ]] || die "не найден инструмент: $t"
  done
  local major; major="$("$CXX" -dumpversion | cut -d. -f1)"
  ((major >= MIN_MAJOR)) || die "нужен $COMPILER_FAMILY >= $MIN_MAJOR (найден $("$CXX" -dumpversion))"
  ok "$COMPILER_FAMILY $("$CXX" -dumpversion) в $PREFIX"
  ok "CMake $("$CMAKE" --version | head -1 | awk '{print $3}'), Ninja $("$NINJA" --version)"
  return 0
}

verify_asan_runtime() {
  ((DO_ASAN)) || return 0
  say "Проверка рантайма AddressSanitizer"
  shopt -s nullglob
  local f found=""
  local cver; cver="$("$CXX" -dumpversion | cut -d. -f1)"
  for f in "$PREFIX"/lib/clang/"$cver"/lib/windows/clang_rt.asan*x86_64* \
           "$PREFIX"/lib/clang/*/lib/windows/clang_rt.asan*x86_64*; do
    [[ -e "$f" ]] && { found="$f"; break; }
  done
  shopt -u nullglob
  [[ -n "$found" ]] || die "пакет compiler-rt установлен, но рантайм ASan не найден в $PREFIX/lib/clang/*/lib/windows.
     Переустановите: pacman -S mingw-w64-clang-x86_64-compiler-rt"
  ok "рантайм: $found"
  ASAN_DLL=""
local dll="$PREFIX/bin/clang_rt.asan_dynamic-x86_64.dll"
if [[ -e "$dll" ]]; then
    ASAN_DLL="$dll"; ok "DLL: $ASAN_DLL"
else
    warn "динамическая ASan DLL не найдена — запуск вне shell CLANG64 невозможен"
fi
}


native_io() {
if ((DO_NATIVE_IO == 0)); then
say "Нативный WinAPI-ввод/вывод выключен (--no-native-io)"
return 0
fi
# Не просто объявляем флаг: проверяем, что ядро и CMake действительно его понимают.
grep -q 'GPTGEN_NATIVE_IO' gptgen_core.cpp || die "GPTGEN_NATIVE_IO не найден в gptgen_core.cpp"
grep -q 'GPTGEN_NATIVE_IO' CMakeLists.txt || die "GPTGEN_NATIVE_IO не проброшен через CMake"
say "Нативный WinAPI включён через -DGPTGEN_NATIVE_IO (исходники не изменяются)"
}

prepare_build_dir() {
  [[ -n "$BUILD_DIR_NAME" ]] || {
    BUILD_DIR_NAME="build-$ENV_NAME"; ((DO_ASAN)) && BUILD_DIR_NAME+="-asan"; }
  case "$BUILD_DIR_NAME" in ""|"."|".."|/*|*..*) die "недопустимое имя каталога сборки";; esac
  BUILD_DIR="$PROJECT_DIR/$BUILD_DIR_NAME"
  [[ -L "$BUILD_DIR" ]] && die "каталог сборки — симлинк, отказываюсь удалять"
  [[ "$BUILD_DIR" == "$PROJECT_DIR" ]] && die "каталог сборки совпадает с корнем проекта"
  if ((DO_CLEAN)); then
    say "Очистка каталога сборки: $BUILD_DIR"
    rm -rf -- "$BUILD_DIR"; ok "каталог удалён"
  else
    warn "очистка пропущена (--no-clean)"
  fi
  mkdir -p -- "$BUILD_DIR"
}

assemble_flags() {
  local windefs=(-D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DNTDDI_VERSION=0x0A000000
                 -DUNICODE -D_UNICODE -DNOMINMAX)
if ((DO_NATIVE_IO)); then windefs+=(-DGPTGEN_NATIVE_IO); fi
  if ((DO_ASAN)); then
    CXXF=(-O1 -g -fno-omit-frame-pointer -fno-optimize-sibling-calls
          "-march=$ARCH" "-mtune=$TUNE" "${windefs[@]}")
    LDF=("${EXTRA_LDF[@]}")            # без -static и без --gc-sections
  else
    CXXF=(-O3 -g0 -fno-ident -DNDEBUG "-march=$ARCH" "-mtune=$TUNE")
    ((NO_GC)) || CXXF+=(-ffunction-sections -fdata-sections)
    CXXF+=("${windefs[@]}")
    LDF=()
    ((NO_STATIC)) || LDF+=("${STATIC_LDF[@]}")
    ((NO_GC))     || LDF+=(-Wl,--gc-sections)
        ((NO_ASLR))   || LDF+=(-Wl,--dynamicbase,--nxcompat,--high-entropy-va,--tsaware)
    # PE OS/subsystem version fields are deliberately NOT set: with binutils
    # 2.47 on this host an image carrying explicit MajorOSystemVersion /
    # MajorSubsystemVersion is refused by the Windows loader
    # (STATUS_INVALID_IMAGE_FORMAT, 0xC000007B), while the same image with the
    # default fields loads fine. The fields are cosmetic; revisit after a
    # binutils upgrade or when the build moves to -fPIE.
    # The fields are dropped by default (see the comment above); this opt-in puts
    # them back so the loader behaviour can be re-tested after a binutils upgrade.
    ((PE_VERSION_FIELDS)) && LDF+=(-Wl,--major-os-version,6,--minor-os-version,0,--major-subsystem-version,6,--minor-subsystem-version,0)
    LDF+=("${EXTRA_LDF[@]}")
    if ((DO_LTO)); then CXXF+=("${LTO_CXXF[@]}"); LDF+=("${LTO_LDF[@]}"); fi
    if ((HARDENING)); then
        if [[ "$BUILD_TYPE" == "Release" ]]; then
            warn "--hardening: Release уже собирается с -fstack-protector-strong и _FORTIFY_SOURCE=2 (CMake); флаг ничего не добавляет"
        else
            CXXF+=(-fstack-protector-strong -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2)
        fi
    fi
  fi
  BUILD_TYPE="${BUILD_TYPE:-Release}"
  FLAGS_VAR="CMAKE_CXX_FLAGS_${BUILD_TYPE^^}"
}

configure_and_build() {
  local args=(
    -S "$PROJECT_DIR" -B "$BUILD_DIR" -G Ninja
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE"
    -DCMAKE_CXX_COMPILER="$CXX"
    -DCMAKE_AR="$AR" -DCMAKE_RANLIB="$RANLIB"
    -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=OFF
    -DBUILD_STATIC="$BUILD_STATIC" -DUSE_ASAN="$( ((DO_ASAN)) && echo ON || echo OFF )"
    -DUSE_UBSAN=OFF
    -D"$FLAGS_VAR=${CXXF[*]}"
    -DCMAKE_EXE_LINKER_FLAGS="${LDF[*]}"
    -DCMAKE_SHARED_LINKER_FLAGS="${LDF[*]}"
  )
  ((DO_TESTS)) && args+=(-DBUILD_TESTING=ON) || args+=(-DBUILD_TESTING=OFF)
  if [[ -n "$VCPKG_ROOT" ]]; then
    [[ -f "$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" ]] || die "vcpkg toolchain не найден"
    args+=(-DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
           -DVCPKG_TARGET_TRIPLET=x64-windows-static)
    warn "vcpkg подключён; у gptgen нет внешних зависимостей — задел на будущее"
  fi
  say "Конфигурирование ($BUILD_TYPE, $ENV_NAME)"
  printf '  arch=%s tune=%s LTO=%s static=%s asan=%s jobs=%s\n' \
         "$ARCH" "$TUNE" "$DO_LTO" "$BUILD_STATIC" "$DO_ASAN" "$JOBS"
  "$CMAKE" "${args[@]}"
  say "Сборка"
  "$CMAKE" --build "$BUILD_DIR" --parallel "$JOBS"
  EXE="$BUILD_DIR/gptgen.exe"
  [[ -f "$EXE" ]] || die "исполняемый файл не появился: $EXE"
local rc=0
"$EXE" --version >/dev/null 2>&1 || rc=$?
((rc == 0)) || die "собранный exe не запускается (код $rc) ещё до стриппинга: проблема во флагах линковки/архитектуре"
ok "exe запускается (--version) до стриппинга"
}

strip_binary() {
  if ((DO_STRIP == 0)); then
    say "Стриппинг пропущен (--no-strip / ASan)"; return 0
  fi
  say "Стриппинг"
  local before after; before=$(wc -c < "$EXE")
  "$STRIP" --strip-all --remove-section=.comment --remove-section=.note "$EXE" 2>/dev/null \
    || "$STRIP" --strip-all --remove-section=.comment "$EXE"
  after=$(wc -c < "$EXE")
  ok "размер: $before -> $after байт"
  "$OBJDUMP" -h "$EXE" | grep -Eq '\.debug_|\.zdebug_' && die "остались отладочные секции"
  ok "отладочных секций нет"
  if ((NO_ASLR == 0)); then
      "$OBJDUMP" -h "$EXE" | grep -Eq '\.reloc' || die "после стриппинга исчезла .reloc: --dynamicbase/--high-entropy-va сломаны"
      ok "секция .reloc на месте (ASLR работает)"
  fi
  if "$NM" "$EXE" 2>&1 | grep -q 'no symbols'; then ok "таблица символов удалена"
  else warn "символы всё ещё присутствуют"; fi
}

check_imports() {
  say "Импорты PE"
  local imports; imports="$("$OBJDUMP" -p "$EXE" | awk '/DLL Name:/ {print $3}')"
  printf '%s\n' "$imports" | sed 's/^/  /'
  if ((DO_ASAN)); then
    warn "ASan-сборка намеренно не статическая: libc++/libunwind/ASan runtime остаются динамическими"
    if [[ -n "${ASAN_DLL:-}" ]]; then
      cp -f -- "$ASAN_DLL" "$BUILD_DIR/" && ok "ASan DLL скопирован рядом с exe"
    fi
    return 0
  fi
  # One policy, one implementation: check_imports.py owns the native-DLL rule
  # for this script and for the CMake post-build gate alike.
  command -v python3 >/dev/null 2>&1 || die "для проверки импортов нужен python3 (pacman -S python)"
  local gate_args=()
  ((NO_STATIC)) && gate_args+=(--allow-dynamic)
  python3 "$PROJECT_DIR/helpers/check_imports.py" --quiet "$EXE" ${gate_args[@]+"${gate_args[@]}"} || die "обнаружена нестатическая/ненативная зависимость — требование не выполнено"
  ok "все зависимости, кроме нативных Windows DLL, статические"
}

smoke_test() {
say "Дымовой тест"
local ver rc
# Запуск диагностируем сами: set -e/pipefail иначе убивают скрипт без кода и вывода.
set +e +E
ver="$("$EXE" --version 2>&1)"
rc=$?
set -e -E
if ((rc != 0)); then
printf '%s\n' "$ver" >&2
die "--version завершился с кодом $rc (0xC000001D/3221225501 = illegal instruction, соберите --arch baseline; 0xC0000135/3221225781 = не найдена DLL)"
fi
ver="$(printf '%s\n' "$ver" | tail -1)"
[[ "$ver" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "неожиданный --version: $ver"
ok "gptgen $ver"
set +e +E
"$EXE" --help >/dev/null 2>&1
rc=$?
set -e -E
((rc == 0)) || die "--help завершился с кодом $rc"
ok "--help работает"
if ((DO_TESTS)); then
say "Unit-тесты"
"$BUILD_DIR/unit_tests.exe" || die "unit_tests завершились с ошибкой"
if command -v python3 >/dev/null 2>&1; then
    say "Кросс-файловая согласованность"
    python3 "$PROJECT_DIR/helpers/check_consistency.py" --root "$PROJECT_DIR" || die "consistency-проверка не прошла"
fi
fi
}

#=============================================================================#
#                          ПРОФИЛИ СРЕД (только данные)                       #
#=============================================================================#

profile_ucrt64() {
  ENV_NAME="ucrt64"; PREFIX="/ucrt64"
  COMPILER_FAMILY="GCC"; MIN_MAJOR=14; CAN_ASAN=0
  PKGS=(mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake
        mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-binutils mingw-w64-ucrt-x86_64-python)
  ASAN_PKGS=()
  CXX_NAME=g++.exe
  AR_NAME=gcc-ar.exe;   RANLIB_NAME=gcc-ranlib.exe
  STRIP_NAME=strip.exe; OBJDUMP_NAME=objdump.exe; NM_NAME=nm.exe
  LTO_CXXF=(-flto=auto); LTO_LDF=(-flto=auto)
  STATIC_LDF=(-static -static-libgcc -static-libstdc++)
  EXTRA_LDF=(-lbcrypt -lshell32)
}

profile_clang64() {
  ENV_NAME="clang64"; PREFIX="/clang64"
  COMPILER_FAMILY="Clang"; MIN_MAJOR=18; CAN_ASAN=1
  PKGS=(mingw-w64-clang-x86_64-clang mingw-w64-clang-x86_64-lld
        mingw-w64-clang-x86_64-llvm mingw-w64-clang-x86_64-cmake
        mingw-w64-clang-x86_64-ninja mingw-w64-clang-x86_64-python)
  ASAN_PKGS=(mingw-w64-clang-x86_64-compiler-rt)
  CXX_NAME=clang++.exe
  AR_NAME=llvm-ar.exe;    RANLIB_NAME=llvm-ranlib.exe
  STRIP_NAME=llvm-strip.exe; OBJDUMP_NAME=llvm-objdump.exe; NM_NAME=llvm-nm.exe
  LTO_CXXF=(-flto=thin); LTO_LDF=(-flto=thin)
  STATIC_LDF=(-static)                       # libc++/libunwind/builtins статически
  EXTRA_LDF=(-fuse-ld=lld -lbcrypt -lshell32)
}

#=============================================================================#
#                             ОСНОВНОЙ ПОТОК                                  #
#=============================================================================#

main() {
  parse_args "$@"
  [[ -f CMakeLists.txt && -f gptgen.cpp ]] || die "это не корень проекта gptgen: $PROJECT_DIR"

  say "Определение среды сборки"
  detect_env
  ok "среда: ${ENV_NAME^^} (MSYSTEM=${MSYSTEM:-<пусто>}, префикс $PREFIX)"

  DO_STRIP=1; BUILD_STATIC=ON; BUILD_TYPE="Release"
((NO_STRIP))  && DO_STRIP=0
((NO_STATIC)) && BUILD_STATIC=OFF
  asan_policy

  check_packages
  resolve_tools
  verify_asan_runtime
  native_io
  prepare_build_dir
  assemble_flags
  configure_and_build
  strip_binary
  check_imports
  smoke_test

  printf '\n%sГотово:%s %s\n' "$C_GRN" "$C_OFF" "$EXE"
  if ((DO_ASAN)); then
    printf 'ASan-сборка (%s, %s). Запуск вне shell CLANG64 требует clang_rt.asan_dynamic-x86_64.dll рядом.\n' \
           "$ENV_NAME" "$ARCH"
  else
    printf 'Релиз: amd64 (%s), Windows 10+, статический runtime, LTO=%s, среда %s\n' \
           "$ARCH" "$DO_LTO" "$ENV_NAME"
  fi
}

main "$@"
