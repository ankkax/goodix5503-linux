#!/bin/bash
# Remove the goodix5503 library and the fprintd drop-in that loads it.
# fprintd goes back to the system libfprint (which has no driver for this
# sensor). Enrolled fingerprints and login settings are not touched: use
# ./remove-fingerprint.sh, and see the README for turning fingerprint login off.
set -euo pipefail

(( EUID != 0 )) || { echo "Run this as your normal user; it asks for sudo." >&2; exit 1; }

sudo rm -f /etc/systemd/system/fprintd.service.d/goodix5503.conf
sudo rm -f /etc/udev/rules.d/71-goodix5503-fprintd.rules
sudo udevadm control --reload 2>/dev/null || true
sudo rmdir /etc/systemd/system/fprintd.service.d 2>/dev/null || true
sudo systemctl daemon-reload
sudo systemctl stop fprintd.service 2>/dev/null || true
sudo rm -rf /opt/goodix5503
if command -v semanage >/dev/null; then
  sudo semanage fcontext -d "/opt/goodix5503/lib(/.*)?" 2>/dev/null || true
fi
echo "Removed /opt/goodix5503 and the fprintd drop-in."
