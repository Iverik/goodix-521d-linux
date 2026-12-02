#include "g521d-proto.h"

G_DEFINE_QUARK (g521d-error-quark, g521d_error)

static guint8
sum8 (const guint8 *data, gsize len)
{
  guint8 s = 0;

  for (gsize i = 0; i < len; i++)
    s += data[i];
  return s;
}

GByteArray *
g521d_pack_encode (guint8 flags, const guint8 *payload, gsize len)
{
  GByteArray *out;
  guint8 hdr[4] = { flags, len & 0xff, (len >> 8) & 0xff, 0 };

  g_return_val_if_fail (len <= G_MAXUINT16, NULL);
  out = g_byte_array_sized_new (len + 4);
  hdr[3] = sum8 (hdr, 3);
  g_byte_array_append (out, hdr, 4);
  if (len)
    g_byte_array_append (out, payload, len);
  return out;
}

gboolean
g521d_pack_decode (const guint8  *data,
                   gsize          len,
                   guint8        *flags,
                   const guint8 **payload,
                   gsize         *payload_len,
                   GError       **error)
{
  gsize plen;

  if (len < 4)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_PROTOCOL,
                   "message pack too short (%" G_GSIZE_FORMAT " bytes)", len);
      return FALSE;
    }
  if (sum8 (data, 3) != data[3])
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_PROTOCOL,
                   "message pack header checksum mismatch");
      return FALSE;
    }
  plen = data[1] | (data[2] << 8);
  if (len - 4 < plen)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_PROTOCOL,
                   "message pack truncated (%" G_GSIZE_FORMAT " < %" G_GSIZE_FORMAT ")",
                   len - 4, plen);
      return FALSE;
    }
  *flags = data[0];
  *payload = data + 4;
  *payload_len = plen;
  return TRUE;
}

GByteArray *
g521d_proto_encode (guint8 cmd, const guint8 *payload, gsize len, gboolean checksum)
{
  GByteArray *out = g_byte_array_sized_new (len + 4);
  guint8 hdr[3] = { cmd, (len + 1) & 0xff, ((len + 1) >> 8) & 0xff };
  guint8 tail;

  g_return_val_if_fail (len < G_MAXUINT16, NULL);
  g_byte_array_append (out, hdr, 3);
  if (len)
    g_byte_array_append (out, payload, len);
  tail = checksum ? (guint8) (0xaa - sum8 (out->data, out->len)) : 0x88;
  g_byte_array_append (out, &tail, 1);
  return out;
}

gboolean
g521d_proto_decode (const guint8  *data,
                    gsize          len,
                    gboolean       checksum,
                    guint8        *cmd,
                    const guint8 **payload,
                    gsize         *payload_len,
                    GError       **error)
{
  gsize field;
  guint8 expect;

  if (len < 4)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_PROTOCOL,
                   "protocol message too short (%" G_GSIZE_FORMAT " bytes)", len);
      return FALSE;
    }
  field = data[1] | (data[2] << 8);  /* payload length + 1 */
  if (field < 1 || 2 + field >= len)  /* checksum byte lives at 2 + field */
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_PROTOCOL,
                   "protocol message length %" G_GSIZE_FORMAT " exceeds %" G_GSIZE_FORMAT,
                   field, len);
      return FALSE;
    }
  expect = checksum ? (guint8) (0xaa - sum8 (data, 2 + field)) : 0x88;
  if (data[2 + field] != expect)
    {
      g_set_error (error, G521D_ERROR, G521D_ERROR_PROTOCOL,
                   "protocol message checksum mismatch (cmd 0x%02x)", data[0]);
      return FALSE;
    }
  *cmd = data[0];
  *payload = data + 3;
  *payload_len = field - 1;
  return TRUE;
}

void
g521d_decode_image (const guint8 *raw, guint16 *pixels)
{
  guint16 *p = pixels;

  for (gsize i = 0; i < G521D_RAW_BYTES; i += 6)
    {
      const guint8 *c = raw + i;

      *p++ = ((c[0] & 0x0f) << 8) | c[1];
      *p++ = (c[3] << 4) | (c[0] >> 4);
      *p++ = ((c[5] & 0x0f) << 8) | c[2];
      *p++ = (c[4] << 4) | (c[5] >> 4);
    }
}
