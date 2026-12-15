// Flake++ — bench_main.cpp
// Микробенчмарки: LPC, партиционирование, SIMD-примитивы, кодирование.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Сборка:
//   cmake -S . -B build -DFLAKEPP_BUILD_BENCHMARKS=ON
//   cmake --build build -j
//   ./build/flakepp_bench
//
// Опции:
//   --filter <regex>   запускать только бенчмарки, чьё имя совпадает
//   --list             вывести список бенчмарков и выйти
//   --samples N        число сэмплов в синтетическом сигнале (по умолчанию 1<<20)
//   --repeat  N        число повторов каждого бенчмарка (по умолчанию 5)
//   --csv              выводить результаты в CSV
//   --simd <level>     зафиксировать уровень SIMD (scalar|sse41|avx2|avx512)

#include "flakepp/core.hpp"
#include "flakepp/encode.hpp"
#include "flakepp/lpc.hpp"
#include "flakepp/partition.hpp"
#include "flakepp/simd.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <random>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

#ifdef __unix__
#  include <sys/resource.h>
#endif

namespace {

using Clock = std::chrono::steady_clock;
using flakepp::i32;
using flakepp::u64;

// ===========================================================================
// Форматирование
// ===========================================================================

[[maybe_unused]] std::string format_number(double v) {
    char buf[64];
    if (v >= 1e9)      std::snprintf(buf, sizeof(buf), "%.2fG", v / 1e9);
    else if (v >= 1e6) std::snprintf(buf, sizeof(buf), "%.2fM", v / 1e6);
    else if (v >= 1e3) std::snprintf(buf, sizeof(buf), "%.2fk", v / 1e3);
    else               std::snprintf(buf, sizeof(buf), "%.2f", v);
    return buf;
}

std::string format_time(double seconds) {
    char buf[64];
    if (seconds < 1e-6)     std::snprintf(buf, sizeof(buf), "%.0f ns", seconds * 1e9);
    else if (seconds < 1e-3) std::snprintf(buf, sizeof(buf), "%.2f us", seconds * 1e6);
    else if (seconds < 1.0)  std::snprintf(buf, sizeof(buf), "%.2f ms", seconds * 1e3);
    else                     std::snprintf(buf, sizeof(buf), "%.3f s",  seconds);
    return buf;
}

// ===========================================================================
// Харнесс
// ===========================================================================

class BenchRegistry {
public:
    using Fn = std::function<void()>;

    void add(std::string name, Fn fn) {
        entries_.push_back({ std::move(name), std::move(fn) });
    }

    void list() const {
        for (const auto& e : entries_) std::printf("%s\n", e.name.c_str());
    }

    // Запускает бенчмарки, чьи имена подходят под filter (пустой = все).
    // Каждый бенчмарк выполняется repeat раз, берётся минимум.
    void run(const std::regex* filter, int repeat, bool csv) const {
        if (!csv) {
            std::printf("\n%-48s %12s %14s\n",
                        "benchmark", "best", "throughput");
            std::printf("%s\n", std::string(78, '-').c_str());
        }

        for (const auto& e : entries_) {
            if (filter && !std::regex_search(e.name, *filter)) continue;

            double best = std::numeric_limits<double>::infinity();

            for (int r = 0; r < repeat; ++r) {
                const auto t0 = Clock::now();
                e.fn();
                const auto t1 = Clock::now();
                const double dt =
                    std::chrono::duration<double>(t1 - t0).count();
                if (dt < best) best = dt;
            }

            if (csv) {
                std::printf("%s,%.9f\n", e.name.c_str(), best);
            } else {
                std::printf("%-48s %12s\n",
                            e.name.c_str(),
                            format_time(best).c_str());
            }
        }
        if (!csv) std::printf("\n");
    }

private:
    struct Entry {
        std::string name;
        Fn fn;
    };
    std::vector<Entry> entries_;
};

// Хелпер: измерить время одного прогона и вернуть секунды.
template <typename Fn>
double time_once(Fn&& fn) {
    const auto t0 = Clock::now();
    fn();
    const auto t1 = Clock::now();
    return std::chrono::duration<double>(t1 - t0).count();
}

// Защита от оптимизации: "использовать" значение.
template <typename T>
inline void do_not_optimize(const T& v) {
#if defined(__GNUC__) || defined(__clang__)
    asm volatile("" : : "r,m"(v) : "memory");
#else
    volatile const T* p = &v;
    (void)p;
#endif
}

// ===========================================================================
// Синтетический сигнал
// ===========================================================================

// Генерирует смесь синусоид + шум. Это ближе к реальной музыке, чем чистый
// шум: LPC на синусах показывает лучший результат, чем на белом шуме.
std::vector<i32> make_signal(std::size_t n, int bits, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> noise(-1.0, 1.0);

    const double peak = static_cast<double>((1 << (bits - 1)) - 1);
    const double pi = 3.14159265358979323846;

    std::vector<i32> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i);
        double v = 0.5 * std::sin(2.0 * pi * 440.0  * t / 44100.0)
                 + 0.3 * std::sin(2.0 * pi * 1320.0 * t / 44100.0)
                 + 0.15 * std::sin(2.0 * pi * 3520.0 * t / 44100.0)
                 + 0.05 * noise(rng);
        v = std::clamp(v, -1.0, 1.0);
        out[i] = static_cast<i32>(v * peak);
    }
    return out;
}

// ===========================================================================
// Бенчмарки LPC
// ===========================================================================

void bench_autocorrelation(const std::vector<i32>& samples,
                           flakepp::lpc::SearchConfig cfg) {
    std::vector<double> autoc(static_cast<std::size_t>(cfg.max_order) + 1, 0.0);
    flakepp::lpc::autocorrelation(samples, autoc, cfg.max_order);
    do_not_optimize(autoc[0]);
}

void bench_levinson_durbin(const std::vector<i32>& samples,
                           flakepp::lpc::SearchConfig cfg) {
    std::vector<double> autoc(static_cast<std::size_t>(cfg.max_order) + 1, 0.0);
    flakepp::lpc::autocorrelation(samples, autoc, cfg.max_order);

    std::vector<double> coeffs(static_cast<std::size_t>(cfg.max_order), 0.0);
    const double err = flakepp::lpc::levinson_durbin(autoc, coeffs, cfg.max_order);
    do_not_optimize(err);
}

void bench_find_best_lpc(const std::vector<i32>& samples,
                         flakepp::lpc::SearchConfig cfg) {
    const auto res = flakepp::lpc::find_best_lpc(samples, cfg);
    do_not_optimize(res.order);
}

void bench_compute_residual(const std::vector<i32>& samples,
                            const flakepp::lpc::LpcResult& lpc) {
    std::vector<i32> residual(samples.size(), 0);
    flakepp::simd::compute_residual(samples, lpc.coeffs, lpc.shift, residual);
    do_not_optimize(residual[samples.size() / 2]);
}

// ===========================================================================
// Бенчмарки партиционирования
// ===========================================================================

void bench_partition_dp(const std::vector<i32>& samples,
                        const flakepp::partition::PartitionConfig& pcfg,
                        const flakepp::lpc::SearchConfig& lcfg) {
    const auto res = flakepp::partition::partition_dp(samples, pcfg, lcfg);
    do_not_optimize(res.blocks.size());
}

void bench_partition_greedy(const std::vector<i32>& samples,
                            const flakepp::partition::PartitionConfig& pcfg,
                            const flakepp::lpc::SearchConfig& lcfg) {
    const auto res = flakepp::partition::partition_greedy(samples, pcfg, lcfg);
    do_not_optimize(res.blocks.size());
}

// ===========================================================================
// Бенчмарки SIMD
// ===========================================================================

void bench_simd_levels(const std::vector<i32>& samples,
                       const flakepp::lpc::LpcResult& lpc,
                       std::vector<i32>& residual) {
    using flakepp::simd::Level;

    const Level saved = flakepp::simd::current_level();

    const Level levels[] = {
        Level::Scalar,
#ifdef FLAKEPP_HAVE_sse41
        Level::Sse41,
#endif
#ifdef FLAKEPP_HAVE_avx2
        Level::Avx2,
#endif
#ifdef FLAKEPP_HAVE_avx512
        Level::Avx512,
#endif
#ifdef FLAKEPP_HAVE_neon
        Level::Neon,
#endif
    };

    for (Level lvl : levels) {
        flakepp::simd::set_level(lvl);
        flakepp::simd::compute_residual(samples, lpc.coeffs, lpc.shift, residual);
        do_not_optimize(residual[samples.size() / 2]);
    }

    flakepp::simd::set_level(saved);
}

// ===========================================================================
// Бенчмарк сквозного кодирования
// ===========================================================================

struct RssSnapshot {
    long peak_kb = 0;  // peak RSS in KiB; 0 = unavailable
};

RssSnapshot get_peak_rss() {
#ifdef __unix__
    struct rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
#if defined(__APPLE__)
        return { ru.ru_maxrss / 1024 };
#else
        return { ru.ru_maxrss };
#endif
    }
#endif
    return {};
}

void bench_encode_buffer(const flakepp::encode::AudioBuffer& buf,
                         const flakepp::encode::EncoderConfig& cfg) {
    const auto out = flakepp::encode::encode_buffer(buf, cfg);
    do_not_optimize(out.size());
}

// Encode the full buffer once and report the peak RSS observed
// by the process. RSS is monotonic within a process, so the
// value reflects the aggregate high-water mark — useful for
// spotting regressions in peak memory during encode.
void bench_encode_rss(const flakepp::encode::AudioBuffer& buf,
                       const flakepp::encode::EncoderConfig& cfg) {
    const auto out = flakepp::encode::encode_buffer(buf, cfg);
    const auto snap = get_peak_rss();
    if (snap.peak_kb > 0) {
        std::fprintf(stderr, "  [rss] peak: %ld KiB\n",
                     snap.peak_kb);
    }
    do_not_optimize(out.size());
}

// Параллельная стресс-нагрузка на аллокатор: множество мелких
// аллокаций/освобождений в пуле потоков. Хорошо демонстрирует
// разницу system allocator vs mimalloc.
void bench_alloc_stress(std::size_t n_iter,
                        std::size_t max_bytes,
                        int n_threads) {
    flakepp::ThreadPool pool(static_cast<unsigned>(n_threads));
    std::atomic<flakepp::u64> checksum{0};

    pool.parallel_for(static_cast<std::size_t>(n_threads),
                      [&](std::size_t thread_id) {
        std::mt19937_64 rng(0xA110C000u + thread_id);
        flakepp::u64 sum = 0;
        for (std::size_t i = 0; i < n_iter; ++i) {
            const std::size_t sz = static_cast<std::size_t>(
                rng() % max_bytes) + 1;
            std::vector<flakepp::u8> buf(sz);
            buf[0] = static_cast<flakepp::u8>(rng());
            sum += buf[0];
        }
        checksum.fetch_add(sum, std::memory_order_relaxed);
    });

    do_not_optimize(checksum.load());
}

// ===========================================================================
// main
// ===========================================================================

struct CliArgs {
    std::string filter;
    bool list    = false;
    bool csv     = false;
    std::size_t samples = 1u << 20; // 1M сэмплов ≈ 23 секунды при 44.1 кГц
    int repeat   = 5;
    int bits     = 16;
    std::string simd_level;
};

CliArgs parse(int argc, char** argv) {
    CliArgs a;
    for (int i = 1; i < argc; ++i) {
        const std::string_view s = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "bench: missing value for %s\n", argv[i]);
                std::exit(1);
            }
            return argv[++i];
        };

        if (s == "--filter")      a.filter  = next();
        else if (s == "--list")   a.list    = true;
        else if (s == "--csv")    a.csv     = true;
        else if (s == "--samples") a.samples = std::stoul(next());
        else if (s == "--repeat")  a.repeat  = std::stoi(next());
        else if (s == "--bits")    a.bits    = std::stoi(next());
        else if (s == "--simd")    a.simd_level = next();
        else if (s == "-h" || s == "--help") {
            std::printf(
                "Usage: flakepp_bench [options]\n"
                "  --filter <regex>   filter benchmarks by name\n"
                "  --list             list all benchmarks and exit\n"
                "  --samples N        signal length in samples (default 1<<20)\n"
                "  --bits N           bits per sample (default 16)\n"
                "  --repeat N         repeats per benchmark (default 5)\n"
                "  --simd <level>     force SIMD level "
                "(scalar|sse41|avx2|avx512)\n"
                "  --csv              output as CSV\n"
            );
            std::exit(0);
        } else {
            std::fprintf(stderr, "bench: unknown option: %s\n", argv[i]);
            std::exit(1);
        }
    }
    return a;
}

void apply_simd_override(const std::string& level) {
    using flakepp::simd::Level;
    if (level.empty()) return;
    if (level == "scalar")      flakepp::simd::set_level(Level::Scalar);
    else if (level == "sse41")  flakepp::simd::set_level(Level::Sse41);
    else if (level == "avx2")   flakepp::simd::set_level(Level::Avx2);
    else if (level == "avx512") flakepp::simd::set_level(Level::Avx512);
    else if (level == "neon")   flakepp::simd::set_level(Level::Neon);
    else {
        std::fprintf(stderr, "bench: unknown SIMD level: %s\n", level.c_str());
        std::exit(1);
    }
}

} // namespace

int main(int argc, char** argv) {
    flakepp::init_allocator();
    const CliArgs args = parse(argc, argv);
    apply_simd_override(args.simd_level);

    const auto& cpu = flakepp::cpu_features();

    if (!args.csv) {
        std::printf("Flake++ benchmark suite\n");
        std::printf("  CPU:     %s\n",
                    cpu.brand.empty() ? "(unknown)" : cpu.brand.c_str());
        std::printf("  cores:   %d logical\n", cpu.logical_cores);
        const auto lvl = flakepp::simd::current_level();
        std::printf("  SIMD:    %s%s\n",
                    flakepp::simd::level_name(lvl),
                    args.simd_level.empty() ? " (auto)" : " (forced)");
        std::printf("  samples: %zu, bits: %d, repeat: %d\n",
                    args.samples, args.bits, args.repeat);
    }

    // -----------------------------------------------------------------
    // Подготовка данных
    // -----------------------------------------------------------------

    const std::vector<i32> signal = make_signal(args.samples, args.bits, 0xC0FFEEu);

    flakepp::lpc::SearchConfig lcfg;
    lcfg.max_order       = 12;
    lcfg.max_candidates  = 8;
    lcfg.precision_bits  = 15;

    flakepp::partition::PartitionConfig pcfg;
    pcfg.min_block_size  = 16;
    pcfg.max_block_size  = 65535;
    pcfg.default_block_size = 4096;
    pcfg.use_dp          = true;
    pcfg.effort          = 8;

    // LPC-результат на первом блоке — нужен для бенчмарков residual/SIMD.
    const std::size_t block_n = std::min<std::size_t>(4096, signal.size());
    std::vector<i32> block(signal.begin(),
                           signal.begin() + static_cast<std::ptrdiff_t>(block_n));
    const auto lpc = flakepp::lpc::find_best_lpc(block, lcfg);

    std::vector<i32> residual(block_n, 0);
    flakepp::simd::compute_residual(block, lpc.coeffs, lpc.shift, residual);

    // AudioBuffer для сквозного кодирования.
    flakepp::encode::AudioBuffer audio;
    audio.channels        = 1;
    audio.bits_per_sample = args.bits;
    audio.sample_rate     = 44100;
    audio.total_frames    = signal.size();
    audio.samples         = signal;

    flakepp::encode::EncoderConfig ecfg;
    ecfg.compression_level       = 8;
    ecfg.block_size              = 4096;
    ecfg.lpc.max_candidates      = 8;
    ecfg.lpc.precision_bits      = 15;
    ecfg.partition.effort        = 8;
    ecfg.partition.use_dp        = true;
    ecfg.partition.max_candidates = 8;

    // -----------------------------------------------------------------
    // Регистрация
    // -----------------------------------------------------------------

    BenchRegistry reg;

    reg.add("lpc/autocorrelation/order12",
            [&] { bench_autocorrelation(block, lcfg); });

    reg.add("lpc/levinson_durbin/order12",
            [&] { bench_levinson_durbin(block, lcfg); });

    reg.add("lpc/find_best_lpc/order12",
            [&] { bench_find_best_lpc(block, lcfg); });

    reg.add("lpc/compute_residual/simd",
            [&] { bench_compute_residual(block, lpc); });

    reg.add("partition/dp/effort8",
            [&] { bench_partition_dp(signal, pcfg, lcfg); });

    reg.add("partition/greedy/effort8",
            [&] { bench_partition_greedy(signal, pcfg, lcfg); });

    reg.add("simd/all_levels",
            [&] { bench_simd_levels(block, lpc, residual); });

    reg.add("encode/buffer/effort8",
            [&] { bench_encode_buffer(audio, ecfg); });

    reg.add("encode/buffer/rss",
            [&] { bench_encode_rss(audio, ecfg); });

    reg.add("allocator/parallel",
            [&] { bench_alloc_stress(100000, 512, 8); });

    // -----------------------------------------------------------------
    // Запуск
    // -----------------------------------------------------------------

    if (args.list) {
        reg.list();
        return 0;
    }

    std::optional<std::regex> filter;
    if (!args.filter.empty()) {
        try {
            filter.emplace(args.filter);
        } catch (const std::regex_error& e) {
            std::fprintf(stderr, "bench: invalid filter regex: %s\n", e.what());
            return 1;
        }
    }

    reg.run(filter ? &*filter : nullptr, args.repeat, args.csv);

    return 0;
}