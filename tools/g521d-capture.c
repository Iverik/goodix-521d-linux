/* g521d-capture: exercise the C session against the real sensor.
 *
 *   g521d-capture [--sessions N] [--frames N] [--out DIR]
 *
 * Each session: open -> start (TLS etc.) -> N finger-mode frames + 1
 * clear-mode frame -> close. Prints per-frame stats; with --out, writes the
 * last frames of each session as 16-bit PGMs (64x80, maxval 4095).
 * Non-destructive (volatile registers + config upload only).
 */
#include <stdio.h>
#include <gusb.h>
#include "g521d-session.h"

static void
stats (const guint16 *px, double *mean, double *sat)
{
  gsize n = 0, s = 0;
  double sum = 0;

  /* active area: drop the 1-px dead border */
  for (int r = 1; r < G521D_ROWS - 1; r++)
    for (int c = 1; c < G521D_COLS - 1; c++)
      {
        guint16 v = px[r * G521D_COLS + c];

        sum += v;
        s += v >= G521D_PIXEL_MAX;
        n++;
      }
  *mean = sum / n;
  *sat = (double) s / n;
}

static gboolean
write_pgm (const char *path, const guint16 *px, GError **error)
{
  g_autoptr(GString) s = g_string_new (NULL);

  g_string_append_printf (s, "P5\n%d %d\n%d\n", G521D_COLS, G521D_ROWS, G521D_PIXEL_MAX);
  for (int i = 0; i < G521D_PIXELS; i++)
    {
      g_string_append_c (s, px[i] >> 8);  /* 16-bit PGM is big-endian */
      g_string_append_c (s, px[i] & 0xff);
    }
  return g_file_set_contents (path, s->str, s->len, error);
}

static gboolean
run_session (GUsbDevice *usb, int idx, int frames, const char *out, GError **error)
{
  g_autoptr(G521dSession) s = NULL;
  guint16 px[G521D_PIXELS];
  gint64 t0 = g_get_monotonic_time ();
  double mean, sat;

  s = g521d_session_new (usb, NULL, error);
  if (!s || !g521d_session_start (s, NULL, error))
    return FALSE;
  g_print ("session %d: %s, setup %.0f ms\n", idx, g521d_session_get_firmware (s),
           (g_get_monotonic_time () - t0) / 1000.0);

  for (int i = 0; i <= frames; i++)
    {
      gboolean clear = i == frames;
      gint64 t = g_get_monotonic_time ();

      if (!g521d_session_grab (s, clear ? G521D_MODE_CLEAR : G521D_MODE_FINGER,
                               px, NULL, error))
        return FALSE;
      stats (px, &mean, &sat);
      g_print ("  %-6s frame %d: mean=%6.0f sat=%.3f (%.0f ms)\n",
               clear ? "clear" : "finger", i, mean, sat,
               (g_get_monotonic_time () - t) / 1000.0);
      if (out && (clear || i == frames - 1))
        {
          g_autofree char *name = g_strdup_printf ("%s/s%02d-%s.pgm", out, idx,
                                                   clear ? "clear" : "finger");
          if (!write_pgm (name, px, error))
            return FALSE;
        }
    }
  return TRUE;
}

int
main (int argc, char **argv)
{
  int sessions = 1, frames = 3;
  g_autofree char *out = NULL;
  GOptionEntry entries[] = {
    { "sessions", 's', 0, G_OPTION_ARG_INT, &sessions, "Back-to-back sessions", "N" },
    { "frames", 'f', 0, G_OPTION_ARG_INT, &frames, "Finger-mode frames per session", "N" },
    { "out", 'o', 0, G_OPTION_ARG_FILENAME, &out, "Write PGMs to DIR", "DIR" },
    { NULL }
  };
  g_autoptr(GOptionContext) ctx = g_option_context_new ("- Goodix 521d capture test");
  g_autoptr(GError) error = NULL;
  g_autoptr(GUsbContext) usb_ctx = NULL;
  g_autoptr(GUsbDevice) usb = NULL;
  int ok = 0;

  g_option_context_add_main_entries (ctx, entries, NULL);
  if (!g_option_context_parse (ctx, &argc, &argv, &error))
    goto fail;

  usb_ctx = g_usb_context_new (&error);
  if (!usb_ctx)
    goto fail;
  usb = g_usb_context_find_by_vid_pid (usb_ctx, 0x27c6, 0x521d, &error);
  if (!usb || !g_usb_device_open (usb, &error))
    goto fail;

  for (int i = 0; i < sessions; i++)
    {
      if (!run_session (usb, i, frames, out, &error))
        {
          g_printerr ("session %d FAILED: %s\n", i, error->message);
          g_clear_error (&error);
          continue;
        }
      ok++;
    }
  g_usb_device_close (usb, NULL);
  g_print ("%d/%d sessions OK\n", ok, sessions);
  return ok == sessions ? 0 : 1;

fail:
  g_printerr ("error: %s\n", error->message);
  return 2;
}
