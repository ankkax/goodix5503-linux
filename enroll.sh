#!/bin/bash
# Enroll a fingerprint for the current user.
#   ./enroll.sh [finger]     finger defaults to right-index-finger
# Fingers: {left,right}-{thumb,index-finger,middle-finger,ring-finger,little-finger}
set -euo pipefail

if (( EUID == 0 )); then
  echo "Run this as the user whose finger is being enrolled; it asks for sudo." >&2
  exit 1
fi
finger=${1:-right-index-finger}

echo "Enrolling the $finger of $USER."
echo
echo "The sensor only sees a small patch of the finger at a time, so the"
echo "enrollment has to cover the fingertip:"
echo
echo "  - touch for about a second, then lift completely"
echo "  - MOVE the finger between touches: centre, both sides, towards the tip,"
echo "    towards the first joint, a few slightly rotated"
echo "  - a touch that shows the same patch as an earlier one is not counted"
echo
echo "It takes 20 counted touches (30 at most)."
echo

# Ask for the password now. With fingerprint login already on, sudo would ask
# for a finger here, and that touch must not be taken for the first sample.
sudo -v

stage=0
sudo fprintd-enroll -f "$finger" "$USER" 2>&1 | while IFS= read -r line; do
  case $line in
    "Enroll result: enroll-stage-passed")
      stage=$((stage + 1))
      echo "  ✓ $stage of 20"
      ;;
    "Enroll result: enroll-finger-not-centered")
      echo "  ↻ same patch as an earlier touch: place a different part of the finger"
      ;;
    "Enroll result: enroll-retry-scan")
      echo "  ↻ that one did not read: touch again"
      ;;
    "Enroll result: enroll-remove-and-retry")
      echo "  ↻ lift the finger, then touch again"
      ;;
    "Enroll result: enroll-completed")
      echo "  ✓ enrolled"
      ;;
    "Enroll result: enroll-duplicate")
      echo "  ✗ this finger is already enrolled (./remove-fingerprint.sh removes it)"
      ;;
    "Enroll result: "*)
      echo "  ✗ ${line#Enroll result: }"
      ;;
    "Using device "* | "Enrolling "*) ;;
    *)
      echo "  $line"
      ;;
  esac
done
status=${PIPESTATUS[0]}

if (( status != 0 )); then
  echo "Enrollment did not finish. Run ./enroll.sh again."
  exit "$status"
fi

echo
echo "Try it:  fprintd-verify"
echo "Then:    ./enable-login.sh   (once per machine, if not done already)"
