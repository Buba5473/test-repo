/**
 * Aften: A/52 audio encoder
 * Copyright (c) 2006-2007 Justin Ruggles
 *               2006-2007 Prakash Punnoor <prakash@punnoor.de>
 *
 * Based on "The simplest AC3 encoder" from FFmpeg
 * Copyright (c) 2000 Fabrice Bellard.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

/**
 * @file aften.h
 * libaften public header for type definitions
 */

#ifndef AFTEN_TYPES_H
#define AFTEN_TYPES_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Some helpful size constants
 */
enum {
    A52_MAX_CODED_FRAME_SIZE = 3840,
    A52_SAMPLES_PER_FRAME = 1536,
    /* Upper bound for AftenEncParams.quality (VBR mode). */
    A52_MAX_VBR_QUALITY = 1023,
    /* Upper bound for AftenEncParams.bwcode / min_bwcode / max_bwcode. */
    A52_MAX_BWCODE = 60,
/* Maximum channel count (5.1). Single source of truth: a52.h derives
 * A52_MAX_CHANNELS from it and encode.cpp static_asserts against it. */
AFTEN_MAX_CHANNELS = 6
};

/**
 * Aften Encoding Mode
 */
typedef enum {
    AFTEN_ENC_MODE_CBR = 0,
    AFTEN_ENC_MODE_VBR
} AftenEncMode;

/**
 * Floating-Point Data Types
 */
typedef enum {
    FLOAT_TYPE_DOUBLE,
    FLOAT_TYPE_FLOAT
} FloatType;

/**
 * Audio Sample Formats
 */
typedef enum {
    A52_SAMPLE_FMT_U8 = 0,
    A52_SAMPLE_FMT_S16,
    A52_SAMPLE_FMT_S20,
    A52_SAMPLE_FMT_S24,
    A52_SAMPLE_FMT_S32,
    A52_SAMPLE_FMT_FLT,
    A52_SAMPLE_FMT_DBL
} A52SampleFormat;

/**
 * Dynamic Range Profiles
 */
typedef enum {
    DYNRNG_PROFILE_FILM_LIGHT=0,
    DYNRNG_PROFILE_FILM_STANDARD,
    DYNRNG_PROFILE_MUSIC_LIGHT,
    DYNRNG_PROFILE_MUSIC_STANDARD,
    DYNRNG_PROFILE_SPEECH,
    DYNRNG_PROFILE_NONE
} DynRngProfile;

/**
 * Audio Coding Mode (acmod) options
 */
enum {
    A52_ACMOD_DUAL_MONO = 0,
    A52_ACMOD_MONO,
    A52_ACMOD_STEREO,
    A52_ACMOD_3_0,
    A52_ACMOD_2_1,
    A52_ACMOD_3_1,
    A52_ACMOD_2_2,
    A52_ACMOD_3_2
};

/**
 * SIMD instruction sets
 */
typedef struct {
    int mmx;
    int sse;
    int sse2;
    int sse3;
    int ssse3;
    int avx;        /* AVX1 (256-bit float) */
    int fma;        /* FMA3 (used by AVX kernels when present) */
    /* AC3SYNCER-API-RESERVE: ssse3/fma are detected but deliberately unused:
     * FMA contraction would break MDCT bit-exactness against the
     * scalar reference, and no SSSE3 kernel exists yet. */
} AftenSimdInstructions;

/**
 * Performance related parameters
 */
typedef struct {
    /**
     * Number of threads
     * How many threads should be used.
     * Default value is 0, which indicates detecting number of CPUs.
     * Maximum value is MAX_NUM_THREADS (CMake PUBLIC define).
     */
    int n_threads;

    /**
     * Available SIMD instruction sets; shouldn't be modified
     */
    AftenSimdInstructions available_simd_instructions;

    /**
     * Wanted SIMD instruction sets
     */
    AftenSimdInstructions wanted_simd_instructions;
} AftenSystemParams;

/**
 * Parameters which affect encoded audio output
 */
typedef struct {
    /**
     * Bitrate selection mode.
     * AFTEN_ENC_MODE_CBR : constant bitrate
     * AFTEN_ENC_MODE_VBR : variable bitrate
     * default is CBR
     */
    AftenEncMode encoding_mode;

    /**
     * Stereo rematrixing option.
     * Set to 0 to disable stereo rematrixing, 1 to enable it.
     * default is 1
     */
    int use_rematrixing;

    /**
     * Block switching option.
     * Set to 0 to disable block switching, 1 to enable it.
     * default is 0
     */
    int use_block_switching;

    /**
     * DC high-pass filter option.
     * Set to 0 to disable the filter, 1 to enable it.
     * default is 0
     */
    int use_dc_filter;

    /**
     * Bandwidth low-pass filter option.
     * Set to 0 to disable the filter, 1 to enable it.
     * This option cannot be enabled with variable bandwidth mode (bwcode=-2)
     * default is 0
     */
    int use_bw_filter;

    /**
     * LFE low-pass filter option.
     * Set to 0 to disable the filter, 1 to enable it.
     * This limits the LFE bandwidth, and can only be used if the input audio
     * has an LFE channel.
     * default is 0
     */
    int use_lfe_filter;

/**
 * Mains-hum notch (band-stop) filter option.
 * 0 disables it, 1 enables a notch at hum_filter_hz.
 * default is 0
 */
int use_hum_filter;

/**
 * Notch centre frequency in Hz (20..500).
 * Only used when use_hum_filter is non-zero.
 */
int hum_filter_hz;
    /**
    * Notch -3 dB width in Hz (Q = hz / width).
    * 0 selects the default 8 Hz. Exposed as --hum-width.
    */
    int hum_filter_width;

    /**
     * Constant bitrate.
     * This option sets the bitrate for CBR encoding mode.
     * In VBR mode the bitrate is always capped at 640 kbps; the CLI
* rejects --vbr together with --bitrate.
     * It is specified in kbps. Only certain bitrates are valid:
     *   0,  32,  40,  48,  56,  64,  80,  96, 112, 128,
     * 160, 192, 224, 256, 320, 384, 448, 512, 576, 640
     * default is 0
     * For CBR mode, this selects bitrate based on the number of channels.
     * For VBR mode, this sets the maximum bitrate to 640 kbps.
     */
    int bitrate;

    /**
     * VBR Quality.
     * This option sets the target quality for VBR encoding mode.
     * The range is 0 to 1023 and corresponds to the SNR offset.
     * default is 240
     */
    int quality;

    /**
     * Bandwidth code.
     * This option determines the cutoff frequency for encoded bandwidth.
     * 0 to 60 corresponds to a cutoff of 28.5% to 98.8% of the full bandwidth.
     * -1 is used for constant adaptive bandwidth. Aften selects a good value
     *    based on the quality or bitrate parameters.
     * -2 is used for variable adaptive bandwidth. Aften selects a value for
     *    each frame based on the encoding quality level for that frame.
     * default is -1
     */
    int bwcode;

    /**
     * Bit Allocation speed/accuracy
     * This determines how accurate the bit allocation search method is.
     * Set to 0 for better quality
     * Set to 1 for faster encoding
     * default is 0
     */
    int bitalloc_fast;

    /**
     * Exponent Strategy speed/quality
     * This determines whether to use a fixed or adaptive exponent strategy.
     * Set to 0 for adaptive strategy (better quality, slower)
     * Set to 1 for fixed strategy (lower quality, faster)
     */
    int expstr_fast;

    /**
     * Maximum-accuracy exponent strategy.
     * Set to 1 to force strategy set 0 (every block EXP_D15).
     * Mutually exclusive with expstr_fast. Full-bandwidth
     * channels only; LFE always uses set 1 (7 coefficients).
     * default is 0
     */
    int expstr_best;

    /**
     * Dynamic Range Compression profile
     * This determines which DRC profile to use.
     * Film Light:     DYNRNG_PROFILE_FILM_LIGHT
     * Film Standard:  DYNRNG_PROFILE_FILM_STANDARD
     * Music Light:    DYNRNG_PROFILE_MUSIC_LIGHT
     * Music Standard: DYNRNG_PROFILE_MUSIC_STANDARD
     * Speech:         DYNRNG_PROFILE_SPEECH,
     * None:           DYNRNG_PROFILE_NONE
     * default is None
     */
    DynRngProfile dynrng_profile;

    /**
     * Minimum bandwidth code.
     * For use with variable bandwidth mode, this option determines the
     * minimum value for the bandwidth code.
     * default is 0.
     */
    int min_bwcode;

    /**
     * Maximum bandwidth code.
     * For use with variable bandwidth mode, this option determines the
     * maximum value for the bandwidth code.
     * default is 60.
     */
    int max_bwcode;
/**
 * Linear-phase FIR bandwidth filter tap count.
 * 0 selects the default cascaded Butterworth II low-pass. A positive
 * value (forced odd, >=3, <=4096) selects FILTER_ID_FIR instead and is
 * passed through FilterContext.taps. Exposed as --bw-filter-fir.
 * default is 0
 */
int bw_filter_fir_taps;
    /** Order of the bandwidth low-pass: 1 selects FILTER_ID_ONEPOLE
*  (a true first-order Butterworth, -20 dB/decade), 2 (default)
*  the cascaded second-order FILTER_ID_BUTTERWORTH_II
*  (-40 dB/decade). Ignored when bw_filter_fir_taps > 0.
*  Exposed as --bw-filter-order. */
    int bw_filter_order;
    /** Direct Form of the Butterworth bandwidth biquad: 1 = DF-I
     *  (lower coefficient sensitivity in float), 2 (default) = DF-II.
     *  Ignored when bw_filter_fir_taps > 0 or bw_filter_order == 1.
     *  Exposed as --bw-filter-df. */
    int bw_filter_df;
} AftenEncParams;

/**
 * Metadata parameters
 * See the A/52 specification for details regarding the metadata.
 *
 * Every field below is emitted by output_frame_header() and is
 * reachable from the AC3Syncer CLI: --dialnorm, --dialnorm2,
 * --dsurmod, --cmixlev, --surmixlev, --dmixmod, --ltrt-*, --loro-*,
 * --dsurexmod, --dheadphonmod, --adconvtyp, --copyright, --origbs,
 * --bsid. Setting xbsi1e/xbsi2e also selects bsid=6.
 * --repair inherits all of them from the source frame (silence.cpp).
 */

typedef struct {
    /** Center mix level */
    int cmixlev;

    /** Surround mix level */
    int surmixlev;

    /** Dolby(R) Surround mode */
    int dsurmod;

    /** Dialog normalization */
    int dialnorm;

    /** Extended bit stream info 1 exists */
    int xbsi1e;

    /** Preferred downmix mode */
    int dmixmod;

    /** LtRt center mix level */
    int ltrtcmixlev;

    /** LtRt surround mix level */
    int ltrtsmixlev;

    /** LoRo center mix level */
    int lorocmixlev;

    /** LoRo surround mix level */
    int lorosmixlev;

    /** Extended bit stream info 2 exists */
    int xbsi2e;

    /** Dolby(R) Surround EX mode */
    int dsurexmod;

    /** Dolby(R) Headphone mode */
    int dheadphonmod;

    /** A/D converter type */
    int adconvtyp;

    /** Dialog normalization of the second program of a dual-mono
     *  (acmod = 0) stream. 0 means "mirror dialnorm", which is what
     *  single-program callers want; set it explicitly to preserve a
     *  source whose two programs differ. */
    int dialnorm2;
    /** Language code present (syncinfo). Inherited by --repair. */
    int langcode;
    /** Language code, 0..255. */
    int langcod;
    /** Audio production info present. */
    int audprodie;
    /** Mixing level, 0..31. */
    int mixlevel;
    /** Room type, 0..3. */
    int roomtyp;
    /** Second program of a dual-mono (acmod = 0) stream. Ignored
     *  for every other acmod. */
    int langcode2;
    int langcod2;
    int audprodie2;
    int mixlevel2;
    int roomtyp2;
    /** Copyright bit (syncinfo). Default 0. */
    int copyrightb;
    /** Original bit stream flag (syncinfo). Default 1. */
    int origbs;
/** Explicit bit stream id (6 or 8). 8 = normal AC-3 syntax;
 *  6 selects the alternate bit stream syntax even when both xbsi
 *  flags are 0. Values other than 6/8 are treated as 8. */
int bsid;
} AftenMetadata;

/**
 * Values in this structure are updated by Aften during encoding.
 * They give information about the previously encoded frame.
 */
typedef struct {
    int quality;
    int bit_rate;
    int bwcode;
} AftenStatus;

/**
 * libaften public encoding context
 */
typedef struct {
    AftenEncParams params;
    AftenMetadata meta;
    AftenStatus status;
    AftenSystemParams system;

    /**
     * Verbosity level.
     * 0 is quiet mode. 1 and 2 are more verbose.
     * default is 1
     */
    int verbose;

    /**
     * Total number of channels in the input stream.
     */
    int channels;

    /**
     * Audio coding mode (channel configuration).
     * There are utility functions to set this if you don't know the proper
     * value.
     */
    int acmod;

/**
* Bit stream mode (bsmod, 0..7). 0 = complete main audio service.
*/
int bsmod;

    /**
     * Indicates that there is an LFE channel present.
     * There are utility functions to set this if you don't know the proper
     * value.
     */
    int lfe;

    /**
     * Audio sample rate in Hz
     */
    int samplerate;

    /**
     * Audio sample format
     * default: A52_SAMPLE_FMT_S16
     */
    A52SampleFormat sample_format;

    /**
     * Used internally by the encoder. The user should leave this alone.
     * It is allocated in aften_encode_init and free'd in aften_encode_close.
     */
    void *private_context;
} AftenContext;

#if defined(__cplusplus)
}
#endif

#endif /* AFTEN_TYPES_H */