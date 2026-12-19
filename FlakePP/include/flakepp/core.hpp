// Flake++ — core.hpp
// Базовые типы, битовый поток, CRC, MD5, определение CPU, пул потоков.
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <source_location>
#include <string>
#include <string_view>
#include <vector>

namespace flakepp {

// ---------- Версия ----------
inline constexpr int version_major = 0;
inline constexpr int version_minor = 1;
inline constexpr int version_patch = 0;
inline constexpr std::string_view version_string = "0.1.0";

// Build metadata: version + optional git hash + build date.
// Populated from CMake when available; falls back to just the
// version string otherwise. Used by --version and logs.
[[nodiscard]] std::string build_info();

// ---------- Ошибки ----------
// ErrorCode enables programmatic handling of failures.
enum class ErrorCode : int {
    None = 0,
    Io,
    Format,
    Cpu,
    InvalidArgument,
    Unsupported,
    Verification,
    Internal,
};

class FlakeError : public std::runtime_error {
public:
    explicit FlakeError(
            std::string msg,
            ErrorCode code = ErrorCode::Internal,
            std::source_location loc =
                std::source_location::current())
        : std::runtime_error(
            std::string(loc.file_name()) + ":" +
            std::to_string(loc.line()) + ": " + msg),
          code_(code), loc_(loc) {}
    [[nodiscard]] ErrorCode code() const noexcept { return code_; }
    [[nodiscard]] const std::source_location&
    location() const noexcept { return loc_; }
private:
    ErrorCode code_;
    std::source_location loc_;
};

class IoError : public FlakeError {
public:
    explicit IoError(std::string msg)
        : FlakeError(std::move(msg), ErrorCode::Io) {}
};

class FormatError : public FlakeError {
public:
    explicit FormatError(std::string msg)
        : FlakeError(std::move(msg), ErrorCode::Format) {}
};

class CpuError : public FlakeError {
public:
    explicit CpuError(std::string msg)
        : FlakeError(std::move(msg), ErrorCode::Cpu) {}
};

// ---------- Базовые псевдонимы ----------
using u8  = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i8  = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

// ---------- Константы формата FLAC ----------
namespace flac {
    inline constexpr int min_block_size       = 16;
    inline constexpr int max_block_size       = 65535;
    inline constexpr int max_lpc_order_16bit      = 12;
    // Extended order, used on 16-bit input at very high effort levels.
    // RFC 9639 permits up to 32; 16 is a safe practical cap that
    // avoids numerical instability in Levinson-Durbin.
    inline constexpr int max_lpc_order_16bit_high = 16;
    inline constexpr int max_lpc_order_24bit  = 8;
    inline constexpr int max_rice_param       = 14;
    // API-EXTENSION: format constant retained for external callers.
inline constexpr int max_residual_bits    = 32;
    inline constexpr std::array<u8, 4> stream_marker = { 'f', 'L', 'a', 'C' };

    // Wire-format invariants (RFC 9639 §9): the FLAC frame header
    // encodes block size as a 16-bit field (minus escape codes) and
    // Rice partition parameters as 4-bit values (minus the escape
    // 0xF). Referenced by the encoder, decoder, frame parser and
    // bitstream; a static_assert here catches any future drift at
    // compile time, not as a mysterious FormatError from a parser.
    static_assert(max_block_size == 65535,
                  "FLAC block size is a 16-bit field");
    static_assert(max_rice_param == 14,
                  "FLAC Rice parameter is 4-bit (0..14, 15=escape)");
    static_assert(min_block_size >= 16,
                  "FLAC minimum block size is 16 samples");

    // Fixed-width integer types are load-bearing for the wire format
    // and every packed struct.
    static_assert(sizeof(u8)  == 1 && sizeof(u16) == 2 &&
                  sizeof(u32) == 4 && sizeof(u64) == 8,
                  "Flake++ requires fixed-width integer types");
}

// ---------- Битовый поток ----------
class BitWriter {
public:
    explicit BitWriter(std::vector<u8>& out) noexcept : out_(out) {}

    // Запись беззнакового значения длиной bits (1..32).
    void write_bits(u32 value, int bits);

    // Запись знакового значения в дополнительном коде длиной bits (1..32).
    void write_signed(i32 value, int bits);

    // Унарное кодирование: value нулей, затем единица.
    void write_unary(u32 value);

    // Rice-кодирование беззнакового значения с параметром param.
    void write_rice_unsigned(u32 value, int param);

    // Rice-кодирование знакового значения (зигзаг + Rice).
    void write_rice_signed(i32 value, int param);

    // Batch version of write_rice_signed. Precomputes
    // zigzag codes in small blocks to break the compute/
    // write dependency chain, giving a modest speedup on
    // the Rice hot path.
    void write_rice_signed_batch(std::span<const i32> values,
                                  int param);

    // Дописать нули до границы байта.
    void align_to_byte();

    // Сбросить накопленный битовый буфер в out_ (обычно вызывается в конце).
    void flush();

    [[nodiscard]] std::size_t bit_position() const noexcept { return bit_pos_; }
    [[nodiscard]] std::size_t byte_position() const noexcept { return out_.size(); }

private:
    std::vector<u8>& out_;
    u64         bit_buf_ = 0;
    int         bit_cnt_ = 0;
    std::size_t bit_pos_ = 0;
};

class BitReader {
public:
    BitReader(const u8* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    explicit BitReader(std::span<const u8> data) noexcept
        : data_(data.data()), size_(data.size()) {}

    // Чтение беззнакового значения длиной bits (1..32).
    u32 read_bits(int bits);

    // Чтение знакового значения в дополнительном коде длиной bits (1..32).
    i32 read_signed(int bits);

    // Чтение унарного кода: считает нули до первой единицы.
    u32 read_unary();

    // Rice-декодирование беззнакового значения.
    u32 read_rice_unsigned(int param);

    // Rice-декодирование знакового значения.
    i32 read_rice_signed(int param);

    // Пропустить нули до границы байта.
    void align_to_byte();

    [[nodiscard]] bool eof() const noexcept { return bit_pos_ >= size_ * 8; }
    [[nodiscard]] std::size_t bit_position() const noexcept { return bit_pos_; }
    [[nodiscard]] std::size_t byte_position() const noexcept { return bit_pos_ / 8; }
    [[nodiscard]] const u8* data() const noexcept { return data_; }

private:
    // Подтянуть очередной байт в bit_buf_ (если есть).
    void refill();

    const u8*   data_;
    std::size_t size_;
    std::size_t byte_pos_ = 0;
    u64         bit_buf_  = 0;
    int         bit_cnt_  = 0;
    std::size_t bit_pos_  = 0;
};

// ---------- CRC ----------
// CRC-8 с полиномом x^8 + x^2 + x + 1 (используется в заголовках кадров FLAC).
u8 crc8(const u8* data, std::size_t size);

// CRC-16 с полиномом x^16 + x^15 + x^2 + 1 (используется в конце кадров FLAC).
u16 crc16(const u8* data, std::size_t size, u16 seed = 0);

// ---------- MD5 ----------
class Md5 {
public:
    Md5() noexcept { reset(); }

    void update(const u8* data, std::size_t size);
    void update(std::span<const u8> data) { update(data.data(), data.size()); }

    // Возвращает 16-байтовый дайджест и сбрасывает состояние.
    [[nodiscard]] std::array<u8, 16> finalize();

    // Сбрасывает состояние к начальному.
    void reset() noexcept;

    // Готовая hex-строка дайджеста (для логов и CLI).
    [[nodiscard]] static std::string to_hex(const std::array<u8, 16>& digest);

private:
    void process_block(const u8* block) noexcept;

    std::array<u32, 4> state_{};
    u64                bit_count_ = 0;
    std::array<u8, 64> buffer_{};
    std::size_t        buf_len_ = 0;
};

// ---------- Аудио-MD5 ----------
// Вычисляет MD5-дайджест аудиопотока в том виде, в котором он
// пишется в STREAMINFO (little-endian, ceil(bps/8) байт на сэмпл).
// Используется encoder'ом и recompressor'ом, чтобы избежать
// дублирования логики сериализации сэмплов.
[[nodiscard]] std::array<u8, 16> compute_audio_md5_digest(
    std::span<const i32> samples, int bits_per_sample);

// То же, но hex-строкой (для логов и сравнений).
[[nodiscard]] std::string compute_audio_md5(
    std::span<const i32> samples, int bits_per_sample);

// -----------------------------------------------------------------
// machine-readable list of what this build can do. CLI tools
// and external callers use it to validate flags before the
// expensive encode phase starts.
// -----------------------------------------------------------------
struct FormatSupport {
    const char* name;
    bool        encode;
    bool        decode;
    bool        experimental = false;
};

struct Capabilities {
    std::vector<FormatSupport> input_formats;
    std::vector<FormatSupport> output_formats;
    std::vector<const char*>   lossy_features;
    std::vector<const char*>   simd_levels;
    bool avx512_compiled = false;
    bool avx2_compiled   = false;
    bool sse41_compiled  = false;
    bool mimalloc        = false;
    // build-gated encoder features. Mirrors
    // FLAKEPP_ENABLE_EXTREME_BLOCKSIZE so CLI/tools can validate
    // a flag before the expensive encode phase starts.
    bool extreme_blocksize = false;
};

[[nodiscard]] Capabilities capabilities();

// ---------- Определение CPU ----------
struct CpuFeatures {
    bool sse2     = false;
    bool sse41    = false;
    bool avx      = false;
    bool avx2     = false;
    bool fma      = false;
    bool bmi1     = false;
    bool bmi2     = false;
    bool avx512f  = false;
    bool avx512bw = false;
    bool avx512vl = false;
    int  logical_cores = 1;
    int  physical_cores = 1;
    std::string vendor;
    std::string brand;
};

// Определяется один раз при первом вызове (thread-safe).
const CpuFeatures& cpu_features();

// Удобные предикаты.
[[nodiscard]] inline bool has_sse41()   noexcept { return cpu_features().sse41; }
[[nodiscard]] inline bool has_avx2()    noexcept { return cpu_features().avx2; }
[[nodiscard]] inline bool has_avx512()  noexcept {
    const auto& f = cpu_features();
    return f.avx512f && f.avx512bw && f.avx512vl;
}

// ---------- Пул потоков ----------
// Forward declaration for global_pool() below.
class ThreadPool;

// Глобальный пул потоков, используемый параллельными секциями
// encoder/decoder. Ленивый синглтон.

// --- Аллокатор -------------------------------------------------------------
// Инициализация глобального аллокатора (mimalloc-override и т.п.).
// Идемпотентно; no-op, если mimalloc не подключён на этапе сборки.
// Рекомендуется вызывать в самом начале main().
void init_allocator() noexcept;
const char* allocator_name() noexcept;   // "mimalloc" | "system"
int allocator_version() noexcept;        // major*100+minor*10+patch, 0 для system
//
// Порядок использования:
//   * flakepp::set_global_threads(N) — задать размер до первого
//     global_pool() (обычно из CLI до старта кодирования).
//   * flakepp::global_pool()       — получить ссылку (создаёт пул).
//   * flakepp::global_threads()    — узнать текущее число воркеров.
// Возвращает ссылку на глобальный пул, создавая его при первом
// обращении. Если set_global_threads() уже был вызван, пул будет
// создан с указанным числом воркеров.
ThreadPool& global_pool();

// Задаёт число воркеров. Может вызываться и после первого
// global_pool(): в этом случае старый пул уничтожается и будет
// пересоздан при следующем обращении. ВАЖНО: вызывающий код
// обязан гарантировать, что в этот момент ни один поток не
// удерживает ссылку на предыдущий пул (например, вызывать
// set_global_threads() из однопоточного CLI до старта
// кодирования).
void set_global_threads(unsigned n);
unsigned global_threads();

class ThreadPool {
public:
    // threads == 0 → hardware_concurrency() (минимум 1).
    explicit ThreadPool(unsigned threads = 0);
    ~ThreadPool();

    ThreadPool(const ThreadPool&)            = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;
    ThreadPool(ThreadPool&&) noexcept;
    ThreadPool& operator=(ThreadPool&&) noexcept;

    // Параллельный for: fn(i) для i в [0, n).
    // Исключения, брошенные в fn, пробрасываются наружу после завершения всех задач.
    //
    // max_workers bounds concurrency within the shared pool:
    //   0 - use every available worker (previous behaviour)
    //   N - submit at most N worker functions for this batch, so at
    //       most N pool threads participate (the pool itself is not
    //       resized). Safe to call concurrently with other
    //       parallel_for batches on the same pool.
    void parallel_for(std::size_t n, const std::function<void(std::size_t)>& fn,
                      unsigned max_workers = 0);

    [[nodiscard]] unsigned size() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// ---------- Утилиты ----------
//
// bit_width_signed is not called by the codec but is kept
// for API stability. round_up_pow2 is used by
// lpc::block_size_for_rate() (see candidate_search.cpp).
// Абсолютное значение без ветвления для горячих циклов энкодера.
// Заменяет повторяющийся паттерн (x < 0) ? -x : x по всему проекту.
[[nodiscard]] inline i64 abs_i64(i32 v) noexcept {
    const i64 x = static_cast<i64>(v);
    return (x < 0) ? -x : x;
}

[[nodiscard]] inline u64 abs_u64(i32 v) noexcept {
    return static_cast<u64>(abs_i64(v));
}

[[nodiscard]] inline u32 zigzag_encode(i32 v) noexcept {
    return (static_cast<u32>(v) << 1) ^ static_cast<u32>(v >> 31);
}

[[nodiscard]] inline i32 zigzag_decode(u32 v) noexcept {
    return static_cast<i32>((v >> 1) ^ (~(v & 1u) + 1u));
}

// Количество бит, необходимое для представления значения.
namespace detail {

// 256-entry byte table for bit_width(), computed at compile
// time. Combined with up to three range checks, it covers the
// full 32-bit range without a per-call loop.
inline constexpr std::array<u8, 256> make_bit_width_table() noexcept {
    std::array<u8, 256> t{};
    for (int i = 1; i < 256; ++i) {
        int n = 0;
        u32 v = static_cast<u32>(i);
        while (v) { v >>= 1; ++n; }
        t[static_cast<std::size_t>(i)] = static_cast<u8>(n);
    }
    return t;
}

inline constexpr auto kBitWidthTable = make_bit_width_table();

} // namespace detail

[[nodiscard]] inline int bit_width(u32 v) noexcept {
    if (v < 256) return detail::kBitWidthTable[v];
    if (v < 65536) return 8 + detail::kBitWidthTable[v >> 8];
    if (v < 16777216) return 16 + detail::kBitWidthTable[v >> 16];
    return 24 + detail::kBitWidthTable[v >> 24];
}

// Количество бит для знакового значения в дополнительном коде.
// Used by write_signed's assert and the Rice escape-width check.
[[nodiscard]] inline int bit_width_signed(i32 v) noexcept {
    if (v >= 0) return bit_width(static_cast<u32>(v)) + 1;
    return bit_width(static_cast<u32>(~v)) + 1;
}

// Shared trailing-zero count (OR of samples, then low zero bits).
[[nodiscard]] inline int shared_trailing_zero_bits(std::span<const i32> samples) noexcept {
if (samples.empty()) return 0;
i32 acc = 0;
for (i32 s : samples) acc |= s;
if (acc == 0) return 0;
int k = 0;
while (k < 31 && ((acc >> k) & 1) == 0) ++k;
return k;
}
// True iff every sample equals the first (true for an empty span).
// Used by the encoder's subframe dispatch, the channel-bits estimator, and
// the partitioner; replaces three independent copies.
[[nodiscard]] inline bool is_constant(std::span<const i32> samples) noexcept {
    if (samples.empty()) return true;
    const i32 first = samples[0];
    for (i32 s : samples) {
        if (s != first) return false;
    }
    return true;
}

// True iff every sample equals zero.
[[nodiscard]] inline bool is_silent(std::span<const i32> samples) noexcept {
    for (i32 s : samples) {
        if (s != 0) return false;
    }
    return true;
}

// -----------------------------------------------------------------
// Integer bit helpers (adapted from ALA, aikiriao/ALA, GPLv3+).
//
// bit_width(v) = floor(log2(v)) + 1 for v > 0; the helpers below
// derive floor/ceil and a power-of-two round-up without a branchy
// loop, which is what the encoder's partition arithmetic needs.
// -----------------------------------------------------------------

// floor(log2(v)) for v > 0. Undefined for v == 0, which never
// occurs in Flake++ (partition counts start at 1).
// API-EXTENSION: deterministic integer helper retained for API stability
[[nodiscard]] inline int log2_floor(u32 v) noexcept {
    return bit_width(v) - 1;
}

// ceil(log2(v)) for v > 0; 0 for v <= 1. Used to turn a partition
// count (always a power of two here) into its partition-order field.
// API-EXTENSION: deterministic integer helper for external callers.
[[nodiscard]] inline int log2_ceil(u32 v) noexcept {
    return (v <= 1) ? 0 : bit_width(v - 1);
}

// Smallest power of two >= v. Pure shift/or, a couple of
// instructions on every target. 1 for v <= 1.
[[nodiscard]] inline u64 round_up_pow2(u64 v) noexcept {
    if (v <= 1) return 1;
    --v;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    v |= v >> 32;
    return v + 1;
}

} // namespace flakepp