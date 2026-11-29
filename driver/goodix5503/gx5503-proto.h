/*
 * Goodix 27c6:5503 driver for libfprint - wire protocol
 *
 * Protocol knowledge comes from the goodix-fp-dump project
 * (https://github.com/goodix-fp-linux-dev/goodix-fp-dump).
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
 * Framing, outermost first:
 *
 *   pack:    flags (1) | length (2, LE) | checksum (1) | payload (length)
 *            checksum = sum of the first three bytes
 *
 *   message: command (1) | length (2, LE) | payload (length - 1) | checksum (1)
 *            checksum = 0xaa - sum of all preceding bytes, or the literal
 *            0x88 for "no checksum" (only used for NOP)
 *
 * A pack with GX5503_FLAGS_MSG carries one message. Packs with the TLS flags
 * carry raw TLS records. Outgoing packs are zero padded to a multiple of the
 * USB packet size; incoming ones are not padded.
 */

#define GX5503_USB_PACKET_SIZE 64
#define GX5503_PACK_HEADER_LEN 4
#define GX5503_MAX_PACK_PAYLOAD 0x7000

#define GX5503_FLAGS_MSG 0xa0
#define GX5503_FLAGS_TLS 0xb0
#define GX5503_FLAGS_TLS_DATA 0xb2

#define GX5503_CMD_NOP 0x00
#define GX5503_CMD_MCU_GET_IMAGE 0x20
#define GX5503_CMD_FDT_DOWN 0x32
#define GX5503_CMD_FDT_UP 0x34
#define GX5503_CMD_FDT_MODE 0x36
#define GX5503_CMD_UPLOAD_CONFIG_MCU 0x90
#define GX5503_CMD_RESET 0xa2
#define GX5503_CMD_READ_OTP 0xa6
#define GX5503_CMD_FIRMWARE_VERSION 0xa8
#define GX5503_CMD_ACK 0xb0
#define GX5503_CMD_SET_DRV_STATE 0xc4
#define GX5503_CMD_REQUEST_TLS_CONNECTION 0xd0
#define GX5503_CMD_MCU_GET_POV_IMAGE 0xd2
#define GX5503_CMD_POV_IMAGE_CHECK 0xd6
#define GX5503_CMD_PRESET_PSK_READ 0xe4

/* FDT replies: 4 byte header, then one little endian 16 bit value per zone. */
#define GX5503_FDT_ZONES 6
#define GX5503_FDT_REPLY_LEN (4 + 2 * GX5503_FDT_ZONES)

typedef enum {
  GX5503_PARSE_OK,
  GX5503_PARSE_NEED_MORE,
  GX5503_PARSE_INVALID,
} Gx5503ParseResult;

guint8 *gx5503_proto_encode_pack (guint8        flags,
                                  const guint8 *payload,
                                  gsize         payload_len,
                                  gsize        *out_len);

guint8 *gx5503_proto_encode_msg (guint8        cmd,
                                 const guint8 *payload,
                                 gsize         payload_len,
                                 gboolean      checksum,
                                 gsize        *out_len);

Gx5503ParseResult gx5503_proto_parse_pack (const guint8  *buf,
                                           gsize          len,
                                           guint8        *flags,
                                           const guint8 **payload,
                                           gsize         *payload_len,
                                           gsize         *consumed);

gboolean gx5503_proto_parse_msg (const guint8  *data,
                                 gsize          len,
                                 guint8        *cmd,
                                 const guint8 **payload,
                                 gsize         *payload_len);

gboolean gx5503_proto_parse_fdt (const guint8 *payload,
                                 gsize         len,
                                 guint16       values[GX5503_FDT_ZONES],
                                 guint        *mean);

gboolean gx5503_proto_build_fdt (guint8        *out,
                                 gsize          out_len,
                                 const guint8  *tmpl,
                                 gsize          tmpl_len,
                                 const guint16  base[GX5503_FDT_ZONES],
                                 guint          margin);

G_END_DECLS
