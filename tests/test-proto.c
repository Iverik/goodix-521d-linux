/* Framing round-trips + known vectors from goodix-fp-dump's goodix.py. */
#include <string.h>
#include "g521d-proto.h"

static void
test_pack_vector (void)
{
  /* encode_message_pack(b"\x01\x02") == a0 02 00 a2 01 02 */
  const guint8 payload[] = { 0x01, 0x02 };
  const guint8 want[] = { 0xa0, 0x02, 0x00, 0xa2, 0x01, 0x02 };
  g_autoptr(GByteArray) p = g521d_pack_encode (0xa0, payload, 2);

  g_assert_cmpmem (p->data, p->len, want, sizeof want);
}

static void
test_proto_vector (void)
{
  /* encode_message_protocol(b"\x00\x00", 0xa8):
   * a8 03 00 00 00 + (0xaa - (0xa8+0x03)) & 0xff = 0xff */
  const guint8 zero[2] = { 0 };
  const guint8 want[] = { 0xa8, 0x03, 0x00, 0x00, 0x00, 0xff };
  g_autoptr(GByteArray) p = g521d_proto_encode (0xa8, zero, 2, TRUE);
  /* nop: checksum disabled -> 0x88 */
  const guint8 zero4[4] = { 0 };
  const guint8 want_nop[] = { 0x00, 0x05, 0x00, 0, 0, 0, 0, 0x88 };
  g_autoptr(GByteArray) n = g521d_proto_encode (0x00, zero4, 4, FALSE);

  g_assert_cmpmem (p->data, p->len, want, sizeof want);
  g_assert_cmpmem (n->data, n->len, want_nop, sizeof want_nop);
}

static void
test_roundtrip (void)
{
  const guint8 payload[] = { 0xde, 0xad, 0xbe, 0xef, 0x42 };
  g_autoptr(GByteArray) proto = g521d_proto_encode (0x20, payload, 5, TRUE);
  g_autoptr(GByteArray) pack = g521d_pack_encode (0xa0, proto->data, proto->len);
  const guint8 *pp, *ip;
  gsize plen, ilen;
  guint8 flags, cmd;
  g_autoptr(GError) e = NULL;

  g_assert_true (g521d_pack_decode (pack->data, pack->len, &flags, &pp, &plen, &e));
  g_assert_no_error (e);
  g_assert_cmpuint (flags, ==, 0xa0);
  g_assert_true (g521d_proto_decode (pp, plen, TRUE, &cmd, &ip, &ilen, &e));
  g_assert_no_error (e);
  g_assert_cmpuint (cmd, ==, 0x20);
  g_assert_cmpmem (ip, ilen, payload, sizeof payload);
}

static void
test_rejects_corruption (void)
{
  const guint8 payload[] = { 1, 2, 3 };
  g_autoptr(GByteArray) proto = g521d_proto_encode (0x20, payload, 3, TRUE);
  g_autoptr(GByteArray) pack = g521d_pack_encode (0xa0, payload, 3);
  const guint8 *ip;
  gsize ilen;
  guint8 cmd, flags;
  g_autoptr(GError) e1 = NULL;
  g_autoptr(GError) e2 = NULL;
  g_autoptr(GError) e3 = NULL;

  proto->data[4] ^= 0xff;  /* payload byte */
  g_assert_false (g521d_proto_decode (proto->data, proto->len, TRUE, &cmd, &ip, &ilen, &e1));
  g_assert_error (e1, G521D_ERROR, G521D_ERROR_PROTOCOL);

  pack->data[3] ^= 0x01;   /* header checksum */
  g_assert_false (g521d_pack_decode (pack->data, pack->len, &flags, &ip, &ilen, &e2));
  g_assert_error (e2, G521D_ERROR, G521D_ERROR_PROTOCOL);

  /* length field pointing past the buffer must not read out of bounds */
  const guint8 bogus[] = { 0x20, 0xff, 0x00, 0x00 };
  g_assert_false (g521d_proto_decode (bogus, sizeof bogus, TRUE, &cmd, &ip, &ilen, &e3));
}

static void
test_decode_image (void)
{
  /* tool.decode_image on chunk 12 34 56 78 9a bc:
   * p0 = (0x2<<8)+0x34 = 0x234, p1 = (0x78<<4)+(0x12>>4) = 0x781,
   * p2 = (0xc<<8)+0x56 = 0xc56, p3 = (0x9a<<4)+(0xbc>>4) = 0x9ab */
  g_autofree guint8 *raw = g_malloc0 (G521D_RAW_BYTES);
  g_autofree guint16 *px = g_malloc0 (G521D_PIXELS * sizeof (guint16));
  const guint8 chunk[6] = { 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc };

  memcpy (raw, chunk, 6);
  memcpy (raw + G521D_RAW_BYTES - 6, chunk, 6);
  g521d_decode_image (raw, px);
  g_assert_cmpuint (px[0], ==, 0x234);
  g_assert_cmpuint (px[1], ==, 0x781);
  g_assert_cmpuint (px[2], ==, 0xc56);
  g_assert_cmpuint (px[3], ==, 0x9ab);
  g_assert_cmpuint (px[G521D_PIXELS - 1], ==, 0x9ab);
  g_assert_cmpuint (px[4], ==, 0);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/proto/pack-vector", test_pack_vector);
  g_test_add_func ("/proto/proto-vector", test_proto_vector);
  g_test_add_func ("/proto/roundtrip", test_roundtrip);
  g_test_add_func ("/proto/rejects-corruption", test_rejects_corruption);
  g_test_add_func ("/proto/decode-image", test_decode_image);
  return g_test_run ();
}
