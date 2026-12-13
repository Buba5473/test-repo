// Flake++ — test_util.hpp
// Общие хелперы для тестов. Подключается вместо локальных CHECK-макросов.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "flakepp/core.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <vector>

namespace test_util {

inline int& failures() {
    static int g = 0;
    return g;
}

inline void fail(const char* file, int line, const char* expr) {
    std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expr);
    ++failures();
}

// Записать минимальный PCM WAV.
inline void write_wav(const std::filesystem::path& path,
                      const std::vector<flakepp::i32>& samples,
                      int channels, int sample_rate, int bits) {
    if (bits <= 0 || bits % 8 != 0) {
        std::fprintf(stderr,
            "test_util::write_wav: bits must be a positive multiple "
            "of 8 (got %d); 12/20-bit requires the production "
            "wav_writer\n", bits);
        std::abort();
    }
    const int bps = bits / 8;
    const std::size_t data_size =
        samples.size() * static_cast<std::size_t>(bps);
    std::ofstream out(path, std::ios::binary);
    if (!out) std::abort();
    auto w32 = [&](flakepp::u32 v) {
        char b[4] = {char(v & 0xFF), char((v >> 8) & 0xFF),
                     char((v >> 16) & 0xFF), char((v >> 24) & 0xFF)};
        out.write(b, 4);
    };
    auto w16 = [&](flakepp::u16 v) {
        char b[2] = {char(v & 0xFF), char((v >> 8) & 0xFF)};
        out.write(b, 2);
    };
    out.write("RIFF", 4); w32(flakepp::u32(36 + data_size));
    out.write("WAVE", 4);
    out.write("fmt ", 4); w32(16); w16(1); w16(flakepp::u16(channels));
    w32(flakepp::u32(sample_rate));
    w32(flakepp::u32(sample_rate * channels * bps));
    w16(flakepp::u16(channels * bps)); w16(flakepp::u16(bits));
    out.write("data", 4); w32(flakepp::u32(data_size));
    for (flakepp::i32 s : samples) {
        const flakepp::u32 u = flakepp::u32(s);
        for (int i = 0; i < bps; ++i) {
            out.put(char((u >> (i * 8)) & 0xFF));
        }
    }
}

// Пропустить FLAC-маркер и все metadata-блоки, вернуть смещение аудио.
inline std::size_t find_audio_start(
    const std::vector<flakepp::u8>& flac) {
    std::size_t pos = 4;
    while (pos + 4 <= flac.size()) {
        const bool last = (flac[pos] & 0x80) != 0;
        const flakepp::u32 len = (flakepp::u32(flac[pos + 1]) << 16)
                               | (flakepp::u32(flac[pos + 2]) << 8)
                               |  flakepp::u32(flac[pos + 3]);
        pos += 4 + len;
        if (last) break;
    }
    return pos;
}

} // namespace test_util

#define CHECK(c) do { if (!(c)) test_util::fail(__FILE__, __LINE__, #c); } while (0)