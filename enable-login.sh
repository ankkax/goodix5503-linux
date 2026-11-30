#!/bin/bash
# Turn on fingerprint authentication, keeping the fingerprint that is already
# enrolled. The password always remains as the fallback.
#
# What it does depends on the system:
#
#   Omarchy         sudo, polkit and the lock screen, using Omarchy's own code
#                   (its setup_pam_config function and omarchy-apply-lock)
#   Debian/Ubuntu   pam-auth-update --enable fprintd
#   Fedora          authselect enable-feature with-fingerprint
#   other           prints what to add by hand
#
# Only the Omarchy path has been tested by the author. See docs/DISTROS.md.
set -euo pipefail

if (( EUID == 0 )); then
  echo "Run this as your normal user, not with sudo." >&2
  exit 1
fi

if ! fprintd-list "$USER" 2>/dev/null | grep -qE '^[[:space:]]*-[[:space:]]*#[0-9]+:'; then
  echo "No fingerprint is enrolled for $USER; run ./enroll.sh first." >&2
  exit 1
fi

# Do not point PAM at a reader that does not recognise the finger right now.
echo "Touch the sensor with your enrolled finger to confirm it is recognised..."
if ! fprintd-verify 2>&1 | grep -q "verify-match"; then
  echo "That was not recognised, so nothing was changed. Run this again to retry." >&2
  exit 1
fi
echo "Recognised."

# Authenticate with the password before sudo itself starts asking for a finger.
sudo -v

omarchy_setup=/usr/share/omarchy/bin/omarchy-setup-security-fingerprint
# omarchy-apply-lock needs OMARCHY_PATH; it is missing under sudo or a bare shell.
export OMARCHY_PATH=${OMARCHY_PATH:-/usr/share/omarchy}
omarchy_lock="$OMARCHY_PATH/bin/omarchy-apply-lock"

if [[ -r $omarchy_setup && -r $omarchy_lock ]]; then
  # Omarchy: run its own PAM function, read from the installed script so that
  # it cannot drift from Omarchy's, then its lock screen setup.
  pam_function=$(sed -n '/^setup_pam_config() {$/,/^}$/p' "$omarchy_setup")
  if [[ -z $pam_function ]]; then
    echo "Could not find setup_pam_config in $omarchy_setup (Omarchy changed it); nothing was changed." >&2
    exit 1
  fi
  eval "$pam_function"
  setup_pam_config
  "$omarchy_lock"
  if [[ ! -f /etc/pam.d/omarchy-lock-fingerprint ]]; then
    echo "sudo and polkit are configured, but the lock screen configuration could not be confirmed." >&2
    echo "Run omarchy-apply-lock and check its output." >&2
    exit 1
  fi
  echo
  echo "Fingerprint authentication is on for sudo, polkit and the lock screen."
  echo "Undo: omarchy-remove-security-fingerprint"

elif command -v pam-auth-update >/dev/null; then
  # Debian, Ubuntu: the fprintd profile comes with the libpam-fprintd package.
  sudo pam-auth-update --enable fprintd
  echo
  echo "Fingerprint authentication is on wherever the common PAM configuration"
  echo "is used (sudo, the login and lock screens of most desktops)."
  echo "Undo: sudo pam-auth-update --disable fprintd"

elif command -v authselect >/dev/null; then
  # Fedora
  sudo authselect enable-feature with-fingerprint
  sudo authselect apply-changes
  echo
  echo "Fingerprint authentication is on (authselect feature with-fingerprint)."
  echo "Undo: sudo authselect disable-feature with-fingerprint"

else
  echo
  echo "This system has none of the tools this script knows. To use the"
  echo "fingerprint for sudo, add this line above the other 'auth' lines of"
  echo "/etc/pam.d/sudo (and of other PAM services in the same way):"
  echo
  echo "    auth  sufficient  pam_fprintd.so"
  echo
  echo "See docs/DISTROS.md."
  exit 1
fi

echo "Your password keeps working everywhere as the fallback."
