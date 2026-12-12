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
 * @file raw.c
 * Raw file format
 */

#include "common.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "pcm.h"

int
pcmfile_probe_raw(uint8_t *data, int size)
{
    if (data == NULL || size < 4)
        return 0;

    /* If the first four bytes are the RIFF magic, this is a
     * WAV file; return zero confidence so pcmfile_init()
     * picks pcmfile_probe_wave() (score 100). */
    if (data[0] == 'R' && data[1] == 'I' &&
        data[2] == 'F' && data[3] == 'F')
        return 0;

    /* Otherwise assume raw PCM with moderate confidence. */
    return 50;
}

int
pcmfile_init_raw(PcmFile *pf)
{
    const int fmt      = (pf->raw_format != PCM_SAMPLE_FMT_UNKNOWN)
                        ? pf->raw_format : PCM_SAMPLE_FMT_S16;
    const int channels = (pf->raw_channels > 0) ? pf->raw_channels : 2;
    const int rate     = (pf->raw_rate > 0)     ? pf->raw_rate     : 48000;
    const int order    = (pf->raw_byte_order != 0)   ? pf->raw_byte_order
                                                 : PCM_BYTE_ORDER_LE;
    if (channels < 1 || channels > 6) return -1;
    if (rate < 8000 || rate > 192000) return -1;
    if (fmt < 0 || fmt > PCM_SAMPLE_FMT_DBL) return -1;
    pf->sample_type = (fmt == PCM_SAMPLE_FMT_FLT ||
                       fmt == PCM_SAMPLE_FMT_DBL)
        ? PCM_SAMPLE_TYPE_FLOAT : PCM_SAMPLE_TYPE_INT;
    pf->channels    = channels;
    pf->sample_rate = rate;
    /* A raw stream carries no container metadata, so for >2 channels
     * the layout is deliberately reported as "unspecified": that makes
     * aften_wav_channels_to_acmod() use the plain channel-count table
     * (e.g. 5.1 from 6 raw channels) instead of a guessed WAVE layout.
     * For 1/2 channels the WAVE defaults are unambiguous and shared
     * with wav.c through pcm_default_ch_mask(). */
    pf->ch_mask = (channels <= 2) ? pcm_default_ch_mask(channels)
                                  : 0x80000000u;
    pcmfile_set_source(pf, fmt, order);

    pf->data_size = 0;
    pf->data_start = 0;
if(pf->seekable && pf->file_size > 0 && pf->file_size >= pf->data_start) {
if(pf->data_size > 0)
            pf->data_size = MIN(pf->data_size, pf->file_size - pf->data_start);
        else
            pf->data_size = pf->file_size - pf->data_start;
    }
    pf->samples = (pf->data_size / pf->block_align);
    pf->read_to_eof = 1;

    return 0;
}
