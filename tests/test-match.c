/* The matcher on synthetic ridges: the same patch of skin is recognised when
 * shifted and turned, another one is not, and neither are parallel ridges. */
#include <math.h>
#include <glib.h>
#include "g521d-match.h"

#define COLS 64
#define ROWS 80
#define ACCEPT 26.5  /* ACCEPT_SCORE of the driver */

typedef struct { double y, x; int turn; } Point;

/* Ridges 9 pixels apart that end or fork at the given points, seen from an
 * offset and an angle, with noise. */
static GBytes *
press (const Point *points, int n, double slope, double dy, double dx, double degrees, guint32 seed)
{
  static const float no_pattern[G521D_ACTIVE_PIXELS];
  g_autoptr(GRand) r = g_rand_new_with_seed (seed);
  float frame[ROWS * COLS];
  double c = cos (degrees * G_PI / 180), s = sin (degrees * G_PI / 180);

  for (int i = 0; i < ROWS * COLS; i++)
    {
      double v = i / COLS - ROWS / 2, u = i % COLS - COLS / 2;
      double y = v * c - u * s + dy, x = v * s + u * c + dx;
      double phase = 2 * G_PI / 9 * (y + slope * x + 0.004 * x * x);

      for (int k = 0; k < n; k++)
        phase += points[k].turn * atan2 (y - points[k].y, x - points[k].x);
      frame[i] = 2000 - 90 * cos (phase) + g_rand_double_range (r, -15, 15);
    }
  return g521d_view_new (frame, no_pattern);
}

static const Point one[] = { { -14, -9, 1 }, { 6, 12, -1 }, { 19, -13, 1 }, { -25, 14, -1 }, { 30, 8, 1 } };
static const Point two[] = { { -20, 6, -1 }, { 2, -15, 1 }, { 12, 3, 1 }, { 27, -8, -1 }, { -8, 17, 1 } };

static void
test_same (void)
{
  static const double moves[][3] = { { 0, 0, 0 }, { 9, -6, 0 }, { -12, 8, 7 }, { 5, 10, -18 }, { 0, 0, 27 } };
  g_autoptr(GBytes) stored = press (one, G_N_ELEMENTS (one), 0.3, 0, 0, 0, 1);

  for (guint i = 0; i < G_N_ELEMENTS (moves); i++)
    {
      g_autoptr(GBytes) probe = press (one, G_N_ELEMENTS (one), 0.3, moves[i][0], moves[i][1], moves[i][2], 2 + i);
      float overlap, score = g521d_view_score (stored, probe, &overlap);

      g_test_message ("moved %g %g, turned %g: score %.1f, overlap %.2f", moves[i][0], moves[i][1], moves[i][2], score, overlap);
      g_assert_cmpfloat (score, >, ACCEPT);
      g_assert_cmpfloat (overlap, >, 0.5);
      g_assert_cmpfloat (overlap, <=, 1);
    }
}

static void
test_other (void)
{
  g_autoptr(GBytes) stored = press (one, G_N_ELEMENTS (one), 0.3, 0, 0, 0, 1);

  for (guint i = 0; i < 8; i++)
    {
      g_autoptr(GBytes) probe = press (two, G_N_ELEMENTS (two), 0.3 - 0.1 * i, 3.0 * i - 10, 8 - 2.0 * i, 4.0 * i - 14, 20 + i);

      g_test_message ("other finger %u: score %.1f", i, g521d_view_score (stored, probe, NULL));
      g_assert_cmpfloat (g521d_view_score (stored, probe, NULL), <, ACCEPT);
    }
}

/* Without an ending or a fork, ridges fit any others that run the same way. */
static void
test_parallel (void)
{
  g_autoptr(GBytes) stored = press (one, G_N_ELEMENTS (one), 0.3, 0, 0, 0, 1);

  for (guint i = 0; i < 6; i++)
    {
      g_autoptr(GBytes) probe = press (NULL, 0, 0.3, 1.5 * i, 0, 3.0 * i - 7, 40 + i);

      g_test_message ("parallel ridges %u: score %.1f", i, g521d_view_score (stored, probe, NULL));
      g_assert_cmpfloat (g521d_view_score (stored, probe, NULL), <, ACCEPT);
    }
}

static void
test_malformed (void)
{
  g_autoptr(GBytes) view = press (one, G_N_ELEMENTS (one), 0.3, 0, 0, 0, 1);
  gsize len;
  const guint8 *data = g_bytes_get_data (view, &len);
  g_autoptr(GBytes) cut = g_bytes_new (data, len - 1);
  g_autoptr(GBytes) other = g_bytes_new (data + 1, len - 1);
  g_autoptr(GBytes) empty = g_bytes_new (NULL, 0);
  float overlap = 1;

  g_assert_cmpfloat (g521d_view_contrast (view), >, 0);
  g_assert_cmpfloat (g521d_view_contrast (cut), ==, 0);
  g_assert_cmpfloat (g521d_view_score (view, cut, &overlap), ==, 0);
  g_assert_cmpfloat (overlap, ==, 0);
  g_assert_cmpfloat (g521d_view_score (other, view, NULL), ==, 0);
  g_assert_cmpfloat (g521d_view_score (empty, empty, NULL), ==, 0);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/match/same", test_same);
  g_test_add_func ("/match/other", test_other);
  g_test_add_func ("/match/parallel", test_parallel);
  g_test_add_func ("/match/malformed", test_malformed);
  return g_test_run ();
}
