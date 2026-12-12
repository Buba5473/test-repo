#!/usr/bin/env bash
# Flake++ — run_tests.sh
# Сборка (если нужно) и запуск тестов через ctest.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Использование:
#   ./scripts/run_tests.sh              # Release + ctest
#   ./scripts/run_tests.sh debug        # Debug + ctest
#   ./scripts/run_tests.sh valgrind     # Debug + ctest под valgrind (если есть)
#   ./scripts/run_tests.sh asan         # Debug + ASan + UBSan
#   ./scripts/run_tests.sh rebuild      # Принудительно пересобрать
#
# Переменные окружения:
#   BUILD_DIR      каталог сборки (по умолчанию ./build)
#   CTEST          путь к ctest (по умолчанию ctest)
#   CTEST_ARGS     дополнительные аргументы для ctest
#   TEST_FILTER    regex для -R в ctest

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd -- "${SCRIPT_DIR}/.." && pwd)"

cd "${PROJECT_ROOT}"

# ---------------------------------------------------------------------------
# Параметры
# ---------------------------------------------------------------------------

MODE="release"
REBUILD="OFF"

for arg in "$@"; do
    case "${arg}" in
        debug|Debug|DEBUG)
            MODE="debug" ;;
        release|Release|RELEASE)
            MODE="release" ;;
        valgrind|vg)
            MODE="valgrind" ;;
        asan)
            MODE="asan" ;;
        ubsan)
            MODE="ubsan" ;;
        rebuild)
            REBUILD="ON" ;;
        -h|--help|help)
            sed -n '2,18p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
            exit 0 ;;
        *)
            echo "run_tests.sh: unknown argument: ${arg}" >&2
            echo "Run './scripts/run_tests.sh help' for usage." >&2
            exit 1 ;;
    esac
done

: "${BUILD_DIR:=build}"
: "${CTEST:=ctest}"
: "${CTEST_ARGS:=}"
: "${TEST_FILTER:=}"

if ! command -v "${CTEST}" >/dev/null 2>&1; then
    echo "run_tests.sh: ctest not found in PATH" >&2
    exit 1
fi

# ---------------------------------------------------------------------------
# Сборка
# ---------------------------------------------------------------------------

BUILD_ARGS=()
case "${MODE}" in
    debug)
        BUILD_ARGS+=( debug ) ;;
    release)
        BUILD_ARGS+=( release ) ;;
    valgrind)
        BUILD_ARGS+=( debug ) ;;
    asan)
        BUILD_ARGS+=( asan ) ;;
    ubsan)
        BUILD_ARGS+=( ubsan ) ;;
esac

if [[ "${REBUILD}" == "ON" ]]; then
    echo "==> Cleaning ${BUILD_DIR} ..."
    rm -rf "${BUILD_DIR}"
fi

if [[ ! -f "${BUILD_DIR}/CMakeCache.txt" ]]; then
    echo "==> Build directory not configured, running build.sh ..."
    "${SCRIPT_DIR}/build.sh" "${BUILD_ARGS[@]}"
else
    echo "==> Ensuring build is up to date ..."
    cmake --build "${BUILD_DIR}" --parallel || {
        echo "run_tests.sh: build failed; reconfiguring ..." >&2
        "${SCRIPT_DIR}/build.sh" "${BUILD_ARGS[@]}"
    }
fi

# ---------------------------------------------------------------------------
# Подготовка аргументов ctest
# ---------------------------------------------------------------------------

CTEST_CMD=( "${CTEST}" --test-dir "${BUILD_DIR}" --output-on-failure )

if [[ -n "${TEST_FILTER}" ]]; then
    CTEST_CMD+=( -R "${TEST_FILTER}" )
fi

if [[ -n "${CTEST_ARGS}" ]]; then
    # shellcheck disable=SC2206
    EXTRA=( ${CTEST_ARGS} )
    CTEST_CMD+=( "${EXTRA[@]}" )
fi

# ---------------------------------------------------------------------------
# Запуск
# ---------------------------------------------------------------------------

echo "==> Running tests (mode: ${MODE}) ..."

case "${MODE}" in
    valgrind)
        if ! command -v valgrind >/dev/null 2>&1; then
            echo "run_tests.sh: valgrind not found; falling back to plain ctest" >&2
            "${CTEST_CMD[@]}"
        else
            CTEST_CMD+=( -T memcheck )
            "${CTEST_CMD[@]}"
        fi
        ;;
    asan)
        # ASan по умолчанию падает на первом же утечке.
        # Настраиваем поведение через переменные окружения.
        export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=1:abort_on_error=0:halt_on_error=0}"
        export UBSAN_OPTIONS="${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=0}"
        "${CTEST_CMD[@]}"
        ;;
    ubsan)
        export UBSAN_OPTIONS="${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=0}"
        "${CTEST_CMD[@]}"
        ;;
    *)
        "${CTEST_CMD[@]}"
        ;;
esac

echo ""
echo "==> All tests passed."