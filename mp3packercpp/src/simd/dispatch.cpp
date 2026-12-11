// ============================================================================
//  mp3packercpp — SIMD feature detection and dispatch implementation
//  ---------------------------------------------------------------------------
//  This translation unit implements the CPUID-based ISA detection declared
//  in `simd/dispatch.hpp`.
//
//  Structure
//  ---------
//    1. Cross-platform CPUID / XGETBV wrappers.
//    2. Internal raw feature detection (uncached).
//    3. OSXSAVE / XCR0 checks for AVX and AVX-512 state.
//    4. `detect_cpu_isa()` — raw hardware capability.
//    5. `detect_isa()` — cached, binary-aware capability.
//    6. Testing override mechanism (`testing::force_isa` / `clear_force`).
//    7. Diagnostic helpers (`query_cpu_features`, `describe_current_isa`).
//
//  Portability
//  -----------
//  The implementation is guarded by `MP3PACKER_TARGET_X86`. On non-x86
//  architectures, all detection functions return `Isa::Scalar` and
//  `CpuFeatures{}` without touching CPUID.
//
//  On x86, we support two toolchains:
//    * GCC / Clang — use `<cpuid.h>` (a tiny header with inline CPUID
//      wrappers). Preferred because it avoids `<intrin.h>` and the
//      MSVC-specific `__cpuid` name mangling.
//    * MSVC — use `<intrin.h>` and its `__cpuid`, `__cpuidex`, `_xgetbv`
//      intrinsics.
//
//  All CPUID accesses are wrapped in a small struct `CpuidResult` that
//  holds the four registers, so the rest of the code can treat CPUID
//  uniformly.
//
//  Thread-safety
//  -------------
//  The cached result of `detect_isa()` is stored in a function-local
//  static, initialized by C++11 magic-static semantics (thread-safe
//  one-time initialization). No explicit locking is needed.
//
//  The testing override uses a `std::atomic<u8>` to allow lock-free
//  reads from multiple threads. Writes are expected only from a single
//  test thread before the code under test runs.
//
//  References
//  ----------
//    - Intel SDM, Volume 2A: CPUID instruction (leaves 0, 1, 7)
//    - Intel SDM, Volume 3A: XSAVE and XRSTOR
//    - AMD64 Architecture Programmer's Manual, Volume 3: CPUID
//
//  License: MIT
// ============================================================================

#include "simd/dispatch.hpp"

// ---------------------------------------------------------------------------
//  Platform-specific CPUID headers
// ---------------------------------------------------------------------------

#include <cstring>
#include <cstdint>

#if MP3PACKER_TARGET_X86

#  if defined(_MSC_VER) && !defined(__clang__)
     // MSVC: use <intrin.h> and its __cpuid / __cpuidex / _xgetbv.
#    include <intrin.h>
#    define MP3PACKER_CPUID_MSVC 1
#  else
     // GCC / Clang: use <cpuid.h> for CPUID and inline asm for XGETBV.
#    include <cpuid.h>
#    define MP3PACKER_CPUID_GCC 1
#  endif

#endif // MP3PACKER_TARGET_X86

namespace mp3packer::simd {

// ============================================================================
//  Platform-specific primitives
// ============================================================================

namespace {

#if MP3PACKER_TARGET_X86

// ---------------------------------------------------------------------------
//  CpuidResult — the four output registers of a CPUID leaf
// ---------------------------------------------------------------------------

struct CpuidResult {
    std::uint32_t eax{0};
    std::uint32_t ebx{0};
    std::uint32_t ecx{0};
    std::uint32_t edx{0};
};

// ---------------------------------------------------------------------------
//  cpuid(leaf, subleaf) — portable wrapper
// ---------------------------------------------------------------------------
//
//  GCC/Clang: `__cpuid_count(leaf, subleaf, eax, ebx, ecx, edx)`.
//  MSVC: `__cpuidex(int regs[4], leaf, subleaf)`.
//
//  We zero-initialize the result on failure (e.g., leaf out of range)
//  to give the caller a predictable baseline.
//

[[nodiscard]] inline CpuidResult
cpuid(std::uint32_t leaf, std::uint32_t subleaf) noexcept
{
    CpuidResult r{};

#if defined(MP3PACKER_CPUID_GCC)
    // __cpuid_count is a macro that assigns to its arguments. We must
    // pass lvalues, not expressions.
    __cpuid_count(leaf, subleaf, r.eax, r.ebx, r.ecx, r.edx);
#elif defined(MP3PACKER_CPUID_MSVC)
    int regs[4] = {0, 0, 0, 0};
    __cpuidex(regs, static_cast<int>(leaf), static_cast<int>(subleaf));
    r.eax = static_cast<std::uint32_t>(regs[0]);
    r.ebx = static_cast<std::uint32_t>(regs[1]);
    r.ecx = static_cast<std::uint32_t>(regs[2]);
    r.edx = static_cast<std::uint32_t>(regs[3]);
#else
    // No CPUID support — return zeros.
    (void)leaf;
    (void)subleaf;
#endif

    return r;
}

// ---------------------------------------------------------------------------
//  xgetbv(index) — read an XCR
// ---------------------------------------------------------------------------
//
//  XGETBV is a 64-bit instruction that reads one of the XCRs (Extended
//  Control Registers). We only use XCR0, which contains the OS-enabled
//  XSAVE state components.
//
//  Returns 0 if:
//    * The CPU does not support XSAVE (XGETBV would #UD).
//    * The instruction is not available on the current toolchain.
//
//  Callers must check `has_osxsave` before calling this — the check is
//  CPUID.01H:ECX.OSXSAVE[bit 27].
//

[[nodiscard]] inline std::uint64_t
xgetbv0() noexcept
{
#if defined(MP3PACKER_CPUID_GCC)
#  if defined(__i386__) || defined(__x86_64__)
    std::uint32_t eax = 0;
    std::uint32_t edx = 0;
    __asm__ __volatile__(
        "xgetbv"
        : "=a"(eax), "=d"(edx)
        : "c"(0)
    );
    return (static_cast<std::uint64_t>(edx) << 32) | eax;
#  else
    return 0;
#  endif
#elif defined(MP3PACKER_CPUID_MSVC)
    return _xgetbv(0);
#else
    return 0;
#endif
}

// ---------------------------------------------------------------------------
//  Bit helpers
// ---------------------------------------------------------------------------

[[nodiscard]] constexpr bool
bit_set(std::uint32_t value, std::uint32_t bit) noexcept
{
    return (value & (1u << bit)) != 0u;
}

#endif // MP3PACKER_TARGET_X86

// ============================================================================
//  Raw feature detection (uncached)
// ============================================================================

#if MP3PACKER_TARGET_X86

/// Detect raw CPU capabilities without consulting the build config.
/// This is called exactly once by `detect_cpu_isa()` (cached) and by
/// `query_cpu_features()` (diagnostics).
[[nodiscard]] CpuFeatures
detect_raw_features() noexcept
{
    CpuFeatures f{};

    // ---- Leaf 0: vendor ID and max leaf ----------------------------------
    const CpuidResult leaf0 = cpuid(0, 0);
    const std::uint32_t max_leaf = leaf0.eax;

    // Some CPUs (especially very old ones) do not support leaf 1.
    if (max_leaf < 1) {
        return f;
    }

    // ---- Leaf 1: baseline features ---------------------------------------
    const CpuidResult leaf1 = cpuid(1, 0);

    // EDX: FPU, VME, DE, PSE, TSC, MSR, PAE, MCE, CX8, APIC, ...
    // We don't use any EDX features, but the SSE2 bit is here:
    //   EDX bit 26 = SSE2
    f.has_sse2 = bit_set(leaf1.edx, 26);

    // ECX: SSE3, PCLMUL, DTES64, MONITOR, DSCPL, VMX, SMX, EIST,
    //      TM2, SSSE3, CNXT-ID, SDBG, FMA, CX16, XTPR, PDCM,
    //      (bit 16 reserved), PCID, DCA, SSE4.1, SSE4.2,
    //      x2APIC, MOVBE, POPCNT, TSC-Deadline, AES, XSAVE,
    //      OSXSAVE, AVX, F16C, RDRAND, HYPERVISOR.
    f.has_sse41 = bit_set(leaf1.ecx, 19);
    f.has_sse42 = bit_set(leaf1.ecx, 20);
    f.has_avx   = bit_set(leaf1.ecx, 28);
    f.has_fma   = bit_set(leaf1.ecx, 12);
    f.has_osxsave = bit_set(leaf1.ecx, 27);

    // ---- Leaf 7 subleaf 0: extended features -----------------------------
    // Only valid if max_leaf >= 7.
    if (max_leaf < 7) {
        return f;
    }

    const CpuidResult leaf7 = cpuid(7, 0);

    // EBX bits we care about:
    //   bit  5 = AVX2
    //   bit 16 = AVX512F
    //   bit 17 = AVX512DQ
    //   bit 30 = AVX512BW
    //   bit 31 = AVX512VL
    f.has_avx2      = bit_set(leaf7.ebx, 5);
    f.has_avx512f   = bit_set(leaf7.ebx, 16);
    f.has_avx512dq  = bit_set(leaf7.ebx, 17);
    f.has_avx512bw  = bit_set(leaf7.ebx, 30);
    f.has_avx512vl  = bit_set(leaf7.ebx, 31);

    // ECX bit 1 = AVX512VBMI
    f.has_avx512vbmi = bit_set(leaf7.ecx, 1);

    // ---- OSXSAVE / XCR0 checks -------------------------------------------
    // Even if CPUID reports AVX2 or AVX-512, the OS must have enabled
    // the corresponding XSAVE state. Otherwise, executing the instructions
    // will trap.
    if (f.has_osxsave) {
        const std::uint64_t xcr0 = xgetbv0();

        // XCR0 bit 1 (mask 0x2): SSE state
        // XCR0 bit 2 (mask 0x4): AVX (YMM) state
        constexpr std::uint64_t kXcr0Sse = 0x2;
        constexpr std::uint64_t kXcr0Ymm = 0x4;
        // XCR0 bits 5,6,7 (mask 0xE0): opmask, ZMM_Hi256, Hi16_ZMM
        constexpr std::uint64_t kXcr0Zmm = 0xE0;

        f.has_xsave_ymm = (xcr0 & (kXcr0Sse | kXcr0Ymm))
                       == (kXcr0Sse | kXcr0Ymm);
        f.has_xsave_zmm = (xcr0 & (kXcr0Sse | kXcr0Ymm | kXcr0Zmm))
                       == (kXcr0Sse | kXcr0Ymm | kXcr0Zmm);

        // If AVX (YMM) state is not enabled, we must not use AVX
        // or AVX2, even if the CPU supports them.
        if (!f.has_xsave_ymm) {
            f.has_avx  = false;
            f.has_avx2 = false;
            f.has_fma  = false;
        }

        // If AVX-512 (ZMM) state is not enabled, we must not use any
        // of the AVX-512 features.
        if (!f.has_xsave_zmm) {
            f.has_avx512f    = false;
            f.has_avx512dq   = false;
            f.has_avx512bw   = false;
            f.has_avx512vl   = false;
            f.has_avx512vbmi = false;
        }
    } else {
        // No OSXSAVE: no AVX or AVX-512 at all.
        f.has_avx       = false;
        f.has_avx2      = false;
        f.has_fma       = false;
        f.has_xsave_ymm = false;
        f.has_xsave_zmm = false;
        f.has_avx512f   = false;
        f.has_avx512dq  = false;
        f.has_avx512bw  = false;
        f.has_avx512vl  = false;
        f.has_avx512vbmi= false;
    }

    return f;
}

// ---------------------------------------------------------------------------
//  Map a raw feature set to the highest usable ISA level.
// ---------------------------------------------------------------------------

[[nodiscard]] Isa
isa_from_features(const CpuFeatures& f) noexcept
{
    // VBMI is NOT required: none of the AVX-512 kernels use
    // vpermb / vpermi2b / vpmultishiftqb. Requiring it excluded
    // Skylake-X and Cascade Lake (AVX-512F/DQ/BW/VL, no VBMI)
    // from the AVX-512 path. Skylake-X is a common host.
    if (f.has_avx512f
        && f.has_avx512dq
        && f.has_avx512bw
        && f.has_avx512vl
        && f.has_xsave_zmm)
    {
        return Isa::Avx512;
    }

    // AVX2 requires AVX, FMA, and YMM state.
    if (f.has_avx && f.has_avx2 && f.has_fma && f.has_xsave_ymm) {
        return Isa::Avx2;
    }

    // SSE4.1 requires SSE2 (baseline for x86_64, but not for i386).
    if (f.has_sse41 && f.has_sse2) {
        return Isa::Sse41;
    }

    return Isa::Scalar;
}

#else // !MP3PACKER_TARGET_X86

// Non-x86: no SIMD at all.
[[nodiscard]] CpuFeatures
detect_raw_features() noexcept
{
    return CpuFeatures{};
}

[[nodiscard]] Isa
isa_from_features(const CpuFeatures&) noexcept
{
    return Isa::Scalar;
}

#endif // MP3PACKER_TARGET_X86

} // anonymous namespace

// ============================================================================
//  Testing override storage
// ============================================================================

/// Storage for the testing override. `kNoOverride` means "no override
/// active — use the real hardware detection result".
///
/// We use `std::atomic<u8>` for lock-free reads from worker threads.
/// Writes are expected only from a single test thread; the memory order
/// is relaxed because there is no data dependency beyond the value itself.
///

namespace {
constexpr std::uint8_t kNoOverride = 0xFF;
std::atomic<std::uint8_t> g_override{kNoOverride};
} // anonymous namespace

// ============================================================================
//  Public detection API
// ============================================================================

Isa
detect_cpu_isa() noexcept
{
    // The raw feature detection is cheap but not free — cache it.
    // C++11 magic static guarantees thread-safe one-time init.
    static const Isa cached = isa_from_features(detect_raw_features());
    return cached;
}

Isa
detect_isa() noexcept
{
    // ---- Testing override -------------------------------------------------
    //  If a test has called `testing::force_isa()`, honor it. The
    //  override is only honored in Debug builds; in Release it is
    //  a no-op (see `testing::force_isa` for details).
    //
#ifndef NDEBUG
    {
        const std::uint8_t ov = g_override.load(std::memory_order_relaxed);
        if (ov != kNoOverride) {
            return static_cast<Isa>(ov);
        }
    }
#endif

    // ---- Actual capability, limited by build config ----------------------
    //  Cached on first call.
    static const Isa cached = []() noexcept -> Isa {
        const Isa cpu = detect_cpu_isa();
        const Isa bin = highest_compiled_isa();
        return (cpu < bin) ? cpu : bin;
    }();

    return cached;
}

// ============================================================================
//  Testing override API
// ============================================================================

namespace testing {

Isa
force_isa(Isa isa) noexcept
{
#ifdef NDEBUG
    // Release: dispatch ignores the override, so honour the
    // documented contract — behave as a no-op that reports
    // the actual capability.
    (void)isa;
    return detect_isa();
#else
    const std::uint8_t old =
        g_override.exchange(static_cast<std::uint8_t>(isa),
                            std::memory_order_relaxed);
    return (old == kNoOverride) ? Isa::Scalar
                                : static_cast<Isa>(old);
#endif
}

void
clear_force() noexcept
{
    g_override.store(kNoOverride, std::memory_order_relaxed);
}

bool
is_forced() noexcept
{
    return g_override.load(std::memory_order_relaxed) != kNoOverride;
}

} // namespace testing

// ============================================================================
//  Diagnostic API
// ============================================================================

CpuFeatures
query_cpu_features() noexcept
{
    // This call bypasses the cache so that callers can inspect the actual
    // hardware state even after an override has been installed by a test.
    return detect_raw_features();
}

std::string_view
describe_current_isa() noexcept
{
    const Isa isa = detect_isa();

    // We use a small set of static strings to avoid allocation.
    // The switch mirrors the enum, so keep them in sync.
    switch (isa) {
        case Isa::Scalar:
            return "scalar (no SIMD available)";

        case Isa::Sse41:
            return "sse4.1 (128-bit SIMD)";

        case Isa::Avx2:
            return "avx2 (256-bit SIMD)";

        case Isa::Avx512:
            return "avx-512 (512-bit SIMD)";
    }
    return "unknown";
}

} // namespace mp3packer::simd