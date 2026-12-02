/* g521d-pair: pair the Goodix 27c6:521d with a private TLS key.
 *
 *   g521d-pair status [--key FILE]     exit 0 only if paired with FILE
 *   g521d-pair pair   --firmware IMAGE [--key FILE] [--zero] [--yes]
 *
 * status is read-only. pair:
 *   1. validates the firmware image (byte-exact GFUSB_GM168SEC_APP_10034,
 *      sha256 0bec6b52...) BEFORE touching the device;
 *   2. loads the key file, or creates it (32 random bytes, mode 0600) if
 *      absent -- also before touching the device; --zero uses the public
 *      all-zero key instead (restores the stock/upstream state);
 *   3. if the sensor already holds that key: does nothing;
 *   4. otherwise, after confirmation: erase app -> IAP (0xA4), write the
 *      wrapped key, verify its hash, reflash the SAME 10034 image signed with
 *      the new key, soft-reset, verify firmware + key.
 * A sensor left in IAP by an interrupted run is resumed from step 4.
 * Never writes the IAP/bootloader region; never installs other firmware.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <gusb.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include "g521d-pair.h"

#define VID 0x27c6
#define PID 0x521d
#define IAP_FIRMWARE "MILAN_GM168SEC_IAP_10007"
#define KEY_DEFAULT  "/var/lib/fprint/goodix521d/psk.bin"

typedef struct {
  GUsbContext *ctx;
  GUsbDevice  *usb;
  G521dSession *s;
} Dev;

static void
dev_close (Dev *d)
{
  g_clear_pointer (&d->s, g521d_session_free);
  if (d->usb)
    g_usb_device_close (d->usb, NULL);
  g_clear_object (&d->usb);
  g_clear_object (&d->ctx);
}

/* (Re)open: the sensor re-enumerates after erase/reset, so use a fresh
 * context and retry for a few seconds. */
static gboolean
dev_open (Dev *d, GError **error)
{
  g_autoptr(GError) last = NULL;

  dev_close (d);
  for (int i = 0; i < 40; i++)
    {
      g_clear_error (&last);
      d->ctx = g_usb_context_new (&last);
      if (d->ctx)
        {
          d->usb = g_usb_context_find_by_vid_pid (d->ctx, VID, PID, &last);
          if (d->usb && g_usb_device_open (d->usb, &last))
            {
              d->s = g521d_session_open_raw (d->usb, NULL, &last);
              if (d->s)
                return TRUE;
              g_usb_device_close (d->usb, NULL);
            }
        }
      g_clear_object (&d->usb);
      g_clear_object (&d->ctx);
      g_usleep (250 * 1000);
    }
  g_propagate_prefixed_error (error, g_steal_pointer (&last), "cannot open sensor: ");
  return FALSE;
}

static void
sha256 (const guint8 *in, gsize n, guint8 out[32])
{
  unsigned int len = 0;

  if (!EVP_Digest (in, n, out, &len, EVP_sha256 (), NULL) || len != 32)
    g_error ("SHA-256 failed");
}

static char *
hex8 (const guint8 *h)
{
  return g_strdup_printf ("%02x%02x%02x%02x%02x%02x%02x%02x…",
                          h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
}

/* Read an existing 32-byte key. FALSE + NOENT error if absent. */
static gboolean
key_read (const char *path, guint8 psk[G521D_PSK_LEN], GError **error)
{
  g_autofree char *data = NULL;
  gsize len;

  if (!g_file_get_contents (path, &data, &len, error))
    return FALSE;
  if (len != G521D_PSK_LEN)
    {
      OPENSSL_cleanse (data, len);
      g_set_error (error, G521D_ERROR, G521D_ERROR_STATE,
                   "%s is not a %d-byte key", path, G521D_PSK_LEN);
      return FALSE;
    }
  memcpy (psk, data, G521D_PSK_LEN);
  OPENSSL_cleanse (data, len);
  return TRUE;
}

/* Create a new random key, durably, never overwriting an existing file. */
static gboolean
key_create (const char *path, guint8 psk[G521D_PSK_LEN], GError **error)
{
  g_autofree char *dir = g_path_get_dirname (path);
  int fd, dfd;

  if (RAND_bytes (psk, G521D_PSK_LEN) != 1)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_TLS, "RAND_bytes failed");
      return FALSE;
    }
  if (g_mkdir_with_parents (dir, 0700) != 0)
    {
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno),
                   "mkdir %s: %s", dir, g_strerror (errno));
      return FALSE;
    }
  fd = open (path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0)
    {
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno),
                   "create %s: %s", path, g_strerror (errno));
      return FALSE;
    }
  if (write (fd, psk, G521D_PSK_LEN) != G521D_PSK_LEN || fsync (fd) != 0)
    {
      int e = errno;

      close (fd);
      unlink (path);
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (e),
                   "write %s: %s", path, g_strerror (e));
      return FALSE;
    }
  close (fd);
  dfd = open (dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dfd >= 0)
    {
      fsync (dfd);
      close (dfd);
    }
  return TRUE;
}

static gboolean
confirm (const char *what)
{
  char line[16] = "";

  g_print ("\n%s\nType 'yes' to continue: ", what);
  fflush (stdout);
  if (!fgets (line, sizeof line, stdin))
    return FALSE;
  return g_strcmp0 (g_strstrip (line), "yes") == 0;
}

static int
cmd_status (const char *key_path)
{
  Dev d = { 0 };
  g_autoptr(GError) error = NULL;
  guint8 have[32], want[32], zero[G521D_PSK_LEN] = { 0 }, zhash[32], psk[G521D_PSK_LEN];
  g_autofree char *h = NULL;
  gboolean have_key;
  int rc = 0;

  if (!dev_open (&d, &error) || !g521d_session_read_key_hash (d.s, have, NULL, &error))
    {
      g_printerr ("error: %s\n", error->message);
      dev_close (&d);
      return 2;
    }
  sha256 (zero, sizeof zero, zhash);
  h = hex8 (have);
  g_print ("firmware: %s\nsensor key hash: %s\n", g521d_session_get_firmware (d.s), h);
  have_key = key_read (key_path, psk, &error);
  if (have_key)
    {
      sha256 (psk, sizeof psk, want);
      OPENSSL_cleanse (psk, sizeof psk);
    }
  if (memcmp (have, zhash, 32) == 0)
    {
      g_print ("state: public all-zero key (NOT paired)\n");
      rc = 1;
    }
  else if (have_key && memcmp (have, want, 32) == 0)
    g_print ("state: paired with %s\n", key_path);
  else
    {
      g_print ("state: private key that does NOT match %s%s%s\n", key_path,
               have_key ? "" : ": ", have_key ? "" : error->message);
      rc = 1;
    }
  if (g_strcmp0 (g521d_session_get_firmware (d.s), G521D_FW_TARGET) != 0)
    rc = 1;
  dev_close (&d);
  return rc;
}

static int
cmd_pair (const char *fw_path, const char *key_path, gboolean zero, gboolean yes)
{
  Dev d = { 0 };
  g_autoptr(GError) error = NULL;
  g_autoptr(GBytes) reframed = NULL;
  g_autofree char *image = NULL;
  gsize image_len;
  guint8 psk[G521D_PSK_LEN] = { 0 }, want[32], have[32];
  gboolean in_iap;
  int rc = 2;

  /* 1. firmware first: nothing below runs without a valid image */
  if (!fw_path)
    {
      g_printerr ("error: --firmware %s.bin is required\n", G521D_FW_TARGET);
      return 2;
    }
  if (!g_file_get_contents (fw_path, &image, &image_len, &error) ||
      !(reframed = g521d_fw_reframe ((const guint8 *) image, image_len, &error)))
    goto fail;
  g_print ("firmware image: %s OK (sha256 verified)\n", G521D_FW_TARGET);

  /* 2. key, persisted before any device write */
  if (zero)
    g_print ("key: public all-zero key (unpairing)\n");
  else if (key_read (key_path, psk, &error))
    g_print ("key: existing %s\n", key_path);
  else if (g_error_matches (error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
    {
      g_clear_error (&error);
      if (!key_create (key_path, psk, &error))
        goto fail;
      g_print ("key: generated %s (0600)\n", key_path);
    }
  else
    goto fail;
  sha256 (psk, sizeof psk, want);

  /* 3. current state */
  if (!dev_open (&d, &error))
    goto fail;
  in_iap = g_strcmp0 (g521d_session_get_firmware (d.s), IAP_FIRMWARE) == 0;
  if (!in_iap && g_strcmp0 (g521d_session_get_firmware (d.s), G521D_FW_TARGET) != 0)
    {
      g_set_error (&error, G521D_ERROR, G521D_ERROR_STATE,
                   "unexpected firmware '%s': refusing to touch it",
                   g521d_session_get_firmware (d.s));
      goto fail;
    }
  if (!g521d_session_read_key_hash (d.s, have, NULL, &error))
    goto fail;
  if (!in_iap && memcmp (have, want, 32) == 0)
    {
      g_print ("sensor already holds this key: nothing to do\n");
      rc = 0;
      goto out;
    }

  if (!yes && !confirm (in_iap
        ? "The sensor is in IAP (firmware update) mode from an interrupted run.\n"
          "This writes the key and reflashes " G521D_FW_TARGET " (same version)."
        : "This ERASES the sensor's firmware app (0xA4), writes the new key in\n"
          "update mode and reflashes " G521D_FW_TARGET " (same version, ~1 min).\n"
          "If it is interrupted, rerun this command to finish."))
    {
      g_printerr ("aborted, nothing written\n");
      rc = 1;
      goto out;
    }

  /* 4. erase -> IAP */
  if (!in_iap)
    {
      g_print ("[1/4] entering update mode (erase app)...\n");
      if (!g521d_pair_enter_iap (d.s, NULL, &error) || !dev_open (&d, &error))
        goto fail;
      if (g_strcmp0 (g521d_session_get_firmware (d.s), IAP_FIRMWARE) != 0)
        {
          g_set_error (&error, G521D_ERROR, G521D_ERROR_STATE,
                       "expected %s after erase, got '%s'", IAP_FIRMWARE,
                       g521d_session_get_firmware (d.s));
          goto fail;
        }
    }

  g_print ("[2/4] writing key...\n");
  if (!g521d_pair_write_key (d.s, psk, NULL, &error) ||
      !g521d_session_read_key_hash (d.s, have, NULL, &error))
    goto fail;
  if (memcmp (have, want, 32) != 0)
    {
      g_set_error (&error, G521D_ERROR, G521D_ERROR_STATE, "sensor reports a different key hash");
      goto fail;
    }

  g_print ("[3/4] flashing %s (%" G_GSIZE_FORMAT " bytes)...\n", G521D_FW_TARGET,
           g_bytes_get_size (reframed));
  if (!g521d_pair_flash (d.s, reframed, psk, NULL, &error))
    goto fail;

  g_print ("[4/4] resetting and verifying...\n");
  if (!g521d_pair_soft_reset (d.s, NULL, &error))
    goto fail;
  g_usleep (1000 * 1000);
  if (!dev_open (&d, &error) ||
      !g521d_session_read_key_hash (d.s, have, NULL, &error))
    goto fail;
  if (g_strcmp0 (g521d_session_get_firmware (d.s), G521D_FW_TARGET) != 0 ||
      memcmp (have, want, 32) != 0)
    {
      g_set_error (&error, G521D_ERROR, G521D_ERROR_STATE,
                   "after reset: firmware '%s', key %s", g521d_session_get_firmware (d.s),
                   memcmp (have, want, 32) == 0 ? "ok" : "MISMATCH");
      goto fail;
    }
  g_print ("paired: %s, %s key verified\n", G521D_FW_TARGET, zero ? "zero" : "private");
  if (zero)
    g_print ("note: remove %s if present; the sensor no longer uses it\n", key_path);
  rc = 0;
  goto out;

fail:
  g_printerr ("error: %s\n", error->message);
  if (d.s && g_strcmp0 (g521d_session_get_firmware (d.s), IAP_FIRMWARE) == 0)
    g_printerr ("the sensor is in update mode: rerun the same command to finish "
                "(or with --zero to restore the stock key)\n");
out:
  OPENSSL_cleanse (psk, sizeof psk);
  dev_close (&d);
  return rc;
}

int
main (int argc, char **argv)
{
  g_autofree char *fw = NULL;
  g_autofree char *key = NULL;
  gboolean zero = FALSE, yes = FALSE;
  GOptionEntry entries[] = {
    { "firmware", 'f', 0, G_OPTION_ARG_FILENAME, &fw, "Byte-exact " G521D_FW_TARGET " image", "IMAGE" },
    { "key", 'k', 0, G_OPTION_ARG_FILENAME, &key, "Key file (default " KEY_DEFAULT ")", "FILE" },
    { "zero", 0, 0, G_OPTION_ARG_NONE, &zero, "Pair with the public all-zero key (unpair)", NULL },
    { "yes", 'y', 0, G_OPTION_ARG_NONE, &yes, "Do not ask for confirmation", NULL },
    { NULL }
  };
  g_autoptr(GOptionContext) ctx = g_option_context_new ("status|pair - Goodix 521d key pairing");
  g_autoptr(GError) error = NULL;

  g_option_context_add_main_entries (ctx, entries, NULL);
  if (!g_option_context_parse (ctx, &argc, &argv, &error))
    {
      g_printerr ("error: %s\n", error->message);
      return 2;
    }
  if (!key)
    key = g_strdup (KEY_DEFAULT);
  if (argc == 2 && g_strcmp0 (argv[1], "status") == 0)
    return cmd_status (key);
  if (argc == 2 && g_strcmp0 (argv[1], "pair") == 0)
    return cmd_pair (fw, key, zero, yes);
  g_printerr ("%s", g_option_context_get_help (ctx, TRUE, NULL));
  return 2;
}
