#!/usr/bin/env bash
# Flake++ — build.sh
# Сборка проекта с разумными настройками по умолчанию.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Использование:
#   ./scripts/build.sh                # Release-сборка в ./build
#   ./scripts/build.sh debug          # Debug-сборка
#   ./scripts/build.sh release native # Release + -march=native
#   ./scripts/build.sh relwithdebinfo asan
#
# Переменные окружения:
#   BUILD_DIR      каталог сборки (по умолчанию ./build)
#   JOBS           число параллельных задач (по умолчанию nproc)
#   CMAKE          путь к cmake (по умолчанию cmake)
#   EXTRA_FLAGS    дополнительные флаги для cmake

set -euo pipefail

# Defaults are defined before the argument loop so that
# early subcommands (e.g. `clean`) see the effective value.
: "${BUILD_DIR:=build}"
: "${CMAKE:=cmake}"
: "${EXTRA_FLAGS:=}"

# ---------------------------------------------------------------------------
# Определение корня проекта
# ---------------------------------------------------------------------------

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd -- "${SCRIPT_DIR}/.." && pwd)"

cd "${PROJECT_ROOT}"

# ---------------------------------------------------------------------------
# Параметры
# ---------------------------------------------------------------------------

BUILD_TYPE="Release"
NATIVE="OFF"
ASAN="OFF"
UBSAN="OFF"
AVX512="ON"
WERROR="OFF"
TESTS="ON"
BENCHMARKS="OFF"
SHARED="OFF"

for arg in "$@"; do
    case "${arg}" in
        debug|Debug|DEBUG)
            BUILD_TYPE="Debug" ;;
        release|Release|RELEASE)
            BUILD_TYPE="Release" ;;
        relwithdebinfo|RelWithDebInfo)
            BUILD_TYPE="RelWithDebInfo" ;;
        native)
            NATIVE="ON" ;;
        asan)
            ASAN="ON"; BUILD_TYPE="Debug" ;;
        ubsan)
            UBSAN="ON"; BUILD_TYPE="Debug" ;;
        no-avx512)
            AVX512="OFF" ;;
        werror)
            WERROR="ON" ;;
        no-tests)
            TESTS="OFF" ;;
        benchmarks|bench)
            BENCHMARKS="ON" ;;
        shared)
            SHARED="ON" ;;
        clean)
            echo "Removing ${BUILD_DIR:-build} ..."
            rm -rf "${BUILD_DIR:-build}"
            exit 0 ;;
        -h|--help|help)
            sed -n '2,20p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
            exit 0 ;;
        *)
            echo "build.sh: unknown argument: ${arg}" >&2
            echo "Run './scripts/build.sh help' for usage." >&2
            exit 1 ;;
    esac
done

# ---------------------------------------------------------------------------
# Окружение
# ---------------------------------------------------------------------------

if [[ -z "${JOBS:-}" ]]; then
    if command -v nproc >/dev/null 2>&1; then
        JOBS="$(nproc)"
    elif command -v sysctl >/dev/null 2>&1; then
        JOBS="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
    else
        JOBS=4
    fi
fi

# ---------------------------------------------------------------------------
# Проверка cmake
# ---------------------------------------------------------------------------

if ! command -v "${CMAKE}" >/dev/null 2>&1; then
    echo "build.sh: cmake not found in PATH" >&2
    exit 1
fi

CMAKE_VERSION="$("${CMAKE}" --version | head -n1 | awk '{print $3}')"
echo "==> Using cmake ${CMAKE_VERSION}"
echo "==> Build type: ${BUILD_TYPE}"
echo "==> Build dir:  ${BUILD_DIR}"
echo "==> Jobs:       ${JOBS}"

# ---------------------------------------------------------------------------
# Санитайзеры
# ---------------------------------------------------------------------------

SANITIZE_FLAGS=""
if [[ "${ASAN}" == "ON" ]]; then
    SANITIZE_FLAGS="${SANITIZE_FLAGS} -fsanitize=address -fno-omit-frame-pointer"
fi
if [[ "${UBSAN}" == "ON" ]]; then
    SANITIZE_FLAGS="${SANITIZE_FLAGS} -fsanitize=undefined -fno-omit-frame-pointer"
fi

# ---------------------------------------------------------------------------
# Конфигурация
# ---------------------------------------------------------------------------

CONFIG_ARGS=(
    -S "${PROJECT_ROOT}"
    -B "${BUILD_DIR}"
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}"
    -DFLAKEPP_BUILD_SHARED="${SHARED}"
    -DFLAKEPP_BUILD_TESTS="${TESTS}"
    -DFLAKEPP_BUILD_BENCHMARKS="${BENCHMARKS}"
    -DFLAKEPP_WERROR="${WERROR}"
    -DFLAKEPP_NATIVE="${NATIVE}"
    -DFLAKEPP_ENABLE_AVX512="${AVX512}"
)

if [[ -n "${SANITIZE_FLAGS}" ]]; then
    CONFIG_ARGS+=( -DCMAKE_CXX_FLAGS="${SANITIZE_FLAGS}" )
    CONFIG_ARGS+=( -DCMAKE_EXE_LINKER_FLAGS="${SANITIZE_FLAGS}" )
fi

if [[ -n "${EXTRA_FLAGS}" ]]; then
    # Разбиваем строку на отдельные аргументы.
    # shellcheck disable=SC2206
    EXTRA_ARRAY=(${EXTRA_FLAGS})
    CONFIG_ARGS+=( "${EXTRA_ARRAY[@]}" )
fi

echo "==> Configuring ..."
"${CMAKE}" "${CONFIG_ARGS[@]}"

# ---------------------------------------------------------------------------
# Сборка
# ---------------------------------------------------------------------------

echo "==> Building ..."
"${CMAKE}" --build "${BUILD_DIR}" --parallel "${JOBS}"

# ---------------------------------------------------------------------------
# Итог
# ---------------------------------------------------------------------------

BIN="${BUILD_DIR}/flakepp"
if [[ -x "${BIN}" ]]; then
    echo ""
    echo "==> Build succeeded."
    echo "    Binary: ${PROJECT_ROOT}/${BIN}"
    echo ""
    echo "    Try:"
    echo "      ./${BIN} version"
    echo "      ./${BIN} cpu"
    echo "      ./${BIN} encode input.wav output.flac -e 8"
else
    echo "==> Build finished, but flakepp binary not found." >&2
    exit 1
fi