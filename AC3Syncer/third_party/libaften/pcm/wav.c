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
 * @file wav.c
 * WAV file format
 */

#include "common.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "pcm.h"

/* chunk id's */
#define RIFF_ID     0x46464952
#define WAVE_ID     0x45564157
#define FMT__ID     0x20746D66
#define DATA_ID     0x61746164

/**
 * Reads a 4-byte little-endian word from the input stream
 */
static inline uint32_t
read4le(ByteIOContext *io)
{
    uint32_t x;
    if(byteio_read(&x, 4, io) != 4)
        return 0;
    return le2me_32(x);
}

/**
 * Reads a 2-byte little-endian word from the input stream
 */
static uint16_t
read2le(ByteIOContext *io)
{
    uint16_t x;
    if(byteio_read(&x, 2, io) != 2)
        return 0;
    return le2me_16(x);
}

/* RIFF chunks are word-aligned: an odd payload is followed by a pad byte
 * that is not counted in the chunk size. */
static int
wav_skip(PcmFile *pf, uint64_t nbytes)
{
    uint64_t padded;
    /* nbytes == INT_MAX нечётен: сложение в int переполнило бы. */
    padded = (uint64_t)nbytes + ((uint64_t)nbytes & 1u);
    if (padded == 0) return 0;
    if (padded > (uint64_t)INT64_MAX - pf->filepos) return -1;
    return pcmfile_seek_set(pf, pf->filepos + padded);
}

int
pcmfile_probe_wave(uint8_t *data, int size)
{
    int id;

    if(!data || size < 12)
        return 0;
    id = data[0] | (data[1] << 8) | (data[2] << 16) | (data[3] << 24);
    if(id != RIFF_ID) {
        return 0;
    }
    id = data[8] | (data[9] << 8) | (data[10] << 16) | (data[11] << 24);
    if(id != WAVE_ID) {
        return 0;
    }
    return 100;
}

int
pcmfile_init_wave(PcmFile *pf)
{
    int id, found_data, found_fmt;
    uint32_t chunksize;

    // read RIFF id. ignore size.
    id = read4le(&pf->io);
    pf->filepos += 4;
    if(id != RIFF_ID) {
        fprintf(stderr, "invalid RIFF id in wav header\n");
        return -1;
    }
    read4le(&pf->io);
    pf->filepos += 4;

    // read WAVE id. ignore size.
    id = read4le(&pf->io);
    pf->filepos += 4;
    if(id != WAVE_ID) {
        fprintf(stderr, "invalid WAVE id in wav header\n");
        return -1;
    }

    // read all header chunks. skip unknown chunks.
    found_data = found_fmt = 0;
    int chunk_guard = 0;
    while(!found_data) {
        uint8_t prefix[8];
        if(byteio_peek(prefix, 8, &pf->io) < 8) {
            fprintf(stderr, "truncated wav header\n");
            return -1;
        }
        if(++chunk_guard > 4096) {
            fprintf(stderr, "too many wav header chunks\n");
            return -1;
        }
        id = read4le(&pf->io);
        pf->filepos += 4;
        chunksize = read4le(&pf->io);
        pf->filepos += 4;
        switch(id) {
            case FMT__ID:
                if(chunksize < 16) {
                    fprintf(stderr, "invalid fmt chunk in wav header\n");
                    return -1;
                }
                pf->wav_format = read2le(&pf->io);
                pf->filepos += 2;
                if(pf->wav_format == WAVE_FORMAT_IEEEFLOAT) {
                    pf->sample_type = PCM_SAMPLE_TYPE_FLOAT;
                } else {
                    pf->sample_type = PCM_SAMPLE_TYPE_INT;
                }
                pf->channels = read2le(&pf->io);
                pf->filepos += 2;
                if(pf->channels == 0) {
                    fprintf(stderr, "invalid number of channels in wav header\n");
                    return -1;
                }
                pf->sample_rate = read4le(&pf->io);
                pf->filepos += 4;
                if(pf->sample_rate == 0) {
                    fprintf(stderr, "invalid sample rate in wav header\n");
                    return -1;
                }
                read4le(&pf->io);
                pf->filepos += 4;
                pf->block_align = read2le(&pf->io);
                pf->filepos += 2;
                pf->bit_width = read2le(&pf->io);
                pf->filepos += 2;
                if(pf->bit_width == 0) {
fprintf(stderr, "invalid sample bit width in wav header\n");
return -1;
}
/* Ранний отказ: нестандартная разрядность не должна доходить до
 * pcmfile_set_source() и вычисления block_align. */
if(pf->bit_width != 8 && pf->bit_width != 16 && pf->bit_width != 20 &&
pf->bit_width != 24 && pf->bit_width != 32 && pf->bit_width != 64) {
fprintf(stderr, "unsupported WAVE bit depth %d\n", pf->bit_width);
return -1;
}
                chunksize -= 16;

                // WAVE_FORMAT_EXTENSIBLE data
                pf->ch_mask = 0;
                if(pf->wav_format == WAVE_FORMAT_EXTENSIBLE && chunksize >= 10) {
                    read4le(&pf->io);    // skip CbSize and ValidBitsPerSample
                    pf->filepos += 4;
                    pf->ch_mask = read4le(&pf->io);
                    pf->filepos += 4;
                    pf->wav_format = read2le(&pf->io);
                    if(pf->wav_format == WAVE_FORMAT_IEEEFLOAT) {
                        pf->sample_type = PCM_SAMPLE_TYPE_FLOAT;
                    } else {
                        pf->sample_type = PCM_SAMPLE_TYPE_INT;
                    }
                    pf->filepos += 2;
                    chunksize -= 10;
                }

                // Only PCM and IEEE float can be decoded here; any other tag would
                // leave block_align/source_format undefined and divide by zero.
                if(pf->wav_format != WAVE_FORMAT_PCM &&
                   pf->wav_format != WAVE_FORMAT_IEEEFLOAT) {
                    fprintf(stderr, "unsupported WAVE format tag 0x%04x\n",
                            pf->wav_format);
                    return -1;
                }
                // override block alignment in header
                if(pf->wav_format == WAVE_FORMAT_IEEEFLOAT ||
                        pf->wav_format == WAVE_FORMAT_PCM) {
                    pf->block_align = MAX(1, ((pf->bit_width + 7) >> 3) * pf->channels);
                }

                // make up channel mask if not using WAVE_FORMAT_EXTENSIBLE
                // or if ch_mask is set to zero (unspecified configuration)
                if(pf->ch_mask == 0)
                    pf->ch_mask = pcm_default_ch_mask(pf->channels);

                // skip any leftover bytes in fmt chunk (plus the RIFF pad byte)
            if(wav_skip(pf, chunksize)) {
                    fprintf(stderr, "error seeking in wav file\n");
                    return -1;
                }
                found_fmt = 1;
                break;
            case DATA_ID:
                        if(!found_fmt) return -1;
                        if(chunksize == 0)
            pf->read_to_eof = 1;
        pf->data_size = chunksize;

pf->data_start = pf->filepos;
if(pf->seekable && pf->file_size > 0 && pf->file_size >= pf->data_start) {
// limit data size to end-of-file
if(pf->data_size > 0)
                        pf->data_size = MIN(pf->data_size, pf->file_size - pf->data_start);
                    else
                        pf->data_size = pf->file_size - pf->data_start;
                }
                pf->samples = (pf->data_size / pf->block_align);
                found_data = 1;
                break;
            default:
                        /* chunksize is unsigned: a negative size is impossible. */
                        if(wav_skip(pf, chunksize)) {

fprintf(stderr, "error seeking in wav file\n");
                    return -1;
                }
        }
    }

    if(ferror(pf->io.fp)) { fprintf(stderr, "i/o error reading wav header\n"); return -1; }
// set audio data format based on bit depth and sample type
    pf->source_format = PCM_SAMPLE_FMT_UNKNOWN;
    switch(pf->bit_width) {
        case 8:  pf->source_format = PCM_SAMPLE_FMT_U8;  break;
        case 16: pf->source_format = PCM_SAMPLE_FMT_S16; break;
        case 20: pf->source_format = PCM_SAMPLE_FMT_S20; break;
        case 24: pf->source_format = PCM_SAMPLE_FMT_S24; break;
        case 32:
            if(pf->sample_type == PCM_SAMPLE_TYPE_FLOAT)
                pf->source_format = PCM_SAMPLE_FMT_FLT;
            else if(pf->sample_type == PCM_SAMPLE_TYPE_INT)
                pf->source_format = PCM_SAMPLE_FMT_S32;
            break;
        case 64:
            if(pf->sample_type == PCM_SAMPLE_TYPE_FLOAT) {
                pf->source_format = PCM_SAMPLE_FMT_DBL;
            } else {
                fprintf(stderr, "64-bit integer samples not supported\n");
                return -1;
            }
            break;
    }
    if(pf->source_format == PCM_SAMPLE_FMT_UNKNOWN) {
        fprintf(stderr, "unsupported WAVE bit depth %d\n", pf->bit_width);
        return -1;
    }
    pcmfile_set_source(pf, pf->source_format, PCM_BYTE_ORDER_LE);

    return 0;
}