/* Pairing the 27c6:521d with a private TLS pre-shared key.
 *
 * Linked ONLY into tools/g521d-pair, never into the libfprint module: these
 * are the erase / key-write / firmware-write operations.
 *
 * The MCU takes a new key only in IAP mode; entering IAP (0xA4) erases the
 * app, so pairing always ends with a reflash of the byte-exact APP 10034
 * image (same version, no downgrade), signed with a key derived from the new
 * PSK. Never touches the IAP/bootloader region.
 */
#pragma once

#include <glib.h>
#include "g521d-session.h"

G_BEGIN_DECLS

#define G521D_FW_TARGET      "GFUSB_GM168SEC_APP_10034"
#define G521D_FW_IMAGE_LEN   26049
#define G521D_FW_IMAGE_SHA256 \
  "0bec6b5292e0a64029cb0f624ae3bfc2a6e6e4ec642e50fd3bd4b60cf574312e"
#define G521D_WB_BLOB_LEN    96

/* Goodix "white-box" key wrapping (see capture/whitebox_psk.py):
 * IV || AES-128-CBC(K, IV, psk||pkcs7) || HMAC-SHA256(K||K2, ciphertext). */
gboolean g521d_wb_wrap_psk (const guint8 psk[G521D_PSK_LEN],
                            guint8       blob[G521D_WB_BLOB_LEN]);

/* CRC-32/MPEG-2 (poly 0x04c11db7, init ~0, no reflection, no xorout). */
guint32 g521d_crc32_mpeg2 (const guint8 *data, gsize len);

/* Validate the 10034 image (sha256) and reframe it the way the Windows
 * driver flashes it: u32 crc(subhdr) || subhdr(u32 bodylen, u32 crc(body)) || body. */
GBytes *g521d_fw_reframe (const guint8 *image, gsize len, GError **error);

/* CHECK_FIRMWARE HMAC over the reframed buffer, keyed from the PSK the MCU
 * holds: pmk = SHA-256(RFC 4279 premaster: u16 N || 0^N || u16 N || psk),
 * k = HMAC(pmk, 01..40), mac = HMAC(k, buf). */
gboolean g521d_fw_hmac (const guint8 psk[G521D_PSK_LEN], const guint8 *buf,
                        gsize len, guint8 mac[32]);

/* Device operations (raw session, see g521d_session_open_raw). */
gboolean g521d_pair_enter_iap   (G521dSession *s, GCancellable *c, GError **error);
gboolean g521d_pair_write_key   (G521dSession *s, const guint8 psk[G521D_PSK_LEN],
                                 GCancellable *c, GError **error);
gboolean g521d_pair_flash       (G521dSession *s, GBytes *reframed,
                                 const guint8 psk[G521D_PSK_LEN],
                                 GCancellable *c, GError **error);
gboolean g521d_pair_soft_reset  (G521dSession *s, GCancellable *c, GError **error);

G_END_DECLS
