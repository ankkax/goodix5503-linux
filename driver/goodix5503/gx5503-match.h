/*
 * Goodix 27c6:5503 driver for libfprint - fingerprint matching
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

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The sensor sees a patch of about 3 x 4 mm, eight ridges across. That is far
 * too little for minutiae matching, and counting matched keypoints alone does
 * not separate fingers reliably either (a different finger occasionally
 * collects enough of them by chance).
 *
 * Matching is therefore done in two stages:
 *
 *  1. SIFT keypoints of the two images propose how one maps onto the other.
 *     Only a rotation plus shift is accepted; a finger does not change size.
 *  2. With the images aligned, their ridge patterns are compared pixel by
 *     pixel over the area they share (normalized cross-correlation). This
 *     uses all of the image, not a few dozen points, and is what decides.
 *
 * A match needs either a strong ridge correlation, or many keypoints agreeing
 * on the alignment together with a moderate correlation. The thresholds, and
 * the recorded data they were chosen on, are described in gx5503-match.cpp.
 */

#define GX5503_MATCH_IMG_WIDTH 64
#define GX5503_MATCH_IMG_HEIGHT 80

/* A frame with fewer keypoints does not show enough of a finger. */
#define GX5503_MATCH_MIN_KEYPOINTS 12

typedef struct Gx5503Features Gx5503Features;

typedef struct
{
  double correlation; /* ridge correlation over the shared area, -1 .. 1 */
  double overlap;     /* shared area as a fraction of the image */
  int    inliers;     /* keypoints that agree with the alignment */
} Gx5503MatchResult;

Gx5503Features *gx5503_match_extract (const unsigned char *image);
void gx5503_match_free (Gx5503Features *features);
int gx5503_match_keypoints (const Gx5503Features *features);

int gx5503_match_compare (const Gx5503Features *probe,
                          const Gx5503Features *enrolled,
                          Gx5503MatchResult    *result);
int gx5503_match_accept (const Gx5503MatchResult *result);

#ifdef __cplusplus
}
#endif
