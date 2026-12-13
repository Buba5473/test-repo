// Flake++ — cpuinfo.cpp
// Определение возможностей CPU (x86-64 / AMD64) через CPUID + XGETBV.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/core.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <thread>

#if defined(_MSC_VER)
#  include <intrin.h>
#elif defined(__x86_64__) || defined(__i386__)
#  include <cpuid.h>
#endif

#if defined(__APPLE__)
#  include <sys/types.h>
#  include <sys/sysctl.h>
#endif

namespace flakepp {

namespace {

#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)

void cpuid_raw(int leaf, int subleaf, u32 regs[4]) noexcept {
#if defined(_MSC_VER)
    int r[4];
    __cpuidex(r, leaf, subleaf);
    regs[0] = static_cast<u32>(r[0]);
    regs[1] = static_cast<u32>(r[1]);
    regs[2] = static_cast<u32>(r[2]);
    regs[3] = static_cast<u32>(r[3]);
#else
    u32 a = 0, b = 0, c = 0, d = 0;
    __cpuid_count(leaf, subleaf, a, b, c, d);
    regs[0] = a;
    regs[1] = b;
    regs[2] = c;
    regs[3] = d;
#endif
}

u64 xgetbv_raw(u32 index) noexcept {
#if defined(_MSC_VER)
    return _xgetbv(index);
#else
    u32 eax = 0, edx = 0;
    __asm__ __volatile__("xgetbv" : "=a"(eax), "=d"(edx) : "c"(index));
    return (static_cast<u64>(edx) << 32) | eax;
#endif
}

void read_vendor(char out[13]) noexcept {
    u32 regs[4];
    cpuid_raw(0, 0, regs);
    std::memcpy(out + 0, &regs[1], 4); // EBX
    std::memcpy(out + 4, &regs[3], 4); // EDX
    std::memcpy(out + 8, &regs[2], 4); // ECX
    out[12] = '\0';
}

void read_brand(char out[49], u32 max_leaf) noexcept {
    if (max_leaf < 0x80000004u) {
        out[0] = '\0';
        return;
    }
    for (u32 i = 0; i < 3; ++i) {
        u32 regs[4];
        cpuid_raw(static_cast<int>(0x80000002u + i), 0, regs);
        std::memcpy(out + i * 16 + 0, &regs[0], 4);
        std::memcpy(out + i * 16 + 4, &regs[1], 4);
        std::memcpy(out + i * 16 + 8, &regs[2], 4);
        std::memcpy(out + i * 16 + 12, &regs[3], 4);
    }
    out[48] = '\0';
    // Убираем ведущие пробелы.
    int start = 0;
    while (out[start] == ' ') ++start;
    if (start > 0) {
        std::memmove(out, out + start, std::strlen(out + start) + 1);
    }
}

#endif // x86

// -----------------------------------------------------------------
// Physical core detection (best-effort).
// -----------------------------------------------------------------

int detect_physical_cores() noexcept {
#if defined(__APPLE__)
    {
        int phys = 0;
        std::size_t sz = sizeof(phys);
        if (sysctlbyname("hw.physicalcpu", &phys, &sz,
                         nullptr, 0) == 0 && phys > 0) {
            return phys;
        }
    }
    return 0;
#elif defined(__linux__)
    std::ifstream f("/proc/cpuinfo");
    if (!f) return 0;

    std::set<std::pair<int, int>> cores;
    int phys_id = -1;
    int core_id = -1;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty()) {
            if (phys_id >= 0 && core_id >= 0) {
                cores.insert({phys_id, core_id});
            }
            phys_id = -1;
            core_id = -1;
            continue;
        }
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = line.substr(0, colon);
        std::string val = line.substr(colon + 1);
        while (!key.empty() &&
               std::isspace(static_cast<unsigned char>(key.back())))
            key.pop_back();
        while (!val.empty() &&
               std::isspace(static_cast<unsigned char>(val.front())))
            val.erase(val.begin());
        if (key == "physical id") {
            phys_id = std::atoi(val.c_str());
        } else if (key == "core id") {
            core_id = std::atoi(val.c_str());
        }
    }
    if (phys_id >= 0 && core_id >= 0) {
        cores.insert({phys_id, core_id});
    }
    if (!cores.empty()) return static_cast<int>(cores.size());
#endif
    return 0;
}

CpuFeatures detect() noexcept {
    CpuFeatures f;

    const unsigned hw = std::thread::hardware_concurrency();
    f.logical_cores = (hw == 0) ? 1 : static_cast<int>(hw);
    const int phys = detect_physical_cores();
    f.physical_cores = (phys > 0) ? phys : f.logical_cores;

#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)
    u32 regs[4] = {0, 0, 0, 0};
    cpuid_raw(0, 0, regs);
    const u32 max_leaf = regs[0];

    char vendor[13] = {};
    read_vendor(vendor);
    f.vendor = vendor;

    char brand[49] = {};
    read_brand(brand, max_leaf);
    f.brand = brand;

    // Leaf 1: базовые возможности.
    cpuid_raw(1, 0, regs);
    const u32 ecx1 = regs[2];
    const u32 edx1 = regs[3];

    f.sse2 = ((edx1 >> 26) & 1u) != 0;
    f.sse41 = ((ecx1 >> 19) & 1u) != 0;
    f.avx = ((ecx1 >> 28) & 1u) != 0;
    f.fma = ((ecx1 >> 12) & 1u) != 0;
    const bool osxsave = ((ecx1 >> 27) & 1u) != 0;

    // Leaf 7: расширенные возможности.
    if (max_leaf >= 7) {
        cpuid_raw(7, 0, regs);
        const u32 ebx7 = regs[1];
        f.bmi1 = ((ebx7 >> 3) & 1u) != 0;
        f.avx2 = ((ebx7 >> 5) & 1u) != 0;
        f.bmi2 = ((ebx7 >> 8) & 1u) != 0;
        f.avx512f = ((ebx7 >> 16) & 1u) != 0;
        f.avx512bw = ((ebx7 >> 30) & 1u) != 0;
        f.avx512vl = ((ebx7 >> 31) & 1u) != 0;
    }

    // Проверка поддержки AVX/AVX-512 операционной системой через XCR0.
    if (f.avx && osxsave) {
        const u64 xcr0 = xgetbv_raw(0);
        const bool ymm_ok = (xcr0 & 0x6u) == 0x6u;
        const bool zmm_ok = (xcr0 & 0xE6u) == 0xE6u;

        if (!ymm_ok) {
            f.avx = false;
            f.avx2 = false;
            f.fma = false;
        }
        if (!zmm_ok) {
            f.avx512f = false;
            f.avx512bw = false;
            f.avx512vl = false;
        }
    } else {
        f.avx = false;
        f.avx2 = false;
        f.fma = false;
        f.avx512f = false;
        f.avx512bw = false;
        f.avx512vl = false;
    }
#endif

    return f;
}

} // namespace

const CpuFeatures& cpu_features() {
    static const CpuFeatures features = detect();
    return features;
}

} // namespace flakepp