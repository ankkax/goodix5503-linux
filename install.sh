#!/bin/bash
# Build libfprint with the goodix5503 driver and install it next to the
# system's libfprint, for fprintd only.
#
#   ./install.sh               build and install
#   ./install.sh --build-only  build, but change nothing on the system
#
# What it installs:
#   /opt/goodix5503/lib/libfprint-2.so.2*                    the library
#   /etc/systemd/system/fprintd.service.d/goodix5503.conf    points fprintd at it
#   /etc/udev/rules.d/71-goodix5503-fprintd.rules            restarts fprintd when
#                                                            the sensor reappears
#                                                            (after suspend)
# No package is replaced. ./uninstall.sh removes both again.
set -euo pipefail

LIBFPRINT_URL=https://gitlab.freedesktop.org/libfprint/libfprint.git
LIBFPRINT_COMMIT=6f9479c3d55f847c1b3769f28ceb99227f9858cf   # 1.94.100, 2026-09-02
PREFIX=/opt/goodix5503
DROPIN=/etc/systemd/system/fprintd.service.d/goodix5503.conf
UDEV_RULE=/etc/udev/rules.d/71-goodix5503-fprintd.rules

here=$(dirname "$(readlink -f "$0")")
build_only=0
[[ ${1:-} == --build-only ]] && build_only=1

say() { printf '\n\e[1m%s\e[0m\n' "$*"; }
die() { printf '\e[31m%s\e[0m\n' "$*" >&2; exit 1; }

(( EUID != 0 )) || die "Run this as your normal user; it asks for sudo when it needs it."

# --- 1. the sensor ----------------------------------------------------------
found=0
for dev in /sys/bus/usb/devices/*; do
  [[ -r $dev/idVendor && -r $dev/idProduct ]] || continue
  if [[ $(<"$dev/idVendor") == 27c6 && $(<"$dev/idProduct") == 5503 ]]; then
    found=1
  fi
done
if (( !found )); then
  echo "No Goodix 27c6:5503 sensor found on this machine."
  (( build_only )) || die "Nothing to install for. (Use --build-only to build anyway.)"
fi

# --- 2. build dependencies --------------------------------------------------
say "Checking build dependencies"

# Package names per distribution family (ID / ID_LIKE in /etc/os-release).
distro=unknown
if [[ -r /etc/os-release ]]; then
  # shellcheck disable=SC1091
  . /etc/os-release
  case " ${ID:-} ${ID_LIKE:-} " in
    *" arch "*) distro=arch ;;
    *" fedora "*) distro=fedora ;;
    *" debian "* | *" ubuntu "*) distro=debian ;;
  esac
fi

case $distro in
  arch)
    deps=(git meson ninja gcc pkgconf glib2 glib2-devel libgusb libgudev pixman openssl opencv fprintd)
    missing=$(pacman -T "${deps[@]}" || true)
    install_cmd=(sudo pacman -S --needed --)
    ;;
  fedora)
    deps=(git meson ninja-build gcc gcc-c++ pkgconf-pkg-config glib2-devel libgusb-devel
          libgudev-devel pixman-devel openssl-devel opencv-devel fprintd fprintd-pam)
    missing=$(for p in "${deps[@]}"; do rpm -q "$p" >/dev/null 2>&1 || echo "$p"; done)
    install_cmd=(sudo dnf install -y)
    ;;
  debian)
    deps=(git meson ninja-build gcc g++ pkg-config libglib2.0-dev libgusb-dev libgudev-1.0-dev
          libpixman-1-dev libssl-dev libopencv-dev fprintd libpam-fprintd)
    missing=$(for p in "${deps[@]}"; do
      dpkg-query -W -f='${Status}' "$p" 2>/dev/null | grep -q "install ok installed" || echo "$p"
    done)
    install_cmd=(sudo apt-get install -y)
    ;;
  *)
    missing=
    echo "Unknown distribution: make sure these are installed, with development files:"
    echo "  git meson (>= 0.62) ninja gcc g++ pkg-config glib2 gusb gudev pixman"
    echo "  openssl (>= 3.0) opencv (>= 4.5) fprintd and its PAM module"
    ;;
esac

if [[ -n $missing ]]; then
  echo "Missing packages:" $missing
  if (( build_only )); then
    echo "(build only: not installing them; continuing if the tools are available anyway)"
  else
    "${install_cmd[@]}" $missing
  fi
fi

for tool in git meson ninja g++ pkg-config; do
  command -v "$tool" >/dev/null || die "$tool is not installed."
done

# libfprint needs meson 0.62 or newer (Ubuntu 22.04 ships 0.61).
meson_version=$(meson --version)
if [[ $(printf '%s\n' 0.62 "$meson_version" | sort -V | head -n1) != 0.62 ]]; then
  die "meson $meson_version is too old; libfprint needs 0.62 or newer."
fi

# --- 3. libfprint at the pinned commit, plus the driver ---------------------
work=${XDG_CACHE_HOME:-$HOME/.cache}/goodix5503-build
say "Fetching libfprint ${LIBFPRINT_COMMIT:0:7} into $work"
rm -rf "$work"
mkdir -p "$work"
git -C "$work" init -q
git -C "$work" fetch -q --depth 1 "$LIBFPRINT_URL" "$LIBFPRINT_COMMIT"
git -C "$work" checkout -q FETCH_HEAD

cp -r "$here/driver/goodix5503" "$work/libfprint/drivers/"
git -C "$work" apply "$here/patches/libfprint-registration.patch"

# --- 4. build ---------------------------------------------------------------
say "Building (a few minutes)"
meson setup "$work/build" "$work" \
  --prefix="$PREFIX" --libdir=lib \
  -Dbuildtype=release -Db_ndebug=false \
  -Ddrivers=default -Dintrospection=false -Ddoc=false \
  -Dgtk-examples=false -Dinstalled-tests=false \
  -Dudev_rules=disabled -Dudev_hwdb=disabled >"$work/meson.log" 2>&1 ||
  { tail -20 "$work/meson.log"; die "Configuring failed; full log: $work/meson.log"; }
ninja -C "$work/build" >"$work/ninja.log" 2>&1 ||
  { grep -E "error|FAILED" "$work/ninja.log" | head -20; die "Building failed; full log: $work/ninja.log"; }

lib=$work/build/libfprint/libfprint-2.so.2.0.0
[[ -f $lib ]] || die "Build finished without producing $lib"
"$work/build/libfprint/fprint-list-supported-devices" 2>/dev/null | grep -q "27c6:5503" ||
  die "The built library does not list the 27c6:5503 sensor."
echo "Built: $lib"

if (( build_only )); then
  echo "Build only: nothing was installed."
  exit 0
fi

# --- 5. install -------------------------------------------------------------
say "Installing to $PREFIX (needs sudo)"
sudo install -d -m 755 -o root -g root "$PREFIX" "$PREFIX/lib"
sudo install -m 755 -o root -g root "$lib" "$PREFIX/lib/libfprint-2.so.2.0.0"
sudo ln -sfn libfprint-2.so.2.0.0 "$PREFIX/lib/libfprint-2.so.2"
sudo tee "$PREFIX/README" >/dev/null <<EOF
libfprint (upstream commit $LIBFPRINT_COMMIT) with the goodix5503 driver
for the Goodix 27c6:5503 fingerprint sensor.
Used only by fprintd, via $DROPIN
The system libfprint package is untouched. Remove with uninstall.sh.
EOF

sudo install -d -m 755 "$(dirname "$DROPIN")"
sudo tee "$DROPIN" >/dev/null <<EOF
# Load libfprint with the goodix5503 driver instead of the system one.
[Service]
Environment=LD_LIBRARY_PATH=$PREFIX/lib
EOF
# With SELinux enforcing (Fedora), fprintd may only load libraries labelled
# as such, and files under /opt are not by default.
if command -v selinuxenabled >/dev/null && selinuxenabled; then
  if command -v semanage >/dev/null; then
    sudo semanage fcontext -a -t lib_t "$PREFIX/lib(/.*)?" 2>/dev/null ||
      sudo semanage fcontext -m -t lib_t "$PREFIX/lib(/.*)?"
    sudo restorecon -R "$PREFIX"
  else
    echo "SELinux is on but semanage is missing (package policycoreutils-python-utils):"
    echo "fprintd may be denied access to $PREFIX/lib."
  fi
fi

sudo install -m 644 -o root -g root "$here/udev/71-goodix5503-fprintd.rules" "$UDEV_RULE"
sudo udevadm control --reload

sudo systemctl daemon-reload
sudo systemctl stop fprintd.service 2>/dev/null || true

# --- 6. check ---------------------------------------------------------------
say "fprintd now reports"
if out=$(fprintd-list "$USER" 2>&1); then
  echo "$out"
else
  echo "$out"
  cat <<'EOF'

fprintd does not see a usable sensor. If it says the sensor does not hold the
key this driver uses, the sensor has to be prepared once: see docs/SENSOR-KEY.md
EOF
  exit 1
fi

cat <<'EOF'

Installed. Next:
  ./enroll.sh          enroll a finger
  ./enable-login.sh    use it for sudo and the desktop's password prompts
EOF
