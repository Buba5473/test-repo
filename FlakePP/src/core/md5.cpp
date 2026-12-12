// Flake++ — md5.cpp
// Реализация MD5 (RFC 1321) для контрольных сумм аудиопотока FLAC.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "flakepp/core.hpp"
#include "flakepp/pcm_common.hpp"

#include <algorithm>
#include <cstring>

namespace flakepp {

namespace {

constexpr std::array<u32, 64> K = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
    0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
    0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
    0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
    0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
    0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
    0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
    0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
    0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
    0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
    0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
    0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
    0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u,
};

constexpr std::array<int, 64> S = {
    7, 12, 17, 22,  7, 12, 17, 22,  7, 12, 17, 22,  7, 12, 17, 22,
    5,  9, 14, 20,  5,  9, 14, 20,  5,  9, 14, 20,  5,  9, 14, 20,
    4, 11, 16, 23,  4, 11, 16, 23,  4, 11, 16, 23,  4, 11, 16, 23,
    6, 10, 15, 21,  6, 10, 15, 21,  6, 10, 15, 21,  6, 10, 15, 21,
};

[[nodiscard]] constexpr u32 rotl32(u32 x, int c) noexcept {
    return (x << c) | (x >> (32 - c));
}

} // namespace

void Md5::reset() noexcept {
    state_[0] = 0x67452301u;
    state_[1] = 0xefcdab89u;
    state_[2] = 0x98badcfeu;
    state_[3] = 0x10325476u;
    bit_count_ = 0;
    buf_len_ = 0;
    buffer_.fill(0);
}

void Md5::process_block(const u8* block) noexcept {
    u32 M[16];
    for (int i = 0; i < 16; ++i) {
        M[i] = static_cast<u32>(block[i * 4 + 0])
             | (static_cast<u32>(block[i * 4 + 1]) << 8)
             | (static_cast<u32>(block[i * 4 + 2]) << 16)
             | (static_cast<u32>(block[i * 4 + 3]) << 24);
    }

    u32 a = state_[0];
    u32 b = state_[1];
    u32 c = state_[2];
    u32 d = state_[3];

    for (int i = 0; i < 64; ++i) {
        u32 f;
        int g;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) & 15;
        } else {
            f = c ^ (b | ~d);
            g = (7 * i) & 15;
        }

        const u32 tmp = d;
        d = c;
        c = b;
        b = b + rotl32(a + f + K[static_cast<std::size_t>(i)] + M[g],
                       S[static_cast<std::size_t>(i)]);
        a = tmp;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
}

void Md5::update(const u8* data, std::size_t size) {
    bit_count_ += static_cast<u64>(size) * 8u;

    while (size > 0) {
        const std::size_t take = std::min<std::size_t>(size, 64 - buf_len_);
        std::memcpy(buffer_.data() + buf_len_, data, take);
        buf_len_ += take;
        data += take;
        size -= take;

        if (buf_len_ == 64) {
            process_block(buffer_.data());
            buf_len_ = 0;
        }
    }
}

std::array<u8, 16> Md5::finalize() {
    const u64 saved_bits = bit_count_;

    // Padding: 0x80 followed by zeros until buf_len_ == 56 (mod 64).
    // Bulk update (one call) instead of one byte per iteration:
    // finalize runs once per audio stream, so per-byte updates on a
    // 100M-sample file are measurable.
    u8 pad_block[64] = {0};
    pad_block[0] = 0x80u;
    const std::size_t pad_len = (buf_len_ <= 55) ? (56 - buf_len_)
                                                  : (120 - buf_len_);
    update(pad_block, pad_len);

    // Длина в битах, little-endian, 8 байт.
    u8 len_bytes[8];
    for (int i = 0; i < 8; ++i) {
        len_bytes[i] = static_cast<u8>((saved_bits >> (i * 8)) & 0xFFu);
    }
    update(len_bytes, 8);

    std::array<u8, 16> out{};
    for (int i = 0; i < 4; ++i) {
        out[static_cast<std::size_t>(i * 4 + 0)] = static_cast<u8>(state_[i] & 0xFFu);
        out[static_cast<std::size_t>(i * 4 + 1)] = static_cast<u8>((state_[i] >> 8) & 0xFFu);
        out[static_cast<std::size_t>(i * 4 + 2)] = static_cast<u8>((state_[i] >> 16) & 0xFFu);
        out[static_cast<std::size_t>(i * 4 + 3)] = static_cast<u8>((state_[i] >> 24) & 0xFFu);
    }

    reset();
    return out;
}

std::string Md5::to_hex(const std::array<u8, 16>& digest) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string s;
    s.reserve(32);
    for (u8 b : digest) {
        s.push_back(hex[b >> 4]);
        s.push_back(hex[b & 0x0Fu]);
    }
    return s;
}


// ---------------------------------------------------------------------------
// compute_audio_md5
// ---------------------------------------------------------------------------
//
// Сериализует interleaved samples в little-endian по
// ceil(bits_per_sample / 8) байт на сэмпл и считает MD5. Это тот
// самый layout, который libFLAC кладёт в STREAMINFO.
std::array<u8, 16> compute_audio_md5_digest(
    std::span<const i32> samples, int bits_per_sample) {
    const int bytes_per_sample = (bits_per_sample + 7) / 8;
    Md5 md5;
    if (bytes_per_sample <= 0) {
        return md5.finalize();
    }
    // Stream through a fixed-size chunk: peak memory stays
    // bounded regardless of input size (a multi-GB 24-bit file
    // no longer needs an extra multi-GB allocation).
    constexpr std::size_t kChunkSamples = 16384;
    std::array<u8, 4 * kChunkSamples> chunk{};
    std::size_t i = 0;
    while (i < samples.size()) {
        const std::size_t n =
            std::min(kChunkSamples, samples.size() - i);
        u8* dst = chunk.data();
        for (std::size_t k = 0; k < n; ++k) {
            pcm_common::pack_i32_le(dst, samples[i + k],
                                    bytes_per_sample);
            dst += bytes_per_sample;
        }
        md5.update(chunk.data(),
                   n * static_cast<std::size_t>(bytes_per_sample));
        i += n;
    }
    return md5.finalize();
}

std::string compute_audio_md5(std::span<const i32> samples,
                              int bits_per_sample) {
    return Md5::to_hex(compute_audio_md5_digest(samples, bits_per_sample));
}

} // namespace flakepp