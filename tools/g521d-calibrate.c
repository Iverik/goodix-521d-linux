/* g521d-calibrate: build the per-device fixed-pattern-noise calibration.
 *
 * The 521d's fixed pattern can't be measured with an empty sensor (finger
 * mode saturates; other gains leave a residual larger than the ridges), so
 * it is estimated as the mean log-frame over many presses of SEVERAL
 * DIFFERENT fingers with varied placement, which averages the ridges away.
 *
 *   g521d-calibrate [--presses 20] [--output PATH]      live, guided
 *   g521d-calibrate --from-dataset captures/dataset.bin [--output PATH]
 *
 * Output: "G521DC01" | u32 n (=4836) | f32 log-FPN[n] over the 62x78 active
 * area. Default path is the driver's (needs root to write).
 */
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <gusb.h>
#include "g521d-match.h"
#include "g521d-session.h"

#define DEFAULT_OUTPUT "/var/lib/fprint/goodix521d/calibration.bin"

static gboolean
save (const char *path, const double *sum, guint n, GError **error)
{
  g_autoptr(GByteArray) b = g_byte_array_new ();
  guint32 count = GUINT32_TO_LE (G521D_ACTIVE_PIXELS);
  g_autofree char *dir = g_path_get_dirname (path);

  g_byte_array_append (b, (const guint8 *) "G521DC01", 8);
  g_byte_array_append (b, (const guint8 *) &count, 4);
  for (int i = 0; i < G521D_ACTIVE_PIXELS; i++)
    {
      float v = (float) (sum[i] / n);
      g_byte_array_append (b, (const guint8 *) &v, sizeof v);
    }
  if (g_mkdir_with_parents (dir, 0700) != 0)
    {
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno),
                   "cannot create %s", dir);
      return FALSE;
    }
  return g_file_set_contents_full (path, (const char *) b->data, b->len,
                                  G_FILE_SET_CONTENTS_CONSISTENT, 0600, error);
}

static void
accumulate (double *sum, const float *frame)
{
  float logs[G521D_ACTIVE_PIXELS];

  g521d_log_active (frame, logs);
  for (int i = 0; i < G521D_ACTIVE_PIXELS; i++)
    sum[i] += logs[i];
}

static gboolean
from_dataset (const char *file, double *sum, guint *n, GError **error)
{
  g_autofree char *data = NULL;
  gsize len;
  guint32 count, pixels;

  if (!g_file_get_contents (file, &data, &len, error))
    return FALSE;
  if (len < 16)
    {
      g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "bad dataset %s", file);
      return FALSE;
    }
  memcpy (&count, data + 8, 4);
  memcpy (&pixels, data + 12, 4);
  if (memcmp (data, "G521DS01", 8) != 0 || pixels != G521D_PIXELS ||
      len != 16 + (gsize) count * (1 + G521D_PIXELS * 4))
    {
      g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "bad dataset %s", file);
      return FALSE;
    }
  for (guint32 i = 0; i < count; i++)
    {
      float frame[G521D_PIXELS];

      memcpy (frame, data + 16 + (gsize) i * (1 + G521D_PIXELS * 4) + 1, sizeof frame);
      accumulate (sum, frame);
    }
  *n = count;
  return TRUE;
}

static gboolean
live (int presses, double *sum, guint *n, GError **error)
{
  g_autoptr(GUsbContext) ctx = g_usb_context_new (error);
  g_autoptr(GUsbDevice) usb = NULL;
  g_autoptr(G521dSession) s = NULL;

  if (!ctx)
    return FALSE;
  usb = g_usb_context_find_by_vid_pid (ctx, 0x27c6, 0x521d, error);
  if (!usb || !g_usb_device_open (usb, error))
    return FALSE;
  s = g521d_session_new (usb, NULL, error);
  if (!s || !g521d_session_start (s, NULL, error))
    return FALSE;

  g_print ("Calibration: %d presses. Use SEVERAL DIFFERENT fingers (rotate through\n"
           "3-4 of them) and shift the placement a little each time.\n", presses);
  for (int k = 0; k < presses; k++)
    {
      float avg[G521D_PIXELS] = { 0 };
      guint16 px[G521D_PIXELS];

      if (!g521d_session_wait_finger (s, FALSE, NULL, error))
        return FALSE;
      g_print ("  [%2d/%d] touch the sensor ... ", k + 1, presses);
      fflush (stdout);
      if (!g521d_session_wait_finger (s, TRUE, NULL, error))
        return FALSE;
      for (int f = 0; f < 2; f++)
        {
          if (!g521d_session_grab (s, G521D_MODE_FINGER, px, NULL, error))
            return FALSE;
          for (int i = 0; i < G521D_PIXELS; i++)
            avg[i] += px[i] / 2.0f;
        }
      accumulate (sum, avg);
      (*n)++;
      g_print ("ok, lift\n");
    }
  g_clear_pointer (&s, g521d_session_free);
  g_usb_device_close (usb, NULL);
  return TRUE;
}

int
main (int argc, char **argv)
{
  int presses = 20;
  g_autofree char *dataset = NULL;
  g_autofree char *output = NULL;
  GOptionEntry entries[] = {
    { "presses", 'n', 0, G_OPTION_ARG_INT, &presses, "Number of presses (live)", "N" },
    { "from-dataset", 0, 0, G_OPTION_ARG_FILENAME, &dataset, "Use an exported dataset", "FILE" },
    { "output", 'o', 0, G_OPTION_ARG_FILENAME, &output, "Output path", "PATH" },
    { NULL }
  };
  g_autoptr(GOptionContext) octx = g_option_context_new ("- calibrate the Goodix 521d");
  g_autoptr(GError) error = NULL;
  g_autofree double *sum = g_new0 (double, G521D_ACTIVE_PIXELS);
  guint n = 0;
  gboolean ok;

  g_option_context_add_main_entries (octx, entries, NULL);
  if (!g_option_context_parse (octx, &argc, &argv, &error))
    goto fail;
  if (!output)
    output = g_strdup (DEFAULT_OUTPUT);
  if (!dataset && presses < 10)
    {
      g_set_error (&error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
                   "--presses must be at least 10");
      goto fail;
    }
  ok = dataset ? from_dataset (dataset, sum, &n, &error) : live (presses, sum, &n, &error);
  if (!ok || !save (output, sum, n, &error))
    goto fail;
  g_print ("wrote %s from %u presses\n", output, n);
  return 0;

fail:
  g_printerr ("error: %s\n", error->message);
  return 1;
}
