#!/usr/bin/env python3
"""Capture a fingerprint image over the TLS-PSK channel (device in APP mode).

Device must be on APP 10034 with the PSK provisioned (see flash_10034_v3.py).
Runs the reverse-engineered run_driver sequence: TLS-PSK handshake -> upload
config -> FDT/get-image calls -> clear-*.pgm + fingerprint.pgm in the repo root.

The capture sequence was RE'd against 10019; 10034 config/FDT bytes may differ,
so this is the R&D frontier. It only reads images / writes scan-config + POV
registers and uploads config: it does NOT flash. Needs `openssl` in PATH.

  sudo uv run capture/capture_image.py
"""

import os
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
UPSTREAM = REPO / "_upstream" / "goodix-fp-dump"
sys.path.insert(0, str(UPSTREAM))

import goodix  # noqa: E402
import protocol  # noqa: E402
import driver_52xd as d  # noqa: E402

PRODUCT = 0x521D
TARGET = "GFUSB_GM168SEC_APP_10034"


def main() -> int:
    device = d.init_device(PRODUCT)
    fw = device.firmware_version()
    print(f"firmware: {fw!r}")
    if not re.fullmatch(d.VALID_FIRMWARE, fw):
        print(f"REFUSING: not in APP mode ({fw!r}). Flash 10034 first.")
        return 2
    psk = d.check_psk(device)
    print(f"PSK valid: {psk}")
    if not psk:
        print("REFUSING: PSK not provisioned. Run flash_10034_v3.py first.")
        return 2

    # run_driver writes the .pgm files into CWD
    os.chdir(REPO)
    print(f"\noutput dir: {REPO}")
    print("Running capture sequence (RE'd vs 10019; watch for the first step "
          "that diverges on 10034)...\n")
    d.run_driver(device)
    print("\nCapture sequence returned. Output: clear-0.pgm .. clear-3.pgm, "
          "fingerprint.pgm (if it reached the finger step).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
