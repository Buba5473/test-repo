/**
 * Aften: A/52 audio encoder
 * Copyright (c) 2007 Justin Ruggles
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
 * @file coupling.h
 * A/52 channel coupling header
 */

#ifndef COUPLING_H
#define COUPLING_H

/*
 * Channel coupling — AC-3 extension point.
 *
 * The current encoder never enables coupling: output_audio_blocks()
 * always writes "no coupling in use", which is spec-legal and
 * matches the behaviour of the reference AC-3 encoders used for
 * verification. Enabling coupling requires:
 *
 *   - per-band bit allocation for the coupling channel;
 *   - a coordinate transform across coupled channels;
 *   - coupling leak / phase / per-band flags;
 *   - coupling-coordinate exponent coding;
 *   - a bit-exact regression harness against a reference decoder.
 *
 * @api_extension the header is kept so that a future implementation
 * can fill in the prototypes without touching the rest of libaften.
 * Public ABI in aften.h is intentionally unaffected.
 */

#endif /* COUPLING_H */
