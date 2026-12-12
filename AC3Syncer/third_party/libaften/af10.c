/**
 * af10 — standalone A/52 (AC-3) encoder built on the bundled libaften fork.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 * Copyright (C) 2024 AC3Syncer contributors
 *
 * Links ONLY libaften and its bundled PCM reader: no C++, no AC3Syncer
 * modules. This is the reference front-end proving the fork is
 * self-contained and relinkable (LGPL-2.1 §6). The full-featured C++
 * pipeline is src/encode.cpp (AC3Syncer --encode); both share the raw
 * format / DRC name tables through cli_tables.h.
 *
 * Limitation (by design, kept C-simple): paths use the process ANSI code
 * page. AC3Syncer --encode handles UTF-8 paths and atomic replacement.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <errno.h>
#ifdef _WIN32
#  include <fcntl.h>
#  include <io.h>
#endif
#include "aften.h"
#include "pcm/pcm.h"
#include "cli_tables.h"

#ifndef MAX_NUM_THREADS
#  define MAX_NUM_THREADS 32
#endif

typedef struct {
    int bitrate, vbr, quality, quality_seen, threads, no_simd;
    int drc, dialnorm, bsmod, bsid, bwcode, min_bwcode, max_bwcode;
    int dc, bw, lfe, bswitch, alloc_fast, exp_fast, exp_best, rematrix;
    int fir, order, df, hum, hum_width;
    int raw_fmt, raw_be, raw_ch, raw_rate, raw_mpeg;
    int verbose;
    long long skip_ms, limit_ms;
    const char *in, *out;
} Af10Opts;

typedef struct { const char *name; int code; int be; } Af10Raw;
static const Af10Raw af10_raw[] = {
#define AF10_RAW(n, c, be) { n, c, be },
    AC3SYNCER_RAW_FORMAT_LIST(AF10_RAW)
#undef AF10_RAW
};

typedef struct { const char *name; int code; } Af10Drc;
static const Af10Drc af10_drc[] = {
#define AF10_DRC(n, c) { n, c },
    AC3SYNCER_DRC_PROFILE_LIST(AF10_DRC)
#undef AF10_DRC
};

/* Registry-driven parsing, same idiom as cli.cpp (kBoolOpts/kValueOpts). */
typedef struct { const char *name; size_t off; int value; } Af10Bool;
static const Af10Bool af10_bools[] = {
    { "--vbr",             offsetof(Af10Opts, vbr),        1 },
    { "--cbr",             offsetof(Af10Opts, vbr),        0 },
    { "--no-simd",         offsetof(Af10Opts, no_simd),    1 },
    { "--dc-filter",       offsetof(Af10Opts, dc),         1 },
    { "--bw-filter",       offsetof(Af10Opts, bw),         1 },
    { "--lfe-filter",      offsetof(Af10Opts, lfe),        1 },
    { "--block-switching", offsetof(Af10Opts, bswitch),    1 },
    { "--bitalloc-fast",   offsetof(Af10Opts, alloc_fast), 1 },
    { "--expstr-fast",     offsetof(Af10Opts, exp_fast),   1 },
    { "--expstr-best",     offsetof(Af10Opts, exp_best),   1 },
    { "--no-rematrixing",  offsetof(Af10Opts, rematrix),   0 },
};

typedef struct {
    const char *name; size_t off; int is_ll; long long lo, hi;
} Af10Int;
static const Af10Int af10_ints[] = {
    { "--bitrate",        offsetof(Af10Opts, bitrate),      0, 0, 640 },
    { "-b",               offsetof(Af10Opts, bitrate),      0, 0, 640 },
    { "--quality",        offsetof(Af10Opts, quality),      0, 0, 1023 },
    { "-q",               offsetof(Af10Opts, quality),      0, 0, 1023 },
    { "--threads",        offsetof(Af10Opts, threads),      0, 0, MAX_NUM_THREADS },
    { "-t",               offsetof(Af10Opts, threads),      0, 0, MAX_NUM_THREADS },
    { "--dialnorm",       offsetof(Af10Opts, dialnorm),     0, 1, 31 },
    { "--bsmod",          offsetof(Af10Opts, bsmod),        0, 0, 7 },
    { "--bsid",           offsetof(Af10Opts, bsid),         0, 6, 8 },
    { "--bwcode",         offsetof(Af10Opts, bwcode),       0, -2, 60 },
    { "--min-bwcode",     offsetof(Af10Opts, min_bwcode),   0, 0, 60 },
    { "--max-bwcode",     offsetof(Af10Opts, max_bwcode),   0, 0, 60 },
    { "--bw-filter-fir",  offsetof(Af10Opts, fir),          0, 0, 4096 },
    { "--bw-filter-order",offsetof(Af10Opts, order),        0, 1, 2 },
    { "--bw-filter-df",   offsetof(Af10Opts, df),           0, 1, 2 },
    { "--hum-filter",     offsetof(Af10Opts, hum),          0, 0, 500 },
    { "--hum-width",      offsetof(Af10Opts, hum_width),    0, 0, 1000 },
    { "--raw-channels",   offsetof(Af10Opts, raw_ch),       0, 1, 6 },
    { "--raw-rate",       offsetof(Af10Opts, raw_rate),     0, 32000, 48000 },
    { "--skip-ms",        offsetof(Af10Opts, skip_ms),      1, 0, AC3SYNCER_MAX_SEGMENT_MS },
    { "--limit-ms",       offsetof(Af10Opts, limit_ms),     1, 0, AC3SYNCER_MAX_SEGMENT_MS },
};

static int af10_bad(const char *what, const char *v)
{
    fprintf(stderr, "af10: %s%s%s\n", what, v ? ": " : "", v ? v : "");
    fprintf(stderr, "try 'af10 --help'\n");
    return 2;
}

static int af10_int(const char *s, long long lo, long long hi, long long *out)
{
    char *end = NULL;
    long long v;
    if (!s || !*s) return 0;
    errno = 0;
    v = strtoll(s, &end, 10);
    if (errno || end == s || *end || v < lo || v > hi) return 0;
    *out = v;
    return 1;
}

static void af10_defaults(Af10Opts *o)
{
    memset(o, 0, sizeof(*o));
    o->quality = 240;
    o->drc = DYNRNG_PROFILE_NONE;
    o->dialnorm = 31;
    o->bsid = 8;
    o->bwcode = -1;
    o->max_bwcode = A52_MAX_BWCODE;
    o->rematrix = 1;
    o->order = 2;
    o->df = 2;
    o->raw_fmt = PCM_SAMPLE_FMT_S16;
    o->raw_be = PCM_BYTE_ORDER_LE;
}

static void af10_usage(FILE *st)
{
    size_t i;
    fputs(
"af10 — standalone AC-3 encoder (bundled libaften fork)\n"
"\n"
"Usage: af10 [options] <input.wav|-> <output.ac3>\n"
"\n"
"  -b, --bitrate <kbps>    CBR bitrate (0 = auto per channel count)\n"
"  -q, --quality <0..1023> VBR quality (implies --vbr)\n"
"      --vbr / --cbr       bitrate mode\n"
"  -t, --threads <0..32>   encoder threads (0 = auto)\n"
"      --no-simd           disable runtime SIMD dispatch\n"
"      --drc <profile>     none, film-light, film-standard,\n"
"                          music-light, music-standard, speech\n"
"      --dialnorm <1..31>  dialog normalization\n"
"      --bsmod <0..7>      bit stream mode\n"
"      --bsid <6|8>        6 = alternate syntax, 8 = normal\n"
"      --bwcode <-2..60>   bandwidth code (-1 adaptive, -2 variable)\n"
"      --min-bwcode / --max-bwcode <0..60>\n"
"      --dc-filter --bw-filter --lfe-filter --block-switching\n"
"      --bw-filter-fir <3..4096>  --bw-filter-order <1|2>  --bw-filter-df <1|2>\n"
"      --hum-filter <Hz> --hum-width <Hz>\n"
"      --bitalloc-fast --expstr-fast --expstr-best --no-rematrixing\n"
"      --raw-format <fmt> --raw-channels <n> --raw-rate <hz>\n"
"      --raw-order <wav|mpeg>   (raw PCM only)\n"
"      --skip-ms <n> --limit-ms <n>\n"
"  -v, --verbose           progress on stderr\n"
"  -h, --help              this help\n"
"      --version           version / float precision / SIMD\n"
"\n"
"Raw formats: ", st);
    for (i = 0; i < sizeof(af10_raw) / sizeof(af10_raw[0]); ++i)
        fprintf(st, "%s%s", i ? ", " : "", af10_raw[i].name);
    fputs("\n", st);
}

static void af10_version(void)
{
    AftenContext s;
    const AftenSimdInstructions *a;
    aften_set_defaults(&s);
    a = &s.system.available_simd_instructions;
    printf("af10 (libaften %s)\n", aften_get_version());
    printf("float: %s\n",
           aften_get_float_type() == FLOAT_TYPE_DOUBLE ? "double" : "float");
    printf("simd:%s%s%s%s%s%s%s\n",
           a->mmx ? " mmx" : "", a->sse ? " sse" : "", a->sse2 ? " sse2" : "",
           a->sse3 ? " sse3" : "", a->ssse3 ? " ssse3" : "",
           a->avx ? " avx" : "", a->fma ? " fma" : "");
}

int main(int argc, char **argv)
{
    Af10Opts o;
    const char *pos[2] = { NULL, NULL };
    int npos = 0, i, rc = 1, k;
    FILE *fin = NULL, *fout = NULL;
    PcmFile pf;
    AftenContext s;
    int acmod = -1, lfe = -1, wide, read_fmt, ch, rate;
    A52SampleFormat a52_fmt;
    size_t sample_bytes;
    unsigned char *buf = NULL;
    unsigned char frame[A52_MAX_CODED_FRAME_SIZE];
    unsigned long long frames = 0, total = 0;
    double duration;
    void (*remap)(void *, int, int, A52SampleFormat, int);

    af10_defaults(&o);
    for (i = 1; i < argc; ++i) {
        const char *a = argv[i];
        int matched = 0;
        if (!strcmp(a, "--")) {
            for (++i; i < argc; ++i) {
                if (npos >= 2) return af10_bad("too many files", argv[i]);
                pos[npos++] = argv[i];
            }
            break;
        }
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) { af10_usage(stdout); return 0; }
        if (!strcmp(a, "--version")) { af10_version(); return 0; }
        if (!strcmp(a, "-v") || !strcmp(a, "--verbose")) { o.verbose = 1; continue; }

        for (k = 0; k < (int)(sizeof(af10_bools) / sizeof(af10_bools[0])); ++k) {
            if (strcmp(a, af10_bools[k].name)) continue;
            *(int *)((char *)&o + af10_bools[k].off) = af10_bools[k].value;
            matched = 1; break;
        }
        if (matched) continue;

        for (k = 0; k < (int)(sizeof(af10_ints) / sizeof(af10_ints[0])); ++k) {
            long long n;
            if (strcmp(a, af10_ints[k].name)) continue;
            if (++i >= argc || !af10_int(argv[i], af10_ints[k].lo,
                                         af10_ints[k].hi, &n))
                return af10_bad(a, i < argc ? argv[i] : NULL);
            if (af10_ints[k].is_ll)
                *(long long *)((char *)&o + af10_ints[k].off) = n;
            else
                *(int *)((char *)&o + af10_ints[k].off) = (int)n;
            if (af10_ints[k].off == offsetof(Af10Opts, quality)) o.quality_seen = 1;
            matched = 1; break;
        }
        if (matched) continue;

        if (!strcmp(a, "--drc") || !strcmp(a, "--raw-format")
            || !strcmp(a, "--raw-order")) {
            const char *v;
            size_t j;
            if (++i >= argc) return af10_bad(a, NULL);
            v = argv[i];
            if (!strcmp(a, "--drc")) {
                for (j = 0; j < sizeof(af10_drc) / sizeof(af10_drc[0]); ++j)
                    if (!strcmp(v, af10_drc[j].name)) { o.drc = af10_drc[j].code; break; }
                if (j == sizeof(af10_drc) / sizeof(af10_drc[0]))
                    return af10_bad(a, v);
            } else if (!strcmp(a, "--raw-format")) {
                for (j = 0; j < sizeof(af10_raw) / sizeof(af10_raw[0]); ++j)
                    if (!strcmp(v, af10_raw[j].name)) {
                        o.raw_fmt = af10_raw[j].code;
                        o.raw_be  = af10_raw[j].be;
                        break;
                    }
                if (j == sizeof(af10_raw) / sizeof(af10_raw[0]))
                    return af10_bad(a, v);
            } else {
                if (!strcmp(v, "wav")) o.raw_mpeg = 0;
                else if (!strcmp(v, "mpeg")) o.raw_mpeg = 1;
                else return af10_bad(a, v);
            }
            continue;
        }
        if (a[0] == '-' && a[1]) return af10_bad("unknown option", a);
        if (npos >= 2) return af10_bad("too many files", a);
        pos[npos++] = a;
    }
    if (npos != 2) return af10_bad("expected <input> and <output>", NULL);
    o.in = pos[0]; o.out = pos[1];
    if (o.quality_seen) o.vbr = 1;
    if (o.vbr && o.bitrate) return af10_bad("--vbr conflicts with --bitrate", NULL);
    if (o.exp_fast && o.exp_best) return af10_bad("--expstr-fast conflicts with --expstr-best", NULL);
    if (o.bwcode == -2 && o.vbr) return af10_bad("--bwcode -2 conflicts with --vbr", NULL);
    if (o.hum_width && !o.hum) return af10_bad("--hum-width requires --hum-filter", NULL);
    if (o.bsid != 6 && o.bsid != 8) return af10_bad("--bsid must be 6 or 8", NULL);

    if (!strcmp(o.in, "-")) {
#ifdef _WIN32
        if (_setmode(_fileno(stdin), _O_BINARY) == -1) {
            fprintf(stderr, "af10: cannot switch stdin to binary\n"); return 1;
        }
#endif
        fin = stdin;
    } else if (!(fin = fopen(o.in, "rb"))) {
        fprintf(stderr, "af10: cannot open '%s'\n", o.in); return 1;
    }

    wide = (aften_get_float_type() == FLOAT_TYPE_DOUBLE);
    read_fmt = wide ? PCM_SAMPLE_FMT_DBL : PCM_SAMPLE_FMT_FLT;
    a52_fmt  = wide ? A52_SAMPLE_FMT_DBL : A52_SAMPLE_FMT_FLT;
    sample_bytes = wide ? sizeof(double) : sizeof(float);

    memset(&pf, 0, sizeof(pf));
    pf.raw_format     = o.raw_fmt;
    pf.raw_channels   = o.raw_ch;
    pf.raw_rate       = o.raw_rate;
    pf.raw_byte_order = o.raw_be;
    if (pcmfile_init(&pf, fin, read_fmt, PCM_FORMAT_UNKNOWN) != 0) {
        fprintf(stderr, "af10: cannot read input\n"); goto done;
    }
    ch = pf.channels; rate = pf.sample_rate;
    if (rate != 32000 && rate != 44100 && rate != 48000) {
        fprintf(stderr, "af10: unsupported sample rate %d Hz\n", rate); goto done;
    }
    if (ch < 1 || ch > AFTEN_MAX_CHANNELS) {
        fprintf(stderr, "af10: unsupported channel count %d\n", ch); goto done;
    }
    if (aften_wav_channels_to_acmod(ch, pf.ch_mask, &acmod, &lfe) != 0) {
        fprintf(stderr, "af10: cannot map %d channels to acmod\n", ch); goto done;
    }
    if (o.verbose) pcmfile_print(&pf, stderr);
    if (o.skip_ms && pcmfile_seek_time_ms(&pf, o.skip_ms, PCM_SEEK_SET) != 0) {
        fprintf(stderr, "af10: seek failed\n"); goto done;
    }

    aften_set_defaults(&s);
    s.samplerate = rate; s.channels = ch;
    s.acmod = acmod; s.lfe = lfe;
    s.sample_format = a52_fmt;
    s.verbose = o.verbose ? 1 : 0;
    s.system.n_threads = o.threads;
    s.bsmod = o.bsmod;
    s.params.encoding_mode = o.vbr ? AFTEN_ENC_MODE_VBR : AFTEN_ENC_MODE_CBR;
    s.params.bitrate = o.bitrate;
    s.params.quality = o.quality;
    s.params.dynrng_profile = (DynRngProfile)o.drc;
    s.params.bwcode = o.bwcode;
    s.params.min_bwcode = o.min_bwcode;
    s.params.max_bwcode = o.max_bwcode;
    s.params.use_dc_filter = o.dc;
    s.params.use_bw_filter = o.bw || o.fir > 0;
    s.params.use_lfe_filter = o.lfe;
    s.params.use_block_switching = o.bswitch;
    s.params.bw_filter_fir_taps = o.fir;
    s.params.bw_filter_order = o.order;
    s.params.bw_filter_df = o.df;
    s.params.use_hum_filter = o.hum ? 1 : 0;
    s.params.hum_filter_hz = o.hum;
    s.params.hum_filter_width = o.hum_width;
    s.params.bitalloc_fast = o.alloc_fast;
    s.params.expstr_fast = o.exp_fast;
    s.params.expstr_best = o.exp_best;
    s.params.use_rematrixing = o.rematrix;
    s.meta.dialnorm = o.dialnorm;
    s.meta.bsid = o.bsid;
    if (o.no_simd)
        memset(&s.system.wanted_simd_instructions, 0,
               sizeof(s.system.wanted_simd_instructions));
    if (aften_encode_init(&s) != 0) {
        fprintf(stderr, "af10: encoder init failed\n");
        aften_encode_close(&s); goto done;
    }

    if (!(fout = fopen(o.out, "wb"))) {
        fprintf(stderr, "af10: cannot create '%s'\n", o.out);
        aften_encode_close(&s); goto done;
    }
    buf = (unsigned char *)malloc((size_t)A52_SAMPLES_PER_FRAME
                                  * (size_t)ch * sample_bytes);
    if (!buf) {
        fprintf(stderr, "af10: out of memory\n");
        aften_encode_close(&s); goto done;
    }
    remap = (o.raw_mpeg && pf.file_format == PCM_FORMAT_RAW)
          ? aften_remap_mpeg_to_a52 : aften_remap_wav_to_a52;

    {
        unsigned long long limit = 0;
        if (o.limit_ms) {
            const uint64_t now = pcmfile_position(&pf);
            limit = now + (unsigned long long)o.limit_ms * (unsigned)rate / 1000u;
        }
        for (;;) {
            int want = A52_SAMPLES_PER_FRAME, got, n;
            if (limit) {
                const uint64_t now = pcmfile_position(&pf);
                if (now >= limit) break;
                if (limit - now < (uint64_t)want) want = (int)(limit - now);
            }
            got = pcmfile_read_samples(&pf, buf, want);
            if (got < 0) { fprintf(stderr, "af10: read error\n"); break; }
            if (got == 0) break;
            if (got < A52_SAMPLES_PER_FRAME)
                memset(buf + (size_t)got * (size_t)ch * sample_bytes, 0,
                       (size_t)(A52_SAMPLES_PER_FRAME - got) * (size_t)ch * sample_bytes);
            remap(buf, A52_SAMPLES_PER_FRAME, ch, a52_fmt, acmod);
            n = aften_encode_frame(&s, frame, buf);
            if (n < 0) { fprintf(stderr, "af10: encode error\n"); break; }
            if (n > 0) {
                if (fwrite(frame, 1, (size_t)n, fout) != (size_t)n) {
                    fprintf(stderr, "af10: write error\n"); break;
                }
                total += (unsigned)n; ++frames;
                if (o.verbose && frames % 100 == 0)
                    fprintf(stderr, "  encoded %llu frames\n", frames);
            }
            if (got < want) break;
        }
        for (;;) {                     /* drain the threaded pipeline */
            const int n = aften_encode_frame(&s, frame, NULL);
            if (n <= 0) break;
            if (fwrite(frame, 1, (size_t)n, fout) != (size_t)n) break;
            total += (unsigned)n; ++frames;
        }
    }
    aften_encode_close(&s);
    if (frames == 0) { fprintf(stderr, "af10: no frames encoded\n"); goto done; }
    if (fflush(fout) != 0 || ferror(fout)) {
        fprintf(stderr, "af10: write flush failed\n"); goto done;
    }
    duration = (double)frames * A52_SAMPLES_PER_FRAME / (double)rate;
    printf("encoded frames: %llu\n", frames);
    printf("duration:       %.3f s\n", duration);
    printf("bitrate:        %u kbps\n",
           (unsigned)((double)total * 8.0 / duration / 1000.0));
    rc = 0;

done:
    free(buf);
    if (fout) fclose(fout);
    pcmfile_close(&pf);
    if (fin && fin != stdin) fclose(fin);
    return rc;
}
