/**
 * Shared CLI name tables (raw PCM formats, DRC profiles).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * Pure macro lists: no includes, no types, no macro pollution. Consumed by
 *   src/pcm_format.hpp        (kRawFormats)
 *   src/encode.hpp            (kDrcProfiles)
 *   third_party/libaften/af10.c (standalone C front-end)
 * so the C and C++ surfaces cannot drift. Codes are PcmSampleFormat /
 * DynRngProfile values; encode.cpp static_asserts the correspondence.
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

#endif /* AC3SYNCER_CLI_TABLES_H */
