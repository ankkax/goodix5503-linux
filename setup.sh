#!/bin/bash
# One-shot setup: driver, fingerprint and login, in one go.
#
#   ./setup.sh [finger]        finger defaults to right-index-finger
#   ./setup.sh --rebuild       rebuild and reinstall the driver even if present
#
# Each step is skipped when it is already done, so this is safe to run again:
#   1. install.sh        build and install the driver (skipped if installed)
#   2. enroll.sh         enroll a finger (skipped if one is enrolled)
#   3. enable-login.sh   sudo, polkit and the lock screen (one touch to confirm)
set -euo pipefail

here=$(dirname "$(readlink -f "$0")")
cd "$here"

say() { printf '\n\e[1;32m== %s\e[0m\n' "$*"; }
die() { printf '\e[31m%s\e[0m\n' "$*" >&2; exit 1; }

(( EUID != 0 )) || die "Run this as your normal user; it asks for sudo when it needs it."

rebuild=0
finger=right-index-finger
for arg in "$@"; do
  case $arg in
    --rebuild) rebuild=1 ;;
    -h | --help) sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) finger=$arg ;;
  esac
done

export OMARCHY_PATH=${OMARCHY_PATH:-/usr/share/omarchy}

enrolled() {
  fprintd-list "$USER" 2>/dev/null | grep -qE '^[[:space:]]*-[[:space:]]*#[0-9]+:'
}

# --- 1. driver --------------------------------------------------------------
say "1/3 Driver"
if (( !rebuild )) &&
   [[ -e /opt/goodix5503/lib/libfprint-2.so.2 &&
      -f /etc/systemd/system/fprintd.service.d/goodix5503.conf ]] &&
   fprintd-list "$USER" >/dev/null 2>&1; then
  echo "Already installed and fprintd sees the sensor. (--rebuild to reinstall)"
else
  ./install.sh
fi

# --- 2. fingerprint ---------------------------------------------------------
say "2/3 Fingerprint"
if enrolled; then
  echo "Already enrolled for $USER:"
  fprintd-list "$USER" 2>/dev/null | grep -E '^[[:space:]]*-[[:space:]]*#' || true
  echo "(./remove-fingerprint.sh first to start over)"
else
  ./enroll.sh "$finger"
  enrolled || die "No fingerprint was enrolled. Run ./setup.sh again."
fi

# --- 3. login ---------------------------------------------------------------
say "3/3 Login: sudo, polkit and lock screen"
./enable-login.sh

# --- summary ----------------------------------------------------------------
say "Check"
ok()  { printf '  \e[32m✓\e[0m %s\n' "$*"; }
bad() { printf '  \e[31m✗\e[0m %s\n' "$*"; failed=1; }
failed=0
enrolled && ok "fingerprint enrolled" || bad "no fingerprint enrolled"
grep -q pam_fprintd.so /etc/pam.d/sudo 2>/dev/null && ok "sudo" || bad "sudo"
if [[ -f /etc/pam.d/polkit-1 ]]; then
  grep -q pam_fprintd.so /etc/pam.d/polkit-1 && ok "polkit (password dialogs)" || bad "polkit"
fi
if [[ -d $OMARCHY_PATH ]]; then
  [[ -f /etc/pam.d/omarchy-lock-fingerprint ]] && ok "lock screen" || bad "lock screen"
fi

if (( failed )); then
  die "Something above is not set up. Run ./setup.sh again, or see the README."
fi
echo
echo "All set. Lock with Super + Ctrl + L and touch the sensor to try it."
