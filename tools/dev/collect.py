"""Record labelled fingerprint frames from the 5503 for matcher tuning.

For each touch: wait for finger-down (calibrated FDT), let the finger settle,
capture several raw frames, wait for finger-up. Frames are saved as the
decrypted 7684-byte payloads plus one empty-sensor background per touch:

  <outdir>/<label>/touch-NN-bg.bin
  <outdir>/<label>/touch-NN-frame-K.bin

Usage: python -u collect.py <outdir> <label> <touches> [frames_per_touch=5]

The data are images of the user's fingerprints: keep them local and delete
them once tuning is done.
"""
import os
import struct
import sys
import time

import usb.core

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "goodix-fp-dump"))

import builtins

say = builtins.print
builtins.print = lambda *a, **k: None  # silence goodix.py command chatter

import capture_inproc as ci  # noqa: E402
import driver_5503 as d  # noqa: E402
import goodix  # noqa: E402

PREFIX = bytes.fromhex("8b0084008c008800")
UP_MARGIN = 0x10
SETTLE = 0.12
FRAME_INTERVAL = 0.06


def payload(op, thresholds):
    return bytes([op, 0x01]) + PREFIX + b"".join(bytes([0x80, max(1, t)]) for t in thresholds)


def vals(reply):
    return struct.unpack("<6H", reply[4:16])


def arm(device, cmd, data):
    device.protocol.write(goodix.encode_message_pack(goodix.encode_message_protocol(data, cmd)))
    goodix.check_ack(goodix.check_message_protocol(
        goodix.check_message_pack(device.protocol.read()), goodix.COMMAND_ACK), cmd)


def wait_event(device, cmd, timeout):
    end = time.time() + timeout
    while time.time() < end:
        try:
            pkt = device.protocol.read(timeout=0.25)
        except usb.core.USBTimeoutError:
            continue
        return goodix.check_message_protocol(goodix.check_message_pack(pkt), cmd)
    return None


def grab(device, srv):
    srv.feed(device.mcu_get_image(ci.IMG_REQ, ci.TLS_DATA)[9:])
    raw = srv.decrypt_all()
    if len(raw) != 7684:
        raise RuntimeError(f"unexpected frame length {len(raw)}")
    return raw


def main(outdir, label, touches, frames):
    dest = os.path.join(outdir, label)
    os.makedirs(dest, exist_ok=True)

    device = d.init_device(0x5503)
    device.reset(True, False, 20)
    device.read_sensor_register(0x0000, 4)
    device.nop()
    device.read_otp()
    device.pov_image_check()
    srv = ci.PskServer(d.PSK)
    ci.tls_connect(device, srv)
    device.upload_config_mcu(d.DEVICE_CONFIG)
    device.set_drv_state()
    device.set_drv_state()
    device.mcu_get_pov_image()

    say(f"READY label={label} touches={touches}", flush=True)
    t0 = time.time()
    n = 0
    while n < touches:
        idle = vals(device.mcu_switch_to_fdt_mode(ci.FDT_BASE, True))
        half = [v >> 1 for v in idle]
        bg = grab(device, srv)

        arm(device, goodix.COMMAND_MCU_SWITCH_TO_FDT_DOWN, payload(0x0c, half))
        if wait_event(device, goodix.COMMAND_MCU_SWITCH_TO_FDT_DOWN, 600) is None:
            say("TIMEOUT waiting for a finger", flush=True)
            break

        time.sleep(SETTLE)
        shots = []
        for k in range(frames):
            shots.append(grab(device, srv))
            time.sleep(FRAME_INTERVAL)

        idle_mean = sum(idle) / 6
        while True:
            arm(device, goodix.COMMAND_MCU_SWITCH_TO_FDT_UP,
                payload(0x0e, [h - UP_MARGIN for h in half]))
            r = wait_event(device, goodix.COMMAND_MCU_SWITCH_TO_FDT_UP, 600)
            if r is None or sum(vals(r)) / 6 + 2 * UP_MARGIN >= idle_mean:
                break
            time.sleep(0.05)

        n += 1
        with open(os.path.join(dest, f"touch-{n:02d}-bg.bin"), "wb") as f:
            f.write(bg)
        for k, raw in enumerate(shots, 1):
            with open(os.path.join(dest, f"touch-{n:02d}-frame-{k}.bin"), "wb") as f:
                f.write(raw)
        say(f"{time.time() - t0:6.1f}s touch {n}/{touches} saved ({frames} frames)", flush=True)

    device.mcu_switch_to_fdt_mode(ci.FDT_BASE, True)
    say(f"DONE {n} touches", flush=True)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], int(sys.argv[3]),
         int(sys.argv[4]) if len(sys.argv) > 4 else 5)
