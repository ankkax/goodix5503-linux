/*
 * Goodix 27c6:5503 driver for libfprint - wire protocol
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

#include "gx5503-proto.h"

#include <string.h>

#define MSG_NO_CHECKSUM 0x88

static guint8
byte_sum (const guint8 *data, gsize len)
{
  guint8 sum = 0;

  for (gsize i = 0; i < len; i++)
    sum += data[i];
  return sum;
}

/**
 * gx5503_proto_encode_pack:
 *
 * Wraps @payload in a pack and zero pads it to a multiple of the USB packet
 * size. Returns: (transfer full): the buffer, @out_len bytes long, or %NULL if
 * the payload is too large.
 */
guint8 *
gx5503_proto_encode_pack (guint8        flags,
                          const guint8 *payload,
                          gsize         payload_len,
                          gsize        *out_len)
{
  gsize len, padded;
  guint8 *out;

  g_return_val_if_fail (out_len != NULL, NULL);
  g_return_val_if_fail (payload != NULL || payload_len == 0, NULL);

  if (payload_len > GX5503_MAX_PACK_PAYLOAD)
    return NULL;

  len = GX5503_PACK_HEADER_LEN + payload_len;
  padded = (len + GX5503_USB_PACKET_SIZE - 1) / GX5503_USB_PACKET_SIZE *
           GX5503_USB_PACKET_SIZE;

  out = g_malloc0 (padded);
  out[0] = flags;
  out[1] = payload_len & 0xff;
  out[2] = payload_len >> 8;
  out[3] = byte_sum (out, 3);
  if (payload_len)
    memcpy (out + GX5503_PACK_HEADER_LEN, payload, payload_len);

  *out_len = padded;
  return out;
}

/**
 * gx5503_proto_encode_msg:
 *
 * Builds a command message and wraps it in a padded pack.
 * Returns: (transfer full): the buffer, or %NULL if the payload is too large.
 */
guint8 *
gx5503_proto_encode_msg (guint8        cmd,
                         const guint8 *payload,
                         gsize         payload_len,
                         gboolean      checksum,
                         gsize        *out_len)
{
  g_autofree guint8 *msg = NULL;
  gsize msg_len;

  g_return_val_if_fail (payload != NULL || payload_len == 0, NULL);

  if (payload_len > GX5503_MAX_PACK_PAYLOAD - 4)
    return NULL;

  msg_len = 3 + payload_len + 1;
  msg = g_malloc (msg_len);
  msg[0] = cmd;
  msg[1] = (payload_len + 1) & 0xff;
  msg[2] = (payload_len + 1) >> 8;
  if (payload_len)
    memcpy (msg + 3, payload, payload_len);
  msg[msg_len - 1] = checksum ? (guint8) (0xaa - byte_sum (msg, msg_len - 1))
                     : MSG_NO_CHECKSUM;

  return gx5503_proto_encode_pack (GX5503_FLAGS_MSG, msg, msg_len, out_len);
}

/**
 * gx5503_proto_parse_pack:
 * @buf: received bytes, starting at a pack boundary
 * @len: number of bytes in @buf
 * @payload: (out): points into @buf
 * @consumed: (out): bytes this pack occupies in @buf
 *
 * Returns %GX5503_PARSE_NEED_MORE if @buf does not hold a complete pack yet,
 * %GX5503_PARSE_INVALID if it does not start with a valid pack header.
 */
Gx5503ParseResult
gx5503_proto_parse_pack (const guint8  *buf,
                         gsize          len,
                         guint8        *flags,
                         const guint8 **payload,
                         gsize         *payload_len,
                         gsize         *consumed)
{
  gsize plen;

  if (len < GX5503_PACK_HEADER_LEN)
    return GX5503_PARSE_NEED_MORE;

  if (byte_sum (buf, 3) != buf[3])
    return GX5503_PARSE_INVALID;

  plen = buf[1] | (buf[2] << 8);
  if (plen > GX5503_MAX_PACK_PAYLOAD)
    return GX5503_PARSE_INVALID;

  if (len < GX5503_PACK_HEADER_LEN + plen)
    return GX5503_PARSE_NEED_MORE;

  *flags = buf[0];
  *payload = buf + GX5503_PACK_HEADER_LEN;
  *payload_len = plen;
  *consumed = GX5503_PACK_HEADER_LEN + plen;
  return GX5503_PARSE_OK;
}

/**
 * gx5503_proto_parse_msg:
 * @data: payload of a %GX5503_FLAGS_MSG pack
 * @payload: (out): points into @data
 *
 * Returns %FALSE if the message is truncated or its checksum is wrong.
 */
gboolean
gx5503_proto_parse_msg (const guint8  *data,
                        gsize          len,
                        guint8        *cmd,
                        const guint8 **payload,
                        gsize         *payload_len)
{
  gsize mlen;
  guint8 sum;

  if (len < 4)
    return FALSE;

  /* Length counts the payload and the trailing checksum byte. */
  mlen = data[1] | (data[2] << 8);
  if (mlen < 1 || 3 + mlen > len)
    return FALSE;

  sum = data[3 + mlen - 1];
  if (sum != MSG_NO_CHECKSUM &&
      sum != (guint8) (0xaa - byte_sum (data, 3 + mlen - 1)))
    return FALSE;

  *cmd = data[0];
  *payload = data + 3;
  *payload_len = mlen - 1;
  return TRUE;
}

/**
 * gx5503_proto_parse_fdt:
 *
 * Extracts the per-zone values of an FDT_MODE / FDT_DOWN / FDT_UP reply.
 */
gboolean
gx5503_proto_parse_fdt (const guint8 *payload,
                        gsize         len,
                        guint16       values[GX5503_FDT_ZONES],
                        guint        *mean)
{
  guint sum = 0;

  if (payload == NULL || len < GX5503_FDT_REPLY_LEN)
    return FALSE;

  for (int i = 0; i < GX5503_FDT_ZONES; i++)
    {
      values[i] = payload[4 + 2 * i] | (payload[5 + 2 * i] << 8);
      sum += values[i];
    }

  if (mean)
    *mean = sum / GX5503_FDT_ZONES;
  return TRUE;
}

/**
 * gx5503_proto_build_fdt:
 * @out: buffer of at least @tmpl_len bytes
 * @tmpl: FDT_DOWN / FDT_UP payload ending in one (0x80, value) pair per zone
 * @base: the sensor's idle FDT values
 * @margin: subtracted from each value (0 for FDT_DOWN)
 *
 * Copies @tmpl and replaces the per-zone values with (base >> 1) - margin.
 *
 * For FDT_DOWN the values are base levels: the firmware reports a finger when
 * a zone moves away from its base, so they have to match this sensor's own
 * idle reading. For FDT_UP they are thresholds the reading has to rise above.
 */
gboolean
gx5503_proto_build_fdt (guint8        *out,
                        gsize          out_len,
                        const guint8  *tmpl,
                        gsize          tmpl_len,
                        const guint16  base[GX5503_FDT_ZONES],
                        guint          margin)
{
  gsize off;

  if (tmpl_len < 2 * GX5503_FDT_ZONES || out_len < tmpl_len)
    return FALSE;

  off = tmpl_len - 2 * GX5503_FDT_ZONES;
  for (int i = 0; i < GX5503_FDT_ZONES; i++)
    if (tmpl[off + 2 * i] != 0x80)
      return FALSE;

  memcpy (out, tmpl, tmpl_len);
  for (int i = 0; i < GX5503_FDT_ZONES; i++)
    {
      gint v = (gint) (base[i] >> 1) - (gint) margin;

      out[off + 2 * i + 1] = CLAMP (v, 0x01, 0xff);
    }
  return TRUE;
}
