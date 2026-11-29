/* Unit tests for the goodix5503 matcher. */
#include <glib.h>
#include <string.h>

#include "gx5503-image.h"
#include "gx5503-match.h"

static guint8 finger[GX5503_IMG_PIXELS];

/* The tests that need a fingerprint image take a pair of decrypted frames
 * (finger, empty sensor) recorded from a sensor, 7684 bytes each:
 *
 *   GX5503_TEST_FRAME=finger.bin GX5503_TEST_BACKGROUND=empty.bin ./test-match
 *
 * None is shipped (it would be somebody's fingerprint); without one those
 * tests are skipped. */
static gboolean have_finger = FALSE;

static void
load_fixture (void)
{
  const gchar *frame_path = g_getenv ("GX5503_TEST_FRAME");
  const gchar *bg_path = g_getenv ("GX5503_TEST_BACKGROUND");
  g_autofree gchar *raw = NULL, *bg = NULL;
  gsize raw_len, bg_len;
  static guint16 frame[GX5503_IMG_PIXELS], background[GX5503_IMG_PIXELS];

  if (!frame_path || !bg_path ||
      !g_file_get_contents (frame_path, &raw, &raw_len, NULL) ||
      !g_file_get_contents (bg_path, &bg, &bg_len, NULL) ||
      !gx5503_image_decode ((guint8 *) raw, raw_len, frame) ||
      !gx5503_image_decode ((guint8 *) bg, bg_len, background))
    return;

  gx5503_image_process (frame, background, finger);
  have_finger = TRUE;
}

#define NEED_FINGER() \
  G_STMT_START { \
    if (!have_finger) \
      { \
        g_test_skip ("no recorded frame given (GX5503_TEST_FRAME, GX5503_TEST_BACKGROUND)"); \
        return; \
      } \
  } G_STMT_END

/* @src moved by (dx, dy); uncovered pixels are mid grey. */
static void
shifted (const guint8 *src, int dx, int dy, guint8 *out)
{
  memset (out, 128, GX5503_IMG_PIXELS);
  for (int y = 0; y < GX5503_IMG_HEIGHT; y++)
    for (int x = 0; x < GX5503_IMG_WIDTH; x++)
      {
        int sx = x - dx, sy = y - dy;
        if (sx >= 0 && sx < GX5503_IMG_WIDTH && sy >= 0 && sy < GX5503_IMG_HEIGHT)
          out[y * GX5503_IMG_WIDTH + x] = src[sy * GX5503_IMG_WIDTH + sx];
      }
}

static void
test_same (void)
{
  Gx5503Features *a, *b;
  Gx5503MatchResult r;

  NEED_FINGER ();
  a = gx5503_match_extract (finger);
  b = gx5503_match_extract (finger);

  g_assert_nonnull (a);
  g_assert_cmpint (gx5503_match_keypoints (a), >=, GX5503_MATCH_MIN_KEYPOINTS);
  g_assert_cmpint (gx5503_match_keypoints (a), <=, 220);
  g_assert_true (gx5503_match_compare (a, b, &r));
  g_assert_cmpfloat (r.correlation, >, 0.99);
  g_assert_cmpfloat (r.overlap, >, 0.8);
  g_assert_true (gx5503_match_accept (&r));
  gx5503_match_free (a);
  gx5503_match_free (b);
}

static void
test_shifted (void)
{
  static const int shifts[][2] = { { 6, 0 }, { -5, 7 }, { 0, -10 }, { 12, 9 } };
  Gx5503Features *a;

  NEED_FINGER ();
  a = gx5503_match_extract (finger);

  for (guint i = 0; i < G_N_ELEMENTS (shifts); i++)
    {
      guint8 moved[GX5503_IMG_PIXELS];
      Gx5503Features *b;
      Gx5503MatchResult r;

      shifted (finger, shifts[i][0], shifts[i][1], moved);
      b = gx5503_match_extract (moved);
      g_assert_true (gx5503_match_compare (b, a, &r));
      g_test_message ("shift (%d,%d): correlation %.3f overlap %.2f inliers %d",
                      shifts[i][0], shifts[i][1], r.correlation, r.overlap, r.inliers);
      g_assert_true (gx5503_match_accept (&r));
      g_assert_cmpfloat (r.overlap, <, 0.95);
      gx5503_match_free (b);
    }
  gx5503_match_free (a);
}

static void
test_rejects (void)
{
  Gx5503Features *a;

  NEED_FINGER ();
  a = gx5503_match_extract (finger);
  guint8 img[GX5503_IMG_PIXELS];
  Gx5503MatchResult r;
  GRand *rand = g_rand_new_with_seed (5503);

  /* noise */
  for (int n = 0; n < 20; n++)
    {
      Gx5503Features *b;

      for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
        img[i] = g_rand_int_range (rand, 0, 256);
      b = gx5503_match_extract (img);
      g_assert_nonnull (b);
      g_assert_cmpint (gx5503_match_keypoints (b), <=, 220);
      if (gx5503_match_compare (b, a, &r))
        g_assert_false (gx5503_match_accept (&r));
      gx5503_match_free (b);
    }

  /* the same finger upside down and mirrored is a different pattern */
  for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
    img[i] = finger[(GX5503_IMG_HEIGHT - 1 - i / GX5503_IMG_WIDTH) * GX5503_IMG_WIDTH + i % GX5503_IMG_WIDTH];
  {
    Gx5503Features *b = gx5503_match_extract (img);
    if (gx5503_match_compare (b, a, &r))
      g_assert_false (gx5503_match_accept (&r));
    gx5503_match_free (b);
  }

  /* flat image: nothing to match, nothing to crash on */
  memset (img, 77, sizeof (img));
  {
    Gx5503Features *b = gx5503_match_extract (img);
    g_assert_nonnull (b);
    g_assert_cmpint (gx5503_match_keypoints (b), ==, 0);
    g_assert_false (gx5503_match_compare (b, a, &r));
    g_assert_false (gx5503_match_compare (a, b, &r));
    g_assert_false (gx5503_match_compare (b, b, &r));
    g_assert_false (gx5503_match_accept (&r));
    gx5503_match_free (b);
  }

  g_assert_false (gx5503_match_compare (NULL, a, &r));
  g_assert_false (gx5503_match_compare (a, NULL, &r));
  g_assert_cmpint (gx5503_match_keypoints (NULL), ==, 0);
  gx5503_match_free (NULL);

  g_rand_free (rand);
  gx5503_match_free (a);
}

/* Inputs with nothing to match: must neither match nor crash. */
static void
test_degenerate (void)
{
  guint8 img[GX5503_IMG_PIXELS];
  Gx5503MatchResult r;
  Gx5503Features *flat, *noise_a, *noise_b;
  GRand *rand = g_rand_new_with_seed (5503);

  memset (img, 77, sizeof (img));
  flat = gx5503_match_extract (img);
  g_assert_nonnull (flat);
  g_assert_cmpint (gx5503_match_keypoints (flat), ==, 0);

  for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
    img[i] = g_rand_int_range (rand, 0, 256);
  noise_a = gx5503_match_extract (img);
  for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
    img[i] = g_rand_int_range (rand, 0, 256);
  noise_b = gx5503_match_extract (img);
  g_assert_nonnull (noise_a);
  g_assert_nonnull (noise_b);
  /* the keypoint cap holds even for pure noise */
  g_assert_cmpint (gx5503_match_keypoints (noise_a), <=, 220);

  g_assert_false (gx5503_match_compare (flat, noise_a, &r));
  g_assert_false (gx5503_match_compare (noise_a, flat, &r));
  g_assert_false (gx5503_match_compare (flat, flat, &r));
  if (gx5503_match_compare (noise_a, noise_b, &r))
    g_assert_false (gx5503_match_accept (&r));

  g_assert_false (gx5503_match_compare (NULL, noise_a, &r));
  g_assert_false (gx5503_match_compare (noise_a, NULL, &r));
  g_assert_cmpint (gx5503_match_keypoints (NULL), ==, 0);
  gx5503_match_free (NULL);

  g_rand_free (rand);
  gx5503_match_free (flat);
  gx5503_match_free (noise_a);
  gx5503_match_free (noise_b);
}

static void
test_accept_rule (void)
{
  Gx5503MatchResult r = { .correlation = 0.95, .overlap = 0.6, .inliers = 8 };

  g_assert_true (gx5503_match_accept (&r));
  r.correlation = 0.81;
  g_assert_false (gx5503_match_accept (&r));
  r.correlation = 0.95; r.overlap = 0.2;
  g_assert_false (gx5503_match_accept (&r));
  r.overlap = 0.6; r.inliers = 2;
  g_assert_false (gx5503_match_accept (&r));

  /* many agreeing keypoints make up for a moderate correlation ... */
  r.inliers = 10; r.correlation = 0.55;
  g_assert_true (gx5503_match_accept (&r));
  /* ... but not for a poor one, too few of them, or too little overlap */
  r.correlation = 0.45;
  g_assert_false (gx5503_match_accept (&r));
  r.inliers = 9; r.correlation = 0.75;
  g_assert_false (gx5503_match_accept (&r));
  r.inliers = 20; r.correlation = 0.7; r.overlap = 0.2;
  g_assert_false (gx5503_match_accept (&r));
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  load_fixture ();
  g_test_add_func ("/gx5503/match/same", test_same);
  g_test_add_func ("/gx5503/match/shifted", test_shifted);
  g_test_add_func ("/gx5503/match/rejects", test_rejects);
  g_test_add_func ("/gx5503/match/degenerate", test_degenerate);
  g_test_add_func ("/gx5503/match/accept-rule", test_accept_rule);
  return g_test_run ();
}
