/*
 * Goodix 27c6:5503 driver for libfprint - sensor frames
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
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

#pragma once

#include <glib.h>

G_BEGIN_DECLS

/*
 * A decrypted frame is 64 x 80 pixels of 12 bit, row major, packed four
 * pixels to six bytes, followed by a 4 byte trailer.
 */
#define GX5503_IMG_WIDTH 64
#define GX5503_IMG_HEIGHT 80
#define GX5503_IMG_PIXELS (GX5503_IMG_WIDTH * GX5503_IMG_HEIGHT)
#define GX5503_FRAME_TRAILER_LEN 4
#define GX5503_FRAME_LEN (GX5503_IMG_PIXELS / 4 * 6 + GX5503_FRAME_TRAILER_LEN)

gboolean gx5503_image_decode (const guint8 *frame,
                              gsize         len,
                              guint16       out[GX5503_IMG_PIXELS]);

void gx5503_image_process (const guint16 frame[GX5503_IMG_PIXELS],
                           const guint16 background[GX5503_IMG_PIXELS],
                           guint8        out[GX5503_IMG_PIXELS]);

guint gx5503_image_contrast (const guint16 frame[GX5503_IMG_PIXELS],
                             const guint16 background[GX5503_IMG_PIXELS]);

gint gx5503_image_level_change (const guint16 frame[GX5503_IMG_PIXELS],
                                const guint16 reference[GX5503_IMG_PIXELS]);

G_END_DECLS
