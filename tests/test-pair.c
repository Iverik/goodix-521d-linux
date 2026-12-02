/* Pairing crypto vs the Python implementation proven on-device
 * (capture/whitebox_psk.py, capture/provision_psk.py). */
#include <stdio.h>
#include <string.h>
#include <glib.h>
#include "g521d-pair.h"

static void
hex (const char *s, guint8 *out, gsize n)
{
  for (gsize i = 0; i < n; i++)
    sscanf (s + 2 * i, "%2hhx", &out[i]);
}

static void
test_crc (void)
{
  g_assert_cmphex (g521d_crc32_mpeg2 ((const guint8 *) "123456789", 9), ==, 0x0376e6e7);
}

static void
test_wrap (void)
{
  guint8 psk[32], blob[96], want[96];

  /* upstream's replayed zero-key blob */
  memset (psk, 0, 32);
  hex ("ec35ae3abb45ed3f12c4751f1e5c2cc05b3c5452e9104d9f2a3118644f37a04b"
       "6fd66b1d97cf80f1345f76c84f03ff30bb51bf308f2a9875c41e6592cd2a2f9e"
       "60809b17b5316037b69bb2fa5d4c8ac31edb3394046ec06bbdacc57da6a756c5", want, 96);
  g_assert_true (g521d_wb_wrap_psk (psk, blob));
  g_assert_cmpmem (blob, 96, want, 96);

  for (int i = 0; i < 32; i++)
    psk[i] = i;
  hex ("ec35ae3abb45ed3f12c4751f1e5c2cc019147cbb4d1b672389b25e83c8929855"
       "1a3b4e501275261e16977e5c7f516dbb416b4d71c942e9abe525635e351b65e4"
       "b4abb2eb90f69bc19bae6e08d58d52405eadb22a95e9e1839bebb37bf8aaace2", want, 96);
  g_assert_true (g521d_wb_wrap_psk (psk, blob));
  g_assert_cmpmem (blob, 96, want, 96);
}

static void
test_fw_hmac (void)
{
  guint8 psk[32] = { 0 }, buf[768], mac[32], want[32];

  for (int i = 0; i < 768; i++)
    buf[i] = i & 0xff;
  hex ("f60d829815e3ae559767fb5c6ec6d2b3a963b0a293b3f5829f4369811cf7008d", want, 32);
  g_assert_true (g521d_fw_hmac (psk, buf, sizeof buf, mac));
  g_assert_cmpmem (mac, 32, want, 32);

  for (int i = 0; i < 32; i++)
    psk[i] = i;
  hex ("1fa79d5d6723302068c4b93ab9a895329ce9d611e8842b1554a68a68bad1ca0b", want, 32);
  g_assert_true (g521d_fw_hmac (psk, buf, sizeof buf, mac));
  g_assert_cmpmem (mac, 32, want, 32);
}

static void
test_reframe_rejects_other_images (void)
{
  guint8 junk[G521D_FW_IMAGE_LEN] = { 0x18 };
  g_autoptr(GError) error = NULL;
  g_autoptr(GBytes) b = g521d_fw_reframe (junk, sizeof junk, &error);

  g_assert_null (b);
  g_assert_error (error, G521D_ERROR, G521D_ERROR_STATE);
}

/* With G521D_FW_IMAGE set (not in the repo: proprietary), check the real
 * image reframes to the known header (checked inside g521d_fw_reframe). */
static void
test_reframe_real_image (void)
{
  const char *path = g_getenv ("G521D_FW_IMAGE");
  g_autofree char *data = NULL;
  gsize len;
  g_autoptr(GError) error = NULL;
  g_autoptr(GBytes) b = NULL;

  if (!path || !g_file_get_contents (path, &data, &len, NULL))
    {
      g_test_skip ("G521D_FW_IMAGE not set");
      return;
    }
  b = g521d_fw_reframe ((const guint8 *) data, len, &error);
  g_assert_no_error (error);
  g_assert_cmpuint (g_bytes_get_size (b), ==, 26032);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/pair/crc32-mpeg2", test_crc);
  g_test_add_func ("/pair/wb-wrap", test_wrap);
  g_test_add_func ("/pair/fw-hmac", test_fw_hmac);
  g_test_add_func ("/pair/reframe-rejects", test_reframe_rejects_other_images);
  g_test_add_func ("/pair/reframe-real", test_reframe_real_image);
  return g_test_run ();
}
