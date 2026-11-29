"""Check, and if asked write, the pre-shared key of a Goodix 27c6:5503 sensor.

Uses the protocol code of goodix-fp-dump, which must be on PYTHONPATH
(provision.sh takes care of that).

  sensor_key.py probe             read-only: firmware and key state
  sensor_key.py write --confirm   write the key the driver uses

The probe sends only NOP, firmware-version and key-hash-read commands.
The write replaces the key stored in the sensor. It never touches the
firmware, and it refuses to run on a firmware it does not know.
"""
import builtins
import re
import sys

_print = builtins.print
builtins.print = lambda *a, **k: None   # goodix-fp-dump prints every command

import driver_5503 as drv  # noqa: E402
import goodix  # noqa: E402
import protocol  # noqa: E402

PRODUCT = 0x5503
KNOWN_FIRMWARE = "GF32[0,5]8_RTSEC_APP_10062"


def open_device():
    device = goodix.Device(PRODUCT, protocol.USBProtocol)
    device.nop()
    return device


def state(device):
    firmware = device.firmware_version()
    return firmware, bool(re.fullmatch(KNOWN_FIRMWARE, firmware)), drv.check_psk(device)


def main():
    mode = sys.argv[1] if len(sys.argv) > 1 else "probe"
    device = open_device()
    firmware, known, has_key = state(device)

    _print(f"firmware: {firmware}")
    _print(f"known firmware: {'yes' if known else 'NO'}")
    _print(f"holds the driver's key: {'yes' if has_key else 'no'}")

    if mode == "probe":
        return 0 if has_key else 3 if known else 4

    if mode != "write" or "--confirm" not in sys.argv:
        _print("usage: sensor_key.py probe | write --confirm")
        return 2
    if not known:
        _print("Refusing to write: this firmware is not one the driver was tested with.")
        return 4
    if has_key:
        _print("Nothing to do: the key is already set.")
        return 0

    if not drv.write_psk(device):
        _print("Writing the key FAILED (the sensor did not confirm it).")
        return 1
    _print("Key written and verified.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
