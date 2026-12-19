// Flake++ — metadata.hpp
// Vorbis Comments, обложки, CUE-листы, padding.
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "core.hpp"
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace flakepp::metadata {

// ---------- Типы блоков FLAC ----------
enum class BlockType : u8 {
    StreamInfo    = 0,
    Padding       = 1,
    Application   = 2,
    SeekTable     = 3,
    VorbisComment = 4,
    CueSheet      = 5,
    Picture       = 6,
    Invalid       = 127,
};

// ---------- Vorbis Comment ----------
struct VorbisComment {
    std::string vendor;
    std::vector<std::pair<std::string, std::string>> entries;

    void set(std::string key, std::string value);
    [[nodiscard]] std::optional<std::string> get(std::string_view key) const;
    void remove(std::string_view key);

    std::vector<u8> serialize() const;
    static VorbisComment parse(std::span<const u8> data);
};

// ---------- Обложка ----------
struct Picture {
    u32 picture_type = 3; // 3 = front cover
    std::string mime_type;
    std::string description;
    u32 width = 0;
    u32 height = 0;
    u32 depth = 0;
    u32 colors = 0;
    std::vector<u8> data;

    std::vector<u8> serialize() const;
static Picture parse(std::span<const u8> data);
    static Picture from_file(const std::filesystem::path& path);
};

// ---------- CUE-лист ----------
struct CueSheet {
    std::string media_catalog;
    u64 lead_in_samples = 0;
    bool is_cd = false;
    std::vector<u8> raw; // сохраняем как есть

    std::vector<u8> serialize() const;
    static CueSheet parse(std::span<const u8> data);
};

// ---------- Цепочка метаданных ----------
class MetadataChain {
public:
    void add_vorbis(VorbisComment vc);
    // Merge a single entry into the first VC block, or create one.
    // Used by --tag-compression to update COMPRESSION in place.
    void merge_or_add_vorbis(std::string key, std::string value);
    void add_picture(Picture pic);
    void add_cue(CueSheet cue);
    void add_padding(std::size_t size);
    // Add a metadata block from its raw payload. Used by
    // copy_metadata() and by callers that already have the
    // serialised bytes of a metadata block on hand.
    void add_raw_block(BlockType type, std::vector<u8> payload);


    // Записать метаданные в новый файл: взять STREAMINFO и аудио-кадры
    // из `input`, а остальные metadata-блоки — из *this. STREAMINFO из
    // *this игнорируется. Соответствует FLAC__metadata_chain_write_new_file
    // из libFLAC 1.5.0. Возвращает размер записанного файла.
    u64 write_new_file(const std::filesystem::path& input,
                       const std::filesystem::path& output) const;

    // Сериализует все блоки по порядку. Флаг last-metadata-block
    // выставляется на последнем блоке. Метод не кэширует
    // результат — вызывающий код, которому нужен стабильный
    // буфер, должен сохранить его самостоятельно. Это делает
    // MetadataChain безопасным для одновременного чтения из
    // нескольких потоков (при отсутствии конкурентных мутаций).
    std::vector<u8> serialize() const;

    static MetadataChain parse(std::span<const u8> data);

private:
    std::vector<std::pair<BlockType, std::vector<u8>>> blocks_;
};

// ------------------------------------------------------------------
// Tags — flat, case-insensitive tag map (AudioKodec pattern).
//
// The FLAC wire format uses Vorbis Comments. Tags provides a
// simpler surface for the CLI and for tools that do not want to
// think about vendors and byte-level serialization. Keys are
// stored as given and compared case-insensitively (ASCII).
//
// The codec itself still builds MetadataChain directly.
// ------------------------------------------------------------------
// Flat tag map. Used by `meta --action show`; the codec itself still
// builds MetadataChain directly. Stable public surface.
class Tags {
public:
    void set(std::string key, std::string value);
    void remove(std::string_view key);
    [[nodiscard]] std::optional<std::string>
        get(std::string_view key) const;
    [[nodiscard]] bool contains(std::string_view key) const;
    [[nodiscard]] std::size_t size() const noexcept {
        return entries_.size();
    }
    [[nodiscard]] const std::vector<std::pair<std::string,
                                               std::string>>&
        entries() const noexcept { return entries_; }

    // Tags<->VorbisComment bridge (from_vorbis_comment is used by meta show).
static Tags from_vorbis_comment(const VorbisComment& vc);
    [[nodiscard]] VorbisComment to_vorbis_comment() const;

private:
    std::vector<std::pair<std::string, std::string>> entries_;
};

// ---------- Копирование метаданных ----------
// Копирует все метаданные (кроме StreamInfo) из источника в приёмник.
void copy_metadata(const MetadataChain& src, MetadataChain& dst);

// Layout of the FLAC metadata chain (from "fLaC" marker onwards).
struct BlockWalk {
    std::size_t audio_start = 4;         // offset of first audio frame
    bool        found_streaminfo = false;
    std::size_t streaminfo_body_pos = 0; // offset of 34-byte body
    std::size_t streaminfo_body_len = 0;
    int         block_count = 0;  // Number of metadata blocks; filled by walk_metadata().
    struct BlockInfo {
        std::size_t offset = 0;   // offset of 4-byte header
        std::size_t length = 0;   // header (4) + body
        int         type   = 0;   // FLAC metadata block type
    };
    std::vector<BlockInfo> blocks;
};

// Walk the metadata chain. Throws FormatError on truncation.
BlockWalk walk_metadata(std::span<const u8> data, std::size_t start = 4);

// ID3v2 tags are sometimes prepended to FLAC files by
// taggers. Skip past them so callers can find "fLaC" at the
// returned offset. Returns 0 when no ID3v2 tag is present
// (or the buffer is too short / malformed).
std::size_t skip_id3v2(std::span<const u8> data) noexcept;

// ---------- Raw block iteration ----------
// Single source of truth for the 4-byte metadata-block header.
// Reads the header at `pos` and, on success, advances `pos` past
// the whole block. Returns std::nullopt when the buffer is too
// short (caller decides whether that is an error).
struct RawBlockHeader {
    int  type = 0;
    bool is_last = false;
    u32  length = 0;
    std::size_t header_offset = 0;
};
std::optional<RawBlockHeader> read_block_header(
std::span<const u8> data, std::size_t& pos);

// Single source of truth for the 4-byte metadata-block header
// (1 last-flag + 7 type + 24 big-endian length). Appends to `out`.
// `last` sets bit 0x80; callers that append several blocks pass
// last=false and run finalize_last_flag() at the end.
// Throws FlakeError if payload exceeds the 24-bit length field.
void append_block_header(std::vector<u8>& out, int type,
std::size_t payload_len, bool last = false);

// Convenience: offset of the first audio frame.
inline std::size_t find_audio_start(std::span<const u8> data) {
    return walk_metadata(data).audio_start;
}

// Clear every last-metadata-block flag (bit 0x80 of the first byte)
// in a serialized chain. Safe on truncated / corrupt input: stops at
// the first block whose declared length exceeds the buffer.
void clear_last_flags(std::vector<u8>& blocks);

// Idempotent: clears all last-flags, then sets the flag on the last
// valid block. Shared by encoder, CLI and metadata write paths;
// previously duplicated in 5 places (4 of which lacked the bounds
// check and could loop forever on corrupt input).
void finalize_last_flag(std::vector<u8>& blocks);

// Parsed STREAMINFO body (34 bytes). Single parser shared by
// parse_flac(), find_total_samples(), stats.md5 extraction, and
// verify_flac_native(), replacing four independent byte-offset
// readers of the same struct.
struct StreamInfo {
    int min_block_size  = 0;
    int max_block_size  = 0;
    int min_frame_size  = 0;
    int max_frame_size  = 0;
    int sample_rate     = 0;
    int channels        = 0;
    int bits_per_sample = 0;
    u64 total_samples   = 0;
    std::array<u8, 16> md5{};

    static StreamInfo parse(std::span<const u8> body);
};


// go-flac-inspired incremental metadata parser. Feed bytes in chunks;
// the parser accumulates enough to decode one FLAC metadata block at a
// time and stops when the last-flag is seen. The lossless path is
// untouched; this is an additive API for external tools.
class MetadataStreamParser {
public:
    bool feed(std::span<const u8> data);

    [[nodiscard]] bool done() const noexcept { return done_; }
    [[nodiscard]] const std::vector<std::pair<BlockType,
                                              std::vector<u8>>>&
    blocks() const noexcept { return blocks_; }

private:
    std::vector<u8> buf_;
    std::size_t pos_ = 0;
    std::vector<std::pair<BlockType, std::vector<u8>>> blocks_;
    bool done_ = false;
};

} // namespace flakepp::metadata