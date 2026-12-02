#include "g521d-pair.h"

#include <string.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include "g521d-proto.h"

#define CMD_MCU_ERASE_APP     0xa4
#define CMD_PRESET_PSK_WRITE  0xe0
#define CMD_WRITE_FIRMWARE    0xf0
#define CMD_CHECK_FIRMWARE    0xf4

#define WB_WRITE_FLAGS        0xbb010003u
#define FW_CHUNK              256
#define FW_WRITE_NUMBER       2

/* Constants of the ASUS/Goodix Windows driver (Wbdi.dll SecWhiteEncrypt). */
static const guint8 WB_KEY[16] = {
  0xb7, 0xe7, 0xf2, 0x34, 0xc4, 0xe9, 0x8b, 0x9e,
  0xef, 0x95, 0xbf, 0xe6, 0x65, 0xba, 0xca, 0xd2,
};
static const guint8 WB_KEY2[16] = {
  0xb8, 0x0a, 0x0a, 0x33, 0xed, 0x2d, 0xde, 0x8a,
  0x98, 0xbe, 0x21, 0xf0, 0x29, 0x42, 0xad, 0x7f,
};
static const guint8 WB_IV[16] = {
  0xec, 0x35, 0xae, 0x3a, 0xbb, 0x45, 0xed, 0x3f,
  0x12, 0xc4, 0x75, 0x1f, 0x1e, 0x5c, 0x2c, 0xc0,
};
static const guint8 WB_PRE_FLAGS[10] = {
  0x56, 0xa5, 0xbb, 0x95, 0x6b, 0x7c, 0x8d, 0x9e, 0x00, 0x00,
};
/* Reframed-buffer header of the genuine 10034 image (sanity check). */
static const guint8 FW_REFRAMED_HEAD[12] = {
  0xf8, 0xb9, 0x2e, 0xd9, 0xa4, 0x65, 0x00, 0x00, 0x0f, 0x7e, 0xe1, 0x8d,
};

static void
put_u32 (guint8 *p, guint32 v)
{
  p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}

/* ------------------------------------------------------------- crypto */

gboolean
g521d_wb_wrap_psk (const guint8 psk[G521D_PSK_LEN], guint8 blob[G521D_WB_BLOB_LEN])
{
  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new ();
  guint8 mac_key[32];
  guint8 *ct = blob + 16;
  int n1 = 0, n2 = 0;
  unsigned int mlen = 0;
  gboolean ok = FALSE;

  memcpy (blob, WB_IV, 16);
  memcpy (mac_key, WB_KEY, 16);
  memcpy (mac_key + 16, WB_KEY2, 16);
  /* PKCS#7: 32-byte key -> one full padding block -> 48 bytes */
  if (ctx &&
      EVP_EncryptInit_ex (ctx, EVP_aes_128_cbc (), NULL, WB_KEY, WB_IV) &&
      EVP_EncryptUpdate (ctx, ct, &n1, psk, G521D_PSK_LEN) &&
      EVP_EncryptFinal_ex (ctx, ct + n1, &n2) &&
      n1 + n2 == 48 &&
      HMAC (EVP_sha256 (), mac_key, sizeof mac_key, ct, 48, blob + 64, &mlen) &&
      mlen == 32)
    ok = TRUE;
  EVP_CIPHER_CTX_free (ctx);
  OPENSSL_cleanse (mac_key, sizeof mac_key);
  return ok;
}

guint32
g521d_crc32_mpeg2 (const guint8 *data, gsize len)
{
  guint32 crc = 0xffffffffu;

  for (gsize i = 0; i < len; i++)
    {
      crc ^= (guint32) data[i] << 24;
      for (int b = 0; b < 8; b++)
        crc = crc & 0x80000000u ? (crc << 1) ^ 0x04c11db7u : crc << 1;
    }
  return crc;
}

GBytes *
g521d_fw_reframe (const guint8 *image, gsize len, GError **error)
{
  g_autofree char *sha = g_compute_checksum_for_data (G_CHECKSUM_SHA256, image, len);
  gsize verlen, bodylen;
  guint8 *out;

  if (len != G521D_FW_IMAGE_LEN || g_strcmp0 (sha, G521D_FW_IMAGE_SHA256) != 0)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_STATE,
                   "not the byte-exact %s image (sha256 %s)", G521D_FW_TARGET, sha);
      return NULL;
    }
  verlen = image[0] + 1;              /* version string length byte + string */
  bodylen = len - verlen - 4;         /* drop version header and 4-byte trailer */
  out = g_malloc (12 + bodylen);
  put_u32 (out + 4, bodylen);
  put_u32 (out + 8, g521d_crc32_mpeg2 (image + verlen, bodylen));
  put_u32 (out, g521d_crc32_mpeg2 (out + 4, 8));
  memcpy (out + 12, image + verlen, bodylen);
  if (memcmp (out, FW_REFRAMED_HEAD, sizeof FW_REFRAMED_HEAD) != 0)
    {
      g_free (out);
      g_set_error (error, G521D_ERROR, G521D_ERROR_STATE, "reframed header mismatch");
      return NULL;
    }
  return g_bytes_new_take (out, 12 + bodylen);
}

gboolean
g521d_fw_hmac (const guint8 psk[G521D_PSK_LEN], const guint8 *buf, gsize len,
               guint8 mac[32])
{
  guint8 premaster[2 + G521D_PSK_LEN + 2 + G521D_PSK_LEN] = { 0 };
  guint8 pmk[32], k[32], mod[64];
  unsigned int n = 0;
  gboolean ok;

  premaster[1] = G521D_PSK_LEN;                       /* u16 BE N, N zeros */
  premaster[2 + G521D_PSK_LEN + 1] = G521D_PSK_LEN;   /* u16 BE N, psk */
  memcpy (premaster + 4 + G521D_PSK_LEN, psk, G521D_PSK_LEN);
  for (int i = 0; i < 64; i++)
    mod[i] = i + 1;
  ok = EVP_Digest (premaster, sizeof premaster, pmk, &n, EVP_sha256 (), NULL) && n == 32 &&
       HMAC (EVP_sha256 (), pmk, 32, mod, sizeof mod, k, &n) && n == 32 &&
       HMAC (EVP_sha256 (), k, 32, buf, len, mac, &n) && n == 32;
  OPENSSL_cleanse (premaster, sizeof premaster);
  OPENSSL_cleanse (pmk, sizeof pmk);
  OPENSSL_cleanse (k, sizeof k);
  return ok;
}

/* -------------------------------------------------------- device ops */

static gboolean
reply_first_byte (GBytes *reply, guint8 want, const char *what, GError **error)
{
  const guint8 *d;

  if (!reply)
    return FALSE;
  d = g_bytes_get_data (reply, NULL);
  if (g_bytes_get_size (reply) < 1 || d[0] != want)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_DEVICE, "%s rejected by the sensor", what);
      return FALSE;
    }
  return TRUE;
}

gboolean
g521d_pair_enter_iap (G521dSession *s, GCancellable *c, GError **error)
{
  /* 0xA4 00 32 == Windows setiap == upstream mcu_erase_app(50): erases the
   * app and drops into IAP. The device then re-enumerates. */
  const guint8 payload[2] = { 0x00, 50 };
  g_autoptr(GBytes) reply = g521d_session_query (s, CMD_MCU_ERASE_APP, payload,
                                                 sizeof payload, c, error);

  return reply != NULL;
}

gboolean
g521d_pair_write_key (G521dSession *s, const guint8 psk[G521D_PSK_LEN],
                      GCancellable *c, GError **error)
{
  /* u32 total, u32 length, u32 offset, then pre_flags||u32 flags||u32 len||blob */
  const gsize data_len = sizeof WB_PRE_FLAGS + 8 + G521D_WB_BLOB_LEN;   /* 114 */
  guint8 msg[12 + sizeof WB_PRE_FLAGS + 8 + G521D_WB_BLOB_LEN];
  guint8 *d = msg + 12;
  g_autoptr(GBytes) reply = NULL;
  gboolean ok;

  put_u32 (msg, data_len);
  put_u32 (msg + 4, data_len);
  put_u32 (msg + 8, 0);
  memcpy (d, WB_PRE_FLAGS, sizeof WB_PRE_FLAGS);
  put_u32 (d + sizeof WB_PRE_FLAGS, WB_WRITE_FLAGS);
  put_u32 (d + sizeof WB_PRE_FLAGS + 4, G521D_WB_BLOB_LEN);
  if (!g521d_wb_wrap_psk (psk, d + sizeof WB_PRE_FLAGS + 8))
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_TLS, "key wrapping failed");
      return FALSE;
    }
  reply = g521d_session_query (s, CMD_PRESET_PSK_WRITE, msg, sizeof msg, c, error);
  OPENSSL_cleanse (msg, sizeof msg);
  ok = reply_first_byte (reply, 0x00, "key write", error);
  return ok;
}

gboolean
g521d_pair_flash (G521dSession *s, GBytes *reframed, const guint8 psk[G521D_PSK_LEN],
                  GCancellable *c, GError **error)
{
  gsize len;
  const guint8 *buf = g_bytes_get_data (reframed, &len);
  guint8 mac[32];
  g_autoptr(GBytes) check = NULL;

  for (gsize off = 0; off < len; off += FW_CHUNK)
    {
      gsize n = MIN (FW_CHUNK, len - off);
      guint8 msg[12 + FW_CHUNK];
      g_autoptr(GBytes) reply = NULL;

      put_u32 (msg, off);
      put_u32 (msg + 4, n);
      put_u32 (msg + 8, FW_WRITE_NUMBER);
      memcpy (msg + 12, buf + off, n);
      reply = g521d_session_query (s, CMD_WRITE_FIRMWARE, msg, 12 + n, c, error);
      if (!reply_first_byte (reply, 0x01, "firmware write", error))
        return FALSE;
    }
  if (!g521d_fw_hmac (psk, buf, len, mac))
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_TLS, "HMAC failed");
      return FALSE;
    }
  check = g521d_session_query (s, CMD_CHECK_FIRMWARE, mac, sizeof mac, c, error);
  return reply_first_byte (check, 0x01, "firmware signature check", error);
}

gboolean
g521d_pair_soft_reset (G521dSession *s, GCancellable *c, GError **error)
{
  const guint8 payload[2] = { 0x02, 50 };   /* soft-reset MCU, 50 ms */

  /* ACK only; the device re-enumerates right after. */
  return g521d_session_command (s, G521D_CMD_RESET, payload, sizeof payload, c, error);
}
