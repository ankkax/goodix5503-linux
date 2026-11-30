# goodix5503-linux

A Linux driver for the **Goodix `27c6:5503`** fingerprint sensor, so that it
works with fprintd: fingerprint for `sudo`, polkit prompts and the lock screen.

libfprint lists this sensor as a known *unsupported* device. This repository
adds a driver for it to current libfprint and installs the result next to the
system's libfprint, without replacing any package.

## Does this apply to my laptop?

```
lsusb | grep 27c6:5503
```

If that prints a line (`Goodix FingerPrint Device`), yes.

| Machine | State |
|---|---|
| Lenovo ThinkPad, machine type 20YG | developed and tested on this one |
| ThinkPad E14 Gen 3, IdeaPad 3 14ITL6 / 17ITL6 | same sensor according to other people's reports; not tested with this driver |

## Before you install: what to expect

- **It is a convenience, not strong security.** The sensor is a 3 x 4 mm
  window. In testing no wrong finger was accepted (numbers below), but that
  was one person's ten fingers on one sensor. Keep a real password; the
  fingerprint is configured as an alternative to it, never a replacement.
- **About one touch in ten to twenty needs repeating**, when the finger lands
  on a part that was not covered when enrolling.
- **A sensor with its factory key needs a one-time, irreversible key change**
  before any Linux driver can talk to it, and the Windows fingerprint driver
  stops working with it afterwards. See [docs/SENSOR-KEY.md](docs/SENSOR-KEY.md).
  `install.sh` tells you if your sensor needs it.
- The scripts support **Arch-based systems, Fedora and Ubuntu/Debian**. Only
  the Arch path (on Omarchy) has been run by the author; see
  [docs/DISTROS.md](docs/DISTROS.md), which also has the steps by hand for
  anything else.

## Install

```
git clone https://github.com/ankkax/goodix5503-linux.git
cd goodix5503-linux
./setup.sh            # everything in one go: driver, finger, login
```

`setup.sh` runs the three steps below and skips any that is already done, so
it is safe to run again. To run them one by one instead:

```
./install.sh          # builds libfprint + driver, installs to /opt/goodix5503
./enroll.sh           # enroll a finger (20 to 30 touches; move the finger around)
./enable-login.sh     # use it for sudo and the desktop's password prompts
```

Run them as your normal user; they ask for sudo when they need it.

| Distribution | Packages installed with | `enable-login.sh` does | Tested |
|---|---|---|---|
| Arch-based: Omarchy | pacman | sudo, polkit, lock screen (Omarchy's own setup) | yes |
| Arch-based: others | pacman | prints the PAM line to add | build only |
| Fedora | dnf | `authselect enable-feature with-fingerprint` | no |
| Ubuntu 24.04+, Debian 12+ | apt | `pam-auth-update --enable fprintd` | no |

Details per distribution, and the manual steps: [docs/DISTROS.md](docs/DISTROS.md).

A fingerprint cannot unlock an encrypted disk at boot; that prompt always
needs the passphrase.

`install.sh` installs exactly three things:

| Path | What |
|---|---|
| `/opt/goodix5503/lib/libfprint-2.so.2*` | libfprint (all its usual drivers) plus this one |
| `/etc/systemd/system/fprintd.service.d/goodix5503.conf` | makes fprintd, and only fprintd, load it |
| `/etc/udev/rules.d/71-goodix5503-fprintd.rules` | restarts fprintd when the sensor reappears after suspend |

The system's libfprint package stays as it is, so system updates neither
break the driver nor get broken by it.

## Enrolling well

The single thing that decides how often a touch is recognised is how much of
the fingertip the enrollment covers.

- touch for about a second, lift completely, repeat
- **move the finger between touches**: centre, both sides, towards the tip,
  towards the first joint, a few slightly rotated
- a touch showing the same patch as an earlier one is not counted (at most
  ten such rejections per enrollment)

`./enroll.sh left-index-finger` enrolls another finger.

## Removing a fingerprint, handing the machine over

```
./remove-fingerprint.sh           # delete the current user's fingerprints
./remove-fingerprint.sh alice     # ... or another user's
```

Fingerprints are stored on the computer only (`/var/lib/fprint`), never in the
sensor, so this removes them completely. Fingerprint login stays configured: a
user without an enrolled fingerprint is simply asked for the password, and the
next person runs `./enroll.sh` under their own account.

## Uninstall

```
./uninstall.sh                        # the driver
```

and turn fingerprint login off again the way it was turned on:
`omarchy-remove-security-fingerprint` (Omarchy; also deletes the enrolled
prints), `sudo authselect disable-feature with-fingerprint` (Fedora),
`sudo pam-auth-update --disable fprintd` (Ubuntu/Debian).

## How it works

- **Driver** (`driver/goodix5503/`): a self-contained libfprint driver. The
  sensor only delivers images, encrypted over TLS-PSK inside a vendor USB
  protocol; the TLS session runs in-process on OpenSSL memory BIOs.
- **Finger detection is calibrated per sensor.** The firmware's finger
  detection takes a baseline as input; this driver measures it at the start
  of every scan instead of using fixed values, which is why it works on units
  where fixed values report a finger permanently.
- **Matching.** The images (64 x 80 pixels, about eight ridges across) are far
  too small for minutiae matching. SIFT keypoints propose how two images line
  up (rotation and shift only), then the ridge patterns are compared pixel by
  pixel over the shared area. A match needs either a strong ridge correlation
  or many keypoints agreeing on the alignment.
- **Stored prints** are the enrolled images themselves, so the matcher can be
  improved later without enrolling again.

More in [docs/HOW-IT-WORKS.md](docs/HOW-IT-WORKS.md), including the protocol
details that were not written down anywhere else.

## Test results

All from one ThinkPad 20YG and one person. "Wrong finger" means the same
person's nine other fingers.

| Test | Enrolled finger accepted | Wrong fingers accepted |
|---|---|---|
| Through fprintd, one touch per prompt | 17 of 18 | 0 of 35 |
| Driver driven directly, one touch per prompt | 27 of 27 | 0 of 30 |
| Recorded frames, offline | 20 of 20 touches | 0 of 150 frames |
| Recorded frames, every cross-finger pairing | - | 0 of 36,000 |

Across 47,040 comparisons between different fingers, no more than 6 keypoints
ever agreed on one alignment (10 are needed for the keypoint route) and the
ridge correlation stayed at or below 0.75 (0.82 is needed for the correlation
route).

Known limitation: if a finger is already resting on the sensor when fprintd
has just started (for instance the first prompt after resume), nothing
happens until the finger is lifted and put down again.

## Development

```
tests/run.sh                 # unit tests under ASan/UBSan
./install.sh --build-only    # build without touching the system
```

`tools/dev/` has the programs used to record data and evaluate the matcher;
see [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md). No fingerprint data is in this
repository, and `.gitignore` is set up to keep it that way.

## Credits

- [goodix-fp-dump](https://github.com/goodix-fp-linux-dev/goodix-fp-dump) and
  its contributors worked out the Goodix protocol and the 5503's command
  sequence. The sensor configuration and command payloads in
  `driver/goodix5503/gx5503-data.h` come from their work.
- [goodix-fp-linux-dev/libfprint pull request 49](https://github.com/goodix-fp-linux-dev/libfprint/pull/49)
  was the first libfprint driver for this sensor and the starting point here.
- [libfprint](https://fprint.freedesktop.org/) and fprintd.

## License

LGPL-2.1-or-later, like libfprint. See [LICENSE](LICENSE).
