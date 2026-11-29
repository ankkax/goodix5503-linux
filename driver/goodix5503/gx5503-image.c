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

#include "gx5503-image.h"

#include <string.h>

/**
 * gx5503_image_decode:
 * @frame: a decrypted frame
 * @len: its length, at least %GX5503_FRAME_LEN
 *
 * Unpacks the 12 bit pixels. Returns %FALSE if the frame is too short.
 */
gboolean
gx5503_image_decode (const guint8 *frame,
                     gsize         len,
                     guint16       out[GX5503_IMG_PIXELS])
{
  guint n = 0;

  if (frame == NULL || len < GX5503_FRAME_LEN)
    return FALSE;

  for (guint i = 0; n < GX5503_IMG_PIXELS; i += 6)
    {
      const guint8 *c = frame + i;

      out[n++] = ((c[0] & 0x0f) << 8) | c[1];
      out[n++] = (c[3] << 4) | (c[0] >> 4);
      out[n++] = ((c[5] & 0x0f) << 8) | c[2];
      out[n++] = (c[4] << 4) | (c[5] >> 4);
    }
  return TRUE;
}

/**
 * gx5503_image_process:
 * @frame: frame with a finger on the sensor
 * @background: (nullable): frame of the empty sensor
 * @out: 8 bit image, ridges dark
 *
 * Subtracts the empty-sensor frame, which removes the sensor's fixed pattern
 * and its reference pixels, and stretches the result to the full 8 bit range.
 *
 * Without @background only the stretch is done. The fixed pattern then stays
 * in the image, which costs a little matching accuracy but does not depend on
 * the empty-sensor frame being a good one.
 */
void
gx5503_image_process (const guint16 frame[GX5503_IMG_PIXELS],
                      const guint16 background[GX5503_IMG_PIXELS],
                      guint8        out[GX5503_IMG_PIXELS])
{
  gint min = G_MAXINT, max = G_MININT;
  gint last = 0;

  /* The sensor has reference pixels that always read 0. Subtracting the
   * empty-sensor frame cancels them; without it they have to be skipped, or
   * they would take up most of the 8 bit range. */
  for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
    {
      gint d;

      if (background == NULL && frame[i] == 0)
        continue;

      d = (gint) frame[i] - (background ? (gint) background[i] : 0);
      min = MIN (min, d);
      max = MAX (max, d);
    }

  if (max <= min)
    {
      memset (out, 0, GX5503_IMG_PIXELS);
      return;
    }

  for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
    {
      gint d;

      if (background == NULL && frame[i] == 0)
        d = i % GX5503_IMG_WIDTH ? last : min;   /* repeat the pixel to the left */
      else
        d = (gint) frame[i] - (background ? (gint) background[i] : 0);

      last = d;
      out[i] = (d - min) * 255 / (max - min);
    }
}

/**
 * gx5503_image_contrast:
 *
 * Mean absolute difference between @frame and @background. A few counts for
 * an empty sensor, several hundred with a finger on it.
 */
guint
gx5503_image_contrast (const guint16 frame[GX5503_IMG_PIXELS],
                       const guint16 background[GX5503_IMG_PIXELS])
{
  guint64 sum = 0;

  for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
    sum += ABS ((gint) frame[i] - (gint) background[i]);

  return sum / GX5503_IMG_PIXELS;
}

/**
 * gx5503_image_level_change:
 *
 * Mean of @frame minus @reference. A finger darkens the image by several
 * hundred counts, so this is strongly negative if @frame has a finger on it
 * that @reference does not have, and strongly positive the other way round.
 * Two frames of the empty sensor differ by a few counts.
 */
gint
gx5503_image_level_change (const guint16 frame[GX5503_IMG_PIXELS],
                           const guint16 reference[GX5503_IMG_PIXELS])
{
  gint64 sum = 0;

  for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
    sum += (gint) frame[i] - (gint) reference[i];

  return sum / GX5503_IMG_PIXELS;
}
