# How the driver works

Notes on the sensor and on the decisions in the driver, including the things
that had to be found out by measuring. Source: `driver/goodix5503/`.

| File | Contents |
|---|---|
| `goodix5503.c` | the libfprint device: transport, open sequence, scanning, enroll / verify / identify |
| `gx5503-proto.[ch]` | packet encoding and parsing |
| `gx5503-tls.[ch]` | the TLS session with the sensor |
| `gx5503-image.[ch]` | frame decoding and processing |
| `gx5503-match.{cpp,h}` | the matcher (C++/OpenCV behind a C interface) |
| `gx5503-data.h` | sensor configuration and command payloads |

It is a plain `FpDevice`, not an `FpImageDevice`: libfprint's image pipeline
is built around minutiae (NBIS), which finds nothing in images this small. The
driver therefore does its own matching and stores its templates as "raw"
prints. Nothing in libfprint's shared code is changed; the patch only
registers the driver with the build and takes the sensor off the list of
known unsupported devices.

## The sensor

- USB `27c6:5503`, one vendor interface, bulk OUT `0x01`, bulk IN `0x82`.
- Image: 64 wide x 80 tall, 12 bit, packed four pixels to six bytes, 4 byte
  trailer; 7684 bytes per frame. (goodix-fp-dump writes them out as 80 x 64,
  which scrambles the image.)
- 284 of the pixels are reference pixels that always read 0.
- It only produces images. Enrollment and matching happen on the host.

## Transport

Two layers, described in `gx5503-proto.h`: a *pack* (flags, length, header
checksum) carrying either one command *message* or raw TLS records.

Things that are easy to get wrong:

- **Writes go out in 64 byte chunks, one USB transfer each.** The endpoint's
  packet size is 512 bytes, so a longer pack sent as one transfer arrives as
  one packet and the sensor does not understand it. Everything up to 64 bytes
  works either way, which hides the problem until the TLS handshake.
- **Replies are not padded**, and one read returns one pack.
- **NOP is never acknowledged.** Waiting for an acknowledgement costs a
  timeout each time.
- **After the TLS handshake the sensor needs a short pause** (50 ms here).
  A command sent too soon is answered with a request for a new TLS
  connection.
- The MCU configuration is uploaded **after** the TLS handshake, in every
  session.

## TLS

The sensor is the client. It offers a single suite, TLS 1.2
`TLS_PSK_WITH_AES_128_CBC_SHA256`. Handshake records travel in packs with flag
`0xb0`, image data in packs with flag `0xb2` (nine header bytes, then the
records). The session runs on OpenSSL memory BIOs inside the driver: no
socket, no helper thread.

## Finger detection

The firmware can wait for a finger (`FDT_DOWN`) or for it to leave (`FDT_UP`).
Both commands take six values, one per detection zone, and their replies carry
six readings. A finger lowers the readings.

What the values mean was not documented and was measured:

- **`FDT_DOWN` values are a baseline**, not a threshold. The firmware reports
  a finger when the readings move away from them. The right value is each
  zone's idle reading divided by two.
- **`FDT_UP` values are thresholds**: finger-up is reported once the readings
  (divided by two) rise above them.
- **The idle level differs between units** (about `0x175` on an IdeaPad 3,
  `0x135` on a ThinkPad 20YG). Fixed values taken from one unit make another
  unit report a finger immediately and then never report it gone.

So the driver reads the idle values at the start of every scan and builds both
payloads from them. It also checks every finger-up report against the idle
level, because the firmware sometimes reports finger-up while the finger is
still down.

### Calibration that goes wrong

The idle values and the empty-sensor frame are taken when a scan starts, which
is a problem if a finger is already there:

- If the driver has an earlier calibration (same fprintd process), a reading
  well below it means a finger is down: the earlier calibration is kept and
  the finger is scanned straight away.
- If the new empty-sensor frame is much darker than the previous one, the
  finger landed in between: the previous calibration is kept.
- If a captured frame is much *brighter* than the empty-sensor frame, that
  frame had a finger in it and the finger has left: calibrate again.
- With no earlier calibration (first scan after fprintd started) the driver
  checks whether the empty-sensor frame itself matches an enrolled finger.
- Whenever a frame does not match, it is also compared without the
  empty-sensor frame subtracted.

What remains: a finger resting on the sensor when fprintd has just started,
showing a part of the finger that was not enrolled, is not noticed until it is
lifted and put down again.

## Suspend and resume

The sensor loses power while the laptop is suspended and comes back as a new
USB device on resume. An fprintd that is started or restarted in that moment
(resume hooks commonly restart it) ends up without a usable sensor for as long
as it runs: every fingerprint attempt fails with "cannot retrieve
authentication info", which lock screens show as the reader being unavailable.
An fprintd started a moment later is fine.

`udev/71-goodix5503-fprintd.rules` therefore restarts fprintd whenever the
sensor appears (`try-restart`, so nothing happens if fprintd is not running;
it is started on demand and then finds the sensor anyway). Seen on a ThinkPad
20YG with deep suspend: without the rule, nine failed attempts over 15 seconds
after resume; with it, unlocked by fingerprint two seconds after resume.

## Matching

Counting matched keypoints alone is not enough at this size. The SIGFM matcher
used by earlier work on small Goodix sensors accepted a wrong finger about
once in twenty touches on this sensor (its score is a count of loosely
consistent keypoint pairs, which a different finger occasionally reaches by
chance).

The matcher here works in two stages (`gx5503-match.cpp`):

1. **Alignment.** The image is contrast-equalised (CLAHE) and enlarged three
   times, SIFT keypoints are matched with a ratio test, and every pair of
   matches proposes a rotation plus shift. The proposal most matches agree
   with wins. No scaling is allowed, and trying all pairs (instead of random
   sampling) makes the result deterministic.
2. **Ridge correlation.** With the images aligned, their band-passed versions
   are compared pixel by pixel over the area they share (normalised
   cross-correlation).

A comparison is accepted if the images share at least 25 % of their area and
either

- the ridge correlation is at least 0.82, or
- at least 10 keypoints agree on the alignment and the correlation is at
  least 0.50. This second route is for touches where the skin is stretched
  differently than when enrolling: the alignment is right, but the ridges
  drift out of step away from the keypoints.

The thresholds come from recorded data (70 touches of one person: 20 to
enroll, 20 of the same finger, 30 of the nine other fingers):

| Between different fingers, 47,040 comparisons | Highest seen | Needed |
|---|---|---|
| ridge correlation | 0.75 | 0.82 |
| keypoints agreeing on one alignment | 6 | 10 |

The number of comparisons reaching a given keypoint count fell about sevenfold
per additional keypoint (7445, 1068, 152, 9 for 3 to 6).

When verifying, the driver looks at up to eight frames of one touch (the
sensor reports a finger while it is still landing, and early frames show only
part of the contact area). One touch still gives one result.

## Enrollment

Twenty images. The driver waits 120 ms after finger-down before capturing, so
that the stored images show the finger fully in contact.

A touch can only be recognised later where it overlaps an enrolled image, so
variety matters more than anything else. A touch that matches an image already
enrolled and shares 75 % or more of its area with it is not counted; this is
limited to two in a row and ten per enrollment, because once the fingertip is
covered almost every touch repeats something.

The print stores the processed images (5120 bytes each), not extracted
features. Features are recomputed when a verification starts, while the sensor
is already waiting for the finger.
