#!/usr/bin/env bash
# ============================================================================
#  build_ucrt64.sh — сборка mp3packercpp в MSYS2 UCRT64
#  ----------------------------------------------------------------------------
#  Особенности:
#    * Генератор сборки — Ninja.
#    * Сборочный каталог — ./build-ucrt64 (или ./build-ucrt64-trace с --trace)
#      в ТЕКУЩЕЙ папке. Каталог ВСЕГДА удаляется перед сборкой.
#    * Проверка обязательных пакетов (gcc, cmake, ninja, git).
#    * Глубокая оптимизация под amd64: -march=x86-64-v3 (AVX2, FMA, BMI).
#    * Целевая ОС: Windows 10+ (_WIN32_WINNT=0x0A00).
#    * LTO, section GC, hidden visibility, без build-id.
#    * СТАТИЧЕСКАЯ линковка MinGW-рантайма:
#         libgcc, libstdc++, libwinpthread — внутрь .exe.
#       Динамическими остаются ТОЛЬКО нативные Windows DLL.
#    * Стриппинг отладочной информации (strip --strip-all) — кроме --trace.
#
#  Использование:
#      ./build_ucrt64.sh              # собрать CLI (релиз, чистая сборка)
#      ./build_ucrt64.sh --with-tests # + тесты (нужен git + интернет)
#      ./build_ucrt64.sh --trace      # диагностическая сборка для поиска
#                                     # segfault в --self-test (см. ниже)
#
#  Режим --trace:
#    * отдельный каталог build-ucrt64-trace (релиз не трогает);
#    * RelWithDebInfo: -O2 -g, без strip (символы для gdb);
#    * LTO выключен (читаемый backtrace);
#    * MP3PACKER_SELFTEST_TRACE=1 вкомпилен: --self-test печатает в stderr
#      каждый инвариант/кейс перед выполнением (переменная окружения не нужна);
#    * тесты включаются автоматически (--with-tests подразумевается);
#    * после сборки скрипт печатает готовые команды запуска и gdb.
#
#  Запускать из корня проекта (там, где CMakeLists.txt).
# ============================================================================
set -euo pipefail

# ---------------------------------------------------------------------------
#  Константы
# ---------------------------------------------------------------------------
# Базируемся на текущей рабочей директории — пользователь запускает скрипт
# из корня проекта. Это делает расположение build-каталога предсказуемым.
readonly PROJECT_ROOT="${PWD}"
readonly BUILD_DIR="${PROJECT_ROOT}/build-ucrt64"
readonly TARGET_EXE="${BUILD_DIR}/bin/mp3packer.exe"

# ---- Компиляция: глубокая оптимизация под amd64 / Windows 10+ ------------
# -march задаётся через MP3PACKER_BASELINE_MARCH (см. ниже),
# иначе его перебивает add_compile_options(-march=...) из
# CMakeLists.txt (CMake добавляет свои опции ПОСЛЕ
# CMAKE_CXX_FLAGS_RELEASE).
readonly OPT_FLAGS="-O3 -mtune=generic \
-flto=auto -fno-plt -fvisibility=hidden -fno-semantic-interposition \
-ffunction-sections -fdata-sections \
-D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 \
-fno-math-errno -fno-trapping-math -fstrict-aliasing"

# ---- Линковка: всё, кроме нативных Windows DLL, статически ---------------
#   -static           → втягивает libgcc.a, libstdc++.a, libwinpthread.a
#   -static-libgcc    → страховка
#   -static-libstdc++ → страховка
#   -Wl,--gc-sections → удаляет мёртвые секции
#   -Wl,-s            → удаляет таблицу символов
#   -Wl,--build-id=none → убирает секцию build-id
readonly LINK_FLAGS="-flto=auto \
-static -static-libgcc -static-libstdc++ \
-Wl,--gc-sections -Wl,-s -Wl,--build-id=none"

# Trace-режим: тот же статический рантайм, но БЕЗ LTO и БЕЗ -s.
# Передаётся через CMAKE_EXE_LINKER_FLAGS (все конфигурации), потому что
# CMAKE_*_RELEASE-переменные в RelWithDebInfo не применяются.
readonly TRACE_LINK_FLAGS="-static -static-libgcc -static-libstdc++ \
-Wl,--gc-sections -Wl,--build-id=none"

# ---------------------------------------------------------------------------
#  Парсинг аргументов
# ---------------------------------------------------------------------------
WITH_TESTS=0
WITH_TRACE=0
for arg in "$@"; do
    case "$arg" in
        --with-tests) WITH_TESTS=1 ;;
        --trace)      WITH_TRACE=1; WITH_TESTS=1 ;;
        -h|--help)
            sed -n '2,33p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "Неизвестный аргумент: $arg" >&2
            exit 1
            ;;
    esac
done

# ---------------------------------------------------------------------------
#  Выбор режима: каталог / тип сборки / линковка / стриппинг / доп. -D
#  ВАЖНО: блок стоит ПОСЛЕ парсинга аргументов — иначе WITH_TRACE ещё
#  не установлен и (( WITH_TRACE )) читает неиниализированную переменную
#  (падение при set -u) либо всегда выбирает релиз-ветку.
# ---------------------------------------------------------------------------
if (( WITH_TRACE )); then
    ACTIVE_BUILD_DIR="${PROJECT_ROOT}/build-ucrt64-trace"
    ACTIVE_TARGET_EXE="${ACTIVE_BUILD_DIR}/bin/mp3packer.exe"
    ACTIVE_BUILD_TYPE="RelWithDebInfo"
    ACTIVE_LINKER_FLAGS="${TRACE_LINK_FLAGS}"
    SKIP_STRIP=1
    # Гейт трассировки — ресурс компиляции; LTO off для читаемого backtrace.
    TRACE_CMAKE_EXTRA="-DMP3PACKER_SELFTEST_TRACE=ON -DMP3PACKER_ENABLE_LTO=OFF"
else
    ACTIVE_BUILD_DIR="${BUILD_DIR}"
    ACTIVE_TARGET_EXE="${TARGET_EXE}"
    ACTIVE_BUILD_TYPE="Release"
    ACTIVE_LINKER_FLAGS=""
    SKIP_STRIP=0
    TRACE_CMAKE_EXTRA=""
fi

# ---------------------------------------------------------------------------
#  Проверка среды
# ---------------------------------------------------------------------------
if [[ "${MSYSTEM:-}" != "UCRT64" ]]; then
    echo "Ошибка: скрипт должен запускаться в MSYS2 UCRT64." >&2
    echo "Текущая среда: ${MSYSTEM:-<не MSYS2>}" >&2
    echo "Запустите 'MSYS2 UCRT64' из меню Пуск." >&2
    exit 1
fi
if [[ ! -f "${PROJECT_ROOT}/CMakeLists.txt" ]]; then
    echo "Ошибка: CMakeLists.txt не найден в ${PROJECT_ROOT}." >&2
    echo "Запустите скрипт из корня проекта:" >&2
    echo "    cd /path/to/mp3packercpp" >&2
    echo "    ./build_ucrt64.sh" >&2
    exit 1
fi

# ---------------------------------------------------------------------------
#  Проверка пакетов
# ---------------------------------------------------------------------------
declare -a REQUIRED_PKGS=(
    "mingw-w64-ucrt-x86_64-gcc"
    "mingw-w64-ucrt-x86_64-cmake"
    "mingw-w64-ucrt-x86_64-ninja"
)
if (( WITH_TESTS )); then
    REQUIRED_PKGS+=("git")
fi
declare -a MISSING=()
for pkg in "${REQUIRED_PKGS[@]}"; do
    if ! pacman -Q "$pkg" &>/dev/null; then
        MISSING+=("$pkg")
    fi
done
if (( ${#MISSING[@]} > 0 )); then
    echo "Отсутствуют обязательные пакеты:" >&2
    for pkg in "${MISSING[@]}"; do
        echo "  * ${pkg}" >&2
    done
    echo "" >&2
    echo "Установите их следующей командой:" >&2
    echo "" >&2
    echo "    pacman -S ${MISSING[*]}" >&2
    echo "" >&2
    exit 1
fi

# ---------------------------------------------------------------------------
#  Проверка статических .a-библиотек рантайма
# ---------------------------------------------------------------------------
for lib in libstdc++.a libgcc.a libwinpthread.a; do
    path="$(g++ -print-file-name=${lib} 2>/dev/null || true)"
    if [[ ! -f "${path}" ]]; then
        echo "Ошибка: ${lib} не найдена в тулчейне UCRT64." >&2
        echo "Переустановите mingw-w64-ucrt-x86_64-gcc (и libwinpthread)." >&2
        echo "    pacman -S --force mingw-w64-ucrt-x86_64-gcc" >&2
        exit 1
    fi
done

# ---------------------------------------------------------------------------
#  Очистка сборочного каталога (ВСЕГДА)
# ---------------------------------------------------------------------------
if [[ -e "${ACTIVE_BUILD_DIR}" ]]; then
    echo "Удаление предыдущего сборочного каталога: ${ACTIVE_BUILD_DIR}"
    rm -rf "${ACTIVE_BUILD_DIR}"
fi
mkdir -p "${ACTIVE_BUILD_DIR}"

# ---------------------------------------------------------------------------
#  Конфигурация CMake (Ninja)
# ---------------------------------------------------------------------------
echo ""
echo "=== Конфигурация ==="
echo "  Генератор          : Ninja"
echo "  Корень проекта     : ${PROJECT_ROOT}"
echo "  Сборочный каталог  : ${ACTIVE_BUILD_DIR}"
echo "  Тип сборки         : ${ACTIVE_BUILD_TYPE}"
echo "  Целевая ОС         : Windows 10+ (_WIN32_WINNT=0x0A00)"
echo "  Архитектура        : amd64 (x86-64-v3)"
echo "  MinGW-рантайм      : СТАТИЧЕСКИЙ (libgcc / libstdc++ / libwinpthread)"
echo "  Нативные DLL       : динамические (KERNEL32, msvcrt/ucrtbase, ...)"
echo "  Тесты              : $(( WITH_TESTS ))"
echo "  Trace-режим        : $(( WITH_TRACE ))"
if (( WITH_TRACE )); then
    echo "  MP3PACKER_SELFTEST_TRACE : ON (вкомпилен в бинарник)"
    echo "  LTO                    : OFF (читаемый backtrace)"
    echo "  Strip                  : SKIP (символы сохранены)"
fi
echo ""
cmake -S "${PROJECT_ROOT}" -B "${ACTIVE_BUILD_DIR}" -G Ninja \
    -DCMAKE_BUILD_TYPE="${ACTIVE_BUILD_TYPE}" \
    -DCMAKE_CXX_COMPILER=g++ \
    -DCMAKE_CXX_FLAGS_RELEASE="${OPT_FLAGS}" \
    -DCMAKE_EXE_LINKER_FLAGS_RELEASE="${LINK_FLAGS}" \
    -DCMAKE_SHARED_LINKER_FLAGS_RELEASE="${LINK_FLAGS}" \
    -DCMAKE_EXE_LINKER_FLAGS="${ACTIVE_LINKER_FLAGS}" \
    -DMP3PACKER_BUILD_TESTS=$(( WITH_TESTS )) \
    -DMP3PACKER_BUILD_BENCHMARKS=OFF \
    -DMP3PACKER_BUILD_CLI=ON \
    -DMP3PACKER_ENABLE_LTO=ON \
    -DMP3PACKER_ENABLE_NATIVE=OFF \
    -DMP3PACKER_BASELINE_MARCH=x86-64-v3 \
    -DMP3PACKER_ENABLE_AVX512=ON \
    -DMP3PACKER_ENABLE_AVX2=ON \
    -DMP3PACKER_ENABLE_SSE41=ON \
    -DMP3PACKER_WARNINGS_AS_ERRORS=OFF \
    -DMP3PACKER_ENABLE_SANITIZERS=OFF \
    -DMP3PACKER_STATIC_RUNTIME=OFF \
    ${TRACE_CMAKE_EXTRA}
# ^ TRACE_CMAKE_EXTRA намеренно ПОСЛЕДНИМ: в trace-режиме он перебивает
#   MP3PACKER_ENABLE_LTO=ON. В релизе переменная пуста и слов не добавляет.
# ^ Опция CMakeLists.txt делает только половину работы —
#   полный контроль у нас в линкер-флагах через -static.

# ---------------------------------------------------------------------------
#  Сборка
# ---------------------------------------------------------------------------
echo ""
echo "=== Сборка (ninja) ==="
cmake --build "${ACTIVE_BUILD_DIR}" --parallel "$(nproc)"

# ---------------------------------------------------------------------------
#  Пост-обработка: стриппинг + проверка зависимостей
# ---------------------------------------------------------------------------
if [[ ! -f "${ACTIVE_TARGET_EXE}" ]]; then
    echo "Предупреждение: ${ACTIVE_TARGET_EXE} не найден (CLI отключён?)" >&2
    exit 0
fi

echo ""
echo "=== Стриппинг ==="
if (( ! SKIP_STRIP )); then
    SIZE_BEFORE=$(stat -c %s "${ACTIVE_TARGET_EXE}")
    strip --strip-all "${ACTIVE_TARGET_EXE}"
    SIZE_AFTER=$(stat -c %s "${ACTIVE_TARGET_EXE}")
    echo "  До    : ${SIZE_BEFORE} байт"
    echo "  После : ${SIZE_AFTER} байт"
else
    echo "  Пропущен (trace-режим): отладочные символы сохранены."
fi
echo ""
echo "Готово: ${ACTIVE_TARGET_EXE}"

# ---- Проверка: не осталось ли динамических MinGW-DLL --------------
# Выполняется в ОБЕИХ режимах: trace линкуется статически тем же
# набором библиотек (без LTO), поэтому проверка для него корректна.
echo ""
echo "=== Динамические зависимости ==="
if command -v objdump &>/dev/null; then
    DEPS="$(objdump -p "${ACTIVE_TARGET_EXE}" \
        | awk '/DLL Name:/ {print tolower($3)}' \
        | sort -u)"
    echo "${DEPS}" | sed 's/^/  /'
    BAD="$(echo "${DEPS}" | grep -E '^(libgcc|libstdc\+\+|libwinpthread)' || true)"
    if [[ -n "${BAD}" ]]; then
        echo "" >&2
        echo "ОШИБКА: обнаружены динамические зависимости MinGW-рантайма:" >&2
        echo "${BAD}" | sed 's/^/  /' >&2
        echo "Проверьте флаги линковки — возможно, -static перекрыт позже." >&2
        exit 1
    fi
    echo ""
    echo "  Все зависимости — нативные DLL Windows. OK."
else
    echo "  objdump не найден — проверка пропущена."
fi

# ---------------------------------------------------------------------------
#  Trace-режим: готовые команды для локализации краха
# ---------------------------------------------------------------------------
if (( WITH_TRACE )); then
    echo ""
    echo "=== Trace-сборка готова ==="
    echo "Самопроверка с трассировкой (stderr в файл):"
    echo ""
    echo "    ${ACTIVE_TARGET_EXE} --self-test 2>trace.txt"
    echo '    echo "exit=$?"'
    echo "    tail -n 5 trace.txt   # последний этап перед крахом"
    echo ""
    echo "Полный backtrace через gdb:"
    echo ""
    echo "    pacman -S mingw-w64-ucrt-x86_64-gdb   # если gdb ещё не установлен"
    echo "    gdb -q -ex \"run --self-test\" -ex bt --args ${ACTIVE_TARGET_EXE}"
    echo ""
fi
