// ============================================================================
//  mp3packercpp — Huffman coding / decoding / recompression implementation
//  ---------------------------------------------------------------------------
//  This translation unit implements:
//
//    1. Region-level decode/encode (big_values + count1).
//    2. Cost estimation for a candidate table.
//    3. SIMD-accelerated cost estimation (AVX2 / AVX-512) with runtime
//       dispatch and scalar fallback.
//    4. The HuffmanRecompressor class (brute force + pruning).
//    5. Frame-level recompression driver.
//
//  Design notes
//  ------------
//  * compute_region_cost_scalar() rejects pairs.size() > kMaxBigValues
//    identically to the SIMD dispatch shim in simd/huffman_dispatch.hpp,
//    so scalar and SIMD paths agree on API contract.
//
//  * decode_count1_batched / encode_big_values_batched use safe
//    thresholds to avoid UB (`used + 11 <= 32`, `accum_bits + width > 32`)
//    in the bit-level loops.
//
//  * recompress_frame_huffman() limits BitReader to the bytes actually
//    written by BitWriter, avoiding uninitialized-memory reads during
//    round-trip verification.
//
//  License: MIT
// ============================================================================

#include "core/huffman.hpp"
#include "core/types.hpp"
#include "simd/dispatch.hpp"
#include "simd/huffman_dispatch.hpp"

#include <array>
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <limits>
#include <mutex>
#include <span>
#include <vector>

namespace mp3packer::core {

// ============================================================================
//  Constants
// ============================================================================

// The cost-kernel sentinel is core::kImpossibleCost (core/huffman.hpp).

// ============================================================================
//  Region-level decoding
// ============================================================================

std::expected<std::vector<QuantPair>, HuffmanError>
decode_big_values(BitReader&   reader,
                  std::uint8_t table_index,
                  std::size_t  num_pairs) noexcept
{
    if (table_index >= kCount1TableA) {  // count1 tables (32/33) use a different codec
        return std::unexpected(HuffmanError::InvalidTableIndex);
    }
    if (num_pairs > kMaxBigValues) {
        return std::unexpected(HuffmanError::ValueOutOfRange);
    }

    // Pre-size and delegate to the ISA-specific batched decoder.
    // Small regions (<32 pairs) transparently fall back to the
    // scalar multi-symbol path inside the dispatcher.
    std::vector<QuantPair> out;
    try {
        out.resize(num_pairs);
    } catch (...) {
        return std::unexpected(HuffmanError::OutputBufferTooSmall);
    }
    auto rc = simd::dispatch::huffman_decode_big_values(
        reader, table_index, num_pairs,
        std::span<QuantPair>{out.data(), out.size()});
    if (!rc.has_value()) {
        return std::unexpected(rc.error());
    }
    return out;
}

// ---------------------------------------------------------------------------
//  count1 decoding
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
//  count1 sign decoding — ONE reader-based implementation
// ---------------------------------------------------------------------------
//  decode_count1() and the two BitReader fallbacks inside
//  decode_count1_batched() carried three identical sign lambdas.
//  The 32-bit-window path in the batched fast loop stays separate: it
//  reads from a peeked window, not from the reader.
// ---------------------------------------------------------------------------
namespace {

[[nodiscard]] constexpr std::int8_t
count1_sign(std::uint32_t bit) noexcept
{
    return bit ? static_cast<std::int8_t>(-1) : static_cast<std::int8_t>(1);
}

[[nodiscard]] inline bool
read_count1_sign(BitReader& reader, std::int8_t& slot, bool nonzero) noexcept
{
    if (!nonzero) { slot = 0; return true; }
    const std::uint32_t s = reader.read_bit();
    if (!reader.ok()) return false;
    slot = count1_sign(s);
    return true;
}

[[nodiscard]] inline bool
read_count1_quad_signs(BitReader& reader, Count1Quad& q,
                       std::uint32_t mag) noexcept
{
    return read_count1_sign(reader, q.v, (mag >> 3) & 1u)
        && read_count1_sign(reader, q.w, (mag >> 2) & 1u)
        && read_count1_sign(reader, q.x, (mag >> 1) & 1u)
        && read_count1_sign(reader, q.y, (mag >> 0) & 1u);
}

} // namespace

std::expected<std::vector<Count1Quad>, HuffmanError>
decode_count1(BitReader&  reader,
              bool        use_table_b,
              std::size_t max_quads) noexcept
{
    if (max_quads > kMaxCount1Quads) {
        return std::unexpected(HuffmanError::Count1Overflow);
    }

    const HuffmanTable& table = get_huffman_table(
        use_table_b ? kCount1TableB : kCount1TableA);

    std::vector<Count1Quad> out;
    try {
        out.resize(max_quads);
    } catch (...) {
        return std::unexpected(HuffmanError::OutputBufferTooSmall);
    }

    for (std::size_t i = 0; i < max_quads; ++i) {
        if (table.decode.empty()) {
            return std::unexpected(HuffmanError::InvalidTableIndex);
        }

        const std::uint32_t peeked = reader.peek(kFastLookupBits);
        const HuffmanEntry& e      = table.decode[peeked];

        if (e.length == 0 || e.length == 0xFF) {
            return std::unexpected(HuffmanError::InvalidCode);
        }
        reader.skip(e.length);

        const std::uint32_t mag = static_cast<std::uint32_t>(e.x) & 0xFu;

        Count1Quad q{};
        if (!read_count1_quad_signs(reader, q, mag)) {
            return std::unexpected(reader.error());
        }

        out[i] = q;
    }
    return out;
}

// ============================================================================
//  Region-level encoding
// ============================================================================

std::expected<std::size_t, HuffmanError>
encode_big_values(BitWriter&                 writer,
                  std::uint8_t               table_index,
                  std::span<const QuantPair> pairs) noexcept
{
    if (table_index >= kCount1TableA) {  // Mirror decode_big_values: reject count1 tables 32/33.
        return std::unexpected(HuffmanError::InvalidTableIndex);
    }

    // Delegate to the ISA-specific batched encoder. The dispatch
    // layer picks AVX-512 / AVX2 / SSE4.1 / scalar and returns the
    // same bit-for-bit output as the scalar loop.
    return simd::dispatch::huffman_encode_big_values(
        writer, table_index, pairs);
}

std::expected<std::size_t, HuffmanError>
encode_count1(BitWriter&                  writer,
              bool                        use_table_b,
              std::span<const Count1Quad> quads) noexcept
{
    const HuffmanTable& table = get_huffman_table(
        use_table_b ? kCount1TableB : kCount1TableA);
    const std::size_t start = writer.bit_position();

    for (const Count1Quad& q : quads) {
        const std::uint32_t mag = q.magnitude();

        const HuffmanEncodeEntry& e = table.encode[mag];
        if (e.length == 0) {
            return std::unexpected(HuffmanError::InvalidCode);
        }

        writer.write(e.code, e.length);

        if (q.v != 0) writer.write_bit(q.v < 0 ? 1u : 0u);
        if (q.w != 0) writer.write_bit(q.w < 0 ? 1u : 0u);
        if (q.x != 0) writer.write_bit(q.x < 0 ? 1u : 0u);
        if (q.y != 0) writer.write_bit(q.y < 0 ? 1u : 0u);

        if (!writer.ok()) {
            return std::unexpected(writer.error());
        }
    }
    return writer.bit_position() - start;
}

// ============================================================================
//  Batched (multi-symbol) decode
// ============================================================================

[[nodiscard]] std::expected<std::size_t, HuffmanError>
decode_big_values_batched(BitReader& reader,
                          std::uint8_t table_index,
                          std::size_t  num_pairs,
                          std::span<QuantPair> out) noexcept
{
    if (table_index >= kCount1TableA) {
        return std::unexpected(HuffmanError::InvalidTableIndex);
    }
    if (out.size() < num_pairs) {
        return std::unexpected(HuffmanError::OutputBufferTooSmall);
    }
    if (num_pairs != 0 && out.data() == nullptr) {
        return std::unexpected(HuffmanError::OutputBufferTooSmall);
    }
    const HuffmanTable& table = get_huffman_table(table_index);
    if (table.decode.empty()) {
        return std::unexpected(HuffmanError::InvalidTableIndex);
    }

    std::size_t i = 0;
    while (i < num_pairs) {
        if (reader.bits_remaining() < 32) {
            // Tail: not enough bits for a batch — finish scalar.
            while (i < num_pairs) {
                auto rc = decode_pair(reader, table);
                if (!rc.has_value()) return std::unexpected(rc.error());
                out[i++] = *rc;
            }
            break;
        }
        const std::uint32_t bits = reader.peek(32);
        int used = 0;
        bool progressed = false;

        while (i < num_pairs && used + 11 <= 32) {
            const std::uint32_t code_idx =
                        (bits >> (32u - kFastLookupBits - static_cast<std::uint32_t>(used)))
                        & ((1u << kFastLookupBits) - 1u);
            #if defined(MP3PACKER_SELFTEST_TRACE) && MP3PACKER_SELFTEST_TRACE
                        if (code_idx >= table.decode.size()) {
                            std::fprintf(stderr,
                                "[huffman] c1-fast: peeked=%u >= decode.size=%zu "
                                "table_b=%d\n",
                                code_idx, table.decode.size(), static_cast<int>(table_index));
                            std::fflush(stderr);
                            return std::unexpected(HuffmanError::InvalidCode);
                        }
            #endif
                        const HuffmanEntry& e = table.decode[code_idx];
                        if (e.length == 0 || e.length == 0xFF) break;

            int width = e.length;
            if (table.linbits > 0 && static_cast<std::uint8_t>(e.x) == table.max_x)
                width += table.linbits;
            if (table.linbits > 0 && static_cast<std::uint8_t>(e.y) == table.max_y)
                width += table.linbits;
            if (e.x != 0) width += 1;
            if (e.y != 0) width += 1;
            if (used + width > 32) break;

            std::int32_t x = e.x;
            std::int32_t y = e.y;
            int cursor = used + e.length;

            if (table.linbits > 0
                && static_cast<std::uint8_t>(e.x) == table.max_x) {
                const std::uint32_t lin =
                    (bits >> (32u - static_cast<std::uint32_t>(cursor) - table.linbits))
                    & ((1u << table.linbits) - 1u);
                x += static_cast<std::int32_t>(lin);
                cursor += table.linbits;
            }
            if (x != 0) {
                const std::uint32_t sign = (bits >> (32u - static_cast<std::uint32_t>(cursor) - 1u)) & 1u;
                x = sign ? -x : x;
                cursor += 1;
            }
            if (table.linbits > 0
                && static_cast<std::uint8_t>(e.y) == table.max_y) {
                const std::uint32_t lin =
                    (bits >> (32u - static_cast<std::uint32_t>(cursor) - table.linbits))
                    & ((1u << table.linbits) - 1u);
                y += static_cast<std::int32_t>(lin);
                cursor += table.linbits;
            }
            if (y != 0) {
                const std::uint32_t sign = (bits >> (32u - static_cast<std::uint32_t>(cursor) - 1u)) & 1u;
                y = sign ? -y : y;
                cursor += 1;
            }

            out[i++] = QuantPair{
                static_cast<std::int16_t>(x),
                static_cast<std::int16_t>(y)};
            used = cursor;
            progressed = true;
        }

        if (progressed) {
            reader.skip(static_cast<std::uint32_t>(used));
            continue;
        }

        auto rc = decode_pair(reader, table);
        if (!rc.has_value()) {
            return std::unexpected(rc.error());
        }
        out[i++] = *rc;
    }

    return i;
}

// ---------------------------------------------------------------------------
//  Batched decode of the count1 region
// ---------------------------------------------------------------------------
//
//  A count1 quad occupies at most 6 (code) + 4 (sign) = 10 bits.
//  Threshold `used + 11 <= 32` guarantees `used + width <= 32` for
//  any quad, so shifts stay within [0, 31].
//
[[nodiscard]] std::expected<std::size_t, HuffmanError>
decode_count1_batched(BitReader& reader,
                      bool         use_table_b,
                      std::size_t  num_quads,
                      std::span<Count1Quad> out,
                      std::size_t  max_bits) noexcept
{
    if (out.size() < num_quads) {
        return std::unexpected(HuffmanError::OutputBufferTooSmall);
    }
    // A span can have the right size and a dead pointer (empty arena
    // vector, stale truncate). Writing through it would fault; reject.
    if (num_quads != 0 && out.data() == nullptr) {
        return std::unexpected(HuffmanError::OutputBufferTooSmall);
    }
    const HuffmanTable& table = get_huffman_table(
        use_table_b ? kCount1TableB : kCount1TableA);
    if (table.decode.empty()) {
        return std::unexpected(HuffmanError::InvalidTableIndex);
    }

    std::size_t i = 0;
    std::size_t consumed = 0;

    while (i < num_quads && consumed < max_bits) {
        // Tail protection: at EOF peek(32) returns zero-padded bits, which
        // would be decoded as spurious "all-zero" symbols. Fall back to
        // per-symbol decode when fewer than 32 bits remain.
        if (reader.bits_remaining() < 32) {
            while (i < num_quads && consumed < max_bits) {
                if (reader.bits_remaining() == 0) break;
                            const std::uint32_t peeked = reader.peek(kFastLookupBits);
                            if (peeked >= table.decode.size()) {
                                return std::unexpected(HuffmanError::InvalidCode);
                            }
                            const HuffmanEntry& e = table.decode[peeked];
                            if (e.length == 0 || e.length == 0xFF) {
                    return std::unexpected(HuffmanError::InvalidCode);
                }
                const std::uint32_t mag =
                    static_cast<std::uint32_t>(e.x) & 0xFu;
                const std::size_t signs =
                    static_cast<std::size_t>(std::popcount(mag));
                const std::size_t width = e.length + signs;
                if (consumed + width > max_bits) break;
                reader.skip(e.length);
                Count1Quad q{};
                if (!read_count1_quad_signs(reader, q, mag)) {
                    return std::unexpected(reader.error());
                }
                out[i++] = q;
                consumed += width;
            }
            break;
        }

        const std::uint32_t bits = reader.peek(32);
        if (!reader.ok()) {
            return std::unexpected(reader.error());
        }
        int used = 0;
        bool progressed = false;
        while (i < num_quads && used + 11 <= 32) {
            const std::uint32_t code_idx =
                (bits >> (32u - kFastLookupBits - static_cast<std::uint32_t>(used)))
                & ((1u << kFastLookupBits) - 1u);
            const HuffmanEntry& e = table.decode[code_idx];
            if (e.length == 0 || e.length == 0xFF) break;
            const std::uint32_t mag =
                static_cast<std::uint32_t>(e.x) & 0xFu;
            const int signs = std::popcount(mag);
            const int width = e.length + signs;
            if (used + width > 32) break;
            if (consumed + static_cast<std::size_t>(width) > max_bits) break;

            int cursor = used + e.length;
            Count1Quad q{};
            auto read_sign = [&](std::int8_t& slot, bool nz) {
                if (!nz) { slot = 0; return; }
                const std::uint32_t s = (bits >> (32u - static_cast<std::uint32_t>(cursor) - 1u)) & 1u;
                slot = count1_sign(s);
                cursor += 1;
            };
            read_sign(q.v, (mag >> 3) & 1u);
            read_sign(q.w, (mag >> 2) & 1u);
            read_sign(q.x, (mag >> 1) & 1u);
            read_sign(q.y, (mag >> 0) & 1u);

            out[i++] = q;
            consumed += static_cast<std::size_t>(width);
            used = cursor;
            progressed = true;
        }
        if (progressed) {
            reader.skip(static_cast<std::uint32_t>(used));
            continue;
        }
        // Fallback: single-symbol decode.
                const std::uint32_t peeked = reader.peek(kFastLookupBits);
                if (peeked >= table.decode.size()) {
                    return std::unexpected(HuffmanError::InvalidCode);
                }
                const HuffmanEntry& e = table.decode[peeked];
        if (e.length == 0 || e.length == 0xFF) {
            return std::unexpected(HuffmanError::InvalidCode);
        }
        const std::uint32_t mag = static_cast<std::uint32_t>(e.x) & 0xFu;
        const std::size_t width = e.length
            + static_cast<std::size_t>(std::popcount(mag));
        if (consumed + width > max_bits) break;
        reader.skip(e.length);
                Count1Quad q{};
                if (!read_count1_quad_signs(reader, q, mag)) {
                    return std::unexpected(reader.error());
                }
        out[i++] = q;
        consumed += width;
    }
    return i;
}


// ============================================================================
//  Batched (multi-symbol) encode
// ============================================================================
//
//  64-bit accumulator. Since writer.write() takes a 32-bit value, the
//  guard `accum_bits + width > 32` flushes before any overflow.
//
[[nodiscard]] std::expected<std::size_t, HuffmanError>
encode_big_values_batched(BitWriter& writer,
                          std::uint8_t table_index,
                          std::span<const QuantPair> pairs) noexcept
{
    if (table_index >= kCount1TableA) {
        return std::unexpected(HuffmanError::InvalidTableIndex);
    }
    const HuffmanTable& table = get_huffman_table(table_index);
    const std::size_t start = writer.bit_position();

    std::uint64_t accum = 0;
    int accum_bits = 0;
    auto flush = [&]() {
        if (accum_bits > 0) {
            // accum holds the bit sequence right-aligned (low bits
            // hold the most recently ORed code). BitWriter::write()
            // consumes the low `accum_bits` bits directly.
            writer.write(static_cast<std::uint32_t>(accum),
                         static_cast<std::uint32_t>(accum_bits));
            accum = 0;
            accum_bits = 0;
        }
    };

    for (const QuantPair& p : pairs) {
        const std::uint32_t ax = p.abs_x();
        const std::uint32_t ay = p.abs_y();
        // Linbits tables (16..31) encode values up to
        // max_x + (1<<linbits)-1 via an escape code. Honour the
        // true range so that any region that picked a linbits
        // table via cost estimation can be packed.
        const std::uint32_t ext_x = huffman_ext_max(table.linbits);
const std::uint32_t ext_y = ext_x;
        if (ax > static_cast<std::uint32_t>(table.max_x) + ext_x
            || ay > static_cast<std::uint32_t>(table.max_y) + ext_y)
        {
            return std::unexpected(HuffmanError::ValueOutOfRange);
        }
        // Escape triggers for values >= max_x (see bit_cost() and
        // encode_pair()), not only for == max_x.
        const std::size_t idx = huffman_flat_index(table, ax, ay);
        if (idx >= table.encode.size()) {
            return std::unexpected(HuffmanError::ValueOutOfRange);
        }
        const HuffmanEncodeEntry& e = table.encode[idx];
        if (e.length == 0) {
            return std::unexpected(HuffmanError::InvalidCode);
        }

        int width = e.length;
        if (table.linbits > 0 && ax >= table.max_x)
            width += table.linbits;
        if (table.linbits > 0 && ay >= table.max_y)
            width += table.linbits;
        if (ax != 0) width += 1;
        if (ay != 0) width += 1;

        // A single symbol's width (code + linbits×2 + sign×2) can
        // exceed 32 bits (up to 47 for table 15/13 escapes). The
        // accumulator is 32 bits, so symbols that don't fit are
        // written directly (each individual writer.write() call is
        // <= 19 bits). Shrinking the flush threshold from 64 to 32
        // keeps accum_bits <= 32 at every flush site.
        if (accum_bits + width > 32) {
            flush();
        }

        if (width > 32) {
            // Direct emission: each component fits in 32 bits.
            writer.write(e.code, e.length);
            if (table.linbits > 0 && ax >= table.max_x)
                writer.write(ax - table.max_x, table.linbits);
            if (ax != 0) writer.write_bit(p.x < 0 ? 1u : 0u);
            if (table.linbits > 0 && ay >= table.max_y)
                writer.write(ay - table.max_y, table.linbits);
            if (ay != 0) writer.write_bit(p.y < 0 ? 1u : 0u);
        } else {
            // After flush, accum_bits == 0 and width <= 32, so
            // accum_bits + width <= 32 at every step.
            accum = (accum << e.length) | e.code;
            accum_bits += e.length;
            if (table.linbits > 0 && ax >= table.max_x) {
                accum = (accum << table.linbits)
                      | (ax - table.max_x);
                accum_bits += table.linbits;
            }
            if (ax != 0) {
                accum = (accum << 1) | (p.x < 0 ? 1u : 0u);
                accum_bits += 1;
            }
            if (table.linbits > 0 && ay >= table.max_y) {
                accum = (accum << table.linbits)
                      | (ay - table.max_y);
                accum_bits += table.linbits;
            }
            if (ay != 0) {
                accum = (accum << 1) | (p.y < 0 ? 1u : 0u);
                accum_bits += 1;
            }
        }
        if (!writer.ok()) {
            return std::unexpected(writer.error());
        }
    }
    flush();
    if (!writer.ok()) {
        return std::unexpected(writer.error());
    }
    return writer.bit_position() - start;
}

// ============================================================================
//  Cost estimation — scalar fallback
// ============================================================================

namespace {

// ---------------------------------------------------------------------------
//  Region cost memo — content-addressed, thread-local, EXACT-key.
// ---------------------------------------------------------------------------
//  recompress_region() is a pure function of (pairs, original_table, cfg).
//  Byte-identical regions recur constantly (silence, steady passages, the
//  same stream analysed by --estimate and then packed by --optimize), so
//  the batch cost kernels were re-run on identical input.
//
//  Correctness: the key stores the EXACT pair values and every field of
//  RecompressionConfig is compared. A hash collision can only cost a miss,
//  never a wrong answer — mandatory for a lossless tool.
//
//  Thread-safety: thread_local, so the parallel Huffman pass needs no
//  locking, and results cannot depend on the thread count.
//
//  Bounded: regions of <= kCostMemoMaxPairs only, fixed 2-way set-associative
//  table with one LRU bit per set. No allocation, trivially destructible.
inline constexpr std::size_t kCostMemoMaxPairs = 64;
inline constexpr std::size_t kCostMemoSets     = 128;   // 256 entries

struct CostMemoKey {
    std::uint16_t count{0};
    std::uint8_t  table{0};
    RecompressionConfig cfg{};
    std::array<QuantPair, kCostMemoMaxPairs> pairs{};
};
struct CostMemoEntry {
    bool                used{false};
    CostMemoKey         key{};
    RecompressionResult res{};
};
struct CostMemo {
    std::array<CostMemoEntry, kCostMemoSets * 2> e{};
    std::array<std::uint8_t, kCostMemoSets>      lru{};
};
[[nodiscard]] inline CostMemo& cost_memo() noexcept {
    thread_local CostMemo m;
    return m;
}
[[nodiscard]] inline bool
cost_cfg_equal(const RecompressionConfig& a,
               const RecompressionConfig& b) noexcept {
    return a.brute_force         == b.brute_force
        && a.keep_original_table == b.keep_original_table
        && a.use_simd            == b.use_simd
        && a.max_candidates      == b.max_candidates
        && a.min_savings         == b.min_savings
        && a.verify_round_trip   == b.verify_round_trip;
}
[[nodiscard]] inline std::size_t
cost_memo_hash(std::span<const QuantPair> pairs,
               std::uint8_t table) noexcept {
    std::uint64_t h = 1469598103934665603ull;
    auto mix = [&h](std::uint64_t v) noexcept {
        h ^= v; h *= 1099511628211ull;
    };
    mix(pairs.size());
    mix(table);
    for (const QuantPair& p : pairs) {
        mix(static_cast<std::uint16_t>(p.x));
        mix(static_cast<std::uint16_t>(p.y));
    }
    return static_cast<std::size_t>(h);
}
[[nodiscard]] inline bool
cost_memo_hit(const CostMemoEntry& en,
              std::span<const QuantPair> pairs,
              std::uint8_t table,
              const RecompressionConfig& cfg) noexcept {
    if (!en.used) return false;
    if (en.key.count != pairs.size() || en.key.table != table) return false;
    if (!cost_cfg_equal(en.key.cfg, cfg)) return false;
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        if (en.key.pairs[i] != pairs[i]) return false;
    }
    return true;
}
inline void cost_memo_store(CostMemoEntry& en,
                            std::span<const QuantPair> pairs,
                            std::uint8_t table,
                            const RecompressionConfig& cfg,
                            const RecompressionResult& res) noexcept {
    en.used      = true;
    en.key.count = static_cast<std::uint16_t>(pairs.size());
    en.key.table = table;
    en.key.cfg   = cfg;
    for (std::size_t i = 0; i < pairs.size(); ++i) en.key.pairs[i] = pairs[i];
    en.res = res;
}

[[nodiscard]] inline std::size_t scalar_cost_one(const HuffmanTable& table,
                                                 std::uint32_t       ax,
                                                 std::uint32_t       ay) noexcept
{
    // Linbits tables encode values beyond max_x / max_y via an
    // escape code. `bit_cost()` handles the extended range; the
    // only hard limit here is the int16_t cast below.
    constexpr std::uint32_t kMaxInt16 = 0x7FFFu;
    if (ax > kMaxInt16 || ay > kMaxInt16) {
        return kImpossibleCost;
    }
    const QuantPair p{
        static_cast<std::int16_t>(ax),
        static_cast<std::int16_t>(ay)};
    return bit_cost(table, p);
}

} // anonymous namespace

std::size_t
compute_region_cost_scalar(std::span<const QuantPair> pairs,
const HuffmanTable&        table) noexcept
{
// API-contract guards identical to the SIMD dispatch shim.
if (pairs.size() > kMaxBigValues) {
return kImpossibleCost;
}
if (table.encode.empty()) {
return kImpossibleCost;
}
// LUT fast path: one L1-resident byte load per pair, no encode-grid
// gather, no per-pair linbits recomputation. Values equal bit_cost()
// by construction; the fuzz oracle and the LUT unit test pin this.
if (const std::array<std::uint8_t, 256>* lut = huffman_cost_lut(table)) {
const std::uint32_t ext = huffman_ext_max(table.linbits);
const std::uint32_t lim_x = static_cast<std::uint32_t>(table.max_x) + ext;
const std::uint32_t lim_y = static_cast<std::uint32_t>(table.max_y) + ext;
std::size_t total = 0;
for (const QuantPair& p : pairs) {
const std::uint32_t ax = p.abs_x();
const std::uint32_t ay = p.abs_y();
if (MP3PACKER_UNLIKELY(ax > lim_x || ay > lim_y)) {
return kImpossibleCost;
}
const std::uint32_t cx = ax < table.max_x ? ax : table.max_x;
const std::uint32_t cy = ay < table.max_y ? ay : table.max_y;
const std::uint8_t c = (*lut)[(cx << 4) | cy];
if (MP3PACKER_UNLIKELY(c == 0)) return kImpossibleCost;
total += c;
}
return total;
}
// Fallback for external/custom tables: per-pair bit_cost reference.
std::size_t total = 0;
for (const QuantPair& p : pairs) {
const std::size_t c = scalar_cost_one(table, p.abs_x(), p.abs_y());
if (c == kImpossibleCost) return kImpossibleCost;
total += c;
}
return total;
}

// ============================================================================
//  Cost estimation — runtime dispatcher
// ============================================================================

std::size_t
compute_region_cost(std::span<const QuantPair> pairs,
                    const HuffmanTable&        table) noexcept
{
    return simd::dispatch::compute_region_cost(pairs, table);
}

// ============================================================================
//  Table pruning
// ============================================================================

namespace {

std::array<u32, 16 * 16>& pruning_mask() noexcept {
    static std::array<u32, 16 * 16> mask{};
    static std::once_flag flag;

    std::call_once(flag, [] {
        for (auto& m : mask) m = 0;

        for (std::uint32_t i = 0; i < 32; ++i) {   // skip count1 tables (32, 33)
            const HuffmanTable& t = get_huffman_table(static_cast<std::uint8_t>(i));
            if (t.encode.empty()) continue;
            const std::uint32_t mx = std::min<std::uint32_t>(t.max_x, 15);
            const std::uint32_t my = std::min<std::uint32_t>(t.max_y, 15);

            for (std::uint32_t a = 0; a <= mx; ++a) {
                for (std::uint32_t b = 0; b <= my; ++b) {
                    mask[a * 16 + b] |= (1u << i);
                }
            }
        }
    });

    return mask;
}

} // anonymous namespace

std::span<const std::uint8_t>
candidate_tables_for(std::span<const QuantPair> pairs) noexcept
{
    // Track the *true* maximum: linbits tables encode beyond max_x
    // via an escape code, so clamping to 15 would drop tables
    // that can legitimately encode the input.
    std::uint32_t mx_true = 0, my_true = 0;
    for (const QuantPair& p : pairs) {
        mx_true = std::max(mx_true, p.abs_x());
        my_true = std::max(my_true, p.abs_y());
    }
    const std::uint32_t mx = std::min<std::uint32_t>(mx_true, 15u);
    const std::uint32_t my = std::min<std::uint32_t>(my_true, 15u);

    u32 mask = pruning_mask()[mx * 16 + my];

    thread_local std::array<std::uint8_t, kNumHuffmanTables> buf;
    std::size_t n = 0;
    while (mask != 0u) {
            const std::uint32_t i =
                static_cast<std::uint32_t>(std::countr_zero(mask));
            mask = clear_lowest_set_bit(mask);
        const HuffmanTable& t =
            get_huffman_table(static_cast<std::uint8_t>(i));
        if (t.encode.empty()) continue;
        const std::uint32_t ext = huffman_ext_max(t.linbits);
        if (mx_true > static_cast<std::uint32_t>(t.max_x) + ext) continue;
        if (my_true > static_cast<std::uint32_t>(t.max_y) + ext) continue;
        buf[n++] = static_cast<std::uint8_t>(i);
    }
    return std::span<const std::uint8_t>{ buf.data(), n };
}

// ============================================================================
//  HuffmanRecompressor
// ============================================================================

RecompressionResult
HuffmanRecompressor::recompress_region(
    std::span<const QuantPair> pairs,
    std::uint8_t               original_table) const noexcept
{
    RecompressionResult res;
    res.original_table = original_table;

    if (original_table < kNumHuffmanTables) {
        res.original_bits = compute_region_cost(
            pairs, get_huffman_table(original_table));
    }

    if (pairs.empty()) {
        res.best_table = original_table;
        res.best_bits  = res.original_bits;
        return res;
    }

    if (cfg_.keep_original_table) {
        res.best_table = original_table;
        res.best_bits  = res.original_bits;
        return res;
    }

    // Content-addressed memo: identical (pairs, table, cfg) => identical
    // result, including the verify_round_trip outcome computed below.
    CostMemoEntry* memo_slot = nullptr;
    std::size_t    memo_set  = 0;
    if (pairs.size() <= kCostMemoMaxPairs) {
        CostMemo& memo = cost_memo();
        memo_set = cost_memo_hash(pairs, original_table) % kCostMemoSets;
        CostMemoEntry* way0 = &memo.e[memo_set * 2];
        CostMemoEntry* way1 = &memo.e[memo_set * 2 + 1];
        if (cost_memo_hit(*way0, pairs, original_table, cfg_)) {
            memo.lru[memo_set] = 0;
            return way0->res;
        }
        if (cost_memo_hit(*way1, pairs, original_table, cfg_)) {
            memo.lru[memo_set] = 1;
            return way1->res;
        }
        memo_slot = (memo.lru[memo_set] == 0) ? way1 : way0;  // evict LRU way
    }

    auto try_table = [&](std::uint8_t idx) noexcept {
        const HuffmanTable& t = get_huffman_table(idx);
        // Table indices 4 and 14 are unused / empty; 0 is valid. Calling
        // compute_region_cost on an empty table would deref nullptr
        // in SIMD paths.
        if (t.encode.empty()) return;
        const std::size_t c = cfg_.use_simd
            ? compute_region_cost(pairs, t)
            : compute_region_cost_scalar(pairs, t);
        if (c < res.best_bits) {
            res.best_bits  = c;
            res.best_table = idx;
        }
    };

    if (cfg_.brute_force) {
        // Clamp to the fixed stack-storage size below. A future
        // ISA with wider batch kernels must grow tbl_ptrs /
        // tbl_costs together with this bound.
        constexpr std::size_t kMaxBatchTables = 8;
        static_assert(simd::max_tables_per_batch(simd::Isa::Avx512)
                      <= kMaxBatchTables,
                      "batch capacity must cover the widest ISA kernel");
        const std::size_t batch_size = std::min<std::size_t>(
            simd::max_tables_per_batch(simd::detect_isa()),
            kMaxBatchTables);
        // Fixed-size stack storage: `recompress_region` is noexcept,
        // so a std::vector allocation here would terminate the process
        // on bad_alloc. The maximum batch size is 8 (AVX-512 path);
        // AVX2 (4) and SSE4.1 (2) fit trivially.
        std::array<const HuffmanTable*, 8> tbl_ptrs{};
        std::array<std::size_t, 8>         tbl_costs{};

        // Prefilter with the SAME pruning implementation the non-brute-force path
        // uses: candidate_tables_for() already drops every table whose
        // (max_x, max_y) + linbits cannot represent this region, so whole batches
        // of impossible tables are never loaded or gathered. Exhaustive semantics
        // are preserved: every feasible table is still evaluated.
        const auto candidates = candidate_tables_for(pairs);
        for (std::size_t base = 0; base < candidates.size(); base += batch_size)
        {
            const std::size_t n = std::min(batch_size, candidates.size() - base);
            for (std::size_t k = 0; k < n; ++k) {
                const auto* t = &get_huffman_table(candidates[base + k]);
                tbl_ptrs[k] = t->encode.empty() ? nullptr : t;
            }
            const std::uint8_t local_idx = cfg_.use_simd
                ? simd::dispatch::compute_region_cost_batch(
                      pairs,
                      std::span<const HuffmanTable*>{tbl_ptrs.data(), n},
                      std::span<std::size_t>{tbl_costs.data(), n})
                : compute_region_cost_batch_scalar(
                      pairs,
                      std::span<const HuffmanTable*>{tbl_ptrs.data(), n},
                      std::span<std::size_t>{tbl_costs.data(), n});
            if (local_idx != kInvalidTable
                && tbl_costs[local_idx] < res.best_bits)
            {
                res.best_bits  = tbl_costs[local_idx];
                res.best_table = candidates[base + local_idx];
            }
        }
        } else {
        // Non-brute-force path: consult the candidate mask, then
        // cap the list to RecompressionConfig::max_candidates when
        // set. Brute-force mode deliberately ignores this cap (the
        // caller explicitly requested an exhaustive scan).
        const auto candidates = candidate_tables_for(pairs);
        const std::size_t limit =
            (cfg_.max_candidates > 0)
                ? std::min<std::size_t>(candidates.size(),
                                        cfg_.max_candidates)
                : candidates.size();
        for (std::size_t ci = 0; ci < limit; ++ci) {
            try_table(candidates[ci]);
        }
    }

    // ---- Optional round-trip verification (opt-in) -----------------
    //  Re-encode with the selected table, decode back, confirm the
    //  pair stream is identical. Expensive (full encode/decode pass)
    //  but the only way to catch a table-selection bug at the site
    //  where it happens, instead of many frames downstream.
    if (cfg_.verify_round_trip
        && res.best_table != kInvalidTable
        && res.best_table != original_table
        && res.best_bits < res.original_bits)
    {
        // Region size is bounded by kMaxBigValues, so a stack buffer removes the
        // per-region heap allocation and its OOM rollback path.
        std::array<u8, kMaxBigValues * 8u + 16u> scratch{};

        BitWriter w{std::span<u8>{scratch.data(), scratch.size()}};
        auto enc = encode_big_values(w, res.best_table, pairs);
        if (!enc.has_value()) {
            res.best_table = original_table;
            res.best_bits  = res.original_bits;
            return res;
        }
        w.flush();
        // flush() aligns to a byte, so byte_position() is already exact.
        const std::size_t used = w.byte_position();
        BitReader r{std::span<const u8>{scratch.data(), used}};
        auto dec = decode_big_values(r, res.best_table, pairs.size());
        const bool ok =
            dec.has_value()
            && dec->size() == pairs.size()
            && std::equal(dec->begin(), dec->end(),
                          pairs.begin(), pairs.end());
        if (!ok) {
            res.best_table = original_table;
            res.best_bits  = res.original_bits;
        }
    }

    if (memo_slot != nullptr) {
        CostMemo& memo = cost_memo();
        cost_memo_store(*memo_slot, pairs, original_table, cfg_, res);
        memo.lru[memo_set] = (memo_slot == &memo.e[memo_set * 2]) ? 0 : 1;
    }

    return res;
}

RecompressionResult
HuffmanRecompressor::recompress_count1(
    std::span<const Count1Quad> quads,
    bool                        original_uses_table_b) const noexcept
{
    RecompressionResult res;
    res.original_table = original_uses_table_b ? kCount1TableB : kCount1TableA;

    auto cost_of = [&](bool table_b) noexcept -> std::size_t {
        const HuffmanTable& t = get_huffman_table(
            table_b ? kCount1TableB : kCount1TableA);
        std::size_t bits = 0;
        for (const Count1Quad& q : quads) {
            const std::uint32_t mag = q.magnitude();

            const HuffmanEncodeEntry& e = t.encode[mag];
            if (e.length == 0) return kImpossibleCost;

            bits += static_cast<std::size_t>(e.length)
                  + static_cast<std::size_t>(q.v != 0)
                  + static_cast<std::size_t>(q.w != 0)
                  + static_cast<std::size_t>(q.x != 0)
                  + static_cast<std::size_t>(q.y != 0);
        }
        return bits;
    };

    const std::size_t cost_a = cost_of(false);
    const std::size_t cost_b = cost_of(true);

    res.original_bits = original_uses_table_b ? cost_b : cost_a;

    if (cfg_.keep_original_table) {
        res.best_table = res.original_table;
        res.best_bits  = res.original_bits;
        return res;
    }

    if (cost_a <= cost_b) {
        res.best_table = kCount1TableA;
        res.best_bits  = cost_a;
    } else {
        res.best_table = kCount1TableB;
        res.best_bits  = cost_b;
    }

    return res;
}

// ============================================================================
//  Frame-level driver
// ============================================================================

std::expected<RecompressionResult, HuffmanError>
recompress_frame_huffman(BitReader&                 reader,
                         BitWriter&                 writer,
                         std::uint8_t               original_table,
                         std::size_t                num_big_values,
                         const RecompressionConfig& cfg) noexcept
{
    auto decoded = decode_big_values(reader, original_table, num_big_values);
    if (!decoded.has_value()) {
        return std::unexpected(decoded.error());
    }

    HuffmanRecompressor recomp{cfg};
    RecompressionResult res = recomp.recompress_region(*decoded, original_table);

    if (res.best_table == kInvalidTable
        || res.best_bits == kImpossibleCost
        || !res.improved()
    || res.bits_saved() < static_cast<std::int64_t>(cfg.min_savings))
{
        res.best_table = original_table;
        res.best_bits  = res.original_bits;
    }

    const std::size_t encode_start = writer.bit_position();

    auto written = encode_big_values(writer, res.best_table, *decoded);
    if (!written.has_value()) {
        return std::unexpected(written.error());
    }

    if (cfg.verify_round_trip) {
        writer.flush();
        // Limit the reader to the bytes actually written, otherwise
        // decode_big_values may consume uninitialized trailing bytes.
        const std::size_t written_bytes = writer.byte_position();
        BitReader vr{writer.data().first(written_bytes)};
        vr.skip(static_cast<std::uint32_t>(encode_start));

        auto redecoded = decode_big_values(
            vr, res.best_table, decoded->size());
        if (!redecoded.has_value()) {
            return std::unexpected(redecoded.error());
        }
        if (*redecoded != *decoded) {
            return std::unexpected(HuffmanError::RoundTripMismatch);
        }
    }

    return res;
}

// ============================================================================
//  Region-aware big_values decode / encode / recompress
// ============================================================================

BigValuesRegions
compute_big_values_regions(std::uint16_t  big_values,
                           bool           window_switching,
                           std::uint8_t   block_type,
                           std::uint8_t   table_select,
                           std::uint8_t   table_select_b,
                           std::uint8_t   table_select_c,
                           std::uint8_t   region0_count,
                           std::uint8_t   region1_count,
                           std::uint32_t  sample_rate_hz) noexcept
                           {
    BigValuesRegions regs{};
    regs.total_pairs = big_values;
    const std::size_t total_coefs = static_cast<std::size_t>(big_values) * 2u;

    std::size_t r0_end = 0, r1_end = 0;
    if (window_switching) {
        // ISO/IEC 11172-3 §2.4.2.7: when window_switching_flag
        // is set, the region boundaries are FIXED at 36 / 576
        // coefficients regardless of block_type (1=start,
        // 2=short, 3=stop). block_type==2 additionally uses
        // short scalefactors; block_type 1 and 3 use long
        // scalefactors but the same fixed regions.
        r0_end = 36;
        r1_end = 576;
    } else {
        // Long blocks: region0_count / region1_count are indices of the
        // *last* sfb in each region (0-based).
        //
        // ISO/IEC 11172-3 §2.4.2.7: when region0_count +
        // region1_count reaches the end of the sfb table
        // (sfb 22), region 2 is empty and all remaining
        // coefficients belong to region 1. Clamp both indices
        // to kSfbLong.size() - 1 so that r1_end = 576
        // (end of spectrum) and c2 = 0.
        const auto& sfb = sfb_long_table(sample_rate_hz);
        std::size_t i0 = static_cast<std::size_t>(region0_count) + 1u;
        std::size_t i1 = static_cast<std::size_t>(region0_count)
                       + static_cast<std::size_t>(region1_count) + 2u;
        if (i0 >= sfb.size()) i0 = sfb.size() - 1u;
        if (i1 >= sfb.size()) i1 = sfb.size() - 1u;
        r0_end = sfb[i0];
        r1_end = sfb[i1];
    }

    if (r0_end > total_coefs) r0_end = total_coefs;
    if (r1_end > total_coefs) r1_end = total_coefs;
    if (r1_end < r0_end)       r1_end = r0_end;

    const std::size_t c0 = r0_end;
    const std::size_t c1 = r1_end - r0_end;

    const std::size_t bv_total = big_values;
    regs.count[0] = std::min(c0 / 2, bv_total);
    const std::size_t rem0 = bv_total - regs.count[0];
    regs.count[1] = std::min(c1 / 2, rem0);
    regs.count[2] = rem0 - regs.count[1];

    if (window_switching && block_type == 2) {
        regs.table[0] = table_select;
        regs.table[1] = table_select_b;
        regs.table[2] = table_select;   // unused; count[2] == 0
    } else {
        regs.table[0] = table_select;
        regs.table[1] = table_select_b;
        regs.table[2] = table_select_c;
    }
    return regs;
}

std::expected<std::vector<QuantPair>, HuffmanError>
decode_big_values_regions(BitReader&              reader,
                          const BigValuesRegions& regs) noexcept
{
    std::vector<QuantPair> out;
    try { out.reserve(regs.total_pairs); }
    catch (...) { return std::unexpected(HuffmanError::OutputBufferTooSmall);}

    for (std::size_t r = 0; r < 3; ++r) {
        const std::size_t n = regs.count[r];
        if (n == 0) continue;
        const std::uint8_t ti = regs.table[r];
        if (ti >= kNumHuffmanTables) {
            return std::unexpected(HuffmanError::InvalidTableIndex);
        }
        auto rc = decode_big_values(reader, ti, n);
        if (!rc.has_value()) return std::unexpected(rc.error());
        for (auto& p : *rc) out.push_back(p);
    }
    return out;
}

// ---------------------------------------------------------------------------
//  Нулевая аллокация: декодирование регионов прямо в предоставленный
//  span. Побитово идентичен `decode_big_values_regions`, но не создаёт
//  промежуточный `std::vector` на каждый вызов.
// ---------------------------------------------------------------------------
std::expected<void, HuffmanError>
decode_big_values_regions_into(BitReader&              reader,
                               const BigValuesRegions& regs,
                               std::span<QuantPair>    out) noexcept
{
    if (out.size() < regs.total_pairs) {
        return std::unexpected(HuffmanError::OutputBufferTooSmall);
    }
    std::size_t cursor = 0;
    for (std::size_t r = 0; r < 3; ++r) {
        const std::size_t n = regs.count[r];
        if (n == 0) continue;
        const std::uint8_t ti = regs.table[r];
        if (ti >= kNumHuffmanTables) {
            return std::unexpected(HuffmanError::InvalidTableIndex);
        }
        auto rc = simd::dispatch::huffman_decode_big_values(
            reader, ti, n, out.subspan(cursor, n));
        if (!rc.has_value()) return std::unexpected(rc.error());
        cursor += n;
    }
    return {};
}

std::expected<std::size_t, HuffmanError>
encode_big_values_regions(BitWriter&                 writer,
                          const BigValuesRegions&    regs,
                          std::span<const QuantPair> pairs) noexcept
{
    if (pairs.size() != regs.total_pairs) {
        return std::unexpected(HuffmanError::ValueOutOfRange);
    }
    const std::size_t start = writer.bit_position();
    std::size_t cursor = 0;

    for (std::size_t r = 0; r < 3; ++r) {
        const std::size_t n = regs.count[r];
        if (n == 0) continue;
        const std::uint8_t ti = regs.table[r];
        if (ti >= kNumHuffmanTables) {
            return std::unexpected(HuffmanError::InvalidTableIndex);
        }
        auto rc = encode_big_values(
            writer, ti, pairs.subspan(cursor, n));
        if (!rc.has_value()) return std::unexpected(rc.error());
        cursor += n;
    }
    return writer.bit_position() - start;
}

RecompressionResult
recompress_big_values_regions(std::span<const QuantPair> pairs,
                              const BigValuesRegions&    regs,
                              const RecompressionConfig& cfg) noexcept
{
    constexpr std::size_t kImpossible = kImpossibleCost;

    RecompressionResult total{};
    if (regs.count[0] > 0) total.original_table = regs.table[0];

    std::size_t original_bits_sum = 0;
    std::size_t best_bits_sum = 0;
    std::uint8_t best_table        = kInvalidTable;
    std::size_t max_region_savings = 0;
    bool         any_impossible    = false;

    std::size_t cursor = 0;
    for (std::size_t r = 0; r < 3; ++r) {
        const std::size_t n = regs.count[r];
        if (n == 0) continue;

        HuffmanRecompressor recomp{cfg};
        auto res = recomp.recompress_region(
            pairs.subspan(cursor, n), regs.table[r]);

        // Per-region aggregate for callers that need to apply each
        // region's best_table independently (see optimizer.cpp's
        // recompress_granule_channel).
        total.regions[r].best_table     = res.best_table;
        total.regions[r].original_table = res.original_table;
        total.regions[r].original_bits  = res.original_bits;
        total.regions[r].best_bits      = res.best_bits;

        original_bits_sum += res.original_bits;
        if (res.best_bits == kImpossible) {
            any_impossible = true;
        } else if (!any_impossible) {
            best_bits_sum += res.best_bits;
        }
        // `best_table` is a single value summarising a 3-region
        // recompression. Return the table of the region that saved
        // the most bits, which is a more useful diagnostic.
        if (res.best_bits != kImpossible
            && res.original_bits > res.best_bits) {
            const std::size_t saved = res.original_bits - res.best_bits;
            if (saved > max_region_savings) {
                max_region_savings = saved;
                best_table = res.best_table;
            }
        }

        cursor += n;
    }

    total.original_bits = original_bits_sum;
    total.best_bits     = any_impossible ? kImpossible : best_bits_sum;
    total.best_table    = best_table;
    total.region_count  = 3;
    return total;
}

// ============================================================================
//  Compile-time sanity checks
// ============================================================================

// HuffmanEntry lost its 4th byte (`flags`) in favour of a
// tighter 3-byte layout — see huffman.hpp for rationale.
// HuffmanEncodeEntry stays 8 bytes (code u32 + length u8 +
// linbits u8 + 2 bytes padding).
static_assert(sizeof(HuffmanEntry) == 3);
static_assert(sizeof(HuffmanEncodeEntry) == 8);

} // namespace mp3packer::core