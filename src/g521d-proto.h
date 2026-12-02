/* Goodix 27c6:521d wire format: message packs, protocol messages, pixels.
 *
 * Pure functions, no I/O. Mirrors goodix-fp-dump's goodix.py framing:
 *   pack     = flags u8 | length u16le | sum(header[0..2]) & 0xff | payload
 *   protocol = cmd u8 | (len+1) u16le | payload | checksum u8
 *              checksum = (0xaa - sum(all preceding bytes)) & 0xff, or 0x88
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

#define G521D_ERROR (g521d_error_quark ())
GQuark g521d_error_quark (void);

typedef enum {
  G521D_ERROR_PROTOCOL,  /* malformed or unexpected message */
  G521D_ERROR_DEVICE,    /* device replied with a failure status */
  G521D_ERROR_TLS,       /* TLS-PSK channel failure */
  G521D_ERROR_STATE,     /* wrong firmware / PSK / session state */
} G521dError;

#define G521D_FLAGS_MESSAGE_PROTOCOL 0xa0
#define G521D_FLAGS_TLS              0xb0
#define G521D_FLAGS_TLS_DATA         0xb2

#define G521D_CMD_NOP                    0x00
#define G521D_CMD_MCU_GET_IMAGE          0x20
#define G521D_CMD_MCU_SWITCH_TO_FDT_MODE 0x36
#define G521D_CMD_WRITE_SENSOR_REGISTER  0x80
#define G521D_CMD_READ_SENSOR_REGISTER   0x82
#define G521D_CMD_UPLOAD_CONFIG_MCU      0x90
#define G521D_CMD_RESET                  0xa2
#define G521D_CMD_READ_OTP               0xa6
#define G521D_CMD_FIRMWARE_VERSION       0xa8
#define G521D_CMD_ACK                    0xb0
#define G521D_CMD_SET_DRV_STATE          0xc4
#define G521D_CMD_REQUEST_TLS_CONNECTION 0xd0
#define G521D_CMD_MCU_GET_POV_IMAGE      0xd2
#define G521D_CMD_PRESET_PSK_READ_R      0xe4

/* Sensor geometry: 64 columns x 80 rows (row stride 64), 12-bit pixels,
 * 1-px dead border. NOT 80x64 as upstream labels it (that shears it). */
#define G521D_COLS        64
#define G521D_ROWS        80
#define G521D_PIXELS      (G521D_COLS * G521D_ROWS)
#define G521D_RAW_BYTES   (G521D_PIXELS * 3 / 2)  /* 7680 */
#define G521D_PLAIN_BYTES (G521D_RAW_BYTES + 4)   /* decrypted image record */
#define G521D_PIXEL_MAX   4095

GByteArray *g521d_pack_encode (guint8        flags,
                               const guint8 *payload,
                               gsize         len);

/* Validates header checksum and length. *payload points into data. */
gboolean g521d_pack_decode (const guint8  *data,
                            gsize          len,
                            guint8        *flags,
                            const guint8 **payload,
                            gsize         *payload_len,
                            GError       **error);

GByteArray *g521d_proto_encode (guint8        cmd,
                                const guint8 *payload,
                                gsize         len,
                                gboolean      checksum);

/* Validates checksum (or the 0x88 marker). *payload points into data. */
gboolean g521d_proto_decode (const guint8  *data,
                             gsize          len,
                             gboolean       checksum,
                             guint8        *cmd,
                             const guint8 **payload,
                             gsize         *payload_len,
                             GError       **error);

/* Unpack 7680 bytes of 12-bit pixels into 5120 values (row stride 64). */
void g521d_decode_image (const guint8 *raw,
                         guint16      *pixels);

G_END_DECLS
