/******************************************************************************\
* guid.hpp — GUID/UUID generation for gptgen (C++23, header-only)              *
* Copyright (c) 2026, buba5473                                                 *
* ISC license; see LICENSE.                                                    *
*                                                                              *
* Two flavours: random UUIDv4-shaped values (default) and deterministic        *
* values derived with FNV-1a from on-disk material (-D).                       *
* Output is a raw 16-byte array already in GPT on-disk order (data1/2/3 LE,    *
* data4 BE), so it can be copied into a GPT buffer verbatim on any host.       *
\******************************************************************************/
#pragma once
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <random>
#if defined(_WIN32)
// A header-only library must not leak min/max macros into an embedder's TU.
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <bcrypt.h>
#elif defined(__APPLE__)
#  include <stdlib.h>
#elif defined(__linux__)
#  include <sys/random.h>
#endif

namespace guid {

using Bytes = std::array<unsigned char, 16>;
using RawGuid = Bytes;   // clearer name for embedders; Bytes stays for compatibility

constexpr std::uint64_t fnv_seed  = 0xCBF29CE484222325ULL;
constexpr std::uint64_t fnv_seed2 = 0x84222325CBF29CE4ULL;

// splitmix64: fast PRNG, also stretches a 64-bit hash into 128 bits.
constexpr std::uint64_t splitmix64(std::uint64_t& state) noexcept
{
    state += 0x9E3779B97F4A7C15ULL;
    std::uint64_t z = state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

constexpr std::uint64_t fnv1a64(std::uint64_t h, const void* data, std::size_t n) noexcept
{
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 0x100000001B3ULL; }
    return h;
}

// The seed is 64-bit on purpose: partition GUIDs are identifiers,
// not secrets. 2^64 independent splitmix64 streams make cross-disk
// collisions negligible; RFC 4122's 122 random bits are not
// required for this use.
inline std::uint64_t seed_entropy() noexcept
{
    std::uint64_t s = 0;
#if defined(_WIN32)
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&s), sizeof s,
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0)
        return s;
#elif defined(__APPLE__)
    arc4random_buf(&s, sizeof s);
    return s;
#elif defined(__linux__)
    if (::getrandom(&s, sizeof s, 0) == static_cast<ssize_t>(sizeof s)) return s;
#endif
    try {
        std::random_device rd;
        const std::uint64_t hi = rd();
        const std::uint64_t lo = rd();
        s = (hi << 32) | lo;
    } catch (...) { /* fall back to clock/stack entropy */ }
    s ^= static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    std::uint64_t marker = 0;
    s ^= static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&marker));
    return s;
}

constexpr Bytes from_words(std::uint64_t a, std::uint64_t b) noexcept
{
    Bytes out{};
    for (int i = 0; i < 8; ++i) {
        out[static_cast<std::size_t>(i)]     = static_cast<unsigned char>(a >> (8 * i));
        out[static_cast<std::size_t>(8 + i)] = static_cast<unsigned char>(b >> (8 * i));
    }
    out[7] = static_cast<unsigned char>((out[7] & 0x0Fu) | 0x40u); // version 4
    out[8] = static_cast<unsigned char>((out[8] & 0x3Fu) | 0x80u); // variant 10xx
    return out;
}

// The two PRNG steps are sequenced explicitly: two splitmix64(state) calls as
// arguments of one call would have unspecified evaluation order.
inline Bytes random_bytes(std::uint64_t& state) noexcept
{
    const std::uint64_t a = splitmix64(state);
    const std::uint64_t b = splitmix64(state);
    return from_words(a, b);
}

// @api-extension: single-stream variant, kept for embedders and unit-tested.
constexpr Bytes hashed_bytes(std::uint64_t h) noexcept
{
    std::uint64_t state = h;
    const std::uint64_t a = splitmix64(state);
    const std::uint64_t b = splitmix64(state);
    return from_words(a, b);
}

constexpr Bytes hashed_bytes128(std::uint64_t h1, std::uint64_t h2) noexcept
{
    const std::uint64_t a = splitmix64(h1);
    const std::uint64_t b = splitmix64(h2);
    return from_words(a, b);
}

} // namespace guid
