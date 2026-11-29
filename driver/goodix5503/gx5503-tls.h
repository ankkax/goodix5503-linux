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

#pragma once

#include <glib.h>

G_BEGIN_DECLS

/*
 * The sensor is the TLS client and the host the server: TLS 1.2 with a single
 * pre-shared-key cipher suite (TLS_PSK_WITH_AES_128_CBC_SHA256). Records are
 * carried inside the vendor USB protocol, so the session runs on memory BIOs
 * and never touches a socket or a thread.
 */

typedef struct _Gx5503Tls Gx5503Tls;

Gx5503Tls *gx5503_tls_new (const guint8 *psk,
                           gsize         psk_len,
                           GError      **error);
void gx5503_tls_free (Gx5503Tls *tls);

gboolean gx5503_tls_handshake (Gx5503Tls    *tls,
                               const guint8 *in,
                               gsize         in_len,
                               GByteArray   *out,
                               gboolean     *done,
                               GError      **error);

gboolean gx5503_tls_decrypt (Gx5503Tls    *tls,
                             const guint8 *in,
                             gsize         in_len,
                             GByteArray   *plain,
                             GError      **error);

G_DEFINE_AUTOPTR_CLEANUP_FUNC (Gx5503Tls, gx5503_tls_free)

G_END_DECLS
