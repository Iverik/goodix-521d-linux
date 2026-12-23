/* g521d-eval: offline matcher evaluation on an exported dataset
 * (analysis/export_dataset.py). Mirrors analysis/eval_matcher.py: each
 * press's FPN is the mean log-frame of the OTHER fingers' presses.
 *
 *   g521d-eval captures/dataset.bin [--pgm DIR]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <glib.h>
#include "g521d-match.h"

#define PIX 5120

static int
cmp_float (const void *a, const void *b)
{
  float x = *(const float *) a, y = *(const float *) b;

  return (x > y) - (x < y);
}

static double
pctl (float *v, gsize n, double p)
{
  double idx = p / 100.0 * (n - 1);
  gsize lo = (gsize) idx, hi = MIN (lo + 1, n - 1);

  return v[lo] + (v[hi] - v[lo]) * (idx - lo);
}

int
main (int argc, char **argv)
{
  g_autofree char *pgm_dir = NULL;
  GOptionEntry entries[] = {
    { "pgm", 0, 0, G_OPTION_ARG_FILENAME, &pgm_dir, "Write preprocessed PGMs", "DIR" },
    { NULL }
  };
  g_autoptr(GOptionContext) ctx = g_option_context_new ("DATASET.bin");
  g_autoptr(GError) error = NULL;
  g_autofree char *data = NULL;
  gsize len;
  guint32 n, pixels;

  g_option_context_add_main_entries (ctx, entries, NULL);
  if (!g_option_context_parse (ctx, &argc, &argv, &error) || argc != 2)
    {
      g_printerr ("usage: g521d-eval DATASET.bin [--pgm DIR]\n");
      return 2;
    }
  if (!g_file_get_contents (argv[1], &data, &len, &error))
    {
      g_printerr ("%s\n", error->message);
      return 2;
    }
  memcpy (&n, data + 8, 4);
  memcpy (&pixels, data + 12, 4);
  if (memcmp (data, "G521DS01", 8) != 0 || pixels != PIX ||
      len != 16 + (gsize) n * (1 + PIX * 4))
    {
      g_printerr ("bad dataset file\n");
      return 2;
    }

  g_autofree guint8 *label = g_new (guint8, n);
  g_autofree float *frames = g_new (float, (gsize) n * PIX);
  g_autofree float *logs = g_new (float, (gsize) n * G521D_ACTIVE_PIXELS);
  for (guint32 i = 0; i < n; i++)
    {
      const char *rec = data + 16 + (gsize) i * (1 + PIX * 4);

      label[i] = rec[0];
      memcpy (frames + (gsize) i * PIX, rec + 1, PIX * 4);
      g521d_log_active (frames + (gsize) i * PIX, logs + (gsize) i * G521D_ACTIVE_PIXELS);
    }

  GBytes **view = g_new0 (GBytes *, n);
  float fpn[G521D_ACTIVE_PIXELS];
  for (guint32 i = 0; i < n; i++)
    {
      guint cnt = 0;

      memset (fpn, 0, sizeof fpn);
      for (guint32 j = 0; j < n; j++)
        if (label[j] != label[i])
          {
            for (int p = 0; p < G521D_ACTIVE_PIXELS; p++)
              fpn[p] += logs[(gsize) j * G521D_ACTIVE_PIXELS + p];
            cnt++;
          }
      for (int p = 0; p < G521D_ACTIVE_PIXELS; p++)
        fpn[p] /= cnt;
      view[i] = g521d_view_new (frames + (gsize) i * PIX, fpn);
      if (pgm_dir)
        {
          g_autofree char *path = g_strdup_printf ("%s/press%02u.pgm", pgm_dir, i);
          g_autoptr(GString) s = g_string_new (NULL);
          const guint8 *image = (const guint8 *) g_bytes_get_data (view[i], NULL) + 12;

          g_string_append_printf (s, "P5\n%d %d\n255\n", G521D_ACTIVE_COLS, G521D_ACTIVE_ROWS);
          for (int p = 0; p < G521D_ACTIVE_PIXELS; p++)
            g_string_append_c (s, (gchar) (image[p] ^ 0x80));  /* i8 -> u8 */
          g_file_set_contents (path, s->str, s->len, NULL);
        }
    }
  g_print ("ridge contrast:");
  for (guint32 i = 0; i < n; i++)
    g_print (" %.3f", g521d_view_contrast (view[i]));
  g_print ("\n");

  g_autofree float *S = g_new0 (float, (gsize) n * n);
  g_autofree float *gen = g_new (float, (gsize) n * n);
  g_autofree float *imp = g_new (float, (gsize) n * n);
  gsize ng = 0, ni = 0;
  for (guint32 i = 0; i < n; i++)
    for (guint32 j = i + 1; j < n; j++)
      {
        float s = g521d_view_score (view[i], view[j], NULL);

        S[i * n + j] = S[j * n + i] = s;
        if (label[i] == label[j])
          gen[ng++] = s;
        else
          imp[ni++] = s;
      }
  qsort (gen, ng, sizeof *gen, cmp_float);
  qsort (imp, ni, sizeof *imp, cmp_float);
  float imax = imp[ni - 1];
  gsize below = 0;
  for (gsize k = 0; k < ng; k++)
    below += gen[k] <= imax;
  g_print ("genuine n=%zu pctl 5/25/50: %.1f %.1f %.1f\n", ng,
           pctl (gen, ng, 5), pctl (gen, ng, 25), pctl (gen, ng, 50));
  g_print ("impostor n=%zu max/99/95: %.1f %.1f %.1f\n", ni, imax,
           pctl (imp, ni, 99), pctl (imp, ni, 95));
  g_print ("pairwise FRR at >%.1f: %.1f%%\n", imax, 100.0 * below / ng);

  /* best-of-N enrolled, random subsets (fixed seed), like the Python check */
  GRand *rng = g_rand_new_with_seed (0);
  const guint enr_sizes[] = { 5, 9 };
  const float thrs[] = { 22.5, 24.5, 26.5, 28.5 };
  for (gsize e = 0; e < G_N_ELEMENTS (enr_sizes); e++)
    for (gsize t = 0; t < G_N_ELEMENTS (thrs); t++)
      {
        guint rejects = 0, trials = 0;

        for (guint32 i = 0; i < n; i++)
          {
            guint same[64], ns = 0;

            for (guint32 j = 0; j < n; j++)
              if (j != i && label[j] == label[i] && ns < 64)
                same[ns++] = j;
            for (int trial = 0; trial < 20; trial++)
              {
                float best = 0;

                for (guint k = 0; k < ns; k++)  /* partial Fisher-Yates */
                  {
                    guint r = k + g_rand_int_range (rng, 0, ns - k), tmp = same[k];
                    same[k] = same[r];
                    same[r] = tmp;
                  }
                for (guint k = 0; k < MIN (enr_sizes[e], ns); k++)
                  best = MAX (best, S[i * n + same[k]]);
                rejects += best <= thrs[t];
                trials++;
              }
          }
        g_print ("enrolled=%u accept if >%.1f: FRR=%.1f%%\n", enr_sizes[e], thrs[t],
                 100.0 * rejects / trials);
      }
  g_rand_free (rng);
  for (guint32 i = 0; i < n; i++)
    g_bytes_unref (view[i]);
  g_free (view);
  return 0;
}
