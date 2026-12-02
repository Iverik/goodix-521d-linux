#!/usr/bin/env python3
"""Empirical finger-scan gain sweep (approach 1) for 10034 capture.

The 10019-tuned finger scan saturates the 10034 sensor (frame clips at 4095).
This reproduces run_driver's setup, waits for a finger, then: while the finger
stays down: captures the finger frame at several values of sensor register
0x022c (the per-scan gain-ish register; finger default = 05 03) and reports
saturation for each, saving sweep_<reg>.pgm. Whichever value lands the frame
mid-range (no clipping) is the one to use; we then baseline-subtract to get ridges.

Device must be APP 10034 + PSK provisioned. Reads images / writes scan registers
only: no flashing. Needs openssl in PATH. Keep your finger on the sensor through
the whole sweep (it prints each capture's stats live).

  sudo uv run capture/gain_sweep.py
"""

import socket
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
UPSTREAM = REPO / "_upstream" / "goodix-fp-dump"
sys.path.insert(0, str(UPSTREAM))

import goodix  # noqa: E402
import tool  # noqa: E402
import driver_52xd as d  # noqa: E402

PRODUCT = 0x521D
W, H = d.SENSOR_WIDTH, d.SENSOR_HEIGHT

# register 0x022c candidates to sweep (default finger = b"\x05\x03").
REG_CANDIDATES = [b"\x01\x03", b"\x02\x03", b"\x03\x03", b"\x05\x03",
                  b"\x08\x03", b"\x0a\x03", b"\x0f\x03"]
FINGER_HEADER = b"\x45\x03\xa7\x00\xa1\x00\xa7\x00\xa3\x00"


def stats(vals):
    n = len(vals)
    mean = sum(vals) / n
    sat = sum(1 for v in vals if v >= 4000) / n * 100
    lo = sum(1 for v in vals if v <= 50) / n * 100
    return mean, sat, lo


def capture_once(device, tls_client, tls_server, reg):
    device.write_sensor_register(0x022c, reg)
    tls_client.sendall(device.mcu_get_image(
        FINGER_HEADER, goodix.FLAGS_TRANSPORT_LAYER_SECURITY_DATA)[9:])
    raw = tls_server.stdout.read(7684)[:-4]
    return tool.decode_image(raw)


def robust_version(device, tries=5):
    """Re-sync after a prior session left a stale frame in the pipe."""
    last = None
    for _ in range(tries):
        try:
            device.empty_buffer()
            device.nop()
            return device.firmware_version()
        except Exception as exc:  # noqa: BLE001
            last = exc
            time.sleep(0.3)
    raise SystemError(f"could not re-sync device: {last!r}")


def main() -> int:
    device = d.init_device(PRODUCT)
    fw = robust_version(device)
    print(f"firmware: {fw!r}")
    if fw != "GFUSB_GM168SEC_APP_10034" or not d.check_psk(device):
        print("REFUSING: need APP 10034 with PSK. Flash first.")
        return 2

    tls_server = subprocess.Popen(
        ["openssl", "s_server", "-nocert", "-psk", d.PSK.hex(),
         "-port", "4433", "-quiet"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        if not device.reset(True, False, 20)[0]:
            raise ValueError("Reset failed")
        device.read_sensor_register(0x0000, 4)
        if len(device.read_otp()) < 64:
            raise ValueError("Invalid OTP")

        tls_client = socket.socket()
        tls_client.connect(("localhost", 4433))
        try:
            tool.connect_device(device, tls_client)
            if not device.upload_config_mcu(d.DEVICE_CONFIG):
                raise ValueError("Failed to upload config")
            device.set_drv_state()
            device.mcu_get_pov_image()

            # match run_driver's pre-finger FDT/POV setup
            for last in (b"\x00", b"\x01"):
                device.mcu_switch_to_fdt_mode(
                    b"\x0d\x01\x27\x01\x21\x01\x27\x01\x23\x01" + b"\x00" * 16
                    + last, last == b"\x01")
            device.set_pov_config(d.DEVICE_POV_CONFIG)
            device.mcu_switch_to_sleep_mode()
            device.query_mcu_state(b"\x01\x01\x01", False)

            base = (b"\x9c\x01\x27\x01\x21\x01\x27\x01\x23\x01"
                    b"\x8d\x8d\x86\x86\x97\x97\x8f\x8f\x9b\x9b\x92\x92\x96\x96"
                    b"\x8c\x8c")
            tail = b"\x00\x05\x03\xa7\x00\xa1\x00\xa7\x00\xa3\x00\x00"
            device.mcu_switch_to_fdt_down(base + b"\x00" + tail, False)
            device.mcu_switch_to_fdt_down(base + b"\x01" + tail, False)
            device.mcu_switch_to_sleep_mode()
            device.query_mcu_state(b"\x00\x00\x00", False)
            device.query_mcu_state(b"\x01\x01\x01", False)
            device.mcu_switch_to_fdt_down(base + b"\x00" + tail, False)

            print("\n>>> Place and HOLD your finger on the sensor <<<\n")
            device.mcu_switch_to_fdt_down(base + b"\x01" + tail, True)  # blocks
            for last in (b"\x00", b"\x01"):
                device.mcu_switch_to_fdt_mode(
                    b"\x0d\x01\x27\x01\x21\x01\x27\x01\x23\x01"
                    b"\x8d\x8d\x86\x86\x97\x97\x8f\x8f\x9b\x9b\x92\x92\x96\x96"
                    b"\x8c\x8c" + last, last == b"\x01")

            print("\n--- gain sweep (keep finger down) ---")
            results = []
            for reg in REG_CANDIDATES:
                img = capture_once(device, tls_client, tls_server, reg)
                mean, sat, lo = stats(img)
                name = f"sweep_022c_{reg.hex()}.pgm"
                tool.write_pgm(img, W, H, str(REPO / name))
                tag = "  <-- usable" if sat < 5 and mean < 3500 else ""
                print(f"  0x022c={reg.hex()}: mean={mean:6.0f} "
                      f"sat%={sat:5.1f} dark%={lo:4.1f} -> {name}{tag}")
                results.append((reg.hex(), mean, sat))
            print("\nLower sat% = less clipping. Best candidate then needs a "
                  "same-params baseline subtraction to reveal ridges.")
        finally:
            tls_client.close()
    finally:
        tls_server.terminate()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
