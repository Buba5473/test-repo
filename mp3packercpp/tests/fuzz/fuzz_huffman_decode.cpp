// ============================================================================
//  mp3packercpp — libFuzzer harness for Huffman decoding
//  ---------------------------------------------------------------------------
//  Портировано из go-mp3packer (FuzzHuffmanDecode).
//
//  Вход: произвольные байты. Первый байт — индекс таблицы,
//  остальные — битовый поток. Мы пытаемся декодировать до
//  kMaxBigValues пар; несовпадение длины кода или исчерпание
//  бит — нормальный результат (не паника).
//
// ============================================================================

#include "core/huffman.hpp"

#include <cstddef>
#include <cstdint>

using namespace mp3packer::core;

extern "C" int
LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    if (size < 2) return 0;

    // Первый байт — выбор таблицы (обёртка по модулю 34).
    const std::uint8_t table_index =
        static_cast<std::uint8_t>(data[0] % kNumHuffmanTables);

    ByteView payload{data + 1, size - 1};
    BitReader reader{payload};
    const HuffmanTable& table = get_huffman_table(table_index);

    // Пытаемся декодировать пары; при ошибке — останавливаемся.
    for (std::size_t i = 0; i < kMaxBigValues; ++i) {
        auto rc = decode_pair(reader, table);
        if (!rc.has_value()) break;
        if (!reader.ok()) break;
    }

    // Также пробуем count1 с обеими таблицами.
    if (size > 3) {
        const bool use_b = (data[1] & 1u) != 0;
        BitReader r2{payload};
        (void)decode_count1(r2, use_b, kMaxCount1Quads);
    }

    return 0;
}