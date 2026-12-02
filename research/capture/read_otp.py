#!/usr/bin/env python3
"""Read this sensor's OTP and compare its DAC/threshold bytes to the hardcoded
values upstream driver_52xd.py replays.

Per the driver RE: the finger-scan DAC header (a7/a1/a7/a3), clear header
(27/21/27/23) and FDT base come from per-device OTP (around offset 0x29-0x2e),
NOT from firmware. Upstream hardcodes one unit's values ("OTP1"); if our OTP
differs there, that's why the finger frame saturates / has no usable ridges.

Read-only (read_otp, opcode 0xa6). Device must be APP 10034.

  sudo uv run capture/read_otp.py
"""

import sys
import time
from pathlib import Path

UPSTREAM = Path(__file__).resolve().parent.parent / "_upstream" / "goodix-fp-dump"
sys.path.insert(0, str(UPSTREAM))

import driver_52xd as d  # noqa: E402

PRODUCT = 0x521D

# from driver_52xd.py comments
OTP1 = bytes.fromhex(
    "4e4c4d31372e0000b9828da2a2d73e09"
    "08196896800000ee6014a774a060b614"
    "ea2704009b0056f007212723a1a7a300"
    "00000000000000000000000083760000")
OTP2 = bytes.fromhex(
    "4e4b35594c2e00002983759520190009"
    "08274c96800000f0103cae6ea010593c"
    "ea2f04009c0053f00729312ba8b0aa00"
    "000000000000000000000000f3830000")


def robust(device, fn, tries=5):
    last = None
    for _ in range(tries):
        try:
            return fn()
        except Exception as exc:  # noqa: BLE001
            last = exc
            device.empty_buffer()
            device.nop()
            time.sleep(0.3)
    raise SystemError(f"failed: {last!r}")


def show(label, otp):
    print(f"\n{label} ({len(otp)} bytes):")
    for off in range(0, len(otp), 16):
        print(f"  {off:#04x}: {otp[off:off+16].hex(' ')}")
    print(f"  bytes 0x29-0x2e (DAC/threshold region): {otp[0x29:0x2f].hex(' ')}")


def main() -> int:
    device = d.init_device(PRODUCT)
    fw = robust(device, device.firmware_version)
    print(f"firmware: {fw!r}")
    otp = bytes(robust(device, device.read_otp))
    show("THIS sensor OTP", otp)
    show("upstream OTP1 (hardcoded source of a7/a1/a7/a3)", OTP1)
    show("upstream OTP2 (a different unit)", OTP2)
    print("\nIf our 0x29-0x2e differs from OTP1's '21 27 23 a1 a7 a3', that's the "
          "DAC mismatch causing bad exposure: we derive headers from OUR bytes.")
    try:
        device.disconnect()
    except Exception:  # noqa: BLE001
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
