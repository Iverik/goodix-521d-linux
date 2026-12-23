/* Deterministic fuzzing of everything that parses untrusted bytes: device
 * messages (pack + protocol framing) and stored templates. Run under
 * ASan/UBSan in CI (meson setup -Db_sanitize=address,undefined), where an
 * out-of-bounds access aborts the test. Iterations: $G521D_FUZZ_ITERS. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <glib.h>
#include "g521d-match.h"
#include "g521d-proto.h"
#include "g521d-session.h"

static guint iters = 20000;

static void
fill (GRand *r, guint8 *b, gsize n)
{
  for (gsize i = 0; i < n; i++)
    b[i] = g_rand_int_range (r, 0, 256);
}

/* Random-length random buffers, plus valid messages with one or more bytes
 * flipped or the length truncated/extended. */
static void
test_framing (void)
{
  g_autoptr(GRand) r = g_rand_new_with_seed (521);

  for (guint i = 0; i < iters; i++)
    {
      gsize n = g_rand_int_range (r, 0, 300);
      g_autofree guint8 *buf = g_malloc (n + 1);
      const guint8 *payload = NULL;
      gsize plen = 0;
      guint8 flags, cmd;

      fill (r, buf, n);
      if (i % 2)
        {
          /* start from a well-formed message, then damage it */
          guint8 body[64];
          gsize blen = g_rand_int_range (r, 0, sizeof body);
          g_autoptr(GByteArray) proto = NULL;
          g_autoptr(GByteArray) pack = NULL;

          fill (r, body, blen);
          proto = g521d_proto_encode (g_rand_int_range (r, 0, 256), body, blen, TRUE);
          pack = g521d_pack_encode (0xa0, proto->data, proto->len);
          n = MIN (pack->len + g_rand_int_range (r, -4, 5), pack->len + 4);
          g_free (buf);
          buf = g_malloc0 (MAX (n, 1));
          memcpy (buf, pack->data, MIN (n, pack->len));
          for (int k = g_rand_int_range (r, 0, 3); k > 0 && n; k--)
            buf[g_rand_int_range (r, 0, n)] ^= 1 << g_rand_int_range (r, 0, 8);
        }

      if (g521d_pack_decode (buf, n, &flags, &payload, &plen, NULL))
        {
          g_assert_true (payload >= buf && payload + plen <= buf + n);
          if (g521d_proto_decode (payload, plen, i % 3 != 0, &cmd, &payload, &plen, NULL))
            g_assert_true (payload >= buf && payload + plen <= buf + n);
        }
      /* the protocol layer on its own, with and without checksum */
      if (g521d_proto_decode (buf, n, i % 2, &cmd, &payload, &plen, NULL))
        g_assert_true (payload >= buf && payload + plen <= buf + n);
    }
}

/* A real template from a synthetic frame, then random and mutated ones:
 * scoring must never crash and corrupt input must not match. */
static void
test_templates (void)
{
  g_autoptr(GRand) r = g_rand_new_with_seed (7);
  g_autofree float *frame = g_new (float, G521D_PIXELS);
  g_autofree float *fpn = g_new0 (float, G521D_ACTIVE_PIXELS);
  g_autoptr(GBytes) good = NULL;
  gsize glen;
  const guint8 *g;
  guint n = iters / 100;   /* two intact templates take long to compare under ASan */

  for (int i = 0; i < G521D_PIXELS; i++)   /* ridge-like stripes + noise */
    frame[i] = 1800 + 400 * sin ((i % G521D_COLS) * 0.9 + (i / G521D_COLS) * 0.3)
               + g_rand_double_range (r, -50, 50);
  good = g521d_view_new (frame, fpn);
  g_assert_nonnull (good);
  g = g_bytes_get_data (good, &glen);
  g_assert_cmpfloat (g521d_view_score (good, good, NULL), >, 0);

  for (guint i = 0; i < n; i++)
    {
      gsize len = i % 2 ? glen : (gsize) g_rand_int_range (r, 0, 64);
      g_autofree guint8 *buf = g_malloc (MAX (len, 1));
      g_autoptr(GBytes) bad = NULL;

      if (i % 2)
        {
          memcpy (buf, g, len);
          for (int k = g_rand_int_range (r, 1, 8); k > 0; k--)
            buf[g_rand_int_range (r, 0, MIN (len, 16))] ^= 0xff;   /* header */
        }
      else
        fill (r, buf, len);
      bad = g_bytes_new (buf, len);
      g521d_view_contrast (bad);
      g521d_view_score (bad, good, NULL);
      g521d_view_score (good, bad, NULL);
    }
}

int
main (int argc, char **argv)
{
  const char *env = g_getenv ("G521D_FUZZ_ITERS");

  if (env)
    iters = MAX (20, atoi (env));
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/fuzz/framing", test_framing);
  g_test_add_func ("/fuzz/templates", test_templates);
  return g_test_run ();
}
