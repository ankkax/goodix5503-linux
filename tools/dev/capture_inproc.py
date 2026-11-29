"""Goodix 27c6:5503 capture with in-process TLS (no openssl s_server).

Same command sequence as goodix-fp-dump/driver_5503.py run_driver(), but the
TLS-PSK server side runs in Python's ssl module over memory BIOs. Saves raw
decrypted payloads (*.bin) and decoded images (*.pgm) to the current dir.

Assumes the project PSK is already on the sensor (see write_psk_5503.py).
Run from a capture directory:
  PYTHONPATH=<goodix-fp-dump checkout> python -u capture_inproc.py [--no-finger]
"""
import os
import ssl
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                "goodix-fp-dump"))

import driver_5503 as d  # noqa: E402
import goodix  # noqa: E402
import tool  # noqa: E402

TLS = goodix.FLAGS_TRANSPORT_LAYER_SECURITY
TLS_DATA = goodix.FLAGS_TRANSPORT_LAYER_SECURITY_DATA
IMG_REQ = bytes.fromhex("01008b0084008c008800")
FDT_BASE = bytes.fromhex("0d018b0084008c0088008096809180928085808c8086")
FDT_DOWN = bytes.fromhex("0c018b0084008c00880080b980ae80b980af80b580aa")
FDT_RESET = bytes.fromhex("0d018b0084008c00880080b980ae80b980af80b580aa")
FDT_UP_1 = bytes.fromhex("0e018b0084008c008800809580898099808a808d808d")
FDT_UP_2 = bytes.fromhex("0e018b0084008c008800809b808e80a28090809f80a8")


class PskServer:
    """TLS 1.2 PSK server over memory BIOs."""

    def __init__(self, psk: bytes):
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version = ctx.maximum_version = ssl.TLSVersion.TLSv1_2
        ctx.set_ciphers("PSK-AES128-CBC-SHA256:@SECLEVEL=0")
        ctx.set_psk_server_callback(lambda identity: psk)
        self.inc, self.out = ssl.MemoryBIO(), ssl.MemoryBIO()
        self.obj = ctx.wrap_bio(self.inc, self.out, server_side=True)

    def feed(self, data: bytes):
        self.inc.write(data)

    def pending_out(self) -> bytes:
        return self.out.read()

    def handshake_step(self) -> bool:
        try:
            self.obj.do_handshake()
            return True
        except ssl.SSLWantReadError:
            return False

    def decrypt_all(self) -> bytes:
        buf = b""
        while True:
            try:
                buf += self.obj.read(65536)
            except ssl.SSLWantReadError:
                return buf


def tls_connect(device: goodix.Device, srv: PskServer):
    # Device is the TLS client: ClientHello comes from request_tls_connection.
    srv.feed(device.request_tls_connection())
    srv.handshake_step()
    device.protocol.write(goodix.encode_message_pack(srv.pending_out(), TLS))
    # ClientKeyExchange, ChangeCipherSpec, Finished arrive as 3 packets.
    for _ in range(3):
        srv.feed(goodix.check_message_pack(device.protocol.read(), TLS))
    if not srv.handshake_step():
        raise RuntimeError("TLS handshake did not complete")
    final = srv.pending_out()
    print(f"[tls] server final flight {len(final)} bytes: {final.hex()}")
    device.protocol.write(goodix.encode_message_pack(final, TLS))
    time.sleep(0.01)  # driver_5503/tool.py: needed or the device misbehaves
    print(f"[tls] {srv.obj.version()} {srv.obj.cipher()[0]}")


def get_image(device: goodix.Device, srv: PskServer, name: str):
    srv.feed(device.mcu_get_image(IMG_REQ, TLS_DATA)[9:])
    raw = srv.decrypt_all()
    with open(f"{name}.bin", "wb") as f:
        f.write(raw)
    print(f"[img] {name}: {len(raw)} bytes decrypted")
    image = tool.decode_image(raw[:-4])
    # goodix-fp-dump has the dimensions swapped: the frame is 64 wide, 80 tall
    tool.write_pgm(image, 64, 80, f"{name}.pgm")
    return image


def main(want_finger: bool):
    device = d.init_device(0x5503)
    _read = device.protocol.read

    def logged_read(*a, **k):
        data = _read(*a, **k)
        print(f"[usb-in] {len(data)} bytes: {data[:12].hex()}")
        return data
    device.protocol.read = logged_read
    if not d.check_psk(device):
        sys.exit("Project PSK not on sensor; run write_psk_5503.py first")

    if not device.reset(True, False, 20)[0]:
        raise RuntimeError("Reset failed")
    device.read_sensor_register(0x0000, 4)
    device.nop()
    device.read_otp()
    device.pov_image_check()

    srv = PskServer(d.PSK)
    tls_connect(device, srv)

    if not device.upload_config_mcu(d.DEVICE_CONFIG):
        raise RuntimeError("Failed to upload config")
    device.set_drv_state()
    device.set_drv_state()
    device.mcu_get_pov_image()

    device.mcu_switch_to_fdt_mode(FDT_BASE, True)
    get_image(device, srv, "clear-0")

    device.mcu_switch_to_fdt_mode(FDT_BASE, True)
    device.mcu_switch_to_idle_mode(20)
    device.read_sensor_register(0x0082, 2)
    get_image(device, srv, "clear-1")

    if not want_finger:
        return

    device.mcu_switch_to_fdt_mode(FDT_BASE, True)
    device.nop()
    device.query_mcu_state(bytes.fromhex("000132"), True)
    device.pov_image_check()
    device.mcu_switch_to_fdt_down(FDT_DOWN, False)
    print("Please place your finger on the sensor", flush=True)
    device.mcu_switch_to_fdt_down(FDT_DOWN, True)
    get_image(device, srv, "fingerprint-0")

    device.mcu_switch_to_fdt_mode(FDT_RESET, True)
    print("Please remove your finger from the sensor", flush=True)
    device.mcu_switch_to_fdt_up(FDT_UP_1)
    device.mcu_switch_to_fdt_up(FDT_UP_2)
    device.mcu_switch_to_fdt_down(FDT_DOWN, False)
    device.query_mcu_state(bytes.fromhex("010032"), True)
    print("Done", flush=True)


if __name__ == "__main__":
    main("--no-finger" not in sys.argv)
