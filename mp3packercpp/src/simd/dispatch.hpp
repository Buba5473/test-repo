// ============================================================================
//  mp3packercpp — SIMD feature detection and dispatch primitives
//  ---------------------------------------------------------------------------
//  This header is the single source of truth for CPU feature detection
//  and ISA dispatch across the project. Every SIMD-accelerated module
//  (`huffman_avx512.cpp`, `huffman_avx2.cpp`, `bit_reservoir.cpp`, …)
//  includes this header and calls `simd::detect_isa()` to pick the right
//  kernel at runtime.
//
//  Design principles
//  -----------------
//    * Zero dynamic allocation. Detection runs once, results cached in a
//      static variable.
//    * Zero intrinsics in this header. `<immintrin.h>` and the `__m256i`
//      types are pulled in only by the `.cpp` files that need them.
//    * Portable. On non-x86 architectures, `detect_isa()` returns
//      `Isa::Scalar`, and all ISA-specific files are excluded from the
//      build by CMake.
//    * Testable. `force_isa()` allows tests to simulate a specific ISA
//      without needing actual hardware — this is how the CI matrix runs
//      the same test binary against all code paths.
//
//  ISA hierarchy
//  -------------
//  The available ISAs form a strict hierarchy — each level is a superset
//  of the previous one:
//
//      Scalar  ⊂  Sse41  ⊂  Avx2  ⊂  Avx512
//
//  `detect_isa()` returns the *highest* ISA supported by the current CPU
//  that the current binary was compiled to use. If a build disables
//  AVX-512 (via `MP3PACKER_ENABLE_AVX512=OFF`), `detect_isa()` will
//  never return `Isa::Avx512`, even on a capable CPU.
//
//  CPUID feature bits we care about
//  --------------------------------
//    SSE4.1 : CPUID.01H:ECX.SSE4_1[bit 19]
//    AVX2   : CPUID.07H:EBX.AVX2[bit 5]
//    AVX-512F   : CPUID.07H:EBX.AVX512F[bit 16]
//    AVX-512DQ  : CPUID.07H:EBX.AVX512DQ[bit 17]
//    AVX-512BW  : CPUID.07H:EBX.AVX512BW[bit 30]
//    AVX-512VL  : CPUID.07H:EBX.AVX512VL[bit 31]
//    AVX-512VBMI: CPUID.07H:ECX.AVX512VBMI[bit 1]
//
//  The AVX-512 kernels use `avx512f,avx512dq,avx512bw,avx512vl,fma`.
//  AVX-512VBMI is NOT required — no kernel uses vpermb / vpermi2b /
//  vpmultishiftqb. Requiring VBMI would exclude Skylake-X and
//  Cascade Lake from the AVX-512 path unnecessarily.
//
//  XGETBV
//  ------
//  On modern CPUs, CPUID reports AVX2/AVX-512 support even when the OS
//  has not enabled the corresponding YMM/ZMM state in CR4.OSXSAVE. We
//  therefore also check `XCR0` (Extended Control Register 0):
//
//      XCR0 bit 1 = SSE state enabled
//      XCR0 bit 2 = AVX (YMM) state enabled
//      XCR0 bits 5,6,7 = opmask, ZMM_Hi256, Hi16_ZMM (AVX-512 state)
//
//  Without these bits set, executing AVX/AVX-512 instructions traps to
//  the OS, which delivers SIGILL to the process. This is a real-world
//  problem on old Windows kernels and on VMs with XSAVE disabled.
//
//  References
//  ----------
//    - Intel SDM, Volume 2A: CPUID instruction
//    - Intel SDM, Volume 3A: XSAVE and XRSTOR
//    - AMD64 Architecture Programmer's Manual, Volume 3: CPUID
//
//  License: MIT
// ============================================================================

#ifndef MP3PACKER_SIMD_DISPATCH_HPP
#define MP3PACKER_SIMD_DISPATCH_HPP

// ---------------------------------------------------------------------------
//  Standard headers
// ---------------------------------------------------------------------------
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>

// ---------------------------------------------------------------------------
//  Project headers
// ---------------------------------------------------------------------------
#include "core/types.hpp"

namespace mp3packer::simd {

// ============================================================================
//  ISA enumeration
// ============================================================================

/// CPU instruction set extensions used by mp3packercpp.
///
/// The enum is ordered by capability level, so comparisons like
/// `isa >= Isa::Avx2` are valid.
///
enum class Isa : std::uint8_t {
    /// No SIMD. Portable C++ only. Always available.
    Scalar = 0,

    /// SSE4.1. Introduced in Penryn (2007). Provides 128-bit integer
    /// SIMD with `pmulld`, `pmaxsd`, `pminsd`, `pblendvb`, and
    /// `ptest`. Required by our SSE4.1 kernels.
    Sse41  = 1,

    /// AVX2 + FMA. Introduced in Haswell (2013). Provides 256-bit
    /// integer SIMD with `vpgatherdd`, `vpermd`, `vpmulld` (256-bit),
    /// and `vpabsd`. Our primary fallback path on Intel/AMD CPUs
    /// without AVX-512.
    Avx2   = 2,

    /// AVX-512. Introduced in Skylake-X (2017). Provides 512-bit
    /// integer SIMD with 32 vector registers, mask registers (`k0..k7`),
    /// `vpgatherdd` with masks, and `vpternlogd`. This is the preferred
    /// path on modern Xeon / Zen 4+ / Sapphire Rapids CPUs.
    ///
    /// Requires all of: avx512f, avx512dq, avx512bw, avx512vl, fma.
    /// AVX-512VBMI is NOT required — no kernel uses it.
    Avx512 = 3,
};

/// Total number of ISAs in the enumeration. Useful for array sizing.
inline constexpr std::size_t kIsaCount = 4;

/// Human-readable name of an ISA level.
[[nodiscard]] constexpr std::string_view
isa_name(Isa isa) noexcept
{
    switch (isa) {
        case Isa::Scalar: return "scalar";
        case Isa::Sse41:  return "sse4.1";
        case Isa::Avx2:   return "avx2";
        case Isa::Avx512: return "avx-512";
    }
    return "unknown";
}

// ============================================================================
//  Compile-time feature flags
// ============================================================================
//
//  These reflect what the *binary* was compiled to include. They do not
//  reflect what the running CPU supports — that is what `detect_isa()`
//  is for.
//
//  If a build sets `MP3PACKER_ENABLE_AVX512=OFF`, the AVX-512 source
//  files are excluded from the build, and `MP3PACKER_COMPILED_AVX512`
//  will be 0.
//

#if defined(MP3PACKER_ENABLE_SSE41) && MP3PACKER_ENABLE_SSE41
#  define MP3PACKER_COMPILED_SSE41 1
#else
#  define MP3PACKER_COMPILED_SSE41 0
#endif

#if defined(MP3PACKER_ENABLE_AVX2) && MP3PACKER_ENABLE_AVX2
#  define MP3PACKER_COMPILED_AVX2 1
#else
#  define MP3PACKER_COMPILED_AVX2 0
#endif

#if defined(MP3PACKER_ENABLE_AVX512) && MP3PACKER_ENABLE_AVX512
#  define MP3PACKER_COMPILED_AVX512 1
#else
#  define MP3PACKER_COMPILED_AVX512 0
#endif

/// Highest ISA level this binary was compiled to use.
[[nodiscard]] constexpr Isa
highest_compiled_isa() noexcept
{
#if MP3PACKER_COMPILED_AVX512
    return Isa::Avx512;
#elif MP3PACKER_COMPILED_AVX2
    return Isa::Avx2;
#elif MP3PACKER_COMPILED_SSE41
    return Isa::Sse41;
#else
    return Isa::Scalar;
#endif
}

// ============================================================================
//  Architecture check
// ============================================================================
//
//  All SIMD code is x86-only. On other architectures, `detect_isa()`
//  returns `Isa::Scalar` unconditionally, and the SIMD .cpp files are
//  not compiled.
//

#if defined(__x86_64__) || defined(_M_X64) || \
    defined(__i386__)   || defined(_M_IX86)
#  define MP3PACKER_TARGET_X86 1
#else
#  define MP3PACKER_TARGET_X86 0
#endif

// MP3PACKER_HAS_X86_INTRINSICS: 1 iff <immintrin.h> is usable.
// Requires both x86 hardware AND a GCC/Clang toolchain — MSVC
// uses <intrin.h> with different intrinsic names and is not
// part of the supported SIMD matrix (see CMakeLists.txt).
// Single source of truth — bit_reservoir.cpp and all SIMD
// files check this macro instead of defining their own.
#if MP3PACKER_TARGET_X86 && (defined(__GNUC__) || defined(__clang__))
#  define MP3PACKER_HAS_X86_INTRINSICS 1
#else
#  define MP3PACKER_HAS_X86_INTRINSICS 0
#endif

// ============================================================================
//  Public detection API
// ============================================================================

/// Detect the highest ISA level supported by *both* the CPU and this
/// binary. The result is cached after the first call.
///
/// Thread-safety: `detect_isa()` is thread-safe. The first call may race
/// with other first calls, but all callers will observe the same result.
///
/// Performance: after the first call, this function is a single load
/// from a static variable — it compiles to ~3 instructions on x86_64.
///
/// Returns:
///   `Isa::Scalar` — no SIMD available or the binary was built without
///                   SIMD support.
///   `Isa::Sse41`  — SSE4.1 available and compiled in.
///   `Isa::Avx2`   — AVX2 available and compiled in.
///   `Isa::Avx512` — AVX-512 available and compiled in.
[[nodiscard]] Isa detect_isa() noexcept;

/// Like `detect_isa()`, but returns the *raw* CPU capability without
/// considering what the binary was compiled to use.
///
/// This is useful for diagnostic tools and for tests. For normal use,
/// prefer `detect_isa()` — it will never return an ISA that this
/// binary cannot actually execute.
[[nodiscard]] Isa detect_cpu_isa() noexcept;

// ============================================================================
//  ISA capability queries
// ============================================================================

/// Does the current CPU (and this binary) support the given ISA level?
[[nodiscard]] inline bool
has_isa(Isa isa) noexcept
{
    return detect_isa() >= isa;
}

// Convenience wrappers around has_isa(Isa::X). Used in-tree by
// `mp3packer --version -v`.
/// Convenience: is SSE4.1 available?
[[nodiscard]] inline bool has_sse41() noexcept {
    return has_isa(Isa::Sse41);
}

/// Convenience: is AVX2 available?
[[nodiscard]] inline bool has_avx2() noexcept {
    return has_isa(Isa::Avx2);
}

/// Convenience: is AVX-512 available?
[[nodiscard]] inline bool has_avx512() noexcept {
    return has_isa(Isa::Avx512);
}

/// Number of bytes in a SIMD register for the given ISA.
/// Used by kernels to size their working batches.
[[nodiscard]] constexpr std::size_t
simd_register_bytes(Isa isa) noexcept
{
    switch (isa) {
        case Isa::Scalar: return 0;
        case Isa::Sse41:  return 16;
        case Isa::Avx2:   return 32;
        case Isa::Avx512: return 64;
    }
    return 0;
}

/// String view for the given ISA. Mirrors isa_name(); provided
/// so that generic to_string dispatchers work on Isa.
/// API extension (external use only): generic to_string dispatcher.
[[nodiscard]] constexpr std::string_view
to_string(Isa isa) noexcept {
    return isa_name(isa);
}

/// Number of 32-bit integer lanes per SIMD register for the given ISA.
[[nodiscard]] constexpr std::size_t
simd_lanes_i32(Isa isa) noexcept
{
    return simd_register_bytes(isa) / 4;
}

/// Maximum number of Huffman tables the batch kernel can evaluate
/// in one call for the given ISA.  Mirrors the per-ISA
/// `k*BatchTables` constants in huffman_{sse41,avx2,avx512}.hpp,
/// but kept here so that generic code (e.g. HuffmanRecompressor)
/// can size its work-array without pulling <immintrin.h> through
/// the ISA-specific headers.
[[nodiscard]] constexpr std::size_t
max_tables_per_batch(Isa isa) noexcept
{
    switch (isa) {
        case Isa::Avx512: return 8;
        case Isa::Avx2:   return 4;
        case Isa::Sse41:  return 2;
        case Isa::Scalar:
        default:          return 1;
    }
}

namespace detail {
/// ISA used for kernel selection.
/// Release: cached once. Debug: uncached, so testing::force_isa() takes
/// effect immediately (the old unconditional static cache froze the ISA
/// on first call, making every cross-ISA test compare a path to itself).
[[nodiscard]] inline Isa dispatch_isa() noexcept
{
#ifdef NDEBUG
static const Isa cached = detect_isa();
return cached;
#else
return detect_isa();
#endif
}
} // namespace detail
// ============================================================================
//  Testing / override API
// ============================================================================
//
//  These functions exist *only* for testing. They allow a test binary to
//  simulate running on a CPU with a specific ISA capability, so that all
//  code paths can be exercised on any hardware.
//
//  In production code, these functions must never be called — the
//  ISA is determined once at startup from the actual hardware.
//
//  The override mechanism uses a global atomic; it is *not* intended to
//  be thread-safe under concurrent modification. Tests set the override
//  before running any code that dispatches, and clear it afterward.
//

namespace testing {

/// Force `detect_isa()` to return `isa` regardless of actual hardware.
/// Returns the previously-forced value (or `Isa::Scalar` if none).
///
/// Only valid in Debug builds. In Release, this function is a no-op
/// that returns `detect_isa()` — preventing accidental use in production.
[[nodiscard]] Isa force_isa(Isa isa) noexcept;

/// Clear any override set by `force_isa()`. Subsequent calls to
/// `detect_isa()` will return the actual hardware capability.
void clear_force() noexcept;

/// Is an override currently active?
[[nodiscard]] MP3PACKER_API_EXTENSION bool is_forced() noexcept;

} // namespace testing

// ============================================================================
//  Diagnostic API
// ============================================================================

/// A snapshot of the current CPU's feature set, for diagnostics and
/// verbose output (`mp3packer --verbose`, test reporting, etc.).
struct CpuFeatures {
    bool has_sse2{false};
    bool has_sse41{false};
    bool has_sse42{false};
    bool has_avx{false};
    bool has_avx2{false};
    bool has_fma{false};
    bool has_avx512f{false};
    bool has_avx512dq{false};
    bool has_avx512bw{false};
    bool has_avx512vl{false};
    bool has_avx512vbmi{false};
    bool has_osxsave{false};
    bool has_xsave_ymm{false};
    bool has_xsave_zmm{false};
};

/// Query the full CPU feature set. This is slower than `detect_isa()`
/// because it performs all CPUID leaves unconditionally — use it for
/// diagnostics, not in hot paths.
[[nodiscard]] MP3PACKER_API_EXTENSION CpuFeatures query_cpu_features() noexcept;

/// Format the detected ISA as a compact string, e.g.:
///     "avx-512 (512-bit SIMD)"
[[nodiscard]] std::string_view describe_current_isa() noexcept;

// ============================================================================
//  Compile-time validation
// ============================================================================

static_assert(static_cast<int>(Isa::Scalar) < static_cast<int>(Isa::Sse41));
static_assert(static_cast<int>(Isa::Sse41)  < static_cast<int>(Isa::Avx2));
static_assert(static_cast<int>(Isa::Avx2)   < static_cast<int>(Isa::Avx512));
static_assert(kIsaCount == 4);
static_assert(simd_register_bytes(Isa::Sse41)  == 16);
static_assert(simd_register_bytes(Isa::Avx2)   == 32);
static_assert(simd_register_bytes(Isa::Avx512) == 64);
static_assert(simd_lanes_i32(Isa::Avx2)   == 8);
static_assert(simd_lanes_i32(Isa::Avx512) == 16);

} // namespace mp3packer::simd

#endif // MP3PACKER_SIMD_DISPATCH_HPP