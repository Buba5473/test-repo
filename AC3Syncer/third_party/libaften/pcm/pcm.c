/**
 * Aften: A/52 audio encoder
 * Copyright (c) 2006 Justin Ruggles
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
 * @file pcm.c
 * raw PCM decoder
 */

#include "common.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>

#include "pcm.h"

/* 64-bit file positioning. long is 32-bit on Win32/Win64 and on 32-bit
 * POSIX, so plain fseek()/ftell() silently truncate multi-gigabyte WAV
 * inputs. Fall back to the 32-bit API only where nothing better exists. */
#if defined(_WIN32)
#  define pcm_fseek(fp, off, wh) _fseeki64((fp), (off), (wh))
#  define pcm_ftell(fp)          _ftelli64((fp))
#elif defined(HAVE_FSEEKO)
#  define pcm_fseek(fp, off, wh) fseeko((fp), (off), (wh))
#  define pcm_ftell(fp)          ftello((fp))
#else
#  define pcm_fseek(fp, off, wh) fseek((fp), (long)(off), (wh))
#  define pcm_ftell(fp)          ((int64_t)ftell((fp)))
#endif

int
pcmfile_seek_set(PcmFile *pf, uint64_t dest)
{
    FILE *fp = pf->io.fp;
    uint64_t offset;
    uint8_t buf[16384]; /* match BYTEIO_BUFFER_SIZE: fewer copy rounds */

    if(pf->seekable) {
        if(pcm_fseek(fp, (int64_t)dest, SEEK_SET)) return -1;
        byteio_flush(&pf->io);
        pf->filepos = dest;
        return 0;
    }

    if(dest < pf->filepos) {
        fprintf(stderr, "error: backward seeking is not possible on this stream");
        return -1;
    }
    offset = dest - pf->filepos;
    while(offset > 0) {
        const int want = (offset > sizeof(buf)) ? (int)sizeof(buf) : (int)offset;
        const int got  = byteio_read(buf, want, &pf->io);
        if(got <= 0) return -1;
        pf->filepos += (uint64_t)got;
        offset      -= (uint64_t)got;
        if(got < want) return -1;
    }
    return 0;
}

int
pcmfile_init(PcmFile *pf, FILE *fp, enum PcmSampleFormat read_format,
             int file_format)
{
    int i;

    if(pf == NULL || fp == NULL) {
        fprintf(stderr, "null input to pcmfile_init()\n");
        return -1;
    }

    pf->read_to_eof = 0;
pf->read_buffer = NULL;
pf->read_buffer_size = 0;
    pf->file_format = file_format;
    pf->read_format = read_format;

    // attempt to get file size
    pf->file_size = 0;
    pf->seekable = 0;
#ifdef _WIN32
    // in Windows, don't try to detect seeking support for stdin
    if(fp != stdin) {
        pf->seekable = !pcm_fseek(fp, 0, SEEK_END);
    }
#else
    pf->seekable = !pcm_fseek(fp, 0, SEEK_END);
#endif
    if(pf->seekable) {
        const int64_t fs = pcm_ftell(fp);
        if(fs < 0) {
            fprintf(stderr, "Warning, unsupported file size.\n");
            pf->file_size = 0;
        } else {
            pf->file_size = (uint64_t)fs;
        }
        pcm_fseek(fp, 0, SEEK_SET);
    }
    pf->filepos = 0;
    if(byteio_init(&pf->io, fp)) {
        fprintf(stderr, "error initializing byte buffer\n");
        return -1;
    }

    // detect file format if not specified by the user
    if(pf->file_format == PCM_FORMAT_UNKNOWN) {
        uint8_t probe_data[12] = {0};
        int probe_scores[2] = {0, 0}, probe_max;
        byteio_peek(probe_data, 12, &pf->io);
        probe_max = 0;
        for(i=0; i<2; i++) {
            switch(i) {
                case PCM_FORMAT_RAW:
                    probe_scores[i] = pcmfile_probe_raw(probe_data, 12);
                    break;
                case PCM_FORMAT_WAVE:
                    probe_scores[i] = pcmfile_probe_wave(probe_data, 12);
                    break;
            }
            if(probe_scores[i] > probe_scores[probe_max])
                probe_max = i;
        }
        pf->file_format = probe_max;
    }

    // initialize format
    switch(pf->file_format) {
        case PCM_FORMAT_RAW:
            if(pcmfile_init_raw(pf))
                return -1;
            break;
        case PCM_FORMAT_WAVE:
            if(pcmfile_init_wave(pf))
                return -1;
            break;
        default:
            fprintf(stderr, "unknown file format\n");
            return -1;
    }

    return 0;
}

void
pcmfile_close(PcmFile *pf)
{
    byteio_close(&pf->io);
    if(pf->read_buffer) {
        free(pf->read_buffer);
        pf->read_buffer = NULL;
        pf->read_buffer_size = 0;
    }
}

int
pcmfile_read_samples(PcmFile *pf, void *output, int num_samples)
{
    uint8_t *buffer;
    uint8_t *read_buffer;
    uint32_t bytes_needed, buffer_size;
    int nr, i, j, bps, nsmp;

    // check input and limit number of samples
    if(pf == NULL || pf->io.fp == NULL || output == NULL || pf->fmt_convert == NULL) {
        fprintf(stderr, "null input to pcmfile_read_samples()\n");
        return -1;
    }
    if(pf->block_align <= 0) {
        fprintf(stderr, "invalid block_align\n");
        return -1;
    }
    num_samples = MIN(num_samples, PCM_MAX_READ);
    if(num_samples <= 0) return 0;

    // calculate number of bytes to read, being careful not to read past
    // the end of the data chunk
/* 64-bit product: a damaged WAV (huge block_align) must not overflow
* uint32 and under-allocate the read buffer (heap overflow). */
if ((uint64_t)pf->block_align * (uint64_t)num_samples > UINT32_MAX)
return -1;
bytes_needed = pf->block_align * num_samples;
    if(!pf->read_to_eof) {
            const uint64_t data_end = pf->data_start + pf->data_size;
            if(pf->filepos >= data_end)
                return 0;
            if((pf->filepos + bytes_needed) >= data_end) {
                bytes_needed = (uint32_t)(data_end - pf->filepos);
                num_samples = bytes_needed / pf->block_align;
            }
        }

if(num_samples <= 0) return 0;

    // allocate temporary buffer for raw input data
    bps = pf->block_align / pf->channels;if (bps == 3 && (uint64_t)num_samples * 4u * (uint64_t)pf->channels > UINT32_MAX)
return -1;
buffer_size = (bps != 3) ? bytes_needed : num_samples * sizeof(int32_t) * pf->channels;
    if(buffer_size > pf->read_buffer_size) {
        uint8_t *nb = realloc(pf->read_buffer, buffer_size);
        if(!nb) {
            fprintf(stderr, "error allocating read buffer\n");
            return -1;
        }
        pf->read_buffer = nb;
        pf->read_buffer_size = buffer_size;
    }
    buffer = pf->read_buffer;
    read_buffer = buffer + (buffer_size - bytes_needed);

    // read raw audio samples from input stream into temporary buffer
    nr = byteio_read(read_buffer, bytes_needed, &pf->io);
    if (nr <= 0) { return ferror(pf->io.fp) ? -1 : nr; }
    pf->filepos += nr;
    nr /= pf->block_align;
    nsmp = nr * pf->channels;

    // do any necessary conversion based on source_format and read_format.
    // also do byte swapping when necessary based on source audio and system
    // byte orders.
        /* Byte-order normalisation.
     *
     * pf->order is known at runtime, and be2me_ / le2me_ already express
     * "swap iff source order != host order", so one runtime choice replaces
     * the four #ifdef WORDS_BIGENDIAN blocks that used to live here (and
     * fixes big-endian f64, which was never swapped on any host).
     * memcpy keeps every access aligned and avoids type-punning through an
     * incompatible lvalue; pcm.c is additionally built with
     * -fno-strict-aliasing because the conversion kernels below read the
     * same buffer as int16/int32/float/double depending on the source. */
    switch (bps) {
    case 1:
        /* u8 has no byte order */
        break;
    case 2:
        for(i=0; i<nsmp; i++) {
            uint16_t v;
            memcpy(&v, buffer + (size_t)i * 2, sizeof(v));
            v = (pf->order == PCM_BYTE_ORDER_BE) ? be2me_16(v) : le2me_16(v);
            memcpy(buffer + (size_t)i * 2, &v, sizeof(v));
        }
        break;
    case 3:
    {
        const int unused_bits = 32 - pf->bit_width;
        /* 24-bit samples are expanded to int32 in place: exactly three
         * bytes are read per sample, so the write cursor (4*j) never
         * overtakes the read cursor (nsmp + 3*j). The shift is done on
         * an unsigned value — left-shifting a negative int32 is UB. */
        for(i=0,j=0; j<nsmp; i+=3,j++) {
            uint32_t u;
            int32_t v;
            if(pf->order == PCM_BYTE_ORDER_BE) {
                u = ((uint32_t)read_buffer[i] << 16)
                  | ((uint32_t)read_buffer[i+1] << 8)
                  |  (uint32_t)read_buffer[i+2];
            } else {
                u =  (uint32_t)read_buffer[i]
                  | ((uint32_t)read_buffer[i+1] << 8)
                  | ((uint32_t)read_buffer[i+2] << 16);
            }
            v = (int32_t)(u << unused_bits) >> unused_bits;
            memcpy(buffer + (size_t)j * 4, &v, sizeof(v));
        }
        break;
    }
    case 4:
        for(i=0; i<nsmp; i++) {
            uint32_t v;
            memcpy(&v, buffer + (size_t)i * 4, sizeof(v));
            v = (pf->order == PCM_BYTE_ORDER_BE) ? be2me_32(v) : le2me_32(v);
            memcpy(buffer + (size_t)i * 4, &v, sizeof(v));
        }
        break;
    default:
        for(i=0; i<nsmp; i++) {
            uint64_t v;
            memcpy(&v, buffer + (size_t)i * 8, sizeof(v));
            v = (pf->order == PCM_BYTE_ORDER_BE) ? be2me_64(v) : le2me_64(v);
            memcpy(buffer + (size_t)i * 8, &v, sizeof(v));
        }
        break;
    }

    pf->fmt_convert(output, buffer, nsmp);
/* buffer persists in PcmFile; released by pcmfile_close() */
return nr;
}

int
pcmfile_seek_samples(PcmFile *pf, int64_t offset, int whence)
{
    int64_t byte_offset;
    uint64_t newpos, fpos, dst, dsz;

    if(pf == NULL || pf->io.fp == NULL) return -1;
    if(pf->block_align <= 0) return -1;
    if(pf->filepos < pf->data_start) return -1;
    if(pf->data_size == 0) {
        int64_t target;
        uint64_t cur;
        if(!pf->read_to_eof) return 0;
        if(whence == PCM_SEEK_END) return -1;
        cur = pcmfile_position(pf);
        if(cur == (uint64_t)-1) return -1;
        target = (whence == PCM_SEEK_SET) ? offset
                                          : (int64_t)cur + offset;
        if(target < 0 || (uint64_t)target < cur) return -1;
        return pcmfile_seek_set(pf, pf->data_start
                                   + (uint64_t)target * pf->block_align);
    }

    fpos = pf->filepos;
    dst = pf->data_start;
    dsz = pf->data_size;
    dsz -= dsz % (uint64_t)pf->block_align;
    /* offset * block_align не должен переполнять int64_t. */
if(offset > (int64_t)(INT64_MAX / pf->block_align) ||
offset < (int64_t)(INT64_MIN / pf->block_align))
return -1;
byte_offset = offset * pf->block_align;

    // calculate new destination within file
    switch(whence) {
case PCM_SEEK_SET:
newpos = dst + CLIP(byte_offset, 0, (int64_t)dsz);
break;
case PCM_SEEK_CUR: {
uint64_t cur = (fpos > dst) ? (fpos - dst) : 0u;
if(cur > dsz) cur = dsz;
if(byte_offset < 0) {
/* -(INT64_MIN) непредставим: считаем модуль без переполнения. */
const uint64_t back = (uint64_t)(-(byte_offset + 1)) + 1u;
newpos = dst + ((back >= cur) ? 0u : cur - back);
} else {
const uint64_t fwd = (uint64_t)byte_offset;
newpos = dst + ((fwd >= dsz - cur) ? dsz : cur + fwd);
}
break;
}
case PCM_SEEK_END: {
/* fseek semantics: a negative offset steps back from the end. */
const uint64_t back = (byte_offset < 0)
? (uint64_t)(-(byte_offset + 1)) + 1u : 0u;
newpos = (back >= dsz) ? dst : dst + dsz - back;
break;
}
default: return -1;
}

    // seek to the destination point
    if(pcmfile_seek_set(pf, newpos)) return -1;

    return 0;
}

int
pcmfile_seek_time_ms(PcmFile *pf, int64_t offset, int whence)
{
    int64_t samples;
    if(pf == NULL || pf->sample_rate <= 0) return -1;
    /* offset * sample_rate не должен переполнять int64_t. */
    if(offset > INT64_MAX / pf->sample_rate ||
       offset < INT64_MIN / pf->sample_rate) return -1;
    samples = offset * pf->sample_rate / 1000;
    return pcmfile_seek_samples(pf, samples, whence);
}

uint64_t
pcmfile_position(PcmFile *pf)
{
    uint64_t cur;
    if(pf == NULL) return (uint64_t)-1;
    if(pf->block_align <= 0) return (uint64_t)-1;
    if(pf->filepos < pf->data_start) return 0;
    cur = (pf->filepos - pf->data_start) / pf->block_align;
    return cur;
}

uint64_t
pcmfile_position_time_ms(PcmFile *pf)
{
    uint64_t pos;
    if(pf == NULL || pf->sample_rate <= 0) return (uint64_t)-1;
    pos = pcmfile_position(pf);
    if(pos == (uint64_t)-1) return (uint64_t)-1;
    return pos * 1000 / (uint64_t)pf->sample_rate;
}

void
pcmfile_print(PcmFile *pf, FILE *st)
{
    char *type, *chan, *fmt, *order;
    if(st == NULL || pf == NULL) return;
    type = "?";
    chan = "?-channel";
    fmt = "unknown";
    order = "?-endian";
    if(pf->sample_type == PCM_SAMPLE_TYPE_INT) {
        if(pf->bit_width > 8) type = "Signed";
        else type = "Unsigned";
    } else if(pf->sample_type == PCM_SAMPLE_TYPE_FLOAT) {
        type = "Floating-point";
    } else {
        type = "[unsupported type]";
    }
    if(pf->ch_mask & 0x08) {
        switch(pf->channels-1) {
            case 1: chan = "1.1-channel"; break;
            case 2: chan = "2.1-channel"; break;
            case 3: chan = "3.1-channel"; break;
            case 4: chan = "4.1-channel"; break;
            case 5: chan = "5.1-channel"; break;
            default: chan = "multi-channel with LFE"; break;
        }
    } else {
        switch(pf->channels) {
            case 1: chan = "mono"; break;
            case 2: chan = "stereo"; break;
            case 3: chan = "3-channel"; break;
            case 4: chan = "4-channel"; break;
            case 5: chan = "5-channel"; break;
            case 6: chan = "6-channel"; break;
            default: chan = "multi-channel"; break;
        }
    }
    switch(pf->file_format) {
        case PCM_FORMAT_RAW:  fmt = "RAW"; break;
        case PCM_FORMAT_WAVE: fmt = "WAVE"; break;
    }
    switch(pf->order) {
        case PCM_BYTE_ORDER_LE: order = "little-endian"; break;
        case PCM_BYTE_ORDER_BE: order = "big-endian"; break;
    }
    fprintf(st, "%s %s %d-bit %s %d Hz %s\n", fmt, type, pf->bit_width, order,
            pf->sample_rate, chan);
    /* pf->samples is maintained by every format probe; surface it so
     * the field is observable instead of write-only. */
    if(pf->samples > 0 && pf->sample_rate > 0) {
        fprintf(st, "  %llu samples/channel (%.3f s)\n",
                (unsigned long long)pf->samples,
                (double)pf->samples / (double)pf->sample_rate);
    }
}