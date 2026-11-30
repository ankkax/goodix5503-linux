#!/bin/bash
# Delete the enrolled fingerprints of a user.
#   ./remove-fingerprint.sh [user]     user defaults to the current one
#
# The fingerprints are stored on this computer only (/var/lib/fprint), not in
# the sensor, so deleting them here removes them completely.
#
# Fingerprint login stays configured: a user without an enrolled fingerprint
# is simply asked for the password. Someone else can enroll with ./enroll.sh.
set -euo pipefail

if (( EUID == 0 )); then
  echo "Run this as your normal user; it asks for sudo." >&2
  exit 1
fi
user=${1:-$USER}

if [[ -z $user || $user == . || $user == .. || $user == */* ]]; then
  echo "Not a user name: $user" >&2
  exit 1
fi

echo "Enrolled now:"
fprintd-list "$user" 2>&1 | sed 's/^/  /' || true
echo

sudo fprintd-delete "$user" || true
# fprintd keeps one directory per user; make sure nothing is left behind.
sudo rm -rf -- "/var/lib/fprint/$user"

# Omarchy's lock screen has its own fingerprint switch, tied to whether the
# session's user has a fingerprint enrolled.
export OMARCHY_PATH=${OMARCHY_PATH:-/usr/share/omarchy}
if [[ $user == "$USER" && -x $OMARCHY_PATH/bin/omarchy-apply-lock ]]; then
  "$OMARCHY_PATH/bin/omarchy-apply-lock" >/dev/null 2>&1 || true
fi

echo
echo "After deleting:"
fprintd-list "$user" 2>&1 | sed 's/^/  /' || true
