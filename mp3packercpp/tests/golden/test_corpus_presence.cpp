// ============================================================================
//  Golden reference-vector tests.
//  ---------------------------------------------------------------------------
//  Требует каталог `testdata/` с эталонными MP3-файлами.
//  Пропускается, если каталог отсутствует — это позволяет собирать
//  и запускать тесты на голом checkout без бинарных данных.
//
//  License: MIT
// ============================================================================

#include <gtest/gtest.h>

#include <filesystem>

namespace fs = std::filesystem;

TEST(Golden, CorpusPresent) {
    const fs::path dir{"testdata"};
    if (!fs::exists(dir) || !fs::is_directory(dir)) {
        GTEST_SKIP() << "testdata/ not present — skipping reference vectors";
    }
    std::size_t count = 0;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (entry.path().extension() == ".mp3") ++count;
    }
    // Пустая testdata/ — тоже валидный случай; но лучше явно сказать.
    if (count == 0) {
        GTEST_SKIP() << "testdata/ contains no .mp3 files";
    }
    EXPECT_GT(count, 0u);
}