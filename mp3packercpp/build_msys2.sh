#!/usr/bin/env bash
# build_msys2.sh — единая сборка mp3packercpp в MSYS2 (UCRT64 или CLANG64).
# Среда определяется по $MSYSTEM. ASan доступен ТОЛЬКО в CLANG64.
# Опции: --with-tests --trace --asan --ubsan --asan-trace --no-auto-install -h
set -euo pipefail

die(){ printf '%s\n' "$*" >&2; exit "${2:-1}"; }
have(){ command -v "$1" >/dev/null 2>&1; }
usage(){ sed -n '2,5p' "$0" | sed 's/^# \{0,1\}//'; }

# ---- Аргументы (без побочных эффектов) ----
WITH_TESTS=0; WITH_TRACE=0; WITH_ASAN=0; WITH_UBSAN=0; AUTO_INSTALL=1
for a in "$@"; do case "$a" in
  --with-tests)      WITH_TESTS=1 ;;
  --trace)           WITH_TRACE=1 ;;
  --asan)            WITH_ASAN=1 ;;
  --ubsan)           WITH_UBSAN=1 ;;
  --asan-trace)      WITH_ASAN=1; WITH_TRACE=1 ;;
  --no-auto-install) AUTO_INSTALL=0 ;;
  -h|--help)         usage; exit 0 ;;
  *) die "Неизвестный аргумент: $a" 2 ;;
esac; done

# ---- Профиль среды: единственное место с различиями ----
case "${MSYSTEM:-}" in
  UCRT64)
    ENV_L=ucrt64; CXX=g++; CC=gcc; PFX=mingw-w64-ucrt-x86_64; TC=gcc
    LIBS="libstdc++.a libgcc.a libwinpthread.a"
    LINK_BASE="-static-libgcc -static-libstdc++ -Wl,--gc-sections -Wl,--build-id=none"
    EXTRA_OPT="-fno-semantic-interposition"; ASAN_OK=0; TRACE_TESTS=1
    BAD='^(libgcc|libstdc\+\+|libwinpthread)' ;;
  CLANG64)
    ENV_L=clang64; CXX=clang++; CC=clang; PFX=mingw-w64-clang-x86_64; TC=clang
    LIBS="libc++.a libunwind.a libwinpthread.a"
    LINK_BASE="-Wl,--gc-sections -Wl,--build-id=none"
    EXTRA_OPT=""; ASAN_OK=1; TRACE_TESTS=0
    BAD='^(libgcc|libstdc\+\+|libwinpthread|libc\+\+|libunwind)' ;;
  "") die "MSYSTEM не задан: запустите «MSYS2 UCRT64» или «MSYS2 CLANG64»." 1 ;;
  *)  die "Неподдерживаемая среда: $MSYSTEM (нужны UCRT64 или CLANG64)." 1 ;;
esac
if (( WITH_ASAN && ! ASAN_OK )); then
  die "ASan недоступен в $MSYSTEM. Используйте CLANG64 либо cmake/BuildAsan.cmake (Linux/macOS)." 2
  fi
  if (( WITH_UBSAN && ! ASAN_OK )); then
    die "UBSan недоступен в $MSYSTEM. Используйте CLANG64 либо cmake/BuildAsan.cmake (Linux/macOS)." 2
fi
if (( WITH_TRACE && TRACE_TESTS )); then WITH_TESTS=1; fi

# ---- Производные параметры: всё объявлено до использования ----
PROJECT_ROOT="$PWD"
[[ -f "$PROJECT_ROOT/CMakeLists.txt" ]] || die "Запустите из корня проекта." 1
SUF=""
if (( WITH_ASAN )); then SUF="-asan"; fi
if (( WITH_UBSAN )); then SUF="${SUF}-ubsan"; fi
if (( WITH_TRACE )); then SUF="${SUF}-trace"; fi
BUILD_DIR="$PROJECT_ROOT/build-${ENV_L}${SUF}"
TARGET_EXE="$BUILD_DIR/bin/mp3packer.exe"
if (( WITH_ASAN || WITH_UBSAN || WITH_TRACE )); then BUILD_TYPE=RelWithDebInfo; STRIP=0; LTO=OFF
else BUILD_TYPE=Release; STRIP=1; LTO=ON; fi
LINK_FLAGS="$LINK_BASE"
if (( ! WITH_ASAN && ! WITH_UBSAN )); then LINK_FLAGS="-static $LINK_FLAGS"; fi
if (( STRIP )); then LINK_FLAGS="$LINK_FLAGS -Wl,-s"; fi
OPT_FLAGS="-O3 -mtune=generic $EXTRA_OPT -ffunction-sections -fdata-sections \
-D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -fno-math-errno -fno-trapping-math -fstrict-aliasing"
MODE_EXTRA=""
if (( WITH_ASAN )); then MODE_EXTRA="$MODE_EXTRA -DMP3PACKER_ENABLE_ASAN=ON"; fi
if (( WITH_UBSAN )); then MODE_EXTRA="$MODE_EXTRA -DMP3PACKER_ENABLE_UBSAN=ON"; fi
if (( WITH_TRACE )); then MODE_EXTRA="$MODE_EXTRA -DMP3PACKER_SELFTEST_TRACE=ON"; fi
JOBS="$( (have nproc && nproc) || echo 4 )"

# ---- Пакеты ----
PKGS=("$PFX-$TC" "$PFX-cmake" "$PFX-ninja")
if [[ "$ENV_L" == clang64 ]]; then PKGS+=("$PFX-libc++"); fi
if (( WITH_TESTS )); then PKGS+=(git "$PFX-gtest"); fi
if (( WITH_ASAN )); then PKGS+=("$PFX-compiler-rt"); fi
MISS=()
for p in "${PKGS[@]}"; do pacman -Q "$p" &>/dev/null || MISS+=("$p"); done
if (( ${#MISS[@]} )); then
  (( AUTO_INSTALL )) || die "Установите вручную: pacman -S --needed ${MISS[*]}" 1
  if [[ -t 0 ]]; then
    read -r -p "Установить ${MISS[*]}? [Y/n] " r
    case "${r:-Y}" in [nN]*) die "Отказано." 1 ;; esac
  fi
  pacman -S --needed --noconfirm "${MISS[@]}"
fi
if (( ! WITH_ASAN )); then
  for l in $LIBS; do
    lp="$($CXX -print-file-name="$l" 2>/dev/null || true)"
    [[ -f "$lp" ]] || die "$l не найдена; pacman -S --force $PFX-$TC" 1
  done
fi

# ---- Чистая сборка ----
if [[ -e "$BUILD_DIR" ]]; then echo "Удаление $BUILD_DIR"; rm -rf "$BUILD_DIR"; fi
mkdir -p "$BUILD_DIR"
echo "=== $MSYSTEM: $BUILD_TYPE -> $BUILD_DIR (tests=$WITH_TESTS asan=$WITH_ASAN trace=$WITH_TRACE) ==="
cmake -S "$PROJECT_ROOT" -B "$BUILD_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
  -DCMAKE_CXX_COMPILER="$CXX" -DCMAKE_C_COMPILER="$CC" \
  -DCMAKE_CXX_FLAGS_RELEASE="$OPT_FLAGS" \
  -DCMAKE_EXE_LINKER_FLAGS="$LINK_FLAGS" -DCMAKE_SHARED_LINKER_FLAGS="$LINK_FLAGS" \
  -DMP3PACKER_BUILD_TESTS="$WITH_TESTS" -DMP3PACKER_BUILD_BENCHMARKS=OFF \
  -DMP3PACKER_BUILD_CLI=ON -DMP3PACKER_ENABLE_LTO="$LTO" \
  -DMP3PACKER_ENABLE_NATIVE=OFF -DMP3PACKER_BASELINE_MARCH=x86-64-v3 \
  -DMP3PACKER_ENABLE_AVX512=ON -DMP3PACKER_ENABLE_AVX2=ON -DMP3PACKER_ENABLE_SSE41=ON \
  -DMP3PACKER_WARNINGS_AS_ERRORS=OFF -DMP3PACKER_STATIC_RUNTIME=OFF \
  $MODE_EXTRA
cmake --build "$BUILD_DIR" --parallel "$JOBS"

# ---- Пост-обработка ----
if [[ ! -f "$TARGET_EXE" ]]; then echo "Предупреждение: $TARGET_EXE не найден."; exit 0; fi
if (( STRIP )); then
  b=$(stat -c %s "$TARGET_EXE"); strip --strip-all "$TARGET_EXE"
  echo "strip: $b -> $(stat -c %s "$TARGET_EXE") байт"
fi
if have objdump; then
  DEPS="$(objdump -p "$TARGET_EXE" | awk '/DLL Name:/ {print tolower($3)}' | sort -u)"
  echo "$DEPS" | sed 's/^/  /'
  if (( WITH_ASAN )); then
    echo "$DEPS" | grep -q libclang_rt.asan || echo "  примечание: ASan runtime должен быть в PATH"
  else
    bad="$(echo "$DEPS" | grep -E "$BAD" || true)"
    [[ -z "$bad" ]] || die "Динамические зависимости рантайма: $bad" 1
  fi
fi
echo "Готово: $TARGET_EXE"
if (( WITH_TRACE )); then echo "  $TARGET_EXE --self-test --depth full 2>trace.txt"; fi
if (( WITH_ASAN )); then
  echo "  ASAN_OPTIONS=detect_leaks=0:abort_on_error=1 $TARGET_EXE --self-test --depth full"
fi
exit 0