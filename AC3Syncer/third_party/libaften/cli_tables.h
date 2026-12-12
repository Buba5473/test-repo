/**
 * Shared CLI name tables (raw PCM formats, DRC profiles, AC-3 bitrates).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * Pure macro lists and derived constant expressions: no includes, no types.
 * Every macro is prefixed AC3SYNCER_ — including the X-list helper
 * AC3SYNCER_AC3_BITRATE_COUNT_ONE, which stays defined on purpose because
 * AC3SYNCER_AC3_BITRATE_COUNT is an expression macro and expands at the
 * point of use. Consumed by
 *   src/pcm_format.hpp            (kRawFormats)
 *   src/encode.hpp                (kDrcProfiles, kMaxSegmentMs)
 *   src/ac3.hpp                   (kAc3Bitrates, AC3_SYNCWORD)
 *   third_party/libaften/a52.h    (a52_bitratetab declaration)
 *   third_party/libaften/a52enc.c (a52_bitratetab, frame syncword)
 *   third_party/libaften/bitalloc.c (frmsizetab bounds)
 *   third_party/libaften/af10.c   (standalone C front-end)
 * so the C and C++ surfaces cannot drift. Codes are PcmSampleFormat /
 * DynRngProfile values; encode.cpp static_asserts the correspondence and
 * --selftest cross-locks the A/52 tables at run time.
 */
#ifndef AC3SYNCER_CLI_TABLES_H
#define AC3SYNCER_CLI_TABLES_H

/* X(name, PcmSampleFormat code, big_endian) */
#define AC3SYNCER_RAW_FORMAT_LIST(X) \
    X("u8",    0, 0) \
    X("s16le", 1, 0) X("s16be", 1, 1) \
    X("s20le", 2, 0) X("s20be", 2, 1) \
    X("s24le", 3, 0) X("s24be", 3, 1) \
    X("s32le", 4, 0) X("s32be", 4, 1) \
    X("f32le", 5, 0) X("f32be", 5, 1) \
    X("f64le", 6, 0) X("f64be", 6, 1)

/* X(name, DynRngProfile code) */
#define AC3SYNCER_DRC_PROFILE_LIST(X) \
    X("film-light",     0) \
    X("film-standard",  1) \
    X("music-light",    2) \
    X("music-standard", 3) \
    X("speech",         4) \
    X("none",           5)

/* X(bitrate_kbps) — the 19 standard CBR bitrates, ATSC A/52 Table 5.4.
 * Single source for src/ac3.hpp (kAc3Bitrates) and libaften's
 * a52_bitratetab; --selftest keeps the runtime cross-lock. */
#define AC3SYNCER_AC3_BITRATE_LIST(X) \
    X(32) X(40) X(48) X(56) X(64) X(80) X(96) X(112) X(128) \
    X(160) X(192) X(224) X(256) X(320) X(384) X(448) X(512) X(576) X(640)

/* Derived constant expressions (C99 + C++): array sizes, static_assert.
 * COUNT is computed from the X-list itself, so the literal 19 never
 * reappears; frmsizecod codes come in pairs per bitrate (A/52 5.4/5.18). */
/* Helper for COUNT below. Deliberately NOT #undef'd: COUNT is an
 * expression macro, so the helper must be visible at every expansion
 * site (array sizes, static_assert, loop bounds). */
#define AC3SYNCER_AC3_BITRATE_COUNT_ONE(v) +1
#define AC3SYNCER_AC3_BITRATE_COUNT \
    (0 AC3SYNCER_AC3_BITRATE_LIST(AC3SYNCER_AC3_BITRATE_COUNT_ONE))
#define AC3SYNCER_AC3_FRMSIZECOD_COUNT (2 * AC3SYNCER_AC3_BITRATE_COUNT)
#define AC3SYNCER_AC3_FRMSIZECOD_MAX   (AC3SYNCER_AC3_FRMSIZECOD_COUNT - 1)
/* A/52 syncword, big-endian on the wire. */
#define AC3SYNCER_AC3_SYNCWORD 0x0B77
/* Upper bound for --skip-ms / --limit-ms (INT32_MAX). */
#define AC3SYNCER_MAX_SEGMENT_MS 2147483647

#endif /* AC3SYNCER_CLI_TABLES_H */
