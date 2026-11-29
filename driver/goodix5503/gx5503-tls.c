/*
 * Goodix 27c6:5503 driver for libfprint - TLS session with the sensor
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#include "gx5503-tls.h"

#include <gio/gio.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <string.h>

#define GX5503_TLS_MAX_PSK 64
#define GX5503_TLS_CIPHER "PSK-AES128-CBC-SHA256:@SECLEVEL=0"

struct _Gx5503Tls
{
  SSL_CTX *ctx;
  SSL     *ssl;
  BIO     *rbio;   /* sensor -> host, owned by ssl */
  BIO     *wbio;   /* host -> sensor, owned by ssl */
  guint8   psk[GX5503_TLS_MAX_PSK];
  gsize    psk_len;
};

static GError *
tls_error (const char *what)
{
  char buf[160] = "unknown error";
  unsigned long code = ERR_get_error ();

  if (code)
    ERR_error_string_n (code, buf, sizeof (buf));
  ERR_clear_error ();

  return g_error_new (G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "TLS: %s: %s", what, buf);
}

static unsigned int
psk_server_cb (SSL *ssl, const char *identity, unsigned char *psk,
               unsigned int max_psk_len)
{
  Gx5503Tls *tls = SSL_get_app_data (ssl);

  if (tls == NULL || tls->psk_len > max_psk_len)
    return 0;

  memcpy (psk, tls->psk, tls->psk_len);
  return tls->psk_len;
}

/* Append everything OpenSSL wants to send to @out. */
static void
drain_wbio (Gx5503Tls *tls, GByteArray *out)
{
  guint8 buf[1024];
  int n;

  while ((n = BIO_read (tls->wbio, buf, sizeof (buf))) > 0)
    g_byte_array_append (out, buf, n);
}

Gx5503Tls *
gx5503_tls_new (const guint8 *psk, gsize psk_len, GError **error)
{
  g_autoptr(Gx5503Tls) tls = NULL;

  g_return_val_if_fail (psk != NULL && psk_len > 0 && psk_len <= GX5503_TLS_MAX_PSK, NULL);

  tls = g_new0 (Gx5503Tls, 1);
  memcpy (tls->psk, psk, psk_len);
  tls->psk_len = psk_len;

  tls->ctx = SSL_CTX_new (TLS_server_method ());
  if (tls->ctx == NULL)
    {
      g_propagate_error (error, tls_error ("creating context"));
      return NULL;
    }

  if (!SSL_CTX_set_min_proto_version (tls->ctx, TLS1_2_VERSION) ||
      !SSL_CTX_set_max_proto_version (tls->ctx, TLS1_2_VERSION) ||
      !SSL_CTX_set_cipher_list (tls->ctx, GX5503_TLS_CIPHER))
    {
      g_propagate_error (error, tls_error ("configuring context"));
      return NULL;
    }
  SSL_CTX_set_psk_server_callback (tls->ctx, psk_server_cb);

  tls->ssl = SSL_new (tls->ctx);
  tls->rbio = BIO_new (BIO_s_mem ());
  tls->wbio = BIO_new (BIO_s_mem ());
  if (tls->ssl == NULL || tls->rbio == NULL || tls->wbio == NULL)
    {
      /* Not yet handed to the SSL object, so free them here. */
      g_clear_pointer (&tls->rbio, BIO_free);
      g_clear_pointer (&tls->wbio, BIO_free);
      g_propagate_error (error, tls_error ("creating session"));
      return NULL;
    }

  SSL_set_bio (tls->ssl, tls->rbio, tls->wbio);
  SSL_set_app_data (tls->ssl, tls);
  SSL_set_accept_state (tls->ssl);

  return g_steal_pointer (&tls);
}

void
gx5503_tls_free (Gx5503Tls *tls)
{
  if (tls == NULL)
    return;

  g_clear_pointer (&tls->ssl, SSL_free);   /* frees both BIOs */
  g_clear_pointer (&tls->ctx, SSL_CTX_free);
  memset (tls->psk, 0, sizeof (tls->psk));
  g_free (tls);
}

/**
 * gx5503_tls_handshake:
 * @in: handshake bytes received from the sensor
 * @out: bytes to send back to the sensor are appended here (may stay empty)
 * @done: (out): %TRUE once the handshake has finished
 *
 * Feeds handshake data from the sensor and advances the handshake.
 */
gboolean
gx5503_tls_handshake (Gx5503Tls    *tls,
                      const guint8 *in,
                      gsize         in_len,
                      GByteArray   *out,
                      gboolean     *done,
                      GError      **error)
{
  int ret;

  g_return_val_if_fail (tls != NULL && out != NULL && done != NULL, FALSE);

  *done = FALSE;

  if (in_len > G_MAXINT || BIO_write (tls->rbio, in, in_len) != (int) in_len)
    {
      g_propagate_error (error, tls_error ("buffering handshake data"));
      return FALSE;
    }

  ret = SSL_do_handshake (tls->ssl);
  drain_wbio (tls, out);

  if (ret == 1)
    {
      *done = TRUE;
      return TRUE;
    }

  if (SSL_get_error (tls->ssl, ret) == SSL_ERROR_WANT_READ)
    return TRUE;

  g_propagate_error (error, tls_error ("handshake failed"));
  return FALSE;
}

/**
 * gx5503_tls_decrypt:
 * @in: TLS records received from the sensor
 * @plain: decrypted application data is appended here
 *
 * Decrypts application data. The handshake must have finished.
 */
gboolean
gx5503_tls_decrypt (Gx5503Tls    *tls,
                    const guint8 *in,
                    gsize         in_len,
                    GByteArray   *plain,
                    GError      **error)
{
  guint8 buf[4096];
  int n;

  g_return_val_if_fail (tls != NULL && plain != NULL, FALSE);

  if (!SSL_is_init_finished (tls->ssl))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                           "TLS: data received before the handshake finished");
      return FALSE;
    }

  if (in_len > G_MAXINT || BIO_write (tls->rbio, in, in_len) != (int) in_len)
    {
      g_propagate_error (error, tls_error ("buffering data"));
      return FALSE;
    }

  while ((n = SSL_read (tls->ssl, buf, sizeof (buf))) > 0)
    g_byte_array_append (plain, buf, n);

  if (SSL_get_error (tls->ssl, n) != SSL_ERROR_WANT_READ)
    {
      g_propagate_error (error, tls_error ("decrypting data"));
      return FALSE;
    }

  ERR_clear_error ();
  return TRUE;
}
