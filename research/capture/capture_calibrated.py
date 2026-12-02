#!/usr/bin/env python3
"""OTP-corrected, baseline-subtracted fingerprint capture for 10034.

Two fixes from the driver RE:
  1. Per-device DAC: derive the clear/finger DAC headers from THIS sensor's OTP
     (bytes 0x29-0x2e) instead of the hardcoded a7/a1/a7/a3 (another unit's).
  2. Baseline subtraction: grab same-params frames with no finger (base), then
     the finger frame, and compute (base - raw) + 4096 (GoodixEngineAdapter's
     FPN-removal). Outputs calibrated.pgm.

Flow: setup -> capture N baseline frames (DO NOT touch) -> wait for finger
(fdt_down blocks) -> capture finger frame -> calibrate. Read-only scan + config;
no flashing. Needs openssl. Device must be APP 10034 + PSK.

  sudo uv run capture/capture_calibrated.py
"""

import socket
import struct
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
FB = bytes.fromhex("8d8d868697978f8f9b9b929296968c8c")  # FDT base (kept as-is)
TLS = goodix.FLAGS_TRANSPORT_LAYER_SECURITY_DATA


def robust(device, fn, tries=5):
    last = None
    for _ in range(tries):
        try:
            return fn()
        except Exception as exc:  # noqa: BLE001
            last = exc
            device.empty_buffer(); device.nop(); time.sleep(0.3)
    raise SystemError(f"failed: {last!r}")


def derive_dacs(otp):
    o = otp
    clear = [o[0x2a], o[0x29], o[0x2a], o[0x2b]]   # +0x100 in header
    finger = [o[0x2d], o[0x2c], o[0x2d], o[0x2e]]  # +0x000 in header
    CL = b"".join(struct.pack("<H", 0x0100 | v) for v in clear)
    FG = b"".join(struct.pack("<H", 0x0000 | v) for v in finger)
    return CL, FG


def grab(device, tls_client, tls_server, header):
    device.write_sensor_register(0x022c, b"\x05\x03")
    tls_client.sendall(device.mcu_get_image(header, TLS)[9:])
    return tool.decode_image(tls_server.stdout.read(7684)[:-4])


def main() -> int:
    device = d.init_device(PRODUCT)
    fw = robust(device, device.firmware_version)
    print(f"firmware: {fw!r}")
    if fw != "GFUSB_GM168SEC_APP_10034" or not d.check_psk(device):
        print("REFUSING: need APP 10034 + PSK."); return 2
    otp = bytes(robust(device, device.read_otp))
    CL, FG = derive_dacs(otp)
    print(f"OTP-derived clear DAC hdr: {CL.hex(' ')}")
    print(f"OTP-derived finger DAC hdr: {FG.hex(' ')}")
    finger_hdr = b"\x45\x03" + FG

    tls_server = subprocess.Popen(
        ["openssl", "s_server", "-nocert", "-psk", d.PSK.hex(),
         "-port", "4433", "-quiet"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        if not device.reset(True, False, 20)[0]:
            raise ValueError("Reset failed")
        device.read_sensor_register(0x0000, 4)
        device.read_otp()
        tls_client = socket.socket(); tls_client.connect(("localhost", 4433))
        try:
            tool.connect_device(device, tls_client)
            if not device.upload_config_mcu(d.DEVICE_CONFIG):
                raise ValueError("config upload failed")
            device.set_drv_state()
            device.mcu_get_pov_image()
            device.mcu_switch_to_fdt_mode(b"\x0d\x01" + CL + b"\x00" * 16 + b"\x00", False)
            device.mcu_switch_to_fdt_mode(b"\x0d\x01" + CL + b"\x00" * 16 + b"\x01", True)

            print("\n>>> Keep the sensor CLEAR: capturing baseline <<<")
            time.sleep(1.5)
            bases = [grab(device, tls_client, tls_server, finger_hdr) for _ in range(4)]
            base = [sum(px) / len(px) for px in zip(*bases)]
            print(f"baseline mean={sum(base)/len(base):.0f}")

            # timed burst: user presses during the burst; capture many frames
            N = 10
            print(f"\n>>> PRESS AND HOLD your finger NOW: {N} frames over ~{N}s <<<")
            best = None
            for i in range(N):
                time.sleep(0.8)
                raw = grab(device, tls_client, tls_server, finger_hdr)
                rmean = sum(raw) / len(raw)
                sat = sum(1 for v in raw if v >= 4000) / len(raw) * 100
                # finger contact raises the mean vs baseline; pick most-contrast, unsaturated
                calib = [int((b - r) + 4096) for b, r in zip(base, raw)]
                cstd = (sum((c - 4096) ** 2 for c in calib) / len(calib)) ** 0.5
                print(f"  frame {i}: raw_mean={rmean:6.0f} sat%={sat:4.1f} calib_std={cstd:5.0f}")
                tool.write_pgm(raw, W, H, str(REPO / f"burst_raw_{i}.pgm"))
                tool.write_pgm(calib, W, H, str(REPO / f"burst_calib_{i}.pgm"))
                if sat < 30 and (best is None or cstd > best[1]):
                    best = (i, cstd)
            if best:
                print(f"\nMost finger-like (unsaturated, highest contrast): frame {best[0]} "
                      f"-> burst_calib_{best[0]}.pgm")
            print("wrote burst_raw_*.pgm + burst_calib_*.pgm")
        finally:
            tls_client.close()
    finally:
        tls_server.terminate()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
