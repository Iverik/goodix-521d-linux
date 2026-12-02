#include "g521d-session.h"

#include <string.h>
#include <errno.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>

#define IFACE         0
#define EP_OUT        0x01
#define EP_IN         0x83
#define PACKET        64
#define READ_MAX      0x10000
#define TIMEOUT_MS    5000
#define IMAGE_TIMEOUT 3000
#define DRAIN_MS      100

#define TARGET_FIRMWARE "GFUSB_GM168SEC_APP_10034"
#define PSK_FLAGS       0xbb020001u

#define PSK_ENV         "G521D_PSK"
#define PSK_DEFAULT     "/var/lib/fprint/goodix521d/psk.bin"

/* driver_52xd.py DEVICE_CONFIG (byte-identical on 10019 and 10034). */
static const char DEVICE_CONFIG_HEX[] =
  "701160712c9d2cc91ce518fd00fd00fd03ba000180ca0008008400bec38600b1"
  "b68800baba8a00b3b38c00bcbc8e00b1b19000bbbb9200b1b194000000960000"
  "00980000009a000000d2000000d4000000d6000000d800000050000105d00000"
  "00700000007200785674003412200010402a0102042200012024003200800001"
  "005c000101560024205800010232000402660000027c00005882007f082a0182"
  "072200012024001400800001405c00ea00560006145800040232000c02660000"
  "027c000058820080082a0108005c000101540000016200080464001000660000"
  "027c0000582a0108005c00e8005200080054000001660000027c00005820c50e";

/* Upstream unit's FDT base. Unused for detection (we poll frames). */
static const guint8 FDT_BASE[16] = {
  0x8d, 0x8d, 0x86, 0x86, 0x97, 0x97, 0x8f, 0x8f,
  0x9b, 0x9b, 0x92, 0x92, 0x96, 0x96, 0x8c, 0x8c,
};

/* DAC words, little-endian: (hi ? 0x100 : 0) | v */
static const guint8 CLEAR_DAC[8]  = { 0x27, 0x01, 0x21, 0x01, 0x27, 0x01, 0x23, 0x01 };
static const guint8 FINGER_DAC[8] = { 0xa7, 0x00, 0xa1, 0x00, 0xa7, 0x00, 0xa3, 0x00 };

struct _G521dSession {
  guint8      psk[G521D_PSK_LEN];
  gboolean    psk_is_zero;
  GUsbDevice *usb;
  gboolean    claimed;
  char       *firmware;
  GBytes     *otp;
  SSL_CTX    *ssl_ctx;
  SSL        *ssl;
  BIO        *rbio;  /* device -> TLS server (we write, SSL reads) */
  BIO        *wbio;  /* TLS server -> device (SSL writes, we read) */
  gboolean    started;
};

/* ------------------------------------------------------------------ USB */

static gboolean
usb_write (G521dSession *self, const guint8 *data, gsize len,
           GCancellable *c, GError **error)
{
  gsize padded = (len + PACKET - 1) / PACKET * PACKET;
  g_autofree guint8 *buf = g_malloc0 (padded);

  memcpy (buf, data, len);
  for (gsize off = 0; off < padded; off += PACKET)
    {
      gsize actual = 0;

      if (!g_usb_device_bulk_transfer (self->usb, EP_OUT, buf + off, PACKET,
                                       &actual, TIMEOUT_MS, c, error))
        return FALSE;
      if (actual != PACKET)
        {
          g_set_error (error, G521D_ERROR, G521D_ERROR_PROTOCOL,
                       "short USB write (%" G_GSIZE_FORMAT "/%d)", actual, PACKET);
          return FALSE;
        }
    }
  return TRUE;
}

/* One bulk IN transfer carries one whole device message. */
static GBytes *
usb_read (G521dSession *self, guint timeout_ms, GCancellable *c, GError **error)
{
  guint8 *buf = g_malloc (READ_MAX);
  gsize actual = 0;

  if (!g_usb_device_bulk_transfer (self->usb, EP_IN, buf, READ_MAX, &actual,
                                   timeout_ms, c, error))
    {
      g_free (buf);
      return NULL;
    }
  return g_bytes_new_take (buf, actual);
}

static gboolean
is_timeout (const GError *e)
{
  return g_error_matches (e, G_USB_DEVICE_ERROR, G_USB_DEVICE_ERROR_TIMED_OUT);
}

/* Drop replies left behind by an interrupted earlier session. */
static gboolean
drain (G521dSession *self, GCancellable *c, GError **error)
{
  for (int i = 0; i < 64; i++)
    {
      g_autoptr(GError) e = NULL;
      g_autoptr(GBytes) b = usb_read (self, DRAIN_MS, c, &e);

      if (b)
        {
          g_debug ("drained stale %" G_GSIZE_FORMAT "-byte message",
                   g_bytes_get_size (b));
          continue;
        }
      if (is_timeout (e))
        return TRUE;
      g_propagate_error (error, g_steal_pointer (&e));
      return FALSE;
    }
  g_set_error (error, G521D_ERROR, G521D_ERROR_STATE, "device keeps sending data");
  return FALSE;
}

/* ------------------------------------------------------------- messages */

static gboolean
send_pack (G521dSession *self, guint8 flags, const guint8 *payload, gsize len,
           GCancellable *c, GError **error)
{
  g_autoptr(GByteArray) pack = g521d_pack_encode (flags, payload, len);

  if (!pack)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_PROTOCOL,
                   "message too long (%" G_GSIZE_FORMAT " bytes)", len);
      return FALSE;
    }
  return usb_write (self, pack->data, pack->len, c, error);
}

/* Read one message, require the given pack flags, return its payload. */
static GBytes *
read_pack (G521dSession *self, guint8 want_flags, guint timeout_ms,
           GCancellable *c, GError **error)
{
  g_autoptr(GBytes) msg = usb_read (self, timeout_ms, c, error);
  const guint8 *payload;
  gsize plen;
  guint8 flags;

  if (!msg)
    return NULL;
  if (!g521d_pack_decode (g_bytes_get_data (msg, NULL), g_bytes_get_size (msg),
                          &flags, &payload, &plen, error))
    return NULL;
  if (flags != want_flags)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_PROTOCOL,
                   "expected pack flags 0x%02x, got 0x%02x", want_flags, flags);
      return NULL;
    }
  return g_bytes_new (payload, plen);
}

/* Read one 0xa0 protocol message for cmd, return its payload. */
static GBytes *
read_proto (G521dSession *self, guint8 want_cmd, guint timeout_ms,
            GCancellable *c, GError **error)
{
  g_autoptr(GBytes) pack = read_pack (self, G521D_FLAGS_MESSAGE_PROTOCOL,
                                      timeout_ms, c, error);
  const guint8 *payload;
  gsize plen;
  guint8 cmd;

  if (!pack)
    return NULL;
  if (!g521d_proto_decode (g_bytes_get_data (pack, NULL), g_bytes_get_size (pack),
                           TRUE, &cmd, &payload, &plen, error))
    return NULL;
  if (cmd != want_cmd)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_PROTOCOL,
                   "expected reply to 0x%02x, got 0x%02x", want_cmd, cmd);
      return NULL;
    }
  return g_bytes_new (payload, plen);
}

/* Send a protocol command and consume its ACK. */
static gboolean
command (G521dSession *self, guint8 cmd, const guint8 *payload, gsize len,
         GCancellable *c, GError **error)
{
  g_autoptr(GByteArray) proto = g521d_proto_encode (cmd, payload, len, TRUE);
  g_autoptr(GBytes) ack = NULL;
  const guint8 *a;

  if (!send_pack (self, G521D_FLAGS_MESSAGE_PROTOCOL, proto->data, proto->len, c, error))
    return FALSE;
  ack = read_proto (self, G521D_CMD_ACK, TIMEOUT_MS, c, error);
  if (!ack)
    return FALSE;
  a = g_bytes_get_data (ack, NULL);
  if (g_bytes_get_size (ack) < 2 || a[0] != cmd || !(a[1] & 0x01))
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_PROTOCOL,
                   "bad ACK for command 0x%02x", cmd);
      return FALSE;
    }
  return TRUE;
}

/* Command + ACK + protocol reply. */
static GBytes *
query (G521dSession *self, guint8 cmd, const guint8 *payload, gsize len,
       GCancellable *c, GError **error)
{
  if (!command (self, cmd, payload, len, c, error))
    return NULL;
  return read_proto (self, cmd, TIMEOUT_MS, c, error);
}

static gboolean
nop (G521dSession *self, GCancellable *c, GError **error)
{
  static const guint8 zero[4] = { 0 };
  g_autoptr(GByteArray) proto = g521d_proto_encode (G521D_CMD_NOP, zero, 4, FALSE);

  /* The MCU may or may not ACK a NOP; any reply is drained afterwards. */
  return send_pack (self, G521D_FLAGS_MESSAGE_PROTOCOL, proto->data, proto->len, c, error);
}

static gboolean
write_register (G521dSession *self, guint16 addr, guint8 v0, guint8 v1,
                GCancellable *c, GError **error)
{
  const guint8 msg[5] = { 0x00, addr & 0xff, addr >> 8, v0, v1 };

  return command (self, G521D_CMD_WRITE_SENSOR_REGISTER, msg, sizeof msg, c, error);
}

static gboolean
first_byte_is (GBytes *b, guint8 want, const char *what, GError **error)
{
  const guint8 *d = g_bytes_get_data (b, NULL);

  if (g_bytes_get_size (b) < 1 || d[0] != want)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_DEVICE, "%s failed", what);
      return FALSE;
    }
  return TRUE;
}

/* ------------------------------------------------------------------ TLS */

static unsigned int
psk_server_cb (SSL *ssl, const char *identity, unsigned char *psk,
               unsigned int max_psk_len)
{
  G521dSession *self = SSL_get_app_data (ssl);

  (void) identity;  /* device always sends "Client_identity" */
  if (!self || max_psk_len < G521D_PSK_LEN)
    return 0;
  memcpy (psk, self->psk, G521D_PSK_LEN);
  return G521D_PSK_LEN;
}

gboolean
g521d_psk_load (guint8 psk[G521D_PSK_LEN], gboolean *is_zero, GError **error)
{
  const char *env = g_getenv (PSK_ENV);
  const char *path = env && *env ? env : PSK_DEFAULT;
  g_autofree char *data = NULL;
  g_autoptr(GError) local = NULL;
  gsize len;

  if (!g_file_get_contents (path, &data, &len, &local))
    {
      /* No silent fallback to the public all-zero key: with it, any USB
       * device that claims to be the sensor can complete the handshake and
       * feed images to the matcher. An unpaired sensor needs an explicit
       * key file of 32 zero bytes. */
      if (g_error_matches (local, G_FILE_ERROR, G_FILE_ERROR_NOENT) && !(env && *env))
        g_set_error (error, G521D_ERROR, G521D_ERROR_STATE,
                     "no sensor key at %s: pair the sensor with 'sudo g521d-pair pair'", path);
      else
        g_set_error (error, G521D_ERROR, G521D_ERROR_STATE,
                     "cannot read sensor key %s: %s%s", path, local->message,
                     env && *env ? "" : " (as non-root, set " PSK_ENV " to a readable copy)");
      return FALSE;
    }
  if (len != G521D_PSK_LEN)
    {
      OPENSSL_cleanse (data, len);
      g_set_error (error, G521D_ERROR, G521D_ERROR_STATE,
                   "sensor key %s must be exactly %d bytes", path, G521D_PSK_LEN);
      return FALSE;
    }
  memcpy (psk, data, G521D_PSK_LEN);
  OPENSSL_cleanse (data, len);
  *is_zero = TRUE;
  for (int i = 0; i < G521D_PSK_LEN; i++)
    *is_zero &= psk[i] == 0;
  if (*is_zero)
    g_warning ("sensor key %s is the public all-zero key: the USB channel is "
               "not authenticated (pair with 'sudo g521d-pair pair')", path);
  return TRUE;
}

static void
set_tls_error (GError **error, const char *what)
{
  char buf[256] = "unknown";
  unsigned long e = ERR_get_error ();

  if (e)
    ERR_error_string_n (e, buf, sizeof buf);
  ERR_clear_error ();
  g_set_error (error, G521D_ERROR, G521D_ERROR_TLS, "%s: %s", what, buf);
}

static gboolean
tls_init (G521dSession *self, GError **error)
{
  self->ssl_ctx = SSL_CTX_new (TLS_server_method ());
  if (!self->ssl_ctx ||
      !SSL_CTX_set_min_proto_version (self->ssl_ctx, TLS1_2_VERSION) ||
      !SSL_CTX_set_max_proto_version (self->ssl_ctx, TLS1_2_VERSION) ||
      !SSL_CTX_set_cipher_list (self->ssl_ctx, "PSK-AES128-CBC-SHA256"))
    {
      set_tls_error (error, "TLS context setup");
      return FALSE;
    }
  SSL_CTX_set_psk_server_callback (self->ssl_ctx, psk_server_cb);
  SSL_CTX_set_options (self->ssl_ctx, SSL_OP_NO_TICKET | SSL_OP_NO_RENEGOTIATION);

  self->ssl = SSL_new (self->ssl_ctx);
  if (self->ssl)
    SSL_set_app_data (self->ssl, self);
  self->rbio = BIO_new (BIO_s_mem ());
  self->wbio = BIO_new (BIO_s_mem ());
  if (!self->ssl || !self->rbio || !self->wbio)
    {
      set_tls_error (error, "TLS object setup");
      return FALSE;
    }
  BIO_set_mem_eof_return (self->rbio, -1);  /* empty == retry, not EOF */
  SSL_set_bio (self->ssl, self->rbio, self->wbio);  /* ssl owns both */
  SSL_set_accept_state (self->ssl);
  return TRUE;
}

static void
tls_free (G521dSession *self)
{
  g_clear_pointer (&self->ssl, SSL_free);  /* frees rbio/wbio too */
  self->rbio = self->wbio = NULL;
  g_clear_pointer (&self->ssl_ctx, SSL_CTX_free);
}

static gboolean
tls_feed (G521dSession *self, GBytes *data, GError **error)
{
  gsize n = g_bytes_get_size (data);

  if (n && BIO_write (self->rbio, g_bytes_get_data (data, NULL), n) != (int) n)
    {
      set_tls_error (error, "TLS input");
      return FALSE;
    }
  return TRUE;
}

/* Send everything the TLS server has queued to the device as one 0xb0 pack. */
static gboolean
tls_flush (G521dSession *self, GCancellable *c, GError **error)
{
  char *data;
  long n = BIO_get_mem_data (self->wbio, &data);
  gboolean ok;

  if (n <= 0)
    return TRUE;
  ok = send_pack (self, G521D_FLAGS_TLS, (const guint8 *) data, n, c, error);
  (void) BIO_reset (self->wbio);
  return ok;
}

/* Device is the TLS client: it sends ClientHello in reply to 0xd0. */
static gboolean
tls_handshake (G521dSession *self, GCancellable *c, GError **error)
{
  static const guint8 zero2[2] = { 0 };
  g_autoptr(GBytes) hello = NULL;
  int r;

  if (!tls_init (self, error))
    return FALSE;
  if (!command (self, G521D_CMD_REQUEST_TLS_CONNECTION, zero2, 2, c, error))
    return FALSE;
  hello = read_pack (self, G521D_FLAGS_TLS, TIMEOUT_MS, c, error);
  if (!hello || !tls_feed (self, hello, error))
    return FALSE;

  /* ClientHello -> ServerHello..ServerHelloDone; then the device sends
   * ClientKeyExchange, ChangeCipherSpec, Finished as separate messages. */
  for (int round = 0; round < 6; round++)
    {
      r = SSL_do_handshake (self->ssl);
      if (r == 1)
        break;
      if (SSL_get_error (self->ssl, r) != SSL_ERROR_WANT_READ)
        {
          set_tls_error (error, "TLS handshake");
          return FALSE;
        }
      if (!tls_flush (self, c, error))
        return FALSE;

      g_autoptr(GBytes) in = read_pack (self, G521D_FLAGS_TLS, TIMEOUT_MS, c, error);
      if (!in || !tls_feed (self, in, error))
        return FALSE;
    }
  if (!SSL_is_init_finished (self->ssl))
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_TLS, "TLS handshake did not finish");
      return FALSE;
    }
  /* ChangeCipherSpec + Finished back to the device. */
  if (!tls_flush (self, c, error))
    return FALSE;
  g_usleep (10 * 1000);  /* upstream: avoids a USB timeout on the next command */
  g_debug ("TLS established: %s", SSL_get_cipher_name (self->ssl));
  return TRUE;
}

/* Decrypt exactly n bytes of application data already fed to the TLS server. */
static gboolean
tls_read_exact (G521dSession *self, guint8 *out, gsize n, GError **error)
{
  gsize got = 0;

  while (got < n)
    {
      int r = SSL_read (self->ssl, out + got, n - got);

      if (r <= 0)
        {
          int e = SSL_get_error (self->ssl, r);

          if (e == SSL_ERROR_WANT_READ)
            g_set_error (error, G521D_ERROR, G521D_ERROR_TLS,
                         "image record incomplete (%" G_GSIZE_FORMAT "/%" G_GSIZE_FORMAT ")",
                         got, n);
          else
            set_tls_error (error, "TLS decrypt");
          return FALSE;
        }
      got += r;
    }
  return TRUE;
}

/* --------------------------------------------------------------- public */

G521dSession *
g521d_session_open_raw (GUsbDevice *usb, GCancellable *c, GError **error)
{
  g_autoptr(G521dSession) self = g_new0 (G521dSession, 1);
  g_autoptr(GBytes) fw = NULL;
  const guint8 zero2[2] = { 0 };

  self->usb = g_object_ref (usb);
  if (!g_usb_device_claim_interface (usb, IFACE,
                                     G_USB_DEVICE_CLAIM_INTERFACE_BIND_KERNEL_DRIVER,
                                     error))
    return NULL;
  self->claimed = TRUE;

  if (!drain (self, c, error) || !nop (self, c, error) || !drain (self, c, error))
    return NULL;

  fw = query (self, G521D_CMD_FIRMWARE_VERSION, zero2, 2, c, error);
  if (!fw)
    return NULL;
  self->firmware = g_strndup (g_bytes_get_data (fw, NULL), g_bytes_get_size (fw));
  return g_steal_pointer (&self);
}

gboolean
g521d_session_read_key_hash (G521dSession *self, guint8 hash[32],
                             GCancellable *c, GError **error)
{
  /* length 32, offset 0, flags, 0 (all u32le) */
  const guint8 req[16] = { 32, 0, 0, 0, 0, 0, 0, 0,
                           PSK_FLAGS & 0xff, (PSK_FLAGS >> 8) & 0xff,
                           (PSK_FLAGS >> 16) & 0xff, PSK_FLAGS >> 24, 0, 0, 0, 0 };
  g_autoptr(GBytes) reply = query (self, G521D_CMD_PRESET_PSK_READ_R, req, sizeof req, c, error);
  const guint8 *p;
  gsize plen;
  guint32 flags, len;

  if (!reply)
    return FALSE;
  p = g_bytes_get_data (reply, &plen);
  if (plen < 9 + 32 || p[0] != 0x00)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_DEVICE, "key hash read failed");
      return FALSE;
    }
  flags = p[1] | p[2] << 8 | p[3] << 16 | (guint32) p[4] << 24;
  len = p[5] | p[6] << 8 | p[7] << 16 | (guint32) p[8] << 24;
  if (flags != PSK_FLAGS || len != 32)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_PROTOCOL, "unexpected key hash reply");
      return FALSE;
    }
  memcpy (hash, p + 9, 32);
  return TRUE;
}

GBytes *
g521d_session_query (G521dSession *self, guint8 cmd, const guint8 *payload,
                     gsize len, GCancellable *c, GError **error)
{
  return query (self, cmd, payload, len, c, error);
}

gboolean
g521d_session_command (G521dSession *self, guint8 cmd, const guint8 *payload,
                       gsize len, GCancellable *c, GError **error)
{
  return command (self, cmd, payload, len, c, error);
}

G521dSession *
g521d_session_new (GUsbDevice *usb, GCancellable *c, GError **error)
{
  g_autoptr(G521dSession) self = NULL;
  guint8 psk[G521D_PSK_LEN];
  gboolean is_zero;
  guint8 want_hash[32], have_hash[32];
  unsigned int hlen = 0;

  if (!g521d_psk_load (psk, &is_zero, error))
    return NULL;
  /* The MCU reports SHA-256 of the key it holds (zero key: 66687aad...). A
   * consistency check only: the reply is plaintext and could be replayed.
   * The TLS handshake below is what proves the device holds the key. */
  if (!EVP_Digest (psk, G521D_PSK_LEN, want_hash, &hlen, EVP_sha256 (), NULL) || hlen != 32)
    {
      OPENSSL_cleanse (psk, sizeof psk);
      set_tls_error (error, "SHA-256");
      return NULL;
    }

  self = g521d_session_open_raw (usb, c, error);
  if (self)
    {
      memcpy (self->psk, psk, G521D_PSK_LEN);
      self->psk_is_zero = is_zero;
    }
  OPENSSL_cleanse (psk, sizeof psk);
  if (!self)
    return NULL;

  if (g_strcmp0 (self->firmware, TARGET_FIRMWARE) != 0)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_STATE,
                   "unsupported firmware '%s' (need %s)", self->firmware, TARGET_FIRMWARE);
      return NULL;
    }
  if (!g521d_session_read_key_hash (self, have_hash, c, error))
    return NULL;
  if (memcmp (have_hash, want_hash, 32) != 0)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_STATE,
                   "sensor key does not match %s (re-pair with 'sudo g521d-pair pair')",
                   g_getenv (PSK_ENV) && *g_getenv (PSK_ENV) ? g_getenv (PSK_ENV) : PSK_DEFAULT);
      return NULL;
    }
  return g_steal_pointer (&self);
}

gboolean
g521d_session_start (G521dSession *self, GCancellable *c, GError **error)
{
  static const guint8 zero2[2] = { 0 };
  const guint8 reset[2] = { 0x05, 20 };            /* reset sensor, 20 ms */
  const guint8 chip_id[4] = { 0x00, 0x00, 0x00, 4 };
  const guint8 drv_state[2] = { 0x01, 0x00 };
  g_autoptr(GBytes) r = NULL;
  g_autoptr(GBytes) id = NULL;
  g_autoptr(GBytes) cfg_reply = NULL;
  g_autoptr(GBytes) pov = NULL;
  g_autoptr(GBytes) fdt = NULL;
  g_autofree guint8 *cfg = NULL;
  gsize cfg_len = strlen (DEVICE_CONFIG_HEX) / 2;
  guint8 mode[2 + 8 + 16 + 1];

  g_return_val_if_fail (!self->started, FALSE);

  r = query (self, G521D_CMD_RESET, reset, sizeof reset, c, error);
  if (!r || !first_byte_is (r, 0x01, "sensor reset", error))
    return FALSE;
  id = query (self, G521D_CMD_READ_SENSOR_REGISTER, chip_id, sizeof chip_id, c, error);
  if (!id)
    return FALSE;
  g_clear_pointer (&self->otp, g_bytes_unref);
  self->otp = query (self, G521D_CMD_READ_OTP, zero2, 2, c, error);
  if (!self->otp)
    return FALSE;

  if (!tls_handshake (self, c, error))
    return FALSE;

  cfg = g_malloc (cfg_len);
  for (gsize i = 0; i < cfg_len; i++)
    cfg[i] = g_ascii_xdigit_value (DEVICE_CONFIG_HEX[2 * i]) << 4 |
             g_ascii_xdigit_value (DEVICE_CONFIG_HEX[2 * i + 1]);
  cfg_reply = query (self, G521D_CMD_UPLOAD_CONFIG_MCU, cfg, cfg_len, c, error);
  if (!cfg_reply || !first_byte_is (cfg_reply, 0x01, "config upload", error))
    return FALSE;
  if (!command (self, G521D_CMD_SET_DRV_STATE, drv_state, 2, c, error))
    return FALSE;
  pov = query (self, G521D_CMD_MCU_GET_POV_IMAGE, zero2, 2, c, error);
  if (!pov)
    return FALSE;

  mode[0] = 0x0d;
  mode[1] = 0x01;
  memcpy (mode + 2, CLEAR_DAC, 8);
  memcpy (mode + 10, FDT_BASE, 16);
  mode[26] = 0x00;
  if (!command (self, G521D_CMD_MCU_SWITCH_TO_FDT_MODE, mode, sizeof mode, c, error))
    return FALSE;
  mode[26] = 0x01;
  fdt = query (self, G521D_CMD_MCU_SWITCH_TO_FDT_MODE, mode, sizeof mode, c, error);
  if (!fdt)
    return FALSE;

  self->started = TRUE;
  return TRUE;
}

gboolean
g521d_session_grab (G521dSession *self, G521dMode m, guint16 *pixels,
                    GCancellable *c, GError **error)
{
  guint8 reg = m == G521D_MODE_FINGER ? 0x05 : 0x0a;
  guint8 header[10] = { m == G521D_MODE_FINGER ? 0x45 : 0x01, 0x03 };
  g_autoptr(GBytes) img = NULL;
  g_autoptr(GBytes) record = NULL;
  guint8 plain[G521D_PLAIN_BYTES];
  gsize n;

  g_return_val_if_fail (self->started, FALSE);
  memcpy (header + 2, m == G521D_MODE_FINGER ? FINGER_DAC : CLEAR_DAC, 8);

  if (!write_register (self, 0x022c, reg, 0x03, c, error))
    return FALSE;
  if (!command (self, G521D_CMD_MCU_GET_IMAGE, header, sizeof header, c, error))
    return FALSE;
  img = read_pack (self, G521D_FLAGS_TLS_DATA, IMAGE_TIMEOUT, c, error);
  if (!img)
    return FALSE;
  n = g_bytes_get_size (img);
  if (n <= 9)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_PROTOCOL, "image message too short");
      return FALSE;
    }
  /* 9-byte image sub-header, then the TLS application-data record(s). */
  record = g_bytes_new_from_bytes (img, 9, n - 9);
  if (!tls_feed (self, record, error) ||
      !tls_read_exact (self, plain, sizeof plain, error))
    return FALSE;
  if (!write_register (self, 0x022c, reg, 0x02, c, error))
    return FALSE;

  g521d_decode_image (plain, pixels);  /* trailing 4 bytes: unknown (crc?) */
  return TRUE;
}

#define PRESENT_SAT    0.02
#define LIFTED_SAT     0.60
#define PRESENT_STABLE 3
#define LIFTED_STABLE  2
#define POLL_SLEEP_US  20000

double
g521d_frame_saturation (const guint16 *px)
{
  guint sat = 0, n = 0;

  for (int r = 1; r < G521D_ROWS - 1; r++)
    for (int c = 1; c < G521D_COLS - 1; c++, n++)
      sat += px[r * G521D_COLS + c] >= G521D_PIXEL_MAX;
  return (double) sat / n;
}

#define UNCOVERED_LEVEL 2800.0
#define PRESENT_UNCOVERED 0.08

double
g521d_frame_uncovered (const float *px)
{
  guint off = 0, n = 0;

  /* active area is rows 1..78, cols 1..62: 13 x 10 blocks of 6x6 */
  for (int br = 0; br < 13; br++)
    for (int bc = 0; bc < 10; bc++, n++)
      {
        double sum = 0;

        for (int r = 0; r < 6; r++)
          for (int c = 0; c < 6; c++)
            sum += px[(1 + br * 6 + r) * G521D_COLS + 1 + bc * 6 + c];
        off += sum / 36 > UNCOVERED_LEVEL;
      }
  return (double) off / n;
}

gboolean
g521d_session_wait_finger (G521dSession *self, gboolean present,
                           GCancellable *c, GError **error)
{
  guint16 px[G521D_PIXELS];
  guint stable = 0;

  for (;;)
    {
      double sat;

      if (g_cancellable_set_error_if_cancelled (c, error))
        return FALSE;
      if (!g521d_session_grab (self, G521D_MODE_FINGER, px, c, error))
        return FALSE;
      sat = g521d_frame_saturation (px);
      if (present && sat <= PRESENT_SAT)
        {
          float f[G521D_PIXELS];

          for (int i = 0; i < G521D_PIXELS; i++)
            f[i] = px[i];
          /* touching but not yet covering the sensor: keep waiting */
          if (g521d_frame_uncovered (f) > PRESENT_UNCOVERED)
            sat = 1.0;
        }
      stable = (present ? sat <= PRESENT_SAT : sat >= LIFTED_SAT) ? stable + 1 : 0;
      if (stable >= (present ? PRESENT_STABLE : LIFTED_STABLE))
        return TRUE;
      g_usleep (POLL_SLEEP_US);
    }
}

const char *
g521d_session_get_firmware (G521dSession *self)
{
  return self->firmware;
}

const guint8 *
g521d_session_get_otp (G521dSession *self, gsize *len)
{
  return self->otp ? g_bytes_get_data (self->otp, len) : NULL;
}

void
g521d_session_free (G521dSession *self)
{
  if (!self)
    return;
  OPENSSL_cleanse (self->psk, sizeof self->psk);
  tls_free (self);
  if (self->claimed)
    {
      g_autoptr(GError) e = NULL;

      if (!g_usb_device_release_interface (self->usb, IFACE,
                                           G_USB_DEVICE_CLAIM_INTERFACE_BIND_KERNEL_DRIVER,
                                           &e))
        g_debug ("release interface: %s", e->message);
    }
  g_clear_object (&self->usb);
  g_clear_pointer (&self->otp, g_bytes_unref);
  g_free (self->firmware);
  g_free (self);
}
