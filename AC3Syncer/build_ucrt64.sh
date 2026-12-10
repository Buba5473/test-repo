#!/usr/bin/env bash
# ============================================================================
# build_ucrt64.sh — сборка AC3Syncer в MSYS2 UCRT64 с глубокой оптимизацией
# под amd64 / Windows 10+ и статической линковкой всех зависимостей
# MinGW-w64 (libstdc++, libgcc, winpthread).
#
# Требования:
#   * запуск строго из оболочки "MSYS2 UCRT64" (переменная MSYSTEM=UCRT64);
#   * интернет для первоначальной установки пакетов через pacman.
#
# Использование:
#   ./build_ucrt64.sh                    # Release + LTO + baseline x86-64
#   ./build_ucrt64.sh --debug            # Debug-сборка (без оптимизаций)
#   ./build_ucrt64.sh --no-lto           # Release без LTO
#   ./build_ucrt64.sh --arch x86-64-v2   # более совместимый таргет
#   ./build_ucrt64.sh --clean            # очистить build-каталог и выйти
# ============================================================================

set -euo pipefail

# ---------------------------------------------------------------------------
# Цвета для читаемого вывода
# ---------------------------------------------------------------------------
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
CYAN='\033[0;36m'
BOLD='\033[1m'
NC='\033[0m'

log()   { echo -e "${CYAN}>>>${NC} $*"; }
ok()    { echo -e "${GREEN}[OK]${NC} $*"; }
warn()  { echo -e "${YELLOW}[WARN]${NC} $*"; }
die()   { echo -e "${RED}[ERROR]${NC} $*" >&2; exit 1; }

# ---------------------------------------------------------------------------
# Параметры по умолчанию
# ---------------------------------------------------------------------------
BUILD_TYPE="Release"
ARCH="x86-64"             # baseline amd64; SIMD выбирается по CPUID.
                          # x86-64-v3 требует Haswell+/Excavator+ и НЕ является
                          # "минимумом для Win10"; включайте осознанно via --arch.

ENABLE_LTO="ON"
JOBS="$(nproc)"
CLEAN_ONLY="no"

# ---------------------------------------------------------------------------
# Разбор аргументов
# ---------------------------------------------------------------------------
while [[ $# -gt 0 ]]; do
    case "$1" in
        --debug)       BUILD_TYPE="Debug"; shift ;;
        --no-lto)      ENABLE_LTO="OFF";  shift ;;
        --arch)        ARCH="${2:?--arch требует значение}"; shift 2 ;;
        --jobs|-j)     JOBS="${2:?--jobs требует значение}";  shift 2 ;;
        --clean)       CLEAN_ONLY="yes";  shift ;;
        -h|--help)
            cat <<'EOF'
build_ucrt64.sh — сборка AC3Syncer в MSYS2 UCRT64.

Использование:
  ./build_ucrt64.sh [options]

Опции:
  --debug            Debug-сборка (без оптимизаций)
  --no-lto           Release без LTO
  --arch <target>    Целевой таргет GCC (по умолчанию x86-64; v3 = AVX2)
  --jobs, -j <N>     Число параллельных задач (по умолчанию nproc)
  --clean            Очистить build-каталог и dist/ и выйти
  -h, --help         Показать эту справку
EOF
            exit 0
            ;;
        *) die "Неизвестный аргумент: $1" ;;
    esac
done

# ---------------------------------------------------------------------------
# Проверка окружения
# ---------------------------------------------------------------------------
[[ "$ARCH" =~ ^[A-Za-z0-9._-]+$ ]] || die "Недопустимое значение --arch: $ARCH"
[[ "$JOBS" =~ ^[0-9]+$ ]] || die "Недопустимое значение --jobs: $JOBS"
[[ "${MSYSTEM:-}" == "UCRT64" ]] \
    || die "Скрипт должен запускаться в оболочке MSYS2 UCRT64 (текущая: ${MSYSTEM:-<пусто>})."

# Переходим в корень проекта (там, где лежит CMakeLists.txt)
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"
[[ -f CMakeLists.txt ]] || die "CMakeLists.txt не найден в $SCRIPT_DIR"

BUILD_DIR="build-${BUILD_TYPE,,}-${ARCH}"
DIST_DIR="dist"

# ---------------------------------------------------------------------------
# Очистка
# ---------------------------------------------------------------------------
if [[ "$CLEAN_ONLY" == "yes" ]]; then
    log "Очистка ${BUILD_DIR} и ${DIST_DIR}..."
    rm -rf "$BUILD_DIR" "$DIST_DIR"
    ok "Очищено."
    exit 0
fi

# ---------------------------------------------------------------------------
# Установка зависимостей (идемпотентно)
# ---------------------------------------------------------------------------
log "Проверка и установка зависимостей через pacman..."
pacman -S --needed --noconfirm \
    mingw-w64-ucrt-x86_64-gcc \
    mingw-w64-ucrt-x86_64-cmake \
    mingw-w64-ucrt-x86_64-ninja \
    mingw-w64-ucrt-x86_64-make \
    mingw-w64-ucrt-x86_64-pkgconf \
    mingw-w64-ucrt-x86_64-ntldd
ok "Зависимости установлены."

# Проверка версии GCC — проект требует C++23 с <print>
GCC_VER="$(gcc -dumpversion | cut -d. -f1)"
[[ "$GCC_VER" -ge 14 ]] \
    || die "Требуется GCC 14+ для <print>; установлен GCC ${GCC_VER}."
ok "GCC ${GCC_VER} подходит."

# ---------------------------------------------------------------------------
# Формирование флагов
# ---------------------------------------------------------------------------
if [[ "$BUILD_TYPE" == "Release" ]]; then
    # --- Базовая оптимизация -------------------------------------------------
    OPT_FLAGS="-O3 -fomit-frame-pointer -ffunction-sections -fdata-sections"

    # --- Агрессивные межпроцедурные оптимизации ------------------------------
    OPT_FLAGS+=" -fno-plt -fno-semantic-interposition"
    # -fdevirtualize-at-ltrans и -fuse-linker-plugin имеют смысл
    # только при включённом LTO; без него GCC либо игнорирует
    # их, либо выдаёт предупреждения. -fipa-pta работает и без LTO.
    OPT_FLAGS+=" -fipa-pta"
    if [[ "$ENABLE_LTO" == "ON" ]]; then
        OPT_FLAGS+=" -fdevirtualize-at-ltrans -fuse-linker-plugin"
    fi
    OPT_FLAGS+=" -fno-math-errno -fno-trapping-math"

    # --- Целевой таргет amd64 / Windows 10+ ----------------------------------
    OPT_FLAGS+=" -march=${ARCH} -mtune=generic"
    else
    OPT_FLAGS="-O0 -g3 -fno-omit-frame-pointer"
fi

# --- LTO ------------------------------------------------------------------
# LTO включается через -DAC3SYNCER_ENABLE_LTO и обрабатывается CMake
# (INTERPROCEDURAL_OPTIMIZATION). Дублировать -flto здесь не нужно.

# --- Статическая линковка всех MinGW-зависимостей --------------------------
# -static-libgcc / -static-libstdc++  → GCC runtime статически.
# winpthread втягивается статически в CMakeLists.txt через --whole-archive;
# системные библиотеки Windows остаются динамическими.
# -Wl,--gc-sections → выбросить неиспользуемые секции (работает в паре
#   с -ffunction-sections/-fdata-sections).
# -Wl,-s → удалить таблицу символов из финального exe.
# -static-libgcc/-static-libstdc++ задаются в CMakeLists.txt;
# дублировать их здесь не нужно.
LINK_FLAGS=""
# winpthread.a подключается статически в CMakeLists.txt через
# --whole-archive; дублировать -lwinpthread здесь нельзя.
LINK_FLAGS+=" -Wl,--gc-sections"
if [[ "$BUILD_TYPE" == "Release" ]]; then
    LINK_FLAGS+=" -Wl,-s"
fi

# ---------------------------------------------------------------------------
# Конфигурация CMake
# ---------------------------------------------------------------------------
log "Конфигурация CMake: тип=${BUILD_TYPE}, arch=${ARCH}, LTO=${ENABLE_LTO}"
cmake -S . -B "$BUILD_DIR" \
    -G Ninja \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
    -DCMAKE_C_COMPILER=gcc \
    -DCMAKE_CXX_COMPILER=g++ \
    -DAC3SYNCER_WARNINGS_AS_ERRORS=OFF \
    -DAC3SYNCER_ENABLE_LTO="$ENABLE_LTO" \
    -DCMAKE_CXX_FLAGS="$OPT_FLAGS" \
-DCMAKE_C_FLAGS="$OPT_FLAGS" \
-DCMAKE_EXE_LINKER_FLAGS="$LINK_FLAGS"

ok "Конфигурация завершена."

# ---------------------------------------------------------------------------
# Сборка
# ---------------------------------------------------------------------------
log "Сборка (параллельно ${JOBS} задач)..."
cmake --build "$BUILD_DIR" --parallel "$JOBS"
ok "Сборка успешно завершена."

# ---------------------------------------------------------------------------
# Проверка статической линковки
# ---------------------------------------------------------------------------
BIN="$BUILD_DIR/AC3Syncer.exe"
[[ -f "$BIN" ]] || die "Бинарник не найден: $BIN"

log "Проверка зависимостей (ntldd)..."
if command -v ntldd >/dev/null 2>&1; then
    DEPS="$(ntldd "$BIN" 2>/dev/null || true)"
    # Ищем динамические зависимости от библиотек MinGW.
    if echo "$DEPS" | grep -qiE 'libstdc\+\+|libgcc|libwinpthread|libiconv'; then
        warn "Обнаружены динамические зависимости MinGW:"
        echo "$DEPS" | grep -iE 'libstdc\+\+|libgcc|libwinpthread|libiconv' \
            | sed 's/^/    /'
        warn "Ожидалось, что все они будут статическими."
    else
        ok "Все MinGW-зависимости слинкованы статически."
    fi
    echo
    echo -e "${BOLD}Динамические зависимости (системные Windows):${NC}"
    echo "$DEPS" | grep -iE 'KERNEL32|USER32|ADVAPI32|ucrtbase|msvcrt|SHELL32' \
        | sed 's/^/    /' || true
else
    warn "ntldd не найден (установите: pacman -S mingw-w64-ucrt-x86_64-ntldd)."
fi

# ---------------------------------------------------------------------------
# Копирование результата в dist/
# ---------------------------------------------------------------------------
mkdir -p "$DIST_DIR"
cp -f "$BIN" "$DIST_DIR/"
# LGPL-2.1 §6 и BSD-3-Clause требуют сопровождать бинарник лицензиями.
for doc in LICENSE README.md NOTICE; do
    if [[ -f "$doc" ]]; then
        cp -f "$doc" "$DIST_DIR/"
    else
        warn "Документ $doc не найден — бинарная поставка неполна."
    fi
done
# LGPL-2.1 §6a: бинарная поставка сопровождается полным исходником,
# из которого получатель может пересобрать libaften и перелинковать.
VERSION="$(sed -n 's/^[[:space:]]*VERSION[[:space:]]\+\([0-9.]\+\).*/\1/p' CMakeLists.txt | head -n1)"
SRC_TARBALL="$DIST_DIR/AC3Syncer-${VERSION:-unknown}-src.tar.gz"
log "Упаковка исходников (LGPL §6a): ${SRC_TARBALL}"
# cmake/ несёт cmake/expect_exit.cmake, на который ссылается
# CMakeLists.txt (ctest кодов возврата). Каталог обязателен в поставке §6a.
tar czf "$SRC_TARBALL" \
    CMakeLists.txt README.md LICENSE NOTICE build_ucrt64.sh syntax_check.sh \
    src third_party cmake
ok "Исходники упакованы."

SIZE="$(stat -c '%s' "$DIST_DIR/AC3Syncer.exe" 2>/dev/null || echo '?')"
ok "Бинарник скопирован: ${DIST_DIR}/AC3Syncer.exe (${SIZE} байт)"

# ---------------------------------------------------------------------------
# Итог
# ---------------------------------------------------------------------------
echo
echo -e "${BOLD}${GREEN}Готово.${NC} Сборка: ${BUILD_DIR}"
echo "  Запуск:  ./${DIST_DIR}/AC3Syncer.exe --help"
echo "  Очистка: ./build_ucrt64.sh --clean"