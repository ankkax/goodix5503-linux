#!/bin/bash
# One-time preparation of a Goodix 27c6:5503 sensor: give it the key the
# driver uses. Read docs/SENSOR-KEY.md first. In short:
#
#   - the sensor talks to the computer over a TLS link secured with a key
#     stored in the sensor; the factory key is unknown and cannot be read
#   - this replaces it with the key used by goodix-fp-dump and this driver
#   - that CANNOT BE UNDONE, and the Windows fingerprint driver will stop
#     working with the sensor (until Windows pairs with it again, if it can)
#   - the firmware is not touched
#
#   ./provision.sh          show the sensor's state (changes nothing)
#   ./provision.sh write    write the key, after asking for confirmation
set -euo pipefail

DUMP_URL=https://github.com/goodix-fp-linux-dev/goodix-fp-dump.git
DUMP_COMMIT=cc43bb3b3154a0bccc0412ae024013c7e1923139

here=$(dirname "$(readlink -f "$0")")
work=${XDG_CACHE_HOME:-$HOME/.cache}/goodix5503-key
mode=${1:-probe}

die() { printf '\e[31m%s\e[0m\n' "$*" >&2; exit 1; }

(( EUID != 0 )) || die "Run this as your normal user; it asks for sudo when it needs it."
[[ $mode == probe || $mode == write ]] || die "usage: provision.sh [probe|write]"
command -v git >/dev/null || die "git is not installed."
command -v python3 >/dev/null || die "python3 is not installed."

if [[ ! -d $work/goodix-fp-dump/.git ]]; then
  echo "Fetching goodix-fp-dump (protocol code) into $work"
  mkdir -p "$work"
  git clone -q "$DUMP_URL" "$work/goodix-fp-dump"
fi
git -C "$work/goodix-fp-dump" checkout -q "$DUMP_COMMIT"

if [[ ! -x $work/venv/bin/python ]]; then
  echo "Setting up a Python environment"
  python3 -m venv "$work/venv"
  "$work/venv/bin/pip" -q install -r "$work/goodix-fp-dump/requirements.txt"
fi

# The sensor is only reachable as root, and not while fprintd holds it.
sudo systemctl stop fprintd.service 2>/dev/null || true
run() {
  sudo env PYTHONPATH="$work/goodix-fp-dump" "$work/venv/bin/python" "$here/sensor_key.py" "$@"
}

echo
status=0
run probe || status=$?

case $status in
  0) echo; echo "The sensor is ready for the driver. Nothing to do."; exit 0 ;;
  3) ;;
  4) die "This sensor's firmware is not one the driver was tested with; not going further." ;;
  *) die "Could not talk to the sensor." ;;
esac

if [[ $mode == probe ]]; then
  echo
  echo "The sensor still has another key. To give it the driver's key:"
  echo "  $0 write"
  exit 3
fi

cat <<'WARNING'

About to REPLACE THE KEY stored in the fingerprint sensor.

  - This cannot be undone: the current key cannot be read out or restored.
  - Windows fingerprint login on this machine will stop working.
  - The firmware is not changed.

WARNING
read -r -p "Type 'write key' to continue: " answer
[[ $answer == "write key" ]] || die "Not confirmed; nothing was changed."

run write --confirm
