/* Synchronous capture session for the Goodix 27c6:521d (APP 10034 + PSK).
 *
 * Port of capture/session.py. All calls block; the libfprint driver runs
 * them on a worker thread. TLS-PSK (PSK-AES128-CBC-SHA256 with the paired
 * key, host = TLS server) runs in-process over OpenSSL memory BIOs.
 *
 * Non-destructive: volatile sensor registers + config upload only. Erase,
 * key write and firmware write live in g521d-pair.c, which is linked only
 * into the g521d-pair tool, never into the libfprint module.
 */
#pragma once

#include <gio/gio.h>
#include <gusb.h>

#include "g521d-proto.h"

G_BEGIN_DECLS

typedef struct _G521dSession G521dSession;

typedef enum {
  G521D_MODE_FINGER,  /* reg 0x022c=05, header 45 03 + DAC a7/a1/a7/a3 */
  G521D_MODE_CLEAR,   /* reg 0x022c=0a, header 01 03 + DAC 127/121/127/123 */
} G521dMode;

#define G521D_PSK_LEN 32

/* The TLS pre-shared key paired with the sensor: the file named by
 * $G521D_PSK, else /var/lib/fprint/goodix521d/psk.bin (root-only, written by
 * g521d-pair). A missing, unreadable or malformed file is an error; there is
 * no fallback. A file of 32 zero bytes selects the public key of an unpaired
 * sensor (*is_zero = TRUE) and logs a warning. */
gboolean g521d_psk_load (guint8    psk[G521D_PSK_LEN],
                         gboolean *is_zero,
                         GError  **error);

/* usb must already be opened by the caller (libfprint opens it for drivers).
 * Loads the key (g521d_psk_load), claims interface 0, drains stale replies,
 * checks firmware is APP 10034 and that the sensor reports SHA-256 of that
 * key. Does not start a session. */
G521dSession *g521d_session_new (GUsbDevice   *usb,
                                 GCancellable *cancellable,
                                 GError      **error);

/* Low-level access for pairing/maintenance tools: claims the interface,
 * drains, reads the firmware version, and checks NOTHING else (works in
 * IAP mode). Not for capture: g521d_session_start needs g521d_session_new. */
G521dSession *g521d_session_open_raw (GUsbDevice   *usb,
                                      GCancellable *cancellable,
                                      GError      **error);

/* SHA-256 of the key the MCU holds (flags 0xbb020001). */
gboolean g521d_session_read_key_hash (G521dSession *self,
                                      guint8        hash[32],
                                      GCancellable *cancellable,
                                      GError      **error);

/* Protocol command + ACK (+ reply for _query). */
gboolean g521d_session_command (G521dSession *self, guint8 cmd,
                                const guint8 *payload, gsize len,
                                GCancellable *cancellable, GError **error);
GBytes  *g521d_session_query (G521dSession *self, guint8 cmd,
                              const guint8 *payload, gsize len,
                              GCancellable *cancellable, GError **error);

/* Reset sensor, read OTP, TLS handshake, upload config, enter FDT mode. */
gboolean g521d_session_start (G521dSession *self,
                              GCancellable *cancellable,
                              GError      **error);

/* One frame: G521D_PIXELS 12-bit values, row stride G521D_COLS. */
gboolean g521d_session_grab (G521dSession *self,
                             G521dMode     mode,
                             guint16      *pixels,
                             GCancellable *cancellable,
                             GError      **error);

/* Fraction of saturated active-area pixels in a finger-mode frame:
 * ~0.97 with no finger, ~0 with a finger on the sensor. */
double g521d_frame_saturation (const guint16 *pixels);

/* Fraction of 6x6 blocks of the active area that are NOT under the finger
 * (finger-mode block mean above the no-contact level). Full presses: <=3%;
 * a corner-only touch: ~35%. Takes a raw 64x80 frame as floats. */
double g521d_frame_uncovered (const float *pixels);

/* Poll finger-mode frames until a finger is present and covers the sensor
 * (or is lifted), stable over a few frames. Blocks until then, cancellation or error. */
gboolean g521d_session_wait_finger (G521dSession *self,
                                    gboolean      present,
                                    GCancellable *cancellable,
                                    GError      **error);

const char   *g521d_session_get_firmware (G521dSession *self);
const guint8 *g521d_session_get_otp      (G521dSession *self,
                                          gsize        *len);

/* Releases TLS state and interface 0. Never closes the GUsbDevice. */
void g521d_session_free (G521dSession *self);

G_DEFINE_AUTOPTR_CLEANUP_FUNC (G521dSession, g521d_session_free)

G_END_DECLS
