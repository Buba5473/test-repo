// ============================================================================
//  Golden round-trip tests: optimize → verify.
//  ---------------------------------------------------------------------------
//  Требует каталог `testdata/` с эталонными MP3. Для каждого файла:
//    1. Оптимизируем с verify_round_trip = true.
//    2. Убеждаемся, что pipeline не вернул VerificationFailed.
//
//  Пропускается, если каталог отсутствует.
//
//  License: MIT
// ============================================================================

#include "core/optimizer.hpp"
#include "core/file_io.hpp"

#include <gtest/gtest.h>

#include <filesystem>

namespace fs = std::filesystem;
using namespace mp3packer;       // ByteView
using namespace mp3packer::core; // Mp3Optimizer, OptimizerConfig, etc.

TEST(Golden, RoundTripOnCorpus) {
    const fs::path dir{"testdata"};
    if (!fs::exists(dir) || !fs::is_directory(dir)) {
        GTEST_SKIP() << "testdata/ not present";
    }

    std::size_t checked = 0;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (entry.path().extension() != ".mp3") continue;

        auto read = file_io::read_file_bytes(entry.path());
        if (!read.ok) {
            // Пропускаем битые/нечитаемые файлы — это не вина optimizer-а.
            continue;
        }

        OptimizerConfig cfg;
        cfg.verify_round_trip = true;
        cfg.huffman.brute_force = true;

        Mp3Optimizer opt{cfg};
        auto result = opt.optimize(ByteView{read.data});
        if (!result.has_value()
            && result.error() == OptimizeError::VerificationFailed)
        {
            ADD_FAILURE() << "verification failed for "
                          << entry.path().string();
        }
        ++checked;
    }
    if (checked == 0) {
        GTEST_SKIP() << "testdata/ contains no readable .mp3 files";
    }
    SUCCEED() << "verified " << checked << " file(s)";
}