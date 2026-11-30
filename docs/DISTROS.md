# Installing on Arch, Fedora and Ubuntu

The steps are the same everywhere:

```
git clone https://github.com/ankkax/goodix5503-linux.git
cd goodix5503-linux
./install.sh          # 1. build and install the driver
./enroll.sh           # 2. enroll a finger
./enable-login.sh     # 3. use it for sudo and password prompts
```

Run them as your normal user; they ask for sudo when they need it.

What differs between distributions is which packages `install.sh` installs and
what `enable-login.sh` does. That is described below.

**Tested status.** The driver and all three scripts were developed and tested
on Omarchy (Arch-based) on a ThinkPad 20YG. The Fedora and Debian/Ubuntu
package lists and login steps were written from those distributions' package
names and documentation and **have not been run by the author**. If something
is off, the manual steps at the end of this page always apply, and a bug
report with the output is welcome.

If `install.sh` ends by saying the sensor does not hold the key the driver
uses, the sensor needs its one-time preparation first:
[SENSOR-KEY.md](SENSOR-KEY.md).

## Arch Linux and Arch-based (Omarchy, EndeavourOS, CachyOS, ...)

`install.sh` installs, with pacman:

```
git meson ninja gcc pkgconf glib2 glib2-devel libgusb libgudev pixman openssl opencv fprintd
```

**Login**

- *Omarchy:* `./enable-login.sh` configures sudo, polkit and the lock screen
  with Omarchy's own code. Undo with `omarchy-remove-security-fingerprint`.
- *Plain Arch:* `./enable-login.sh` stops and tells you to edit PAM yourself.
  Add this line above the other `auth` lines of `/etc/pam.d/sudo`, and in the
  same way to `/etc/pam.d/polkit-1` and your screen locker's PAM file:

  ```
  auth  sufficient  pam_fprintd.so
  ```

  The [ArchWiki page on fprint](https://wiki.archlinux.org/title/Fprint)
  covers the display managers and lockers.

## Fedora

`install.sh` installs, with dnf:

```
git meson ninja-build gcc gcc-c++ pkgconf-pkg-config glib2-devel libgusb-devel
libgudev-devel pixman-devel openssl-devel opencv-devel fprintd fprintd-pam
```

**SELinux.** fprintd runs confined and may only load libraries that are
labelled as libraries. `install.sh` labels `/opt/goodix5503/lib` accordingly
(`semanage fcontext ... lib_t`, then `restorecon`). This needs `semanage`,
from the package `policycoreutils-python-utils`. If fprintd reports no device
after installing, check for denials with `sudo ausearch -m avc -ts recent`.

**Login.** `./enable-login.sh` runs

```
sudo authselect enable-feature with-fingerprint
sudo authselect apply-changes
```

which turns the fingerprint on for sudo, GDM and the lock screen. Undo with
`sudo authselect disable-feature with-fingerprint`. Fingers can also be
enrolled in GNOME Settings under Users; that uses the same fprintd.

## Ubuntu and Debian

Ubuntu 24.04 or newer, Debian 12 or newer. (Ubuntu 22.04 has meson 0.61;
libfprint needs 0.62, and `install.sh` stops with that message.)

`install.sh` installs, with apt:

```
git meson ninja-build gcc g++ pkg-config libglib2.0-dev libgusb-dev libgudev-1.0-dev
libpixman-1-dev libssl-dev libopencv-dev fprintd libpam-fprintd
```

**Login.** `./enable-login.sh` runs

```
sudo pam-auth-update --enable fprintd
```

which turns the fingerprint on wherever the common PAM configuration is used:
sudo, GDM and the lock screen. Undo with `sudo pam-auth-update --disable
fprintd`. Fingers can also be enrolled in GNOME Settings under Users.

Ubuntu's own `libfprint-2-2` package stays installed and untouched; fprintd is
simply pointed at the library in `/opt/goodix5503`.

## Any other distribution, or doing it by hand

Needed, with development files: git, meson (0.62 or newer), ninja, gcc and
g++, pkg-config, glib2, gusb, gudev, pixman, openssl (3.0 or newer), opencv
(4.5 or newer), and fprintd with its PAM module.

```
# libfprint at the commit the patch was made for
git clone https://gitlab.freedesktop.org/libfprint/libfprint.git
cd libfprint
git checkout 6f9479c3d55f847c1b3769f28ceb99227f9858cf

# add the driver
cp -r /path/to/goodix5503-linux/driver/goodix5503 libfprint/drivers/
git apply /path/to/goodix5503-linux/patches/libfprint-registration.patch

# build
meson setup build --prefix=/opt/goodix5503 --libdir=lib -Dbuildtype=release \
  -Ddrivers=default -Dintrospection=false -Ddoc=false -Dgtk-examples=false \
  -Dinstalled-tests=false -Dudev_rules=disabled -Dudev_hwdb=disabled
ninja -C build

# install the library and point fprintd at it
sudo install -D -m 755 build/libfprint/libfprint-2.so.2.0.0 /opt/goodix5503/lib/libfprint-2.so.2.0.0
sudo ln -sfn libfprint-2.so.2.0.0 /opt/goodix5503/lib/libfprint-2.so.2
sudo mkdir -p /etc/systemd/system/fprintd.service.d
printf '[Service]\nEnvironment=LD_LIBRARY_PATH=/opt/goodix5503/lib\n' |
  sudo tee /etc/systemd/system/fprintd.service.d/goodix5503.conf

# restart fprintd when the sensor reappears after suspend
sudo install -m 644 /path/to/goodix5503-linux/udev/71-goodix5503-fprintd.rules /etc/udev/rules.d/
sudo udevadm control --reload

sudo systemctl daemon-reload
sudo systemctl stop fprintd

fprintd-list "$USER"     # should name the Goodix 5503 Fingerprint Sensor
```

The system's fprintd has to be compatible with libfprint 1.94 (any release
from the last few years is).

Then enroll with `./enroll.sh` (or `sudo fprintd-enroll "$USER"`), and add the
PAM line shown in the Arch section to the services that should accept a
fingerprint.

## What a fingerprint cannot do

- **Unlock an encrypted disk at boot.** The driver, fprintd and the enrolled
  fingerprint are on that disk, and a fingerprint match is a yes or no, not a
  key.
- **Unlock the login keyring.** After logging in with a fingerprint, the
  keyring that holds saved passwords stays locked until the password is typed
  once.
