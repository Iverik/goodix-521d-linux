/* libfprint TOD driver for the Goodix 27c6:521d (ASUS ROG Zephyrus G14).
 *
 * Host-side matching FpDevice. The blocking capture session (g521d-session)
 * runs on a worker GTask thread, one task per finger press; progress and
 * finger-status reports happen on the main thread between tasks.
 *
 * Requires: sensor on APP 10034 paired with a key (g521d-pair), and a
 * per-device calibration file (fixed-pattern noise, see g521d-calibrate).
 * Loaded alongside the distro libfprint via FP_TOD_DRIVERS_DIR or the TOD
 * drivers dir; never replaces anything.
 */
#define FP_COMPONENT "goodix521d"

#include <drivers_api.h>
#include <gmodule.h>
#include <math.h>
#include <string.h>

#include "g521d-match.h"
#include "g521d-session.h"

/* Enrolment in two phases, like phone/laptop readers: touches in the natural
 * spot first (covers where verify presses land), then "move slightly"
 * touches that must add new area (the sensor only sees ~3x4 mm). */
#define NR_ENROLL_STAGES     16
#define CENTRE_STAGES        8
#define MAX_ENROLL_OVERLAP   0.85f /* phase 2: more in common with a stored touch = same spot */
/* Accept if best score > this. Of 130,338 touches of other fingers (80
 * fingers of public databases, cut to this sensor's area, against 15 stored
 * touches each) 8 got past it: one in 16,000. */
#define ACCEPT_SCORE         26.5f
#define MIN_CONTRAST         0.012f /* weaker ridges = barely touching, ask to retry */
#define MAX_UNCOVERED        0.08 /* fraction of 6x6 blocks not under the finger */
#define TEMPLATE_VERSION     2
#define TEMPLATE_TYPE        "(qaay)"
#define CALIBRATION_ENV      "G521D_CALIBRATION"
#define CALIBRATION_DEFAULT  "/var/lib/fprint/goodix521d/calibration.bin"
#define CALIBRATION_MAGIC    "G521DC01"

G_DECLARE_FINAL_TYPE (FpiDeviceGoodix521d, fpi_device_goodix521d, FPI,
                      DEVICE_GOODIX521D, FpDevice)

struct _FpiDeviceGoodix521d
{
  FpDevice      parent;
  G521dSession *session;   /* touched only from the worker thread */
  gboolean      session_dirty;
  float         fpn[G521D_ACTIVE_PIXELS];
  gboolean      have_fpn;
  GPtrArray    *enroll_views;
};

G_DEFINE_TYPE (FpiDeviceGoodix521d, fpi_device_goodix521d, FP_TYPE_DEVICE)

/* --------------------------------------------------------- calibration */

static gboolean
load_calibration (FpiDeviceGoodix521d *self, GError **error)
{
  const char *path = g_getenv (CALIBRATION_ENV);
  g_autofree char *data = NULL;
  gsize len;
  guint32 n;

  if (!path || !*path)
    path = CALIBRATION_DEFAULT;
  if (!g_file_get_contents (path, &data, &len, error))
    return FALSE;
  if (len < 12 || memcmp (data, CALIBRATION_MAGIC, 8) != 0)
    goto bad;
  memcpy (&n, data + 8, 4);
  if (GUINT32_FROM_LE (n) != G521D_ACTIVE_PIXELS ||
      len != 12 + sizeof (float) * G521D_ACTIVE_PIXELS)
    goto bad;
  memcpy (self->fpn, data + 12, sizeof self->fpn);
  for (int i = 0; i < G521D_ACTIVE_PIXELS; i++)
    if (!isfinite (self->fpn[i]))
      goto bad;
  fp_dbg ("loaded calibration %s", path);
  return TRUE;

bad:
  g_set_error (error, G521D_ERROR, G521D_ERROR_STATE, "invalid calibration file %s", path);
  return FALSE;
}

/* ------------------------------------------------------- worker thread */

/* (Re)start the TLS capture session if we have none or it was disturbed. */
static gboolean
ensure_session (FpiDeviceGoodix521d *self, GCancellable *c, GError **error)
{
  if (self->session && !self->session_dirty)
    return TRUE;
  g_clear_pointer (&self->session, g521d_session_free);
  self->session = g521d_session_new (fpi_device_get_usb_device (FP_DEVICE (self)), c, error);
  if (!self->session || !g521d_session_start (self->session, c, error))
    {
      g_clear_pointer (&self->session, g521d_session_free);
      return FALSE;
    }
  self->session_dirty = FALSE;
  return TRUE;
}

/* Debug: with G521D_DUMP_DIR set, save each press's raw frame
 * (float32[5120], row stride 64) for offline analysis. Contains biometric
 * data: keep it out of version control. */
static void
dump_frame (const float *frame)
{
  const char *dir = g_getenv ("G521D_DUMP_DIR");
  g_autofree char *path = NULL;
  g_autoptr(GError) error = NULL;

  if (!dir || !*dir)
    return;
  path = g_strdup_printf ("%s/press-%" G_GINT64_FORMAT ".f32", dir, g_get_real_time ());
  if (!g_file_set_contents (path, (const char *) frame, sizeof (float) * G521D_PIXELS, &error))
    fp_warn ("dump failed: %s", error->message);
  else
    fp_dbg ("dumped %s", path);
}

/* task_data: GINT_TO_POINTER (wait_for_lift). Returns a view (g521d-match.h). */
static void
capture_thread (GTask *task, gpointer source, gpointer task_data, GCancellable *c)
{
  FpiDeviceGoodix521d *self = source;
  gboolean wait_lift = GPOINTER_TO_INT (task_data);
  g_autoptr(GError) error = NULL;
  g_autoptr(GBytes) view = NULL;
  g_autofree float *frame = g_new (float, G521D_PIXELS);
  guint16 px[G521D_PIXELS];

  if (!ensure_session (self, c, &error))
    goto fail;
  if (wait_lift && !g521d_session_wait_finger (self->session, FALSE, c, &error))
    goto fail;
  if (!g521d_session_wait_finger (self->session, TRUE, c, &error))
    goto fail;
  /* One frame, not the mean of two: a finger that slides a few pixels
   * between them smears the ridges of the mean. */
  if (!g521d_session_grab (self->session, G521D_MODE_FINGER, px, c, &error))
    goto fail;
  for (int i = 0; i < G521D_PIXELS; i++)
    frame[i] = px[i];

  dump_frame (frame);
  if (g521d_frame_uncovered (frame) > MAX_UNCOVERED)
    {
      fp_dbg ("partial touch: %.0f%% uncovered", 100 * g521d_frame_uncovered (frame));
      g_task_return_error (task, fpi_device_retry_new_msg (FP_DEVICE_RETRY_CENTER_FINGER,
                                                           "Cover the whole sensor"));
      return;
    }
  view = g521d_view_new (frame, self->fpn);
  fp_dbg ("press captured: ridge contrast %.3f", g521d_view_contrast (view));
  if (g521d_view_contrast (view) < MIN_CONTRAST)
    {
      g_task_return_error (task, fpi_device_retry_new (FP_DEVICE_RETRY_CENTER_FINGER));
      return;
    }
  g_task_return_pointer (task, g_steal_pointer (&view), (GDestroyNotify) g_bytes_unref);
  return;

fail:
  /* Any failure or cancellation may leave a TLS record or reply in flight:
   * restart the session before the next capture. */
  self->session_dirty = TRUE;
  if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    fp_warn ("capture failed: %s", error->message);
  g_task_return_error (task, g_steal_pointer (&error));
}

static void
start_capture (FpiDeviceGoodix521d *self, gboolean wait_lift, GAsyncReadyCallback cb)
{
  FpDevice *dev = FP_DEVICE (self);
  g_autoptr(GTask) task = g_task_new (self, fpi_device_get_cancellable (dev), cb, NULL);

  fpi_device_report_finger_status (dev, FP_FINGER_STATUS_NEEDED);
  g_task_set_task_data (task, GINT_TO_POINTER (wait_lift), NULL);
  g_task_run_in_thread (task, capture_thread);
}

static GBytes *
finish_capture (FpDevice *dev, GAsyncResult *res, GError **error)
{
  GBytes *view = g_task_propagate_pointer (G_TASK (res), error);

  fpi_device_report_finger_status (dev, view ? FP_FINGER_STATUS_PRESENT
                                             : FP_FINGER_STATUS_NONE);
  return view;
}

static gboolean
is_retry (const GError *e)
{
  return e && e->domain == FP_DEVICE_RETRY;
}

/* --------------------------------------------------------------- match */

static float
score_print (FpPrint *print, GBytes *probe)
{
  g_autoptr(GVariant) data = NULL;
  g_autoptr(GVariant) blobs = NULL;
  GVariantIter iter;
  GVariant *child;
  guint16 version;
  float best = 0;

  g_object_get (print, "fpi-data", &data, NULL);
  if (!data || !g_variant_is_of_type (data, G_VARIANT_TYPE (TEMPLATE_TYPE)))
    return 0;
  g_variant_get (data, "(q@aay)", &version, &blobs);
  if (version != TEMPLATE_VERSION)
    {
      fp_warn ("print enrolled with another version of this driver; enrol the finger again");
      return 0;
    }
  g_variant_iter_init (&iter, blobs);
  while ((child = g_variant_iter_next_value (&iter)))
    {
      g_autoptr(GBytes) b = g_variant_get_data_as_bytes (child);

      best = MAX (best, g521d_view_score (b, probe, NULL));
      g_variant_unref (child);
    }
  return best;
}

/* ---------------------------------------------------------------- open */

static void
open_cb (GObject *src, GAsyncResult *res, gpointer user_data)
{
  GError *error = NULL;

  (void) user_data;
  g_task_propagate_boolean (G_TASK (res), &error);
  fpi_device_open_complete (FP_DEVICE (src), error);
}

static void
open_thread (GTask *task, gpointer source, gpointer task_data, GCancellable *c)
{
  GError *error = NULL;

  (void) task_data;
  if (!ensure_session (source, c, &error))
    g_task_return_error (task, error);
  else
    g_task_return_boolean (task, TRUE);
}

static void
dev_open (FpDevice *dev)
{
  FpiDeviceGoodix521d *self = FPI_DEVICE_GOODIX521D (dev);
  g_autoptr(GError) cal_error = NULL;
  g_autoptr(GTask) task = NULL;

  /* libfprint has already opened the GUsbDevice (and closes it after
   * close_complete); we only claim/release the interface in the session. */
  self->have_fpn = load_calibration (self, &cal_error);
  if (!self->have_fpn)
    fp_warn ("no calibration (%s); enroll/verify will fail until "
             "g521d-calibrate is run", cal_error->message);

  task = g_task_new (self, fpi_device_get_cancellable (dev), open_cb, NULL);
  g_task_run_in_thread (task, open_thread);
}

static void
dev_close (FpDevice *dev)
{
  FpiDeviceGoodix521d *self = FPI_DEVICE_GOODIX521D (dev);

  g_clear_pointer (&self->session, g521d_session_free);
  g_clear_pointer (&self->enroll_views, g_ptr_array_unref);
  fpi_device_close_complete (dev, NULL);
}

static gboolean
require_calibration (FpiDeviceGoodix521d *self, GError **error)
{
  if (self->have_fpn)
    return TRUE;
  *error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                     "sensor not calibrated: run g521d-calibrate");
  return FALSE;
}

/* -------------------------------------------------------------- enroll */

static void enroll_cb (GObject *src, GAsyncResult *res, gpointer user_data);

static void
enroll_finish (FpiDeviceGoodix521d *self)
{
  FpDevice *dev = FP_DEVICE (self);
  GVariantBuilder b;
  FpPrint *print;

  g_variant_builder_init (&b, G_VARIANT_TYPE ("aay"));
  for (guint i = 0; i < self->enroll_views->len; i++)
    g_variant_builder_add_value (&b, g_variant_new_from_bytes (
                                   G_VARIANT_TYPE_BYTESTRING,
                                   g_ptr_array_index (self->enroll_views, i), TRUE));

  fpi_device_get_enroll_data (dev, &print);
  fpi_print_set_type (print, FPI_PRINT_RAW);
  fpi_print_set_device_stored (print, FALSE);
  g_object_set (print, "fpi-data",
                g_variant_new ("(q@aay)", TEMPLATE_VERSION, g_variant_builder_end (&b)),
                NULL);
  g_clear_pointer (&self->enroll_views, g_ptr_array_unref);
  fpi_device_enroll_complete (dev, g_object_ref (print), NULL);
}

/* Share of the image that a new press has in common with the stage closest to it. */
static float
enrolled_overlap (FpiDeviceGoodix521d *self, GBytes *view)
{
  float most = 0;

  for (guint i = 0; i < self->enroll_views->len; i++)
    {
      float overlap;

      if (g521d_view_score (g_ptr_array_index (self->enroll_views, i), view, &overlap) > ACCEPT_SCORE)
        most = MAX (most, overlap);
    }
  return most;
}

static void
enroll_cb (GObject *src, GAsyncResult *res, gpointer user_data)
{
  FpiDeviceGoodix521d *self = FPI_DEVICE_GOODIX521D (src);
  FpDevice *dev = FP_DEVICE (src);
  GError *error = NULL;
  GBytes *view = finish_capture (dev, res, &error);

  (void) user_data;
  if (!view)
    {
      if (is_retry (error))
        {
          fpi_device_enroll_progress (dev, self->enroll_views->len, NULL, error);
          start_capture (self, TRUE, enroll_cb);
          return;
        }
      g_clear_pointer (&self->enroll_views, g_ptr_array_unref);
      fpi_device_enroll_complete (dev, NULL, error);
      return;
    }

  if (self->enroll_views->len >= CENTRE_STAGES)
    {
      float overlap = enrolled_overlap (self, view);

      fp_dbg ("enroll stage %u: %.0f%% in common with a stored touch (new area if <= %.0f%%)",
              self->enroll_views->len + 1, 100 * overlap, 100 * MAX_ENROLL_OVERLAP);
      if (overlap > MAX_ENROLL_OVERLAP)
        {
          g_bytes_unref (view);
          error = fpi_device_retry_new_msg (FP_DEVICE_RETRY_REMOVE_FINGER,
                                            "Move your finger slightly");
          fpi_device_enroll_progress (dev, self->enroll_views->len, NULL, error);
          start_capture (self, TRUE, enroll_cb);
          return;
        }
    }
  g_ptr_array_add (self->enroll_views, view);
  if (self->enroll_views->len == CENTRE_STAGES)
    fp_info ("centre done: now move your finger slightly between touches");
  fpi_device_enroll_progress (dev, self->enroll_views->len, NULL, NULL);
  if (self->enroll_views->len >= NR_ENROLL_STAGES)
    enroll_finish (self);
  else
    start_capture (self, TRUE, enroll_cb);
}

static void
dev_enroll (FpDevice *dev)
{
  FpiDeviceGoodix521d *self = FPI_DEVICE_GOODIX521D (dev);
  GError *error = NULL;

  if (!require_calibration (self, &error))
    {
      fpi_device_enroll_complete (dev, NULL, error);
      return;
    }
  g_clear_pointer (&self->enroll_views, g_ptr_array_unref);
  self->enroll_views = g_ptr_array_new_with_free_func ((GDestroyNotify) g_bytes_unref);
  start_capture (self, FALSE, enroll_cb);
}

/* ------------------------------------------------------ verify/identify */

static void
verify_cb (GObject *src, GAsyncResult *res, gpointer user_data)
{
  FpDevice *dev = FP_DEVICE (src);
  GError *error = NULL;
  g_autoptr(GBytes) probe = finish_capture (dev, res, &error);
  FpPrint *print;
  float score;

  (void) user_data;
  if (!probe)
    {
      if (is_retry (error))
        {
          fpi_device_verify_report (dev, FPI_MATCH_ERROR, NULL, error);
          fpi_device_verify_complete (dev, NULL);
        }
      else
        fpi_device_verify_complete (dev, error);
      return;
    }
  fpi_device_get_verify_data (dev, &print);
  score = score_print (print, probe);
  fp_info ("verify score %.1f (accept > %.1f)", score, ACCEPT_SCORE);
  fpi_device_verify_report (dev, score > ACCEPT_SCORE ? FPI_MATCH_SUCCESS : FPI_MATCH_FAIL,
                            NULL, NULL);
  fpi_device_verify_complete (dev, NULL);
}

static void
identify_cb (GObject *src, GAsyncResult *res, gpointer user_data)
{
  FpDevice *dev = FP_DEVICE (src);
  GError *error = NULL;
  g_autoptr(GBytes) probe = finish_capture (dev, res, &error);
  GPtrArray *prints;
  FpPrint *match = NULL;
  float best = 0;

  (void) user_data;
  if (!probe)
    {
      if (is_retry (error))
        {
          fpi_device_identify_report (dev, NULL, NULL, error);
          fpi_device_identify_complete (dev, NULL);
        }
      else
        fpi_device_identify_complete (dev, error);
      return;
    }
  fpi_device_get_identify_data (dev, &prints);
  for (guint i = 0; i < prints->len; i++)
    {
      FpPrint *p = g_ptr_array_index (prints, i);
      float s = score_print (p, probe);

      fp_dbg ("identify: print %u score %.1f", i, s);
      if (s > ACCEPT_SCORE && s > best)
        {
          best = s;
          match = p;
        }
    }
  fp_info ("identify best score %.1f (accept > %.1f)", best, ACCEPT_SCORE);
  fpi_device_identify_report (dev, match, NULL, NULL);
  fpi_device_identify_complete (dev, NULL);
}

static void
dev_verify (FpDevice *dev)
{
  GError *error = NULL;

  if (!require_calibration (FPI_DEVICE_GOODIX521D (dev), &error))
    {
      fpi_device_verify_complete (dev, error);
      return;
    }
  start_capture (FPI_DEVICE_GOODIX521D (dev), TRUE, verify_cb);
}

static void
dev_identify (FpDevice *dev)
{
  GError *error = NULL;

  if (!require_calibration (FPI_DEVICE_GOODIX521D (dev), &error))
    {
      fpi_device_identify_complete (dev, error);
      return;
    }
  start_capture (FPI_DEVICE_GOODIX521D (dev), TRUE, identify_cb);
}

/* -------------------------------------------------------------- GObject */

static const FpIdEntry id_table[] = {
  { .vid = 0x27c6, .pid = 0x521d },
  { .vid = 0, .pid = 0, .driver_data = 0 },
};

static void
fpi_device_goodix521d_finalize (GObject *obj)
{
  FpiDeviceGoodix521d *self = FPI_DEVICE_GOODIX521D (obj);

  g_clear_pointer (&self->session, g521d_session_free);
  g_clear_pointer (&self->enroll_views, g_ptr_array_unref);
  G_OBJECT_CLASS (fpi_device_goodix521d_parent_class)->finalize (obj);
}

static void
fpi_device_goodix521d_init (FpiDeviceGoodix521d *self)
{
  (void) self;
}

static void
fpi_device_goodix521d_class_init (FpiDeviceGoodix521dClass *klass)
{
  FpDeviceClass *dev_class = FP_DEVICE_CLASS (klass);

  G_OBJECT_CLASS (klass)->finalize = fpi_device_goodix521d_finalize;
  dev_class->id = "goodix521d";
  dev_class->full_name = "Goodix 27c6:521d (host matching)";
  dev_class->type = FP_DEVICE_TYPE_USB;
  dev_class->id_table = id_table;
  dev_class->nr_enroll_stages = NR_ENROLL_STAGES;
  dev_class->scan_type = FP_SCAN_TYPE_PRESS;
  dev_class->open = dev_open;
  dev_class->close = dev_close;
  dev_class->enroll = dev_enroll;
  dev_class->verify = dev_verify;
  dev_class->identify = dev_identify;
}

/* TOD entry point: libfprint looks this symbol up in lib*.so modules. */
G_MODULE_EXPORT GType
fpi_tod_shared_driver_get_type (void)
{
  return fpi_device_goodix521d_get_type ();
}
