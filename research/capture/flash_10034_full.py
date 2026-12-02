#!/usr/bin/env python3
"""Full no-downgrade flow from IAP: write PSK -> flash 10034 -> reset -> verify.

We extracted a BYTE-EXACT `GFUSB_GM168SEC_APP_10034` image (the device's own
current firmware) from the V3.0.21.290 ASUS driver's Wbdi.dll, via its embedded
{pointer, length} descriptor (validated against the .260/10019 driver too). So
this is NOT a downgrade: we reflash the same version the device already ran.

The device is currently in IAP (MILAN_GM168SEC_IAP_10007), which is the state
where preset_psk_write and write_firmware work. This script:

  1. writes the white-box (zero-key) PSK            [device write]
  2. flashes the 10034 image (write_firmware loop)  [device write, IRREVERSIBLE]
  3. check_firmware (HMAC) + soft reset to APP
  4. re-opens, verifies firmware == 10034 and PSK valid
  5. with --capture: opens the TLS-PSK channel and grabs an image

Recovery if anything goes wrong: boot Windows (the .290 driver reflashes the
reader). The device is not brickable: IAP is never written.

    sudo uv run capture/flash_10034_full.py            # DRY RUN
    sudo uv run capture/flash_10034_full.py --flash    # do steps 1-4
    sudo uv run capture/flash_10034_full.py --flash --capture
"""

import argparse
import os
import re
import sys
import time
from pathlib import Path

UPSTREAM = Path(__file__).resolve().parent.parent / "_upstream" / "goodix-fp-dump"
sys.path.insert(0, str(UPSTREAM))

import goodix  # noqa: E402
import protocol  # noqa: E402
import driver_52xd as d  # noqa: E402

PRODUCT = 0x521D
TARGET = "GFUSB_GM168SEC_APP_10034"
FW_BIN = UPSTREAM / "firmware" / "52xd" / f"{TARGET}.bin"


def open_device(retries: int = 10, delay: float = 0.5):
    last = None
    for _ in range(retries):
        try:
            dev = goodix.Device(PRODUCT, protocol.USBProtocol)
            dev.nop()
            return dev
        except Exception as exc:  # noqa: BLE001
            last = exc
            time.sleep(delay)
    raise SystemError(f"could not open device: {last!r}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--flash", action="store_true",
                    help="actually write PSK + flash 10034 (irreversible)")
    ap.add_argument("--capture", action="store_true",
                    help="after flashing, run the capture sequence")
    args = ap.parse_args()

    if not FW_BIN.exists():
        print(f"missing firmware blob: {FW_BIN}")
        return 1
    import hashlib
    blob = FW_BIN.read_bytes()
    print(f"firmware blob: {FW_BIN.name}  {len(blob)} bytes  "
          f"sha256={hashlib.sha256(blob).hexdigest()[:24]}")
    if blob[1:25] != TARGET.encode():
        print(f"REFUSING: blob does not start with {TARGET!r} header.")
        return 1

    device = open_device()
    fw = device.firmware_version()
    print(f"firmware now: {fw!r}")

    if not re.fullmatch(d.IAP_FIRMWARE, fw):
        if fw == TARGET:
            print("\nDevice is already on APP 10034. Nothing to flash. "
                  "(Re-enter IAP first if you intend to re-provision.)")
            return 0
        print(f"\nREFUSING: device is not in IAP ({fw!r}); this flow runs from "
              "IAP. Power-cycle / re-enter IAP first.")
        return 2

    if not args.flash:
        print("\n[DRY RUN] With --flash this would, in order:")
        print("  1. write white-box PSK (preset_psk_write)")
        print(f"  2. flash {len(blob)} bytes of {TARGET} in 256-byte chunks")
        print("  3. check_firmware (HMAC) + reset(False, True, 50)")
        print("  4. re-open, verify firmware == 10034 and PSK valid")
        print("  recovery on failure: boot Windows (reflashes 10034).")
        print("\nNo writes were made.")
        return 0

    # Point the upstream flasher at the 10034 blob (default is 10019).
    d.TARGET_FIRMWARE = TARGET
    os.chdir(UPSTREAM)  # update_firmware opens a path relative to CWD

    print("\n[1/4] writing white-box PSK in IAP ...")
    if not d.write_psk(device):
        print("  write_psk FAILED (MCU rejected or hash mismatch). Aborting.")
        return 1
    print("  PSK written + verified.")

    print(f"\n[2-3/4] flashing {TARGET} ({len(blob)} bytes) + check + reset ...")
    d.update_firmware(device)  # writes, checks HMAC, resets, disconnects
    print("  flash + check_firmware + reset completed.")

    print("\n[4/4] re-opening to verify ...")
    time.sleep(1.0)
    device = open_device()
    fw2 = device.firmware_version()
    psk_ok = False
    try:
        psk_ok = d.check_psk(device)
    except Exception as exc:  # noqa: BLE001
        psk_ok = f"<error: {exc!r}>"
    print(f"  firmware after flash: {fw2!r}")
    print(f"  PSK valid: {psk_ok}")

    ok = (fw2 == TARGET)
    print("\n" + "=" * 60)
    if ok:
        print("SUCCESS: device reflashed to 10034 (no downgrade) with PSK set.")
    else:
        print(f"Firmware is {fw2!r}, not {TARGET}. Inspect; boot Windows to recover.")
    print("=" * 60)

    if ok and args.capture:
        print("\nRunning capture sequence (reverse-engineered vs 10019; 10034 "
              "config/FDT differences may surface here)...")
        d.run_driver(device)
        print("Capture done: see fingerprint.pgm / clear-*.pgm in", os.getcwd())

    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
