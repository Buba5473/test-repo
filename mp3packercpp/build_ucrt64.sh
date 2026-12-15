#!/usr/bin/env bash
# ============================================================================
#  build_ucrt64.sh — сборка mp3packercpp в MSYS2 UCRT64
#  ----------------------------------------------------------------------------
#  Особенности:
#    * Генератор сборки — Ninja.
#    * Сборочный каталог — ./build-ucrt64 (или ./build-ucrt64-trace с --trace,
#      ./build-ucrt64-asan с --asan, ./build-ucrt64-ubsan с --ubsan)
#      в ТЕКУЩЕЙ папке. Каталог ВСЕГДА удаляется перед сборкой.
#    * Проверка обязательных пакетов (gcc, cmake, ninja; git для тестов);
#      при их отсутствии — авто-установка (отключается --no-auto-install).
#    * Глубокая оптимизация под amd64: -march=x86-64-v3 (AVX2, FMA, BMI).
#    * Целевая ОС: Windows 10+ (_WIN32_WINNT=0x0A00).
#    * LTO, section GC, hidden visibility, без build-id.
#    * СТАТИЧЕСКАЯ линковка MinGW-рантайма (релиз и trace):
#         libgcc, libstdc++, libwinpthread — внутрь .exe.
#       Динамическими остаются ТОЛЬКО нативные Windows DLL.
#    * Стриппинг отладочной информации (strip --strip-all) —
#      кроме --trace / --asan / --ubsan.
#
#  Использование:
#      ./build_ucrt64.sh              # собрать CLI (релиз, чистая сборка)
#      ./build_ucrt64.sh --with-tests # + тесты (нужен git + интернет)
#      ./build_ucrt64.sh --trace      # диагностическая сборка для поиска
#                                     # segfault в --self-test (см. ниже)
#      ./build_ucrt64.sh --asan       # самопроверка под AddressSanitizer
#      ./build_ucrt64.sh --asan --trace  # ASan + трассировка одновременно
#      ./build_ucrt64.sh --ubsan      # самопроверка под UBSan (GCC; работает
#                                     # в UCRT64 без дополнительных пакетов)
#      ./build_ucrt64.sh --no-auto-install # не устанавливать пакеты самим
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
#  Режим --asan:
#    * отдельный каталог build-ucrt64-asan (релиз и trace не трогает);
#    * RelWithDebInfo + -fsanitize=address,undefined
#      (MP3PACKER_ENABLE_SANITIZERS=ON);
#    * БЕЗ статической линковки рантайма: libasan на Windows — DLL;
#    * LTO выключен, strip пропущен (читаемые отчёты санитайзера);
#    * проверки «статические .a» и «только нативные DLL» пропускаются;
#    * тулчейн выбирается probe'ом: g++ → clang++. GCC mingw-w64 НЕ собирает
#      libasan (из санитайзеров там только UBSan), а MSYS2 собирает
#      mingw-w64-*-compiler-rt БЕЗ санитайзер-рантаймов, поэтому ASan в
#      UCRT64 даёт только Clang + compiler-rt;
#    * detect_leaks=0 вкомпилен через __asan_default_options()
#      (src/core/asan_defaults.cpp): LSan на Windows не реализован,
#      ASAN_OPTIONS по-прежнему перебивает дефолт;
#    * комбинируется с --trace и --with-tests.
#
#  Режим --ubsan:
#    * отдельный каталог build-ucrt64-ubsan;
#    * RelWithDebInfo + -fsanitize=undefined -fno-sanitize-recover=all
#      (первое UB = abort с сообщением и стеком);
#    * работает на GCC: libubsan присутствует в mingw-рантайме;
#    * LTO выключен, strip пропущен, статические проверки пропущены.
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

# ASan на Windows несовместим со статической линковкой: libasan
# поставляется как DLL и должна оставаться динамической, поэтому
# без -static / -static-lib* / --gc-sections / -s.
readonly ASAN_LINK_FLAGS="-Wl,--build-id=none"

# ---------------------------------------------------------------------------
#  Парсинг аргументов
# ---------------------------------------------------------------------------
WITH_TESTS=0
WITH_TRACE=0
WITH_ASAN=0
WITH_UBSAN=0
AUTO_INSTALL=1
for arg in "$@"; do
    case "$arg" in
        --with-tests) WITH_TESTS=1 ;;
        --trace)      WITH_TRACE=1; WITH_TESTS=1 ;;
        --asan)       WITH_ASAN=1 ;;
        --ubsan)      WITH_UBSAN=1 ;;
        --no-auto-install) AUTO_INSTALL=0 ;;
        -h|--help)
            # Печатаем шапку до маркера конца комментариев: диапазон не
            # зависит от числа строк документации.
            awk 'NR==1{next} /^set -euo pipefail$/{exit} {print}' "$0" \
                | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "Неизвестный аргумент: $arg" >&2
            exit 1
            ;;
    esac
done
if (( WITH_ASAN && WITH_UBSAN )); then
    echo "Ошибка: --asan и --ubsan взаимоисключающи." >&2
    exit 1
fi

# ---------------------------------------------------------------------------
#  Выбор режима: каталог / тип сборки / линковка / стриппинг / доп. -D
#  ВАЖНО: блок стоит ПОСЛЕ парсинга аргументов — иначе WITH_TRACE ещё
#  не установлен и (( WITH_TRACE )) читает неинициализированную переменную
#  (падение при set -u) либо всегда выбирает релиз-ветку.
# ---------------------------------------------------------------------------
MODE_CMAKE_EXTRA=""
ACTIVE_CXX_FLAGS=""
if (( WITH_ASAN )); then
    ACTIVE_BUILD_DIR="${PROJECT_ROOT}/build-ucrt64-asan"
    ACTIVE_TARGET_EXE="${ACTIVE_BUILD_DIR}/bin/mp3packer.exe"
    ACTIVE_BUILD_TYPE="RelWithDebInfo"
    ACTIVE_LINKER_FLAGS="${ASAN_LINK_FLAGS}"
    SKIP_STRIP=1
    # Санитайзеры + отсутствие LTO: отчёты ASan должны быть читаемыми.
    MODE_CMAKE_EXTRA="-DMP3PACKER_ENABLE_SANITIZERS=ON -DMP3PACKER_ENABLE_LTO=OFF"
elif (( WITH_UBSAN )); then
    ACTIVE_BUILD_DIR="${PROJECT_ROOT}/build-ucrt64-ubsan"
    ACTIVE_TARGET_EXE="${ACTIVE_BUILD_DIR}/bin/mp3packer.exe"
    ACTIVE_BUILD_TYPE="RelWithDebInfo"
    ACTIVE_CXX_FLAGS="-fsanitize=undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g"
    ACTIVE_LINKER_FLAGS="-fsanitize=undefined -Wl,--build-id=none"
    SKIP_STRIP=1
    MODE_CMAKE_EXTRA="-DMP3PACKER_ENABLE_LTO=OFF"
elif (( WITH_TRACE )); then
    ACTIVE_BUILD_DIR="${PROJECT_ROOT}/build-ucrt64-trace"
    ACTIVE_TARGET_EXE="${ACTIVE_BUILD_DIR}/bin/mp3packer.exe"
    ACTIVE_BUILD_TYPE="RelWithDebInfo"
    ACTIVE_LINKER_FLAGS="${TRACE_LINK_FLAGS}"
    SKIP_STRIP=1
    # Гейт трассировки — ресурс компиляции; LTO off для читаемого backtrace.
    MODE_CMAKE_EXTRA="-DMP3PACKER_ENABLE_LTO=OFF"
else
    ACTIVE_BUILD_DIR="${BUILD_DIR}"
    ACTIVE_TARGET_EXE="${TARGET_EXE}"
    ACTIVE_BUILD_TYPE="Release"
    ACTIVE_LINKER_FLAGS=""
    SKIP_STRIP=0
fi
if (( WITH_TRACE )); then
    # Гейт трассировки комбинируется с --asan / --ubsan.
    MODE_CMAKE_EXTRA+=" -DMP3PACKER_SELFTEST_TRACE=ON"
fi
# Компилятор по умолчанию; в ASan-режиме ниже может быть перебит на clang++.
ACTIVE_CXX="g++"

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
    exit 1
fi

# ---------------------------------------------------------------------------
#  Проверка пакетов (с авто-установкой)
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
    if (( AUTO_INSTALL )); then
        echo "Установка отсутствующих пакетов: ${MISSING[*]}"
        pacman -S --needed --noconfirm "${MISSING[@]}"
    else
        echo "Отсутствуют обязательные пакеты:" >&2
        for pkg in "${MISSING[@]}"; do
            echo "  * ${pkg}" >&2
        done
        echo "" >&2
        echo "Установите вручную или запустите без --no-auto-install:" >&2
        echo "    pacman -S ${MISSING[*]}" >&2
        exit 1
    fi
fi

# ---------------------------------------------------------------------------
#  Проверка статических .a-библиотек рантайма
#  (в ASan/UBSan-режимах пропускается: рантайм линкуется динамически)
# ---------------------------------------------------------------------------
if (( ! WITH_ASAN && ! WITH_UBSAN )); then
    for lib in libstdc++.a libgcc.a libwinpthread.a; do
        path="$(g++ -print-file-name=${lib} 2>/dev/null || true)"
        if [[ ! -f "${path}" ]]; then
            echo "Ошибка: ${lib} не найдена в тулчейне UCRT64." >&2
            echo "Переустановите mingw-w64-ucrt-x86_64-gcc (и libwinpthread)." >&2
            echo "    pacman -S --force mingw-w64-ucrt-x86_64-gcc" >&2
            exit 1
        fi
    done
fi

# ---------------------------------------------------------------------------
#  ASan: выбор тулчейна (libasan есть не в каждом MinGW-GCC)
# ---------------------------------------------------------------------------
#  Минимальный probe: компилируем И запускаем бинарь с -fsanitize=address.
#  Компиляция ловит отсутствие libasan.dll.a / libclang_rt.asan*, запуск —
#  отсутствие рантайм-DLL в PATH.
ASAN_PROBE_LOG=""
probe_asan_with() {
    local cxx="$1" tmp
    command -v "$cxx" >/dev/null 2>&1 || return 1
    tmp="$(mktemp -d)" || return 1
    if printf 'int main(){return 0;}' \
        | "$cxx" -fsanitize=address -x c++ - -o "${tmp}/a.exe" >"${tmp}/log" 2>&1 \
        && "${tmp}/a.exe" >>"${tmp}/log" 2>&1; then
        rm -rf "${tmp}"; return 0
    fi
    ASAN_PROBE_LOG="$(tail -n 4 "${tmp}/log" 2>/dev/null || true)"
    rm -rf "${tmp}"; return 1
}
if (( WITH_ASAN )); then
    ASAN_CXX=""
    for cand in g++ clang++; do
        if probe_asan_with "$cand"; then ASAN_CXX="$cand"; break; fi
    done
    if [[ -z "$ASAN_CXX" ]] && (( AUTO_INSTALL )); then
        # MSYS2 собирает mingw-w64-*-compiler-rt БЕЗ санитайзер-рантаймов, а
        # GCC mingw не содержит libasan. Ставить пакеты имеет смысл только
        # если рантайм в них реально присутствует, но не подхватился.
        if pacman -Ql mingw-w64-ucrt-x86_64-compiler-rt 2>/dev/null \
            | grep -q 'libclang_rt\.asan'; then
            echo "ASan-рантайм есть в пакете, но probe провалился — ставлю Clang + compiler-rt ..."
            pacman -S --needed --noconfirm \
                mingw-w64-ucrt-x86_64-clang mingw-w64-ucrt-x86_64-compiler-rt
            if probe_asan_with clang++; then ASAN_CXX="clang++"; fi
        else
            echo "В mingw-w64-ucrt-x86_64-compiler-rt нет libclang_rt.asan* —"
            echo "установка бессмысленна, пропускаю её."
        fi
    fi
    if [[ -z "$ASAN_CXX" ]]; then
        echo "Ошибка: AddressSanitizer недоступен ни в одном тулчейне UCRT64." >&2
        echo "" >&2
        echo "  Причина (probe-лог ниже): MSYS2 собирает mingw-w64-*-compiler-rt" >&2
        echo "  БЕЗ санитайзер-рантаймов, а GCC mingw не содержит libasan." >&2
        echo "  Установка пакетов это не исправляет: libclang_rt.asan* / libasan" >&2
        echo "  в среде нет и не будет." >&2
        echo "  Проверка: pacman -Ql mingw-w64-ucrt-x86_64-compiler-rt | grep -ci asan" >&2
        echo "" >&2
        echo "  Последний probe-лог:" >&2
        echo "${ASAN_PROBE_LOG:-  (пусто)}" | sed 's/^/    /' >&2
        echo "" >&2
        echo "  Рабочие альтернативы:" >&2
        echo "    1) ./build_ucrt64.sh --ubsan  — UBSan на GCC, работает в UCRT64 сейчас;" >&2
        echo "    2) WSL2 / Linux: -DCMAKE_BUILD_TYPE=Debug -DMP3PACKER_ENABLE_SANITIZERS=ON" >&2
        echo "       (полный ASan+UBSan+LSan, как CI-джоб linux-debug-sanitizers);" >&2
        echo "    3) Page Heap: gflags /p /enable mp3packer.exe /full (Windows SDK)." >&2
        exit 1
    fi
    ACTIVE_CXX="$ASAN_CXX"
    echo "ASan-тулчейн: ${ACTIVE_CXX} (probe compiled + ran)"
    echo "  Рантайм Clang ASan — динамическая DLL из compiler-rt;"
    echo "  запускайте бинарь из оболочки UCRT64 (/ucrt64/bin в PATH)."
fi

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
echo "  Компилятор         : ${ACTIVE_CXX}"
if (( ! WITH_ASAN && ! WITH_UBSAN )); then
    echo "  MinGW-рантайм      : СТАТИЧЕСКИЙ (libgcc / libstdc++ / libwinpthread)"
else
    echo "  MinGW-рантайм      : ДИНАМИЧЕСКИЙ (требуется санитайзерам)"
fi
echo "  Нативные DLL       : динамические (KERNEL32, msvcrt/ucrtbase, ...)"
echo "  Тесты              : $(( WITH_TESTS ))"
echo "  Trace-режим        : $(( WITH_TRACE ))"
echo "  ASan-режим         : $(( WITH_ASAN ))"
echo "  UBSan-режим        : $(( WITH_UBSAN ))"
echo "  Авто-установка     : $(( AUTO_INSTALL ))"
if (( WITH_TRACE )); then
    echo "  MP3PACKER_SELFTEST_TRACE : ON (вкомпилен в бинарник)"
fi
if (( WITH_ASAN || WITH_TRACE || WITH_UBSAN )); then
    echo "  LTO                    : OFF (читаемый backtrace / отчёты)"
    echo "  Strip                  : SKIP (символы сохранены)"
fi
if (( WITH_ASAN )); then
    echo "  Sanitizers             : ON (address+undefined, тулчейн ${ACTIVE_CXX})"
    echo "  detect_leaks           : 0 (вкомпилен через __asan_default_options)"
    echo "  Статический рантайм    : OFF (несовместим с ASan на Windows)"
fi
if (( WITH_UBSAN )); then
    echo "  UBSan-флаги            : ${ACTIVE_CXX_FLAGS}"
fi
echo ""
cmake -S "${PROJECT_ROOT}" -B "${ACTIVE_BUILD_DIR}" -G Ninja \
    -DCMAKE_BUILD_TYPE="${ACTIVE_BUILD_TYPE}" \
    -DCMAKE_CXX_COMPILER="${ACTIVE_CXX}" \
    -DCMAKE_CXX_FLAGS="${ACTIVE_CXX_FLAGS}" \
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
    ${MODE_CMAKE_EXTRA}
# ^ MODE_CMAKE_EXTRA намеренно ПОСЛЕДНИМ: в asan/ubsan/trace-режимах он
#   перебивает MP3PACKER_ENABLE_LTO=ON и MP3PACKER_ENABLE_SANITIZERS=OFF.
#   В релизе переменная пуста и слов не добавляет.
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
    echo "  Пропущен (diag-режим): отладочные символы сохранены."
fi
echo ""
echo "Готово: ${ACTIVE_TARGET_EXE}"

# ---- Проверка: не осталось ли динамических MinGW-DLL --------------
# Выполняется в релизе и trace: оба линкуются статически одним набором
# библиотек. В ASan/UBSan динамический рантайм ожидаем — проверка пропущена.
echo ""
echo "=== Динамические зависимости ==="
if command -v objdump &>/dev/null; then
    DEPS="$(objdump -p "${ACTIVE_TARGET_EXE}" \
        | awk '/DLL Name:/ {print tolower($3)}' \
        | sort -u)"
    echo "${DEPS}" | sed 's/^/  /'
    if (( WITH_ASAN || WITH_UBSAN )); then
        echo "  (ASan/UBSan: динамический рантайм ожидаем — проверка статики пропущена)"
        BAD=""
    else
        BAD="$(echo "${DEPS}" | grep -E '^(libgcc|libstdc\+\+|libwinpthread)' || true)"
    fi
    if [[ -n "${BAD}" ]]; then
        echo "" >&2
        echo "ОШИБКА: обнаружены динамические зависимости MinGW-рантайма:" >&2
        echo "${BAD}" | sed 's/^/  /' >&2
        echo "Проверьте флаги линковки — возможно, -static перекрыт позже." >&2
        exit 1
    fi
    if [[ -z "${BAD}" && (( ! WITH_ASAN && ! WITH_UBSAN )) ]]; then
        echo ""
        echo "  Все зависимости — нативные DLL Windows. OK."
    fi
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

# ---------------------------------------------------------------------------
#  ASan-режим: готовые команды (detect_leaks=0 вкомпилен в бинарь)
# ---------------------------------------------------------------------------
if (( WITH_ASAN )); then
    echo ""
    echo "=== ASan-сборка готова ==="
    echo "detect_leaks=0 передан сборке через __asan_default_options() —"
    echo "ASAN_OPTIONS не требуется (переменная окружения всё ещё перебивает)."
    echo ""
    echo "    ${ACTIVE_TARGET_EXE} --self-test --depth full"
    echo ""
    echo "Если exe не стартует из-за отсутствующей clang_rt.asan*-dll:"
    echo "    pacman -S mingw-w64-ucrt-x86_64-compiler-rt  # DLL лежит в /ucrt64/bin"
    echo "    (оболочка UCRT64 уже держит /ucrt64/bin в PATH)"
    echo ""
    echo "С трассировкой для покадровой локализации:"
    echo "    ./build_ucrt64.sh --asan --trace"
    echo "    ${ACTIVE_TARGET_EXE} --self-test 2>asan_trace.txt"
    echo ""
fi

# ---------------------------------------------------------------------------
#  UBSan-режим: готовые команды
# ---------------------------------------------------------------------------
if (( WITH_UBSAN )); then
    echo ""
    echo "=== UBSan-сборка готова ==="
    echo "Самопроверка под UndefinedBehaviorSanitizer (фатально на первом UB):"
    echo ""
    echo "    ${ACTIVE_TARGET_EXE} --self-test --depth full 2>ubsan.txt"
    echo '    echo "exit=$?"'
    echo "    grep -m1 -B2 -A15 'runtime error' ubsan.txt"
    echo ""
fi
