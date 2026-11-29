# Development

## Building and testing

```
./install.sh --build-only    # fetch libfprint, add the driver, build; installs nothing
tests/run.sh                 # unit tests, built with ASan and UBSan
```

The build is left in `~/.cache/goodix5503-build`. Its `build/examples/`
programs (`enroll`, `verify`, `identify`) use the freshly built library and
are the quickest way to try a change, with `G_MESSAGES_DEBUG=all` for the
driver's log. They need access to the USB device, so either run them as root
or add a udev rule for your user while developing:

```
SUBSYSTEM=="usb", ENV{DEVTYPE}=="usb_device", ATTR{idVendor}=="27c6", ATTR{idProduct}=="5503", TAG+="uaccess"
```

(in a file under `/etc/udev/rules.d/` that sorts before `73-`). Remove it
again afterwards: it lets any program of the logged-in user read the sensor.

For a build with sanitizers, add `-Db_sanitize=address,undefined
-Db_lundef=false` to the meson options in `install.sh`.

### Unit tests

`tests/test-core.c` covers the packet code (including truncated, corrupted and
random input), a complete TLS session against an OpenSSL client, and frame
handling. `tests/test-match.c` covers the matcher.

Three matcher tests need a real fingerprint image and are skipped unless you
supply a pair of recorded frames (finger and empty sensor):

```
GX5503_TEST_FRAME=finger.bin GX5503_TEST_BACKGROUND=empty.bin tests/run.sh
```

## Testing with a finger: one touch per attempt

A verification reports its result within about a tenth of a second, long
before the finger is lifted. A loop that starts the next attempt immediately
scans the same touch again, sometimes as the finger is leaving, and produces
failures that real use never sees. Always pace the attempts.

- `tools/dev/fprintd-round.sh <n> <logfile>` runs `fprintd-verify` n times,
  with a notification and a sound before each and a pause after.
- `tools/dev/fpd_sim.c` drives the driver the way fprintd does (one device
  object, open - identify - cancel on result - close per attempt) but as a
  normal program, so the driver's debug log is visible. Build it against the
  library in the build directory; with `FPD_SIM_NOTIFY=1` it shows a cue per
  attempt.

Setting `GX5503_DUMP_DIR=<dir>` makes the driver write every frame it
evaluates, with its empty-sensor frame, as raw 16 bit pixels. These are
fingerprint images: use it for debugging only.

## Evaluating the matcher on recorded data

`tools/dev/collect.py` records labelled touches straight from the sensor
(it uses goodix-fp-dump's protocol code and `capture_inproc.py`):

```
python collect.py dataset enroll 20 3      # 20 touches, 3 frames each
python collect.py dataset genuine 20 5     # the same finger, as when unlocking
python collect.py dataset impostor 30 5    # other fingers
```

The C++ tools run the driver's real matcher and frame code over such a
dataset (build each with the driver directory on the include path, linking
`gx5503-match.cpp`, `gx5503-image.c`, glib and OpenCV):

| Tool | Question it answers |
|---|---|
| `match_eval.cpp` | how many genuine touches and impostor frames are accepted (`--tail`: every cross-finger pairing; `--no-bg`: without the empty-sensor frame) |
| `inlier_dist.cpp` | how many keypoints agree, for same-finger and cross-finger pairs |
| `tmpl_eval.cpp` | how varied an enrolled print is, and what it accepts |
| `empty_eval.cpp` | whether raw empty-sensor frames can match a print |
| `printdump.c` | extracts the images from a stored print |

Any change to the matcher or its thresholds should be measured this way, and
then confirmed with fresh touches that were not used to choose the numbers:
an enrollment, a round with the enrolled finger, and a round with other
fingers.

**Recorded data are fingerprints.** Keep them out of the repository
(`.gitignore` covers the usual names) and delete them when you are done.
