/* Unit tests for the standalone parts of the goodix5503 driver: wire protocol,
 * TLS session and frame handling. The reference bytes in refdata.h come from
 * goodix-fp-dump's encoders and from packets a real sensor sent. */
#include <glib.h>
#include <glib/gstdio.h>
#include <openssl/ssl.h>
#include <string.h>

#include "gx5503-image.h"
#include "gx5503-proto.h"
#include "gx5503-tls.h"
#include "refdata.h"

/* ---- protocol ---- */

static void
test_encode (void)
{
  static const guint8 zero2[] = { 0, 0 }, zero4[] = { 0, 0, 0, 0 };
  g_autofree guint8 *fw = NULL, *nop = NULL, *cfg = NULL;
  gsize len;

  fw = gx5503_proto_encode_msg (GX5503_CMD_FIRMWARE_VERSION, zero2, 2, TRUE, &len);
  g_assert_cmpmem (fw, len, ref_fw, sizeof (ref_fw));

  nop = gx5503_proto_encode_msg (GX5503_CMD_NOP, zero4, 4, FALSE, &len);
  g_assert_cmpmem (nop, len, ref_nop, sizeof (ref_nop));

  cfg = gx5503_proto_encode_msg (GX5503_CMD_UPLOAD_CONFIG_MCU, ref_cfg_payload,
                                 sizeof (ref_cfg_payload), TRUE, &len);
  g_assert_cmpmem (cfg, len, ref_cfg, sizeof (ref_cfg));
  g_assert_cmpuint (len % GX5503_USB_PACKET_SIZE, ==, 0);

  g_assert_null (gx5503_proto_encode_pack (GX5503_FLAGS_MSG, ref_cfg,
                                           GX5503_MAX_PACK_PAYLOAD + 1, &len));
}

static void
test_parse (void)
{
  const guint8 *payload, *mp;
  gsize plen, consumed, mlen;
  guint8 flags, cmd;
  guint16 values[GX5503_FDT_ZONES];
  guint mean;

  /* acknowledgement of MCU_GET_IMAGE, as sent by the sensor */
  g_assert_cmpint (gx5503_proto_parse_pack (rx_ack_image, sizeof (rx_ack_image), &flags,
                                            &payload, &plen, &consumed), ==, GX5503_PARSE_OK);
  g_assert_cmpuint (flags, ==, GX5503_FLAGS_MSG);
  g_assert_cmpuint (consumed, ==, sizeof (rx_ack_image));
  g_assert_true (gx5503_proto_parse_msg (payload, plen, &cmd, &mp, &mlen));
  g_assert_cmpuint (cmd, ==, GX5503_CMD_ACK);
  g_assert_cmpuint (mlen, ==, 2);
  g_assert_cmpuint (mp[0], ==, GX5503_CMD_MCU_GET_IMAGE);

  /* FDT_MODE reply */
  g_assert_cmpint (gx5503_proto_parse_pack (rx_fdt_mode, sizeof (rx_fdt_mode), &flags,
                                            &payload, &plen, &consumed), ==, GX5503_PARSE_OK);
  g_assert_true (gx5503_proto_parse_msg (payload, plen, &cmd, &mp, &mlen));
  g_assert_cmpuint (cmd, ==, GX5503_CMD_FDT_MODE);
  g_assert_cmpmem (mp, mlen, ref_fdt_payload, sizeof (ref_fdt_payload));
  g_assert_true (gx5503_proto_parse_fdt (mp, mlen, values, &mean));
  g_assert_cmpuint (values[0], ==, 0x13d);
  g_assert_cmpuint (values[5], ==, 0x123);
  g_assert_cmpuint (mean, ==, 0x135);
  g_assert_false (gx5503_proto_parse_fdt (mp, mlen - 1, values, &mean));
}

static void
test_parse_hostile (void)
{
  const guint8 *payload, *mp;
  gsize plen, consumed, mlen;
  guint8 flags, cmd;
  guint8 buf[sizeof (rx_fdt_mode)];

  /* every truncation of a valid pack asks for more, never reads past it */
  for (gsize n = 0; n < sizeof (rx_fdt_mode); n++)
    {
      g_autofree guint8 *exact = g_memdup2 (rx_fdt_mode, n);   /* for ASan */
      g_assert_cmpint (gx5503_proto_parse_pack (exact, n, &flags, &payload, &plen, &consumed),
                       ==, GX5503_PARSE_NEED_MORE);
    }

  /* corrupt header checksum */
  memcpy (buf, rx_fdt_mode, sizeof (buf));
  buf[3] ^= 0x01;
  g_assert_cmpint (gx5503_proto_parse_pack (buf, sizeof (buf), &flags, &payload, &plen, &consumed),
                   ==, GX5503_PARSE_INVALID);

  /* length field larger than allowed */
  buf[0] = 0xa0; buf[1] = 0xff; buf[2] = 0xff; buf[3] = (guint8) (0xa0 + 0xff + 0xff);
  g_assert_cmpint (gx5503_proto_parse_pack (buf, sizeof (buf), &flags, &payload, &plen, &consumed),
                   ==, GX5503_PARSE_INVALID);

  /* message whose length field points past the pack payload */
  memcpy (buf, rx_fdt_mode, sizeof (buf));
  g_assert_cmpint (gx5503_proto_parse_pack (buf, sizeof (buf), &flags, &payload, &plen, &consumed),
                   ==, GX5503_PARSE_OK);
  for (gsize n = 0; n < plen; n++)
    {
      g_autofree guint8 *exact = g_memdup2 (payload, n);
      g_assert_false (gx5503_proto_parse_msg (exact, n, &cmd, &mp, &mlen));
    }
  buf[GX5503_PACK_HEADER_LEN + 1] = 0xff;
  g_assert_false (gx5503_proto_parse_msg (payload, plen, &cmd, &mp, &mlen));
  buf[GX5503_PACK_HEADER_LEN + 1] = 0x00;   /* length 0: no room for the checksum */
  buf[GX5503_PACK_HEADER_LEN + 2] = 0x00;
  g_assert_false (gx5503_proto_parse_msg (payload, plen, &cmd, &mp, &mlen));

  /* message checksum */
  memcpy (buf, rx_fdt_mode, sizeof (buf));
  buf[GX5503_PACK_HEADER_LEN + 5] ^= 0x10;
  g_assert_false (gx5503_proto_parse_msg (buf + GX5503_PACK_HEADER_LEN, plen, &cmd, &mp, &mlen));

  /* random garbage never crashes */
  for (int i = 0; i < 20000; i++)
    {
      gsize n = g_random_int_range (0, 96);
      g_autofree guint8 *junk = g_malloc (n + 1);

      for (gsize k = 0; k < n; k++)
        junk[k] = g_random_int ();
      if (gx5503_proto_parse_pack (junk, n, &flags, &payload, &plen, &consumed) == GX5503_PARSE_OK)
        {
          g_assert_cmpuint (consumed, <=, n);
          gx5503_proto_parse_msg (payload, plen, &cmd, &mp, &mlen);
        }
    }
}

static void
test_fdt_build (void)
{
  /* the payloads this driver starts from, and the idle values of this unit */
  static const guint8 down_tmpl[] = { 0x0c, 0x01, 0x8b, 0x00, 0x84, 0x00, 0x8c, 0x00, 0x88, 0x00,
                                      0x80, 0xb9, 0x80, 0xae, 0x80, 0xb9, 0x80, 0xaf, 0x80, 0xb5, 0x80, 0xaa };
  static const guint16 base[GX5503_FDT_ZONES] = { 0x13d, 0x128, 0x14a, 0x138, 0x138, 0x123 };
  static const guint8 want_down[] = { 0x9e, 0x94, 0xa5, 0x9c, 0x9c, 0x91 };
  static const guint8 want_up[] = { 0x8e, 0x84, 0x95, 0x8c, 0x8c, 0x81 };
  static const guint16 low[GX5503_FDT_ZONES] = { 0, 1, 2, 0x10, 0x1f, 0x20 };
  guint8 out[sizeof (down_tmpl)], bad[sizeof (down_tmpl)];

  g_assert_true (gx5503_proto_build_fdt (out, sizeof (out), down_tmpl, sizeof (down_tmpl), base, 0));
  g_assert_cmpmem (out, 10, down_tmpl, 10);
  for (int i = 0; i < GX5503_FDT_ZONES; i++)
    {
      g_assert_cmpuint (out[10 + 2 * i], ==, 0x80);
      g_assert_cmpuint (out[11 + 2 * i], ==, want_down[i]);
    }

  g_assert_true (gx5503_proto_build_fdt (out, sizeof (out), down_tmpl, sizeof (down_tmpl), base, 0x10));
  for (int i = 0; i < GX5503_FDT_ZONES; i++)
    g_assert_cmpuint (out[11 + 2 * i], ==, want_up[i]);

  /* values never wrap below 1 */
  g_assert_true (gx5503_proto_build_fdt (out, sizeof (out), down_tmpl, sizeof (down_tmpl), low, 0x10));
  for (int i = 0; i < GX5503_FDT_ZONES; i++)
    g_assert_cmpuint (out[11 + 2 * i], ==, 0x01);

  /* refuses a template of the wrong shape or an output that is too small */
  memcpy (bad, down_tmpl, sizeof (bad));
  bad[12] = 0x81;
  g_assert_false (gx5503_proto_build_fdt (out, sizeof (out), bad, sizeof (bad), base, 0));
  g_assert_false (gx5503_proto_build_fdt (out, sizeof (out) - 1, down_tmpl, sizeof (down_tmpl), base, 0));
  g_assert_false (gx5503_proto_build_fdt (out, sizeof (out), down_tmpl, 11, base, 0));
}

/* ---- image ---- */

/* Packs 12 bit pixels the way the sensor does: four pixels in six bytes. */
static void
pack_frame (const guint16 px[GX5503_IMG_PIXELS], guint8 out[GX5503_FRAME_LEN])
{
  memset (out, 0, GX5503_FRAME_LEN);
  for (guint i = 0, o = 0; i < GX5503_IMG_PIXELS; i += 4, o += 6)
    {
      guint16 a = px[i], b = px[i + 1], c = px[i + 2], d = px[i + 3];

      out[o + 0] = ((a >> 8) & 0x0f) | ((b & 0x0f) << 4);
      out[o + 1] = a & 0xff;
      out[o + 2] = c & 0xff;
      out[o + 3] = b >> 4;
      out[o + 4] = d >> 4;
      out[o + 5] = ((c >> 8) & 0x0f) | ((d & 0x0f) << 4);
    }
}

static void
test_image (void)
{
  static guint16 empty[GX5503_IMG_PIXELS], finger[GX5503_IMG_PIXELS], decoded[GX5503_IMG_PIXELS];
  static guint8 packed[GX5503_FRAME_LEN];
  guint8 image[GX5503_IMG_PIXELS];
  gint min = G_MAXINT, max = G_MININT;

  /* An "empty sensor" with a fixed pattern and reference pixels that read 0,
   * and a "finger" that darkens it in stripes. */
  for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
    {
      guint x = i % GX5503_IMG_WIDTH, y = i / GX5503_IMG_WIDTH;
      gboolean reference = x % 16 == 7 && y % 2 == 0;

      empty[i] = reference ? 0 : 2400 + (i * 37) % 200;
      finger[i] = reference ? 0 : empty[i] - 300 - ((x + y) % 8 < 4 ? 600 : 0);
    }

  /* every 12 bit value survives packing and decoding */
  for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
    decoded[i] = (i * 2731) & 0x0fff;
  pack_frame (decoded, packed);
  {
    static guint16 back[GX5503_IMG_PIXELS];

    g_assert_true (gx5503_image_decode (packed, GX5503_FRAME_LEN, back));
    g_assert_cmpmem (back, sizeof (back), decoded, sizeof (decoded));
  }

  pack_frame (finger, packed);
  g_assert_true (gx5503_image_decode (packed, GX5503_FRAME_LEN, decoded));
  g_assert_cmpmem (decoded, sizeof (decoded), finger, sizeof (finger));

  /* too short by one byte */
  {
    g_autofree guint8 *exact = g_memdup2 (packed, GX5503_FRAME_LEN - 1);
    g_assert_false (gx5503_image_decode (exact, GX5503_FRAME_LEN - 1, decoded));
  }

  /* background subtraction and stretch */
  for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
    {
      gint d = (gint) finger[i] - (gint) empty[i];

      min = MIN (min, d);
      max = MAX (max, d);
    }
  gx5503_image_process (finger, empty, image);
  for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
    g_assert_cmpuint (image[i], ==, ((gint) finger[i] - (gint) empty[i] - min) * 255 / (max - min));

  /* a finger darkens the image */
  g_assert_cmpuint (gx5503_image_contrast (finger, empty), >, 300);
  g_assert_cmpuint (gx5503_image_contrast (empty, empty), ==, 0);
  g_assert_cmpint (gx5503_image_level_change (finger, empty), <, -300);
  g_assert_cmpint (gx5503_image_level_change (empty, finger), >, 300);
  g_assert_cmpint (gx5503_image_level_change (finger, finger), ==, 0);

  /* without an empty-sensor frame: stretch only, skipping the reference
   * pixels and filling them from the pixel to their left */
  {
    guint8 raw_image[GX5503_IMG_PIXELS];
    guint16 lo = 0xffff, hi = 0;

    for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
      {
        if (finger[i] == 0)
          continue;
        lo = MIN (lo, finger[i]);
        hi = MAX (hi, finger[i]);
      }

    gx5503_image_process (finger, NULL, raw_image);
    for (guint i = 0; i < GX5503_IMG_PIXELS; i++)
      {
        if (finger[i] != 0)
          g_assert_cmpuint (raw_image[i], ==, (finger[i] - lo) * 255 / (hi - lo));
        else if (i % GX5503_IMG_WIDTH)
          g_assert_cmpuint (raw_image[i], ==, raw_image[i - 1]);
        else
          g_assert_cmpuint (raw_image[i], ==, 0);
      }
  }

  /* a flat frame does not divide by zero */
  gx5503_image_process (empty, empty, image);
  g_assert_cmpuint (image[0], ==, 0);
}

/* ---- TLS: an OpenSSL client plays the sensor ---- */

static const guint8 test_psk[32] = { 0 };

static unsigned int
client_psk_cb (SSL *ssl, const char *hint, char *identity, unsigned int max_identity_len,
               unsigned char *psk, unsigned int max_psk_len)
{
  g_strlcpy (identity, "Client_identity", max_identity_len);
  memcpy (psk, test_psk, sizeof (test_psk));
  return sizeof (test_psk);
}

typedef struct { SSL_CTX *ctx; SSL *ssl; BIO *rbio, *wbio; } Client;

static void
client_init (Client *c, const char *ciphers)
{
  c->ctx = SSL_CTX_new (TLS_client_method ());
  SSL_CTX_set_min_proto_version (c->ctx, TLS1_2_VERSION);
  SSL_CTX_set_max_proto_version (c->ctx, TLS1_2_VERSION);
  g_assert_true (SSL_CTX_set_cipher_list (c->ctx, ciphers));
  SSL_CTX_set_psk_client_callback (c->ctx, client_psk_cb);
  c->ssl = SSL_new (c->ctx);
  c->rbio = BIO_new (BIO_s_mem ());
  c->wbio = BIO_new (BIO_s_mem ());
  SSL_set_bio (c->ssl, c->rbio, c->wbio);
  SSL_set_connect_state (c->ssl);
}

static void
client_free (Client *c)
{
  SSL_free (c->ssl);
  SSL_CTX_free (c->ctx);
}

static GByteArray *
client_flush (Client *c)
{
  GByteArray *out = g_byte_array_new ();
  guint8 buf[2048];
  int n;

  while ((n = BIO_read (c->wbio, buf, sizeof (buf))) > 0)
    g_byte_array_append (out, buf, n);
  return out;
}

/* Runs the handshake; returns whether it completed on both sides. */
static gboolean
run_handshake (Client *c, Gx5503Tls *tls, GError **error)
{
  gboolean done = FALSE;

  for (int round = 0; round < 10 && !done; round++)
    {
      g_autoptr(GByteArray) to_server = NULL;
      g_autoptr(GByteArray) to_client = g_byte_array_new ();

      SSL_do_handshake (c->ssl);
      to_server = client_flush (c);
      if (!gx5503_tls_handshake (tls, to_server->data, to_server->len, to_client, &done, error))
        return FALSE;
      if (to_client->len)
        BIO_write (c->rbio, to_client->data, to_client->len);
    }
  return done && SSL_do_handshake (c->ssl) == 1;
}

static void
test_tls (void)
{
  g_autoptr(Gx5503Tls) tls = NULL;
  g_autoptr(GError) error = NULL;
  g_autoptr(GByteArray) records = NULL;
  g_autoptr(GByteArray) plain = g_byte_array_new ();
  g_autofree guint8 *msg = g_malloc (GX5503_FRAME_LEN);
  Client c;

  for (gsize i = 0; i < GX5503_FRAME_LEN; i++)
    msg[i] = i * 7;

  tls = gx5503_tls_new (test_psk, sizeof (test_psk), &error);
  g_assert_no_error (error);
  client_init (&c, "PSK-AES128-CBC-SHA256:@SECLEVEL=0");

  /* data before the handshake is refused */
  g_assert_false (gx5503_tls_decrypt (tls, msg, 16, plain, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  g_assert_true (run_handshake (&c, tls, &error));
  g_assert_no_error (error);
  g_assert_cmpstr (SSL_get_cipher_name (c.ssl), ==, "PSK-AES128-CBC-SHA256");

  /* an image sized message, delivered in two pieces like split USB reads */
  g_assert_cmpint (SSL_write (c.ssl, msg, GX5503_FRAME_LEN), ==, GX5503_FRAME_LEN);
  records = client_flush (&c);
  g_assert_true (gx5503_tls_decrypt (tls, records->data, 100, plain, &error));
  g_assert_no_error (error);
  g_assert_true (gx5503_tls_decrypt (tls, records->data + 100, records->len - 100, plain, &error));
  g_assert_no_error (error);
  g_assert_cmpmem (plain->data, plain->len, msg, GX5503_FRAME_LEN);

  /* a tampered record is rejected */
  g_assert_cmpint (SSL_write (c.ssl, msg, 64), ==, 64);
  g_byte_array_unref (records);
  records = client_flush (&c);
  records->data[records->len - 1] ^= 0x01;
  g_assert_false (gx5503_tls_decrypt (tls, records->data, records->len, plain, &error));
  g_assert_nonnull (error);

  client_free (&c);
}

static void
test_tls_wrong_cipher (void)
{
  g_autoptr(Gx5503Tls) tls = NULL;
  g_autoptr(GError) error = NULL;
  Client c;

  /* a peer that does not offer the PSK suite cannot connect */
  tls = gx5503_tls_new (test_psk, sizeof (test_psk), &error);
  g_assert_no_error (error);
  client_init (&c, "AES128-SHA256:@SECLEVEL=0");
  g_assert_false (run_handshake (&c, tls, &error));
  g_assert_nonnull (error);
  client_free (&c);
}

static void
test_tls_garbage (void)
{
  g_autoptr(Gx5503Tls) tls = NULL;
  g_autoptr(GError) error = NULL;
  g_autoptr(GByteArray) out = g_byte_array_new ();
  guint8 junk[200];
  gboolean done;

  for (gsize i = 0; i < sizeof (junk); i++)
    junk[i] = g_random_int ();
  junk[0] = 0x16;

  tls = gx5503_tls_new (test_psk, sizeof (test_psk), &error);
  g_assert_no_error (error);
  g_assert_false (gx5503_tls_handshake (tls, junk, sizeof (junk), out, &done, &error));
  g_assert_nonnull (error);
  g_assert_false (done);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/gx5503/proto/encode", test_encode);
  g_test_add_func ("/gx5503/proto/parse", test_parse);
  g_test_add_func ("/gx5503/proto/parse-hostile", test_parse_hostile);
  g_test_add_func ("/gx5503/proto/fdt-build", test_fdt_build);
  g_test_add_func ("/gx5503/image", test_image);
  g_test_add_func ("/gx5503/tls/session", test_tls);
  g_test_add_func ("/gx5503/tls/wrong-cipher", test_tls_wrong_cipher);
  g_test_add_func ("/gx5503/tls/garbage", test_tls_garbage);
  return g_test_run ();
}
