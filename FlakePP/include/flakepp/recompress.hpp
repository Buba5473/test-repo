// Flake++ — recompress.hpp
// Перекомпрессия существующих FLAC-файлов.
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "core.hpp"
#include "lpc.hpp"
#include "partition.hpp"
#include <filesystem>
#include <vector>

namespace flakepp::recompress {

// ---------- Параметры ----------
struct RecompressConfig {
    int effort = 10;           // 0..12 (аналог -E)
    int max_candidates = 4;
    bool patience = false;
    bool exhaustive = false;
    bool reuse_frames = true;  // переиспользовать существующие кадры
    bool keep_metadata = true; // сохранять теги, обложки и т.д.
    int threads = 0;
    int block_size = 4096;     // samples per frame; clamped to 16..65535
    bool verify = false;
};

// ---------- Статистика ----------
struct RecompressStats {
    u64 input_bytes = 0;
    u64 output_bytes = 0;
    u64 frames_reused = 0;
    u64 frames_reencoded = 0;
    double elapsed_seconds = 0.0;
    std::string md5_before;
    std::string md5_after;
};

// ---------- Разобранный FLAC ----------
struct ParsedFlac {
    // Метаданные в исходном виде (для сохранения)
    std::vector<u8> metadata_blocks;
    // Аудиокадры (сырые байты, если reuse_frames)
    std::vector<std::vector<u8>> frames;
    int channels = 2;
    int bits_per_sample = 16;
    int sample_rate = 44100;
    u64 total_samples = 0;
    int block_count = 0;  // number of metadata blocks
    std::string md5;
};

// ---------- Парсинг ----------
ParsedFlac parse_flac(const std::filesystem::path& path);

// Быстрое определение total_samples без полного парсинга кадров.
// Для native FLAC читает STREAMINFO; для Ogg-FLAC суммирует granule
// последних страниц каждой цепочки. Аналог
// FLAC__stream_decoder_find_total_samples() из libFLAC 1.5.0.
u64 find_total_samples(const std::filesystem::path& path);


// ---------- Перекомпрессия ----------
RecompressStats recompress_file(const std::filesystem::path& input,
                                const std::filesystem::path& output,
                                const RecompressConfig& cfg);

// Перекомпрессия «на месте» (in-place) с сохранением метаданных.
RecompressStats recompress_in_place(const std::filesystem::path& path,
                                    const RecompressConfig& cfg);

// ---------- Переиспользование кадров ----------
// Пытается переиспользовать кадр, если он не хуже нового.
bool try_reuse_frame(const std::vector<u8>& existing,
                     u64 new_bits,
                     std::vector<u8>& out);

} // namespace flakepp::recompress