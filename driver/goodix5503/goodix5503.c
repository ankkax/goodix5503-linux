/*
 * Goodix 27c6:5503 driver for libfprint
 *
 * An 80x64 capacitive press sensor found in Lenovo ThinkPad E14/E15 Gen 3 and
 * IdeaPad 3 laptops. It only delivers images, over a TLS-PSK session carried
 * in a vendor USB protocol; matching is done on the host.
 *
 * The images are far too small for minutiae matching, so this driver does not
 * use libfprint's image device and NBIS pipeline. It is a plain FpDevice with
 * its own matcher (see gx5503-match.h) that stores the enrolled images as raw
 * prints.
 *
 * Protocol knowledge comes from the goodix-fp-dump project and the libfprint
 * work built on it (goodix-fp-linux-dev/libfprint, pull request 49).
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

#define FP_COMPONENT "goodix5503"

#include "drivers_api.h"

#include <unistd.h>
#include "fpi-byte-utils.h"

#include "gx5503-data.h"
#include "gx5503-image.h"
#include "gx5503-match.h"
#include "gx5503-proto.h"
#include "gx5503-tls.h"

/* Timeouts, in milliseconds */
#define GX_CMD_TIMEOUT 1000
#define GX_IMAGE_TIMEOUT 2000
#define GX_WRITE_TIMEOUT 1000
#define GX_HANDSHAKE_TIMEOUT 2000
#define GX_NO_TIMEOUT 0

/* The sensor may still hold a reply from the previous session (a finger-up
 * report, typically). It would be dropped as unexpected whenever it arrives;
 * this short wait just lets it arrive before the first command. */
#define GX_FLUSH_DELAY 20
/* The sensor ignores the session, and asks for a new one, if the first
 * command follows the handshake too closely. */
#define GX_POST_HANDSHAKE_DELAY 50
/* Pause before asking again after a finger-up report that was not one. */
#define GX_FDT_UP_RETRY_DELAY 50

#define GX_READ_BUFFER_LEN 0x8000
/* TLS data packs carry this many header bytes before the first TLS record. */
#define GX_TLS_DATA_HEADER_LEN 9

/* FDT_UP thresholds sit this far below the idle reading (in reading >> 1). */
#define GX_FDT_UP_MARGIN 0x10
/* A reading whose mean is this far below the idle mean has a finger in it. */
#define GX_FDT_FINGER_DROP 0x20

#define GX_ENROLL_STAGES 20
/* Mean difference to the empty-sensor frame below which a frame shows no
 * finger. An empty sensor gives about 5 (up to 20 as it warms up), a finger
 * several hundred. */
#define GX_MIN_CONTRAST 150
/* A finger darkens the image. A frame whose mean level differs from the
 * empty-sensor frame by more than this has a finger that the other lacks. */
#define GX_FINGER_LEVEL_CHANGE 150

/* The sensor reports a finger while it is still landing, so the first frames
 * of a touch often show only part of the contact area. When enrolling, wait
 * for the finger to settle before capturing. When matching, start at once and
 * keep looking at new frames for as long as the finger stays down, up to this
 * many (a little under a second). */
#define GX_ENROLL_SETTLE_DELAY 120
#define GX_FRAMES_PER_TOUCH 8
#define GX_FRAME_INTERVAL 100

/* Enrolling only helps if the touches show different parts of the finger: a
 * later touch can only be recognised where it overlaps an enrolled image.
 * A touch that matches an image enrolled already and shares at least this
 * much of its area with it adds little; it is not counted and the user is
 * asked to place the finger again.
 *
 * The sensor is small compared to a fingertip, so once a dozen varied images
 * are stored nearly every touch repeats one of them. The check is therefore
 * limited: never more than two such rejections in a row, and a fixed number
 * over the whole enrollment, which then takes 30 touches at most. */
#define GX_ENROLL_MAX_OVERLAP 0.75
#define GX_ENROLL_MAX_SIMILAR_IN_A_ROW 2
#define GX_ENROLL_MAX_SIMILAR_TOTAL 10

/* Debugging aid: if this environment variable names a directory, every frame
 * that is evaluated is written there with its empty-sensor frame (raw 16 bit
 * little endian pixels). These are fingerprint images; never set it for
 * normal use. */
#define GX_DUMP_ENV "GX5503_DUMP_DIR"

/* Print data: format version, then one processed 8 bit image per enrolled
 * touch. Storing images rather than extracted features keeps prints valid
 * when the matcher changes. */
#define GX_PRINT_FORMAT_VERSION 2
#define GX_PRINT_VARIANT_TYPE "(qaay)"

struct _FpiDeviceGoodix5503;
typedef struct _FpiDeviceGoodix5503 FpiDeviceGoodix5503;

typedef void (*GxReplyCb) (FpiDeviceGoodix5503 *self,
                           const guint8        *data,
                           gsize                len,
                           GError              *error,
                           gpointer             user_data);

typedef enum {
  GX_EXPECT_NOTHING,      /* done once sent (the sensor does not answer NOP) */
  GX_EXPECT_ACK,          /* only the acknowledgement */
  GX_EXPECT_REPLY,        /* a reply message for the command */
  GX_EXPECT_TLS_DATA,     /* encrypted data (an image) */
} GxExpect;

typedef enum {
  GX_AFTER_UP_LOOP,       /* scan again once the finger is lifted */
  GX_AFTER_UP_DONE,       /* the action ends once the finger is lifted */
} GxAfterUp;

typedef enum {
  GX_NEXT_DONE,           /* the action is finished */
  GX_NEXT_WAIT_UP,        /* wait for the finger to be lifted */
  GX_NEXT_RECAPTURE,      /* take another frame of the same touch */
} GxNext;

typedef struct
{
  FpPrint   *print;       /* not owned, lives as long as the action */
  GVariant  *images;      /* "aay", validated: one enrolled image each */
  GPtrArray *features;    /* Gx5503Features; %NULL until prepared */
} GxTemplate;

struct _FpiDeviceGoodix5503
{
  FpDevice parent;

  /* Transport */
  GCancellable *read_cancel;
  GByteArray   *rx;
  GQueue        tx;         /* GBytes, one USB transfer each */
  gboolean      writing;
  gboolean      reading;
  gboolean      closing;
  GError       *open_error;

  struct
  {
    gboolean  active;
    guint8    cmd;
    GxExpect  expect;
    gboolean  interruptible;
    GxReplyCb callback;
    gpointer  user_data;
    GSource  *timeout;
  } pending;

  /* TLS */
  Gx5503Tls *tls;
  FpiSsm    *handshake_ssm;
  GSource   *handshake_timeout;

  /* Calibration. Kept across sessions so that a finger which is already on
   * the sensor when a session starts can be told from an idle sensor. */
  gboolean have_fdt_base;
  guint16  fdt_base[GX5503_FDT_ZONES];
  guint    fdt_base_mean;
  gboolean have_fdt_base_prev;  /* what this scan's FDT reading replaced */
  guint16  fdt_base_prev[GX5503_FDT_ZONES];
  guint    fdt_base_mean_prev;
  gboolean have_background;
  guint16  background[GX5503_IMG_PIXELS];
  /* This scan's calibration had no earlier one to be checked against. */
  gboolean calibration_unchecked;

  /* Current action */
  FpiSsm   *scan_ssm;
  gboolean  cancelled;
  gboolean  finger_on_at_start;
  GxAfterUp after_up;
  guint     touch_frames;   /* frames taken of the current touch */
  gboolean  touch_usable;   /* one of them showed enough of a finger */
  guint16   frame[GX5503_IMG_PIXELS];
  GPtrArray *enroll_images; /* guint8[GX5503_IMG_PIXELS] */
  GPtrArray *enroll_features; /* Gx5503Features of enroll_images */
  guint      enroll_similar; /* rejections for similarity in a row */
  guint      enroll_similar_total; /* ... and in this enrollment */
  GPtrArray *templates;     /* GxTemplate */
};

G_DECLARE_FINAL_TYPE (FpiDeviceGoodix5503, fpi_device_goodix5503, FPI,
                      DEVICE_GOODIX5503, FpDevice)
G_DEFINE_TYPE (FpiDeviceGoodix5503, fpi_device_goodix5503, FP_TYPE_DEVICE)

static void gx_read_start (FpiDeviceGoodix5503 *self);

/* ---- Transport ----------------------------------------------------------- */

static void
gx_pending_clear (FpiDeviceGoodix5503 *self)
{
  g_clear_pointer (&self->pending.timeout, g_source_destroy);
  self->pending.active = FALSE;
  self->pending.callback = NULL;
  self->pending.user_data = NULL;
}

/* Completes the pending command. Takes ownership of @error. */
static void
gx_pending_finish (FpiDeviceGoodix5503 *self,
                   const guint8        *data,
                   gsize                len,
                   GError              *error)
{
  GxReplyCb callback = self->pending.callback;
  gpointer user_data = self->pending.user_data;

  if (!self->pending.active)
    {
      g_clear_error (&error);
      return;
    }

  gx_pending_clear (self);
  callback (self, data, len, error, user_data);
}

static void
gx_handshake_clear (FpiDeviceGoodix5503 *self)
{
  g_clear_pointer (&self->handshake_timeout, g_source_destroy);
  self->handshake_ssm = NULL;
}

/* A transport level failure: whatever is waiting for the sensor fails with
 * it. Takes ownership of @error. */
static void
gx_fail (FpiDeviceGoodix5503 *self, GError *error)
{
  if (self->pending.active)
    {
      gx_pending_finish (self, NULL, 0, error);
    }
  else if (self->handshake_ssm)
    {
      FpiSsm *ssm = self->handshake_ssm;

      gx_handshake_clear (self);
      fpi_ssm_mark_failed (ssm, error);
    }
  else
    {
      fp_warn ("Transport error while idle: %s", error->message);
      g_error_free (error);
    }
}

static void gx_write_next (FpiDeviceGoodix5503 *self);

static void
gx_write_cb (FpiUsbTransfer *transfer, FpDevice *dev, gpointer user_data,
             GError *error)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (dev);

  self->writing = FALSE;

  if (error)
    {
      g_queue_clear_full (&self->tx, (GDestroyNotify) g_bytes_unref);
      gx_fail (self, error);
      return;
    }

  gx_write_next (self);

  if (!self->writing && self->pending.active &&
      self->pending.expect == GX_EXPECT_NOTHING)
    gx_pending_finish (self, NULL, 0, NULL);
}

static void
gx_write_next (FpiDeviceGoodix5503 *self)
{
  g_autoptr(GBytes) chunk = g_queue_pop_head (&self->tx);
  FpiUsbTransfer *transfer;
  gsize len;
  guint8 *data;

  if (chunk == NULL)
    return;

  data = g_bytes_unref_to_data (g_steal_pointer (&chunk), &len);

  self->writing = TRUE;
  transfer = fpi_usb_transfer_new (FP_DEVICE (self));
  transfer->short_is_error = TRUE;
  fpi_usb_transfer_fill_bulk_full (transfer, GX5503_EP_OUT, data, len, g_free);
  fpi_usb_transfer_submit (transfer, GX_WRITE_TIMEOUT, NULL, gx_write_cb, NULL);
}

/* Sends an encoded, padded pack. Takes ownership of @buf.
 *
 * The sensor takes its input in chunks of GX5503_USB_PACKET_SIZE, one USB
 * transfer each. The endpoint's own packet size is larger (512 bytes at high
 * speed), so a pack sent as a single transfer is not understood. */
static void
gx_write (FpiDeviceGoodix5503 *self, guint8 *buf, gsize len)
{
  g_autofree guint8 *owned = buf;

  g_assert (len % GX5503_USB_PACKET_SIZE == 0);

  for (gsize off = 0; off < len; off += GX5503_USB_PACKET_SIZE)
    g_queue_push_tail (&self->tx,
                       g_bytes_new (owned + off, GX5503_USB_PACKET_SIZE));

  if (!self->writing)
    gx_write_next (self);
}

static void
gx_cmd_timeout_cb (FpDevice *dev, gpointer user_data)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (dev);

  /* The source is removed once this returns. */
  self->pending.timeout = NULL;

  gx_pending_finish (self, NULL, 0,
                     g_error_new (G_IO_ERROR, G_IO_ERROR_TIMED_OUT,
                                  "No answer to command 0x%02x",
                                  self->pending.cmd));
}

/**
 * gx_send_cmd:
 * @timeout_ms: how long to wait for what @expect asks for, or %GX_NO_TIMEOUT
 *   to wait until the sensor reports (finger detection). Such a wait is
 *   dropped when the action is cancelled.
 *
 * Sends a command. Only one command can be outstanding. @callback runs
 * exactly once unless the wait is dropped by a cancellation.
 */
static void
gx_send_cmd (FpiDeviceGoodix5503 *self,
             guint8               cmd,
             const guint8        *payload,
             gsize                payload_len,
             GxExpect             expect,
             guint                timeout_ms,
             GxReplyCb            callback,
             gpointer             user_data)
{
  guint8 *buf;
  gsize len;

  if (self->pending.active)
    {
      callback (self, NULL, 0,
                fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                          "Command 0x%02x sent while 0x%02x is outstanding",
                                          cmd, self->pending.cmd),
                user_data);
      return;
    }

  buf = gx5503_proto_encode_msg (cmd, payload, payload_len,
                                 cmd != GX5503_CMD_NOP, &len);
  if (buf == NULL)
    {
      callback (self, NULL, 0,
                fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL,
                                          "Command 0x%02x payload too large", cmd),
                user_data);
      return;
    }

  self->pending.active = TRUE;
  self->pending.cmd = cmd;
  self->pending.expect = expect;
  self->pending.interruptible = timeout_ms == GX_NO_TIMEOUT;
  self->pending.callback = callback;
  self->pending.user_data = user_data;
  if (timeout_ms != GX_NO_TIMEOUT)
    self->pending.timeout = fpi_device_add_timeout (FP_DEVICE (self), timeout_ms,
                                                    gx_cmd_timeout_cb, NULL, NULL);

  gx_write (self, buf, len);
}

static void
gx_handshake_data (FpiDeviceGoodix5503 *self, const guint8 *data, gsize len)
{
  g_autoptr(GByteArray) out = g_byte_array_new ();
  FpiSsm *ssm = self->handshake_ssm;
  GError *error = NULL;
  gboolean done;

  if (!gx5503_tls_handshake (self->tls, data, len, out, &done, &error))
    {
      gx_handshake_clear (self);
      fpi_ssm_mark_failed (ssm, error);
      return;
    }

  fp_dbg ("TLS handshake: %" G_GSIZE_FORMAT " bytes in, %u bytes out%s", len,
          out->len, done ? ", finished" : "");

  if (out->len > 0)
    {
      gsize pack_len;
      guint8 *pack = gx5503_proto_encode_pack (GX5503_FLAGS_TLS, out->data,
                                               out->len, &pack_len);

      if (pack == NULL)
        {
          gx_handshake_clear (self);
          fpi_ssm_mark_failed (ssm,
                               fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                                         "TLS handshake flight too large"));
          return;
        }
      gx_write (self, pack, pack_len);
    }

  if (done)
    {
      fp_dbg ("TLS session established");
      gx_handshake_clear (self);
      fpi_ssm_next_state_delayed (ssm, GX_POST_HANDSHAKE_DELAY);
    }
}

static void
gx_dispatch_msg (FpiDeviceGoodix5503 *self, const guint8 *data, gsize len)
{
  const guint8 *payload;
  gsize payload_len;
  guint8 cmd;

  if (!gx5503_proto_parse_msg (data, len, &cmd, &payload, &payload_len))
    {
      fp_warn ("Dropping malformed message (%" G_GSIZE_FORMAT " bytes)", len);
      return;
    }

  if (cmd == GX5503_CMD_ACK)
    {
      if (payload_len < 2 || !self->pending.active ||
          payload[0] != self->pending.cmd)
        {
          fp_dbg ("Dropping unexpected acknowledgement");
          return;
        }
      if (!(payload[1] & 0x01))
        fp_warn ("Sensor did not accept command 0x%02x", self->pending.cmd);

      if (self->pending.expect == GX_EXPECT_ACK)
        gx_pending_finish (self, NULL, 0, NULL);
      return;
    }

  if (self->pending.active && self->pending.expect == GX_EXPECT_REPLY &&
      cmd == self->pending.cmd)
    {
      gx_pending_finish (self, payload, payload_len, NULL);
      return;
    }

  if (cmd == GX5503_CMD_REQUEST_TLS_CONNECTION && self->pending.active)
    {
      /* The sensor asks for a new session instead of answering. */
      gx_pending_finish (self, NULL, 0,
                         fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                                   "Sensor dropped the TLS session"));
      return;
    }

  fp_dbg ("Dropping unexpected reply to command 0x%02x", cmd);
}

static void
gx_dispatch_tls_data (FpiDeviceGoodix5503 *self, const guint8 *data, gsize len)
{
  g_autoptr(GByteArray) plain = NULL;
  GError *error = NULL;

  if (!self->pending.active || self->pending.expect != GX_EXPECT_TLS_DATA ||
      self->tls == NULL)
    {
      fp_dbg ("Dropping unexpected TLS data");
      return;
    }

  if (len <= GX_TLS_DATA_HEADER_LEN)
    {
      gx_pending_finish (self, NULL, 0,
                         fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                                   "TLS data pack too short"));
      return;
    }

  plain = g_byte_array_new ();
  if (!gx5503_tls_decrypt (self->tls, data + GX_TLS_DATA_HEADER_LEN,
                           len - GX_TLS_DATA_HEADER_LEN, plain, &error))
    {
      gx_pending_finish (self, NULL, 0, error);
      return;
    }

  gx_pending_finish (self, plain->data, plain->len, NULL);
}

static void
gx_dispatch (FpiDeviceGoodix5503 *self, guint8 flags, const guint8 *data,
             gsize len)
{
  switch (flags)
    {
    case GX5503_FLAGS_MSG:
      gx_dispatch_msg (self, data, len);
      break;

    case GX5503_FLAGS_TLS:
      if (self->tls && self->handshake_ssm)
        gx_handshake_data (self, data, len);
      else
        fp_dbg ("Dropping unexpected TLS handshake data");
      break;

    case GX5503_FLAGS_TLS_DATA:
      gx_dispatch_tls_data (self, data, len);
      break;

    default:
      fp_dbg ("Dropping pack with unknown flags 0x%02x", flags);
    }
}

static void
gx_process_rx (FpiDeviceGoodix5503 *self)
{
  while (TRUE)
    {
      g_autofree guint8 *copy = NULL;
      const guint8 *payload;
      gsize payload_len, consumed;
      guint8 flags;

      switch (gx5503_proto_parse_pack (self->rx->data, self->rx->len, &flags,
                                       &payload, &payload_len, &consumed))
        {
        case GX5503_PARSE_NEED_MORE:
          return;

        case GX5503_PARSE_INVALID:
          fp_warn ("Dropping %u bytes that do not start with a valid pack",
                   self->rx->len);
          g_byte_array_set_size (self->rx, 0);
          return;

        case GX5503_PARSE_OK:
          break;
        }

      /* Take the pack out of the buffer before calling out, so the buffer
       * is consistent whatever the handler does. */
      copy = g_memdup2 (payload, payload_len);
      g_byte_array_remove_range (self->rx, 0, consumed);
      fp_dbg ("rx pack: flags 0x%02x, %" G_GSIZE_FORMAT " bytes", flags, payload_len);
      gx_dispatch (self, flags, copy, payload_len);
    }
}

/* Runs once the read loop has stopped, for a close or a failed open. */
static void
gx_teardown_finish (FpiDeviceGoodix5503 *self)
{
  FpDevice *dev = FP_DEVICE (self);
  GError *error = NULL;

  gx_pending_clear (self);
  gx_handshake_clear (self);
  g_clear_pointer (&self->tls, gx5503_tls_free);
  g_byte_array_set_size (self->rx, 0);
  g_queue_clear_full (&self->tx, (GDestroyNotify) g_bytes_unref);
  g_clear_object (&self->read_cancel);
  self->closing = FALSE;

  g_usb_device_release_interface (fpi_device_get_usb_device (dev),
                                  GX5503_USB_INTERFACE, 0, &error);

  if (self->open_error)
    {
      g_clear_error (&error);
      fpi_device_open_complete (dev, g_steal_pointer (&self->open_error));
    }
  else
    {
      fpi_device_close_complete (dev, error);
    }
}

static void
gx_teardown (FpiDeviceGoodix5503 *self)
{
  self->closing = TRUE;

  if (self->reading)
    g_cancellable_cancel (self->read_cancel);   /* continues in gx_read_cb */
  else
    gx_teardown_finish (self);
}

static void
gx_read_cb (FpiUsbTransfer *transfer, FpDevice *dev, gpointer user_data,
            GError *error)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (dev);

  self->reading = FALSE;

  if (error)
    {
      if (self->closing)
        {
          g_error_free (error);
          gx_teardown_finish (self);
        }
      else
        {
          gx_fail (self, error);
        }
      return;
    }

  g_byte_array_append (self->rx, transfer->buffer, transfer->actual_length);
  gx_process_rx (self);

  if (self->closing)
    gx_teardown_finish (self);
  else
    gx_read_start (self);
}

static void
gx_read_start (FpiDeviceGoodix5503 *self)
{
  FpiUsbTransfer *transfer = fpi_usb_transfer_new (FP_DEVICE (self));

  self->reading = TRUE;
  fpi_usb_transfer_fill_bulk (transfer, GX5503_EP_IN, GX_READ_BUFFER_LEN);
  fpi_usb_transfer_submit (transfer, 0, self->read_cancel, gx_read_cb, NULL);
}

/* ---- Open ---------------------------------------------------------------- */

enum {
  OPEN_FLUSH,
  OPEN_NOP,
  OPEN_FIRMWARE,
  OPEN_PSK,
  OPEN_RESET,
  OPEN_NOP_AFTER_RESET,
  OPEN_OTP,
  OPEN_POV_CHECK,
  OPEN_TLS,
  OPEN_CONFIG,
  OPEN_DRV_STATE_1,
  OPEN_DRV_STATE_2,   /* the vendor driver sends it twice */
  OPEN_POV_IMAGE,
  OPEN_NUM_STATES,
};

static const guint8 gx_payload_zero[] = { 0x00, 0x00 };
static const guint8 gx_payload_nop[] = { 0x00, 0x00, 0x00, 0x00 };
/* reset the sensor, then sleep 20 ms */
static const guint8 gx_payload_reset[] = { 0x05, 0x14 };
static const guint8 gx_payload_drv_state[] = { 0x01, 0x00 };

static GError *
gx_check_firmware (const guint8 *data, gsize len)
{
  g_autofree gchar *version = g_strndup ((const gchar *) data, len);

  fp_dbg ("Firmware: %s", version);

  for (guint i = 0; i < G_N_ELEMENTS (gx5503_firmware_versions); i++)
    if (g_str_equal (version, gx5503_firmware_versions[i]))
      return NULL;

  return fpi_device_error_new_msg (FP_DEVICE_ERROR_NOT_SUPPORTED,
                                   "Unsupported sensor firmware \"%s\"", version);
}

static GError *
gx_check_psk (const guint8 *data, gsize len)
{
  gsize hash_len;

  /* status (1) | flags (4) | length (4) | hash */
  if (len < 9 || data[0] != 0x00)
    return fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                     "Sensor refused to report its key hash");

  hash_len = FP_READ_UINT32_LE (data + 5);
  if (hash_len != sizeof (gx5503_psk_hash) || len - 9 < hash_len ||
      memcmp (data + 9, gx5503_psk_hash, hash_len) != 0)
    return fpi_device_error_new_msg (FP_DEVICE_ERROR_NOT_SUPPORTED,
                                     "Sensor does not hold the key this driver uses; "
                                     "it has to be re-keyed once with goodix-fp-dump");

  return NULL;
}

static void
gx_open_reply_cb (FpiDeviceGoodix5503 *self, const guint8 *data, gsize len,
                  GError *error, gpointer user_data)
{
  FpiSsm *ssm = user_data;

  if (error == NULL)
    {
      switch (fpi_ssm_get_cur_state (ssm))
        {
        case OPEN_FIRMWARE:
          error = gx_check_firmware (data, len);
          break;

        case OPEN_PSK:
          error = gx_check_psk (data, len);
          break;

        case OPEN_RESET:
          if (len < 1 || data[0] != 0x01)
            error = fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                              "Sensor reset failed");
          break;

        case OPEN_CONFIG:
          if (len < 1 || data[0] != 0x01)
            error = fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                              "Sensor rejected its configuration");
          break;

        default:
          break;
        }
    }

  if (error)
    fpi_ssm_mark_failed (ssm, error);
  else
    fpi_ssm_next_state (ssm);
}

static void
gx_handshake_timeout_cb (FpDevice *dev, gpointer user_data)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (dev);
  FpiSsm *ssm = self->handshake_ssm;

  self->handshake_timeout = NULL;
  self->handshake_ssm = NULL;
  if (ssm)
    fpi_ssm_mark_failed (ssm,
                         g_error_new_literal (G_IO_ERROR, G_IO_ERROR_TIMED_OUT,
                                              "TLS handshake timed out"));
}

static void
gx_tls_request_cb (FpiDeviceGoodix5503 *self, const guint8 *data, gsize len,
                   GError *error, gpointer user_data)
{
  FpiSsm *ssm = user_data;

  /* On success the handshake data drives the state machine from here. If it
   * already failed, the handshake state is gone and so is this error's use. */
  if (error == NULL)
    return;

  if (self->handshake_ssm == ssm)
    {
      gx_handshake_clear (self);
      fpi_ssm_mark_failed (ssm, error);
    }
  else
    {
      g_error_free (error);
    }
}

static void
gx_open_run_state (FpiSsm *ssm, FpDevice *dev)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (dev);
  GError *error = NULL;
  guint8 psk_read[8];

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case OPEN_FLUSH:
      gx_read_start (self);
      fpi_ssm_next_state_delayed (ssm, GX_FLUSH_DELAY);
      break;

    case OPEN_NOP:
    case OPEN_NOP_AFTER_RESET:
      gx_send_cmd (self, GX5503_CMD_NOP, gx_payload_nop, sizeof (gx_payload_nop),
                   GX_EXPECT_NOTHING, GX_WRITE_TIMEOUT, gx_open_reply_cb, ssm);
      break;

    case OPEN_FIRMWARE:
      gx_send_cmd (self, GX5503_CMD_FIRMWARE_VERSION, gx_payload_zero,
                   sizeof (gx_payload_zero), GX_EXPECT_REPLY, GX_CMD_TIMEOUT,
                   gx_open_reply_cb, ssm);
      break;

    case OPEN_PSK:
      FP_WRITE_UINT32_LE (psk_read, GX5503_PSK_READ_FLAGS);
      FP_WRITE_UINT32_LE (psk_read + 4, 0);
      gx_send_cmd (self, GX5503_CMD_PRESET_PSK_READ, psk_read, sizeof (psk_read),
                   GX_EXPECT_REPLY, GX_CMD_TIMEOUT, gx_open_reply_cb, ssm);
      break;

    case OPEN_RESET:
      gx_send_cmd (self, GX5503_CMD_RESET, gx_payload_reset,
                   sizeof (gx_payload_reset), GX_EXPECT_REPLY, GX_CMD_TIMEOUT,
                   gx_open_reply_cb, ssm);
      break;

    case OPEN_OTP:
      gx_send_cmd (self, GX5503_CMD_READ_OTP, gx_payload_zero,
                   sizeof (gx_payload_zero), GX_EXPECT_REPLY, GX_CMD_TIMEOUT,
                   gx_open_reply_cb, ssm);
      break;

    case OPEN_POV_CHECK:
      gx_send_cmd (self, GX5503_CMD_POV_IMAGE_CHECK, gx_payload_zero,
                   sizeof (gx_payload_zero), GX_EXPECT_REPLY, GX_CMD_TIMEOUT,
                   gx_open_reply_cb, ssm);
      break;

    case OPEN_TLS:
      self->tls = gx5503_tls_new (gx5503_psk, sizeof (gx5503_psk), &error);
      if (self->tls == NULL)
        {
          fpi_ssm_mark_failed (ssm, error);
          break;
        }
      self->handshake_ssm = ssm;
      self->handshake_timeout =
        fpi_device_add_timeout (dev, GX_HANDSHAKE_TIMEOUT,
                                gx_handshake_timeout_cb, NULL, NULL);
      gx_send_cmd (self, GX5503_CMD_REQUEST_TLS_CONNECTION, gx_payload_zero,
                   sizeof (gx_payload_zero), GX_EXPECT_ACK, GX_CMD_TIMEOUT,
                   gx_tls_request_cb, ssm);
      break;

    case OPEN_CONFIG:
      gx_send_cmd (self, GX5503_CMD_UPLOAD_CONFIG_MCU, gx5503_config,
                   sizeof (gx5503_config), GX_EXPECT_REPLY, GX_CMD_TIMEOUT,
                   gx_open_reply_cb, ssm);
      break;

    case OPEN_DRV_STATE_1:
    case OPEN_DRV_STATE_2:
      gx_send_cmd (self, GX5503_CMD_SET_DRV_STATE, gx_payload_drv_state,
                   sizeof (gx_payload_drv_state), GX_EXPECT_ACK, GX_CMD_TIMEOUT,
                   gx_open_reply_cb, ssm);
      break;

    case OPEN_POV_IMAGE:
      gx_send_cmd (self, GX5503_CMD_MCU_GET_POV_IMAGE, gx_payload_zero,
                   sizeof (gx_payload_zero), GX_EXPECT_REPLY, GX_CMD_TIMEOUT,
                   gx_open_reply_cb, ssm);
      break;
    }
}

static void
gx_open_complete (FpiSsm *ssm, FpDevice *dev, GError *error)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (dev);

  if (error)
    {
      /* Stop the read loop and release the interface before reporting. */
      self->open_error = error;
      gx_teardown (self);
      return;
    }

  fpi_device_open_complete (dev, NULL);
}

static void
gx_open (FpDevice *dev)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (dev);
  GError *error = NULL;

  if (!g_usb_device_claim_interface (fpi_device_get_usb_device (dev),
                                     GX5503_USB_INTERFACE, 0, &error))
    {
      fpi_device_open_complete (dev, error);
      return;
    }

  self->read_cancel = g_cancellable_new ();
  g_byte_array_set_size (self->rx, 0);

  fpi_ssm_start (fpi_ssm_new (dev, gx_open_run_state, OPEN_NUM_STATES),
                 gx_open_complete);
}

static void
gx_close (FpDevice *dev)
{
  gx_teardown (FPI_DEVICE_GOODIX5503 (dev));
}

/* ---- Templates ----------------------------------------------------------- */

G_STATIC_ASSERT (GX5503_MATCH_IMG_WIDTH == GX5503_IMG_WIDTH);
G_STATIC_ASSERT (GX5503_MATCH_IMG_HEIGHT == GX5503_IMG_HEIGHT);

static void
gx_template_free (GxTemplate *tmpl)
{
  g_clear_pointer (&tmpl->features, g_ptr_array_unref);
  g_clear_pointer (&tmpl->images, g_variant_unref);
  g_free (tmpl);
}

static GVariant *
gx_images_to_variant (GPtrArray *images)
{
  GVariantBuilder builder;

  g_variant_builder_init (&builder, G_VARIANT_TYPE ("aay"));

  for (guint i = 0; i < images->len; i++)
    g_variant_builder_add_value (&builder,
                                 g_variant_new_fixed_array (G_VARIANT_TYPE_BYTE,
                                                            g_ptr_array_index (images, i),
                                                            GX5503_IMG_PIXELS, 1));

  return g_variant_new ("(q@aay)", (guint16) GX_PRINT_FORMAT_VERSION,
                        g_variant_builder_end (&builder));
}

/* Checks the print's data. Extracting the features is left to
 * gx_templates_prepare(), which runs once the sensor is waiting for a finger
 * so that it does not delay the start of the scan. */
static GxTemplate *
gx_template_load (FpPrint *print, GError **error)
{
  g_autoptr(GVariant) data = NULL;
  g_autoptr(GVariant) images = NULL;
  GxTemplate *tmpl;
  guint16 version;

  g_object_get (print, "fpi-data", &data, NULL);

  if (data == NULL ||
      !g_variant_is_of_type (data, G_VARIANT_TYPE (GX_PRINT_VARIANT_TYPE)))
    goto invalid;

  g_variant_get (data, "(q@aay)", &version, &images);
  if (version != GX_PRINT_FORMAT_VERSION || g_variant_n_children (images) == 0)
    goto invalid;

  for (gsize i = 0; i < g_variant_n_children (images); i++)
    {
      g_autoptr(GVariant) image = g_variant_get_child_value (images, i);

      if (g_variant_get_size (image) != GX5503_IMG_PIXELS)
        goto invalid;
    }

  tmpl = g_new0 (GxTemplate, 1);
  tmpl->print = print;
  tmpl->images = g_steal_pointer (&images);
  return tmpl;

invalid:
  g_propagate_error (error, fpi_device_error_new (FP_DEVICE_ERROR_DATA_INVALID));
  return NULL;
}

static void
gx_templates_prepare (FpiDeviceGoodix5503 *self)
{
  for (guint t = 0; self->templates && t < self->templates->len; t++)
    {
      GxTemplate *tmpl = g_ptr_array_index (self->templates, t);

      if (tmpl->features)
        continue;

      tmpl->features = g_ptr_array_new_with_free_func ((GDestroyNotify) gx5503_match_free);
      for (gsize i = 0; i < g_variant_n_children (tmpl->images); i++)
        {
          g_autoptr(GVariant) image = g_variant_get_child_value (tmpl->images, i);
          gsize len;
          const guchar *bytes = g_variant_get_fixed_array (image, &len, 1);
          Gx5503Features *features = NULL;

          if (bytes != NULL && len == GX5503_IMG_PIXELS)
            features = gx5503_match_extract (bytes);
          if (features)
            g_ptr_array_add (tmpl->features, features);
        }
    }
}

static gboolean
gx_template_matches (GxTemplate *tmpl, Gx5503Features *probe)
{
  Gx5503MatchResult best = { 0 };
  gboolean accepted = FALSE;

  for (guint i = 0; i < tmpl->features->len && !accepted; i++)
    {
      Gx5503MatchResult result;

      if (!gx5503_match_compare (probe, g_ptr_array_index (tmpl->features, i), &result))
        continue;

      accepted = gx5503_match_accept (&result);
      if (accepted || result.correlation > best.correlation)
        best = result;
    }

  fp_dbg ("%s: best correlation %.2f (overlap %.0f%%, %d keypoints agree)",
          accepted ? "Match" : "No match", best.correlation,
          best.overlap * 100, best.inliers);
  return accepted;
}

/* ---- Scanning ------------------------------------------------------------ */

enum {
  SCAN_FDT_MODE,     /* read the idle FDT values */
  SCAN_BACKGROUND,   /* image of the empty sensor */
  SCAN_WAIT_DOWN,    /* wait for a finger */
  SCAN_CAPTURE,      /* image of the finger */
  SCAN_EVALUATE,     /* extract features, enroll or match */
  SCAN_WAIT_UP,      /* wait for the finger to be lifted */
  SCAN_NUM_STATES,
};

static GError *
gx_cancelled_error (void)
{
  return g_error_new_literal (G_IO_ERROR, G_IO_ERROR_CANCELLED,
                              "Action was cancelled");
}

static void
gx_fdt_mode_cb (FpiDeviceGoodix5503 *self, const guint8 *data, gsize len,
                GError *error, gpointer user_data)
{
  FpiSsm *ssm = user_data;
  guint16 values[GX5503_FDT_ZONES];
  guint mean;

  if (error)
    {
      fpi_ssm_mark_failed (ssm, error);
      return;
    }

  if (!gx5503_proto_parse_fdt (data, len, values, &mean))
    {
      fpi_ssm_mark_failed (ssm,
                           fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                                     "Short FDT reply"));
      return;
    }

  /* A finger lowers the values. A reading well below the known idle level
   * means the finger is already down: keep the calibration and scan it. */
  self->finger_on_at_start = self->have_fdt_base && self->have_background &&
                             mean + GX_FDT_FINGER_DROP < self->fdt_base_mean;

  if (self->finger_on_at_start)
    {
      fp_dbg ("Finger already on the sensor (FDT mean 0x%03x, idle 0x%03x)",
              mean, self->fdt_base_mean);
      fpi_ssm_jump_to_state (ssm, SCAN_WAIT_DOWN);
      return;
    }

  self->calibration_unchecked = !self->have_background;

  self->have_fdt_base_prev = self->have_fdt_base;
  memcpy (self->fdt_base_prev, self->fdt_base, sizeof (self->fdt_base));
  self->fdt_base_mean_prev = self->fdt_base_mean;

  memcpy (self->fdt_base, values, sizeof (values));
  self->fdt_base_mean = mean;
  self->have_fdt_base = TRUE;
  fp_dbg ("Idle FDT values %03x %03x %03x %03x %03x %03x (mean 0x%03x)",
          values[0], values[1], values[2], values[3], values[4], values[5], mean);

  fpi_ssm_next_state (ssm);
}

static void
gx_image_cb (FpiDeviceGoodix5503 *self, const guint8 *data, gsize len,
             GError *error, gpointer user_data)
{
  FpiSsm *ssm = user_data;
  gboolean background = fpi_ssm_get_cur_state (ssm) == SCAN_BACKGROUND;

  if (error)
    {
      fpi_ssm_mark_failed (ssm, error);
      return;
    }

  if (!gx5503_image_decode (data, len, self->frame))
    {
      fpi_ssm_mark_failed (ssm,
                           fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO,
                                                     "Image frame too short (%" G_GSIZE_FORMAT " bytes)",
                                                     len));
      return;
    }

  if (background)
    {
      /* The finger may have landed between the FDT reading and this frame.
       * A frame much darker than the last empty-sensor frame has it in it:
       * keep the calibration we had and scan the finger. */
      if (self->have_background &&
          gx5503_image_level_change (self->frame, self->background) < -GX_FINGER_LEVEL_CHANGE)
        {
          fp_dbg ("Finger landed during calibration, keeping the previous one");
          if (self->have_fdt_base_prev)
            {
              memcpy (self->fdt_base, self->fdt_base_prev, sizeof (self->fdt_base));
              self->fdt_base_mean = self->fdt_base_mean_prev;
            }
        }
      else
        {
          memcpy (self->background, self->frame, sizeof (self->background));
          self->have_background = TRUE;
        }
    }

  fpi_ssm_next_state (ssm);
}

static void
gx_fdt_down_cb (FpiDeviceGoodix5503 *self, const guint8 *data, gsize len,
                GError *error, gpointer user_data)
{
  FpiSsm *ssm = user_data;

  if (error)
    {
      fpi_ssm_mark_failed (ssm, error);
      return;
    }

  fpi_device_report_finger_status_changes (FP_DEVICE (self),
                                           FP_FINGER_STATUS_PRESENT,
                                           FP_FINGER_STATUS_NEEDED);
  self->touch_frames = 0;
  self->touch_usable = FALSE;

  if (fpi_device_get_current_action (FP_DEVICE (self)) == FPI_DEVICE_ACTION_ENROLL)
    fpi_ssm_next_state_delayed (ssm, GX_ENROLL_SETTLE_DELAY);
  else
    fpi_ssm_next_state (ssm);
}

static void
gx_fdt_up_cb (FpiDeviceGoodix5503 *self, const guint8 *data, gsize len,
              GError *error, gpointer user_data)
{
  FpiSsm *ssm = user_data;
  guint16 values[GX5503_FDT_ZONES];
  guint mean;

  if (error)
    {
      fpi_ssm_mark_failed (ssm, error);
      return;
    }

  /* The firmware also reports finger-up while the finger is still down. A
   * real one brings the values back near their idle level. */
  if (gx5503_proto_parse_fdt (data, len, values, &mean) &&
      mean + 2 * GX_FDT_UP_MARGIN < self->fdt_base_mean)
    {
      fp_dbg ("Finger still down (FDT mean 0x%03x, idle 0x%03x)", mean,
              self->fdt_base_mean);
      fpi_ssm_jump_to_state_delayed (ssm, SCAN_WAIT_UP, GX_FDT_UP_RETRY_DELAY);
      return;
    }

  fpi_device_report_finger_status_changes (FP_DEVICE (self),
                                           FP_FINGER_STATUS_NONE,
                                           FP_FINGER_STATUS_PRESENT);

  if (self->after_up == GX_AFTER_UP_LOOP)
    fpi_ssm_jump_to_state (ssm, SCAN_FDT_MODE);
  else
    fpi_ssm_mark_completed (ssm);
}

/* The enrolled print among the templates that @features match, or %NULL. */
static FpPrint *
gx_find_match (FpiDeviceGoodix5503 *self, Gx5503Features *features)
{
  for (guint i = 0; features && i < self->templates->len; i++)
    {
      GxTemplate *tmpl = g_ptr_array_index (self->templates, i);

      if (gx_template_matches (tmpl, features))
        return tmpl->print;
    }
  return NULL;
}

/* Reports the outcome of a verify or identify touch. Takes ownership of
 * @retry. */
static void
gx_report_result (FpiDeviceGoodix5503 *self, FpPrint *match, GError *retry)
{
  FpDevice *dev = FP_DEVICE (self);

  if (fpi_device_get_current_action (dev) == FPI_DEVICE_ACTION_VERIFY)
    fpi_device_verify_report (dev,
                              retry ? FPI_MATCH_ERROR :
                              match ? FPI_MATCH_SUCCESS : FPI_MATCH_FAIL,
                              NULL, retry);
  else
    fpi_device_identify_report (dev, match, NULL, retry);
}

/* Checks a calibration that could not be compared with an earlier one.
 *
 * If a finger was resting on the sensor when it was taken, the idle FDT
 * values are those of the finger, so the sensor never reports it, and the
 * empty-sensor frame is a fingerprint. Nothing would happen until the finger
 * is lifted and put down again. So look at that frame: if it shows an
 * enrolled finger, that is the result, and the calibration is thrown away.
 * (An unknown finger, or a truly empty sensor, matches nothing and the scan
 * simply goes on.)
 *
 * Called with the sensor armed for finger-down. Returns %TRUE if it reported
 * a match and moved the state machine on. */
static void gx_dump_frame (FpiDeviceGoodix5503 *self);

static gboolean
gx_check_resting_finger (FpiDeviceGoodix5503 *self, FpiSsm *ssm)
{
  FpDevice *dev = FP_DEVICE (self);
  guint8 image[GX5503_IMG_PIXELS];
  Gx5503Features *features;
  FpPrint *match = NULL;

  if (self->templates == NULL)
    return FALSE;

  /* For the debugging dump: the frame being looked at is the background. */
  memcpy (self->frame, self->background, sizeof (self->frame));
  self->touch_frames = 0;
  gx_dump_frame (self);

  gx5503_image_process (self->background, NULL, image);
  features = gx5503_match_extract (image);
  if (gx5503_match_keypoints (features) >= GX5503_MATCH_MIN_KEYPOINTS)
    match = gx_find_match (self, features);
  gx5503_match_free (features);

  if (match == NULL)
    return FALSE;

  fp_dbg ("An enrolled finger was resting on the sensor when the scan started");

  /* Stop waiting for finger-down and do not keep this calibration. */
  gx_pending_clear (self);
  self->have_fdt_base = FALSE;
  self->have_background = FALSE;

  fpi_device_report_finger_status_changes (dev, FP_FINGER_STATUS_PRESENT,
                                           FP_FINGER_STATUS_NEEDED);
  self->after_up = GX_AFTER_UP_DONE;
  gx_report_result (self, match, NULL);
  fpi_ssm_jump_to_state (ssm, SCAN_WAIT_UP);
  return TRUE;
}

/* Whether @features show (nearly) the same part of the finger as an image
 * that has been enrolled already. */
static gboolean
gx_enroll_is_repeat (FpiDeviceGoodix5503 *self, Gx5503Features *features)
{
  for (guint i = 0; i < self->enroll_features->len; i++)
    {
      Gx5503MatchResult result;

      if (gx5503_match_compare (features, g_ptr_array_index (self->enroll_features, i), &result) &&
          gx5503_match_accept (&result) && result.overlap >= GX_ENROLL_MAX_OVERLAP)
        {
          fp_dbg ("Same part of the finger as enrolled image %u (overlap %.0f%%)",
                  i + 1, result.overlap * 100);
          return TRUE;
        }
    }
  return FALSE;
}

/* The same frame without the empty-sensor frame subtracted.
 *
 * The empty-sensor frame is taken when a scan starts. If a finger was resting
 * on the sensor at that moment, and the driver has no earlier calibration to
 * notice it by (the first scan after it was started), that frame is a
 * fingerprint and subtracting it ruins every image. The raw frame still shows
 * the finger: enrolled fingers match it nearly as well, other fingers no
 * better than otherwise. */
static FpPrint *
gx_find_match_raw (FpiDeviceGoodix5503 *self)
{
  guint8 image[GX5503_IMG_PIXELS];
  Gx5503Features *features;
  FpPrint *match = NULL;

  gx5503_image_process (self->frame, NULL, image);
  features = gx5503_match_extract (image);
  if (gx5503_match_keypoints (features) >= GX5503_MATCH_MIN_KEYPOINTS)
    match = gx_find_match (self, features);
  gx5503_match_free (features);

  if (match)
    fp_dbg ("Matched without the empty-sensor frame");
  return match;
}

/* Handles one frame for the running action. *@features is %NULL if the frame
 * does not show enough of a finger; ownership is taken if they are kept.
 *
 * Verify and identify report their result as soon as it is known but only
 * complete once the finger is lifted, so that one touch gives one attempt.
 * Only the last enroll stage finishes without waiting for that. */
static GxNext
gx_evaluate (FpiDeviceGoodix5503 *self, const guint8 *image,
             Gx5503Features **features_inout)
{
  Gx5503Features *features = *features_inout;
  FpDevice *dev = FP_DEVICE (self);
  FpiDeviceAction action = fpi_device_get_current_action (dev);
  FpPrint *match = NULL;
  gboolean matched = FALSE;
  GError *retry = NULL;

  if (action == FPI_DEVICE_ACTION_ENROLL)
    {
      self->after_up = GX_AFTER_UP_LOOP;
      if (features == NULL)
        {
          retry = fpi_device_retry_new (FP_DEVICE_RETRY_GENERAL);
        }
      else if (self->enroll_similar < GX_ENROLL_MAX_SIMILAR_IN_A_ROW &&
               self->enroll_similar_total < GX_ENROLL_MAX_SIMILAR_TOTAL &&
               gx_enroll_is_repeat (self, features))
        {
          self->enroll_similar++;
          self->enroll_similar_total++;
          retry = fpi_device_retry_new_msg (FP_DEVICE_RETRY_CENTER_FINGER,
                                            "Place a different part of the finger on the sensor");
        }
      else
        {
          self->enroll_similar = 0;
          g_ptr_array_add (self->enroll_images, g_memdup2 (image, GX5503_IMG_PIXELS));
          g_ptr_array_add (self->enroll_features, g_steal_pointer (features_inout));
        }
      fpi_device_enroll_progress (dev, self->enroll_images->len, NULL, retry);

      return self->enroll_images->len >= GX_ENROLL_STAGES ? GX_NEXT_DONE : GX_NEXT_WAIT_UP;
    }

  g_assert (action == FPI_DEVICE_ACTION_VERIFY || action == FPI_DEVICE_ACTION_IDENTIFY);

  gx_templates_prepare (self);

  match = gx_find_match (self, features);
  if (match == NULL)
    match = gx_find_match_raw (self);
  matched = match != NULL;

  if (features)
    self->touch_usable = TRUE;

  /* No match yet: the finger may still be settling, look again. Stop once it
   * has gone (a frame without a finger after frames with one). */
  if (!matched && self->touch_frames < GX_FRAMES_PER_TOUCH &&
      (features || !self->touch_usable))
    return GX_NEXT_RECAPTURE;

  /* Ask for another try only if no frame of this touch was usable. */
  if (!matched && !self->touch_usable)
    retry = fpi_device_retry_new (FP_DEVICE_RETRY_GENERAL);

  self->after_up = GX_AFTER_UP_DONE;
  gx_report_result (self, match, retry);

  return GX_NEXT_WAIT_UP;
}

static void
gx_dump_frame (FpiDeviceGoodix5503 *self)
{
  static guint serial = 0;
  const gchar *dir = g_getenv (GX_DUMP_ENV);
  g_autofree gchar *frame_path = NULL;
  g_autofree gchar *bg_path = NULL;

  if (dir == NULL || *dir == '\0')
    return;

  G_STATIC_ASSERT (G_BYTE_ORDER == G_LITTLE_ENDIAN);

  serial++;
  frame_path = g_strdup_printf ("%s/%d-%04u-t%u-frame.u16", dir, (int) getpid (),
                                serial, self->touch_frames);
  bg_path = g_strdup_printf ("%s/%d-%04u-t%u-bg.u16", dir, (int) getpid (),
                             serial, self->touch_frames);
  if (!g_file_set_contents (frame_path, (const gchar *) self->frame, sizeof (self->frame), NULL) ||
      !g_file_set_contents (bg_path, (const gchar *) self->background, sizeof (self->background), NULL))
    fp_warn ("Could not write frame dump to %s", dir);
}

static void
gx_scan_evaluate (FpiDeviceGoodix5503 *self, FpiSsm *ssm)
{
  guint8 image[GX5503_IMG_PIXELS];
  Gx5503Features *features = NULL;
  guint contrast;
  GxNext next;

  /* A frame much brighter than the empty-sensor frame means that one was
   * taken with a finger on the sensor (which can not be told when there is
   * no earlier calibration to compare with) and the finger has been lifted
   * now. This frame is the empty sensor: calibrate again and keep waiting. */
  if (gx5503_image_level_change (self->frame, self->background) > GX_FINGER_LEVEL_CHANGE)
    {
      fp_dbg ("Calibration was taken with a finger on the sensor, redoing it");
      memcpy (self->background, self->frame, sizeof (self->background));
      self->have_fdt_base = FALSE;
      fpi_device_report_finger_status_changes (FP_DEVICE (self),
                                               FP_FINGER_STATUS_NONE,
                                               FP_FINGER_STATUS_PRESENT);
      fpi_ssm_jump_to_state (ssm, SCAN_FDT_MODE);
      return;
    }

  self->touch_frames++;
  gx_dump_frame (self);

  contrast = gx5503_image_contrast (self->frame, self->background);
  if (contrast >= GX_MIN_CONTRAST)
    {
      gx5503_image_process (self->frame, self->background, image);
      features = gx5503_match_extract (image);
    }

  fp_dbg ("Frame %u of this touch: contrast %u, %d keypoints", self->touch_frames,
          contrast, gx5503_match_keypoints (features));

  if (gx5503_match_keypoints (features) < GX5503_MATCH_MIN_KEYPOINTS)
    g_clear_pointer (&features, gx5503_match_free);

  next = gx_evaluate (self, image, &features);
  g_clear_pointer (&features, gx5503_match_free);

  if (next == GX_NEXT_DONE)
    fpi_ssm_mark_completed (ssm);
  else if (next == GX_NEXT_RECAPTURE)
    fpi_ssm_jump_to_state_delayed (ssm, SCAN_CAPTURE, GX_FRAME_INTERVAL);
  else
    fpi_ssm_next_state (ssm);
}

static void
gx_scan_run_state (FpiSsm *ssm, FpDevice *dev)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (dev);
  guint8 fdt[sizeof (gx5503_fdt_down_template)];

  G_STATIC_ASSERT (sizeof (gx5503_fdt_down_template) == sizeof (gx5503_fdt_up_template));

  if (self->cancelled)
    {
      fpi_ssm_mark_failed (ssm, gx_cancelled_error ());
      return;
    }

  switch (fpi_ssm_get_cur_state (ssm))
    {
    case SCAN_FDT_MODE:
      gx_send_cmd (self, GX5503_CMD_FDT_MODE, gx5503_fdt_mode,
                   sizeof (gx5503_fdt_mode), GX_EXPECT_REPLY, GX_CMD_TIMEOUT,
                   gx_fdt_mode_cb, ssm);
      break;

    case SCAN_BACKGROUND:
    case SCAN_CAPTURE:
      gx_send_cmd (self, GX5503_CMD_MCU_GET_IMAGE, gx5503_get_image,
                   sizeof (gx5503_get_image), GX_EXPECT_TLS_DATA,
                   GX_IMAGE_TIMEOUT, gx_image_cb, ssm);
      break;

    case SCAN_WAIT_DOWN:
      fpi_device_report_finger_status_changes (dev, FP_FINGER_STATUS_NEEDED,
                                               FP_FINGER_STATUS_NONE);
      gx5503_proto_build_fdt (fdt, sizeof (fdt), gx5503_fdt_down_template,
                              sizeof (gx5503_fdt_down_template),
                              self->fdt_base, 0);
      gx_send_cmd (self, GX5503_CMD_FDT_DOWN, fdt, sizeof (fdt),
                   GX_EXPECT_REPLY, GX_NO_TIMEOUT, gx_fdt_down_cb, ssm);
      /* The sensor is armed; use the wait to get the templates ready. */
      gx_templates_prepare (self);
      if (self->calibration_unchecked)
        {
          self->calibration_unchecked = FALSE;
          gx_check_resting_finger (self, ssm);
        }
      break;

    case SCAN_EVALUATE:
      gx_scan_evaluate (self, ssm);
      break;

    case SCAN_WAIT_UP:
      gx5503_proto_build_fdt (fdt, sizeof (fdt), gx5503_fdt_up_template,
                              sizeof (gx5503_fdt_up_template),
                              self->fdt_base, GX_FDT_UP_MARGIN);
      gx_send_cmd (self, GX5503_CMD_FDT_UP, fdt, sizeof (fdt),
                   GX_EXPECT_REPLY, GX_NO_TIMEOUT, gx_fdt_up_cb, ssm);
      break;
    }
}

static void
gx_scan_complete (FpiSsm *ssm, FpDevice *dev, GError *error)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (dev);
  FpiDeviceAction action = fpi_device_get_current_action (dev);
  g_autoptr(GPtrArray) enroll_images = g_steal_pointer (&self->enroll_images);

  g_clear_pointer (&self->enroll_features, g_ptr_array_unref);
  FpPrint *print = NULL;

  self->scan_ssm = NULL;
  g_clear_pointer (&self->templates, g_ptr_array_unref);
  fpi_device_report_finger_status (dev, FP_FINGER_STATUS_NONE);

  if (error == NULL && action == FPI_DEVICE_ACTION_ENROLL)
    {
      fpi_device_get_enroll_data (dev, &print);
      fpi_print_set_type (print, FPI_PRINT_RAW);
      fpi_print_set_device_stored (print, FALSE);
      g_object_set (print, "fpi-data", gx_images_to_variant (enroll_images), NULL);
    }

  if (error)
    {
      fpi_device_action_error (dev, error);
      return;
    }

  if (action == FPI_DEVICE_ACTION_ENROLL)
    fpi_device_enroll_complete (dev, g_object_ref (print), NULL);
  else if (action == FPI_DEVICE_ACTION_VERIFY)
    fpi_device_verify_complete (dev, NULL);
  else if (action == FPI_DEVICE_ACTION_IDENTIFY)
    fpi_device_identify_complete (dev, NULL);
  else
    g_assert_not_reached ();
}

static void
gx_scan_start (FpiDeviceGoodix5503 *self)
{
  FpDevice *dev = FP_DEVICE (self);

  self->cancelled = FALSE;
  self->scan_ssm = fpi_ssm_new (dev, gx_scan_run_state, SCAN_NUM_STATES);
  fpi_ssm_start (self->scan_ssm, gx_scan_complete);
}

static void
gx_enroll (FpDevice *dev)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (dev);

  self->enroll_images = g_ptr_array_new_with_free_func (g_free);
  self->enroll_features = g_ptr_array_new_with_free_func ((GDestroyNotify) gx5503_match_free);
  self->enroll_similar = 0;
  self->enroll_similar_total = 0;
  gx_scan_start (self);
}

/* Loads the templates of @prints, or fails the action. */
static gboolean
gx_load_templates (FpiDeviceGoodix5503 *self, FpPrint **prints, guint n_prints)
{
  g_autoptr(GPtrArray) templates = g_ptr_array_new_with_free_func ((GDestroyNotify) gx_template_free);
  GError *error = NULL;

  for (guint i = 0; i < n_prints; i++)
    {
      GxTemplate *tmpl = gx_template_load (prints[i], &error);

      if (tmpl == NULL)
        {
          fpi_device_action_error (FP_DEVICE (self), error);
          return FALSE;
        }
      g_ptr_array_add (templates, tmpl);
    }

  self->templates = g_steal_pointer (&templates);
  return TRUE;
}

static void
gx_verify (FpDevice *dev)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (dev);
  FpPrint *print = NULL;

  fpi_device_get_verify_data (dev, &print);
  if (gx_load_templates (self, &print, 1))
    gx_scan_start (self);
}

static void
gx_identify (FpDevice *dev)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (dev);
  GPtrArray *prints = NULL;

  fpi_device_get_identify_data (dev, &prints);
  if (gx_load_templates (self, (FpPrint **) prints->pdata, prints->len))
    gx_scan_start (self);
}

static void
gx_cancel_idle_cb (FpiDeviceGoodix5503 *self, const guint8 *data, gsize len,
                   GError *error, gpointer user_data)
{
  /* Whether or not the sensor answered, the action ends as cancelled. */
  g_clear_error (&error);

  if (self->scan_ssm)
    fpi_ssm_mark_failed (self->scan_ssm, gx_cancelled_error ());
}

static void
gx_cancel (FpDevice *dev)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (dev);

  if (self->scan_ssm == NULL)
    return;

  self->cancelled = TRUE;

  /* A command with a short timeout finishes by itself and the state machine
   * stops at its next state. A wait for the finger does not: drop it and
   * take the sensor out of finger detection. */
  if (self->pending.active && self->pending.interruptible)
    {
      gx_pending_clear (self);
      gx_send_cmd (self, GX5503_CMD_FDT_MODE, gx5503_fdt_mode,
                   sizeof (gx5503_fdt_mode), GX_EXPECT_REPLY, GX_CMD_TIMEOUT,
                   gx_cancel_idle_cb, NULL);
    }
}

/* ---- Class --------------------------------------------------------------- */

static const FpIdEntry gx_id_table[] = {
  { .vid = 0x27c6, .pid = 0x5503, },
  { .vid = 0, .pid = 0, .driver_data = 0 },
};

static void
fpi_device_goodix5503_finalize (GObject *object)
{
  FpiDeviceGoodix5503 *self = FPI_DEVICE_GOODIX5503 (object);

  gx_pending_clear (self);
  gx_handshake_clear (self);
  g_clear_pointer (&self->tls, gx5503_tls_free);
  g_clear_pointer (&self->rx, g_byte_array_unref);
  g_queue_clear_full (&self->tx, (GDestroyNotify) g_bytes_unref);
  g_clear_pointer (&self->enroll_images, g_ptr_array_unref);
  g_clear_pointer (&self->enroll_features, g_ptr_array_unref);
  g_clear_pointer (&self->templates, g_ptr_array_unref);
  g_clear_object (&self->read_cancel);
  g_clear_error (&self->open_error);

  G_OBJECT_CLASS (fpi_device_goodix5503_parent_class)->finalize (object);
}

static void
fpi_device_goodix5503_init (FpiDeviceGoodix5503 *self)
{
  self->rx = g_byte_array_new ();
  g_queue_init (&self->tx);
}

static void
fpi_device_goodix5503_class_init (FpiDeviceGoodix5503Class *klass)
{
  FpDeviceClass *dev_class = FP_DEVICE_CLASS (klass);

  G_OBJECT_CLASS (klass)->finalize = fpi_device_goodix5503_finalize;

  dev_class->id = FP_COMPONENT;
  dev_class->full_name = "Goodix 5503 Fingerprint Sensor";
  dev_class->type = FP_DEVICE_TYPE_USB;
  dev_class->id_table = gx_id_table;
  dev_class->scan_type = FP_SCAN_TYPE_PRESS;
  dev_class->nr_enroll_stages = GX_ENROLL_STAGES;
  /* The sensor does not warm up; no need to throttle it. */
  dev_class->temp_hot_seconds = -1;

  dev_class->open = gx_open;
  dev_class->close = gx_close;
  dev_class->enroll = gx_enroll;
  dev_class->verify = gx_verify;
  dev_class->identify = gx_identify;
  dev_class->cancel = gx_cancel;

  fpi_device_class_auto_initialize_features (dev_class);
}
