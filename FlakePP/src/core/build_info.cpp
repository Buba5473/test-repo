// Flake++ — build_info.cpp
// SPDX-License-Identifier: GPL-3.0-or-later
#include "flakepp/core.hpp"

namespace flakepp {

std::string build_info() {
    std::string s(version_string);
#ifdef FLAKEPP_GIT_HASH
    s += " (git ";
    s += FLAKEPP_GIT_HASH;
    s += ")";
#endif
#ifdef FLAKEPP_BUILD_DATE
    s += " ";
    s += FLAKEPP_BUILD_DATE;
#endif
    return s;
}


// ---------------------------------------------------------------------------
// flakepp::capabilities() — see core.hpp.
// ---------------------------------------------------------------------------

Capabilities capabilities() {
    Capabilities c;

    c.input_formats = {
        {"WAV",            true,  true},
        {"AIFF",           true,  true},
        {"CAF",            true,  true},
        {"FLAC (native)",  true,  true},
        {"Ogg-FLAC",       true,  true},
    };
#ifdef FLAKEPP_HAVE_ALAC
    c.input_formats.push_back({"ALAC (MP4)", false, true});
#endif
#ifdef FLAKEPP_HAVE_WAVPACK
    c.input_formats.push_back({"WavPack", false, true});
#endif
#ifdef FLAKEPP_HAVE_MONKEY
    c.input_formats.push_back({"Monkey's Audio (APE)", false, true, true});
#endif
#ifdef FLAKEPP_HAVE_WMA
    c.input_formats.push_back({"WMA Lossless", false, true, true});
#endif
#ifdef FLAKEPP_HAVE_TTA
    c.input_formats.push_back({"TTA (True Audio)", false, true, true});
#endif
#ifdef FLAKEPP_HAVE_DSD
    c.input_formats.push_back({"DSD (DSF/DFF)", false, true});
#endif

    c.input_formats.push_back({"Shorten (SHN)", false, true, true});
    c.input_formats.push_back({"TAK", false, true, true});
    c.input_formats.push_back({"Bonk", false, true, true});
    c.input_formats.push_back({"AU (Sun/NeXT)", false, true});
    c.input_formats.push_back({"Wave64", false, true});

    c.output_formats = {
        {"FLAC (native)", true, false},
        {"Ogg-FLAC",      true, false},
    };

    c.lossy_features = {
        "noise-shaping", "a-weighting", "spectral-weighting",
        "exhaustive-k", "vad-gate", "psychoacoustic",
        "psychoacoustic-multiscale", "banded-lsb", "mdct-psycho",
        "mdct-vad", "gradient-lsb", "parcor-noise-floor",
        "hybrid-correction",
    };

    c.simd_levels = {"scalar"};
#ifdef FLAKEPP_HAVE_sse41
    c.sse41_compiled = true;
    c.simd_levels.push_back("sse41");
#endif
#ifdef FLAKEPP_HAVE_avx2
    c.avx2_compiled = true;
    c.simd_levels.push_back("avx2");
#endif
#ifdef FLAKEPP_HAVE_avx512
    c.avx512_compiled = true;
    c.simd_levels.push_back("avx512");
#endif
#ifdef FLAKEPP_HAVE_neon
    c.simd_levels.push_back("neon");
#endif
#ifdef FLAKEPP_USE_MIMALLOC
    c.mimalloc = true;
#endif
    #ifdef FLAKEPP_ENABLE_EXTREME_BLOCKSIZE
    c.extreme_blocksize = true;
#endif
    return c;
}


} // namespace flakepp