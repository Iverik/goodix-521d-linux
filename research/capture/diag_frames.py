#!/usr/bin/env python3
"""Diagnostic frame capture: clear vs finger vs lifted, across scan variants.

Goal: answer "does finger contact change the image at all, and under which
scan parameters?" with raw data we can analyse offline (no sudo needed later).

Sequence (timed, no keyboard input needed):
  1. setup (same as run_driver: reset, TLS-PSK, config upload, FDT mode)
  2. CLEAR phase   - keep the sensor untouched
  3. FINGER phase  - press and hold a finger flat on the sensor
  4. LIFTED phase  - remove the finger
In each phase every VARIANT is captured REPEAT times, plus the FDT-mode reply
bytes (per-region FDT readings, which should move when a finger is present).

Output: captures/diag-<timestamp>.json (git-ignored). Analyse with
  uv run --with numpy capture/analyse_diag.py captures/diag-*.json

Non-destructive: volatile sensor registers + config upload only; no flash ops.
Device must be APP 10034 + PSK. Needs `openssl` on PATH.

  sudo uv run capture/diag_frames.py
"""

import json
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
TLS = goodix.FLAGS_TRANSPORT_LAYER_SECURITY_DATA
REPEAT = 3
FDT_BASE = bytes.fromhex("8d8d868697978f8f9b9b929296968c8c")  # upstream unit's


def dac_hdr(vals, hi):
    return b"".join(struct.pack("<H", (0x100 if hi else 0) | v) for v in vals)


def variants(otp):
    up_clear = [0x27, 0x21, 0x27, 0x23]
    up_finger = [0xA7, 0xA1, 0xA7, 0xA3]
    our_clear = [otp[0x2A], otp[0x29], otp[0x2A], otp[0x2B]]
    our_finger = [otp[0x2D], otp[0x2C], otp[0x2D], otp[0x2E]]
    # (name, reg 0x022c start value, mcu_get_image header)
    return [
        ("clear_up", b"\x0a", b"\x01\x03" + dac_hdr(up_clear, True)),
        ("clear_ours", b"\x0a", b"\x01\x03" + dac_hdr(our_clear, True)),
        ("finger_up", b"\x05", b"\x45\x03" + dac_hdr(up_finger, False)),
        ("finger_ours", b"\x05", b"\x45\x03" + dac_hdr(our_finger, False)),
    ]


def grab(device, tls_client, tls_server, reg, header):
    device.write_sensor_register(0x022C, reg + b"\x03")
    tls_client.sendall(device.mcu_get_image(header, TLS)[9:])
    frame = tool.decode_image(tls_server.stdout.read(7684)[:-4])
    device.write_sensor_register(0x022C, reg + b"\x02")
    return frame


def fdt_probe(device, clear_dac):
    """Re-enter FDT mode and return the reply (carries per-region readings)."""
    mode = b"\x0d\x01" + clear_dac
    device.mcu_switch_to_fdt_mode(mode + FDT_BASE + b"\x00", False)
    reply = device.mcu_switch_to_fdt_mode(mode + FDT_BASE + b"\x01", True)
    return reply.hex() if reply is not None else None


def countdown(msg, secs):
    print(f"\n{'=' * 60}\n>>> {msg} <<<\n{'=' * 60}", flush=True)
    for s in range(secs, 0, -1):
        print(f"   {s}...", flush=True)
        time.sleep(1)


def phase(name, device, tls_client, tls_server, vs, clear_dac):
    out = {"fdt": [], "frames": {}}
    out["fdt"].append(fdt_probe(device, clear_dac))
    for vname, reg, hdr in vs:
        out["frames"][vname] = [
            grab(device, tls_client, tls_server, reg, hdr) for _ in range(REPEAT)
        ]
        m = [sum(f) / len(f) for f in out["frames"][vname]]
        print(f"[{name}] {vname:12s} means={[round(x) for x in m]}", flush=True)
    out["fdt"].append(fdt_probe(device, clear_dac))
    return out


def main() -> int:
    device = d.init_device(PRODUCT)
    fw = device.firmware_version()
    print(f"firmware: {fw!r}")
    if fw != "GFUSB_GM168SEC_APP_10034" or not d.check_psk(device):
        print("REFUSING: need APP 10034 + PSK.")
        return 2

    tls_server = subprocess.Popen(
        ["openssl", "s_server", "-nocert", "-psk", d.PSK.hex(),
         "-port", "4433", "-quiet"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    result = {"firmware": fw}
    try:
        time.sleep(0.5)
        if not device.reset(True, False, 20)[0]:
            raise ValueError("Reset failed")
        result["chip_id"] = bytes(device.read_sensor_register(0x0000, 4)).hex()
        otp = bytes(device.read_otp())
        result["otp"] = otp.hex()
        vs = variants(otp)
        result["variants"] = [(n, r.hex(), h.hex()) for n, r, h in vs]
        clear_dac = dac_hdr([0x27, 0x21, 0x27, 0x23], True)

        tls_client = socket.socket()
        tls_client.connect(("localhost", 4433))
        try:
            tool.connect_device(device, tls_client)
            if not device.upload_config_mcu(d.DEVICE_CONFIG):
                raise ValueError("config upload failed")
            device.set_drv_state()
            device.mcu_get_pov_image()

            countdown("KEEP SENSOR CLEAR (don't touch)", 3)
            result["clear"] = phase("clear", device, tls_client, tls_server,
                                    vs, clear_dac)
            countdown("PRESS AND HOLD a finger flat on the sensor NOW", 5)
            print(">>> keep holding until told to lift <<<", flush=True)
            result["finger"] = phase("finger", device, tls_client, tls_server,
                                     vs, clear_dac)
            countdown("LIFT your finger off the sensor", 3)
            result["lifted"] = phase("lifted", device, tls_client, tls_server,
                                     vs, clear_dac)
        finally:
            tls_client.close()
    finally:
        tls_server.terminate()
        out_dir = REPO / "captures"
        out_dir.mkdir(exist_ok=True)
        path = out_dir / f"diag-{time.strftime('%Y%m%d-%H%M%S')}.json"
        path.write_text(json.dumps(result))
        print(f"\nwrote {path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
