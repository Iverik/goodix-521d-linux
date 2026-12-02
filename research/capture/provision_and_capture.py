#!/usr/bin/env python3
"""No-rollback experiment for the Goodix 27c6:521d.

Tests the path derived in docs/windows-driver-re.md: on the device's CURRENT
firmware (no erase, no reflash), provision the known zero-key PSK and capture an
image over the TLS-PSK channel.

This script NEVER erases or flashes firmware. It refuses to run unless the
device is already in normal APP mode, and it imports: but never calls , 
the upstream erase/flash routines.

Modes (default is a safe, read-only dry run):

    sudo uv run capture/provision_and_capture.py
        -> DRY RUN: read firmware + PSK state, print the plan. No writes.

    sudo uv run capture/provision_and_capture.py --provision
        -> writes the known PSK to the MCU IF it is not already present.
           This is the one persistent device-state change (a channel key,
           not firmware). See "Reversibility" in docs/windows-driver-re.md.

    sudo uv run capture/provision_and_capture.py --provision --capture
        -> after provisioning, run the capture sequence (writes fingerprint.pgm).
"""

import argparse
import re
import sys
from pathlib import Path

UPSTREAM = Path(__file__).resolve().parent.parent / "_upstream" / "goodix-fp-dump"
sys.path.insert(0, str(UPSTREAM))

import driver_52xd as d  # noqa: E402  (write_psk/check_psk/run_driver/constants)

PRODUCT = 0x521D


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--provision", action="store_true",
                    help="write the known PSK to the MCU if absent (device write)")
    ap.add_argument("--capture", action="store_true",
                    help="run the image-capture sequence (implies a working channel)")
    args = ap.parse_args()

    device = d.init_device(PRODUCT)
    firmware = device.firmware_version()
    valid_psk = d.check_psk(device)
    print(f"\nFirmware  : {firmware}")
    print(f"PSK known : {valid_psk}  (known hash already on MCU?)")

    # Hard safety gate: only operate in normal APP mode. Never touch IAP/erase.
    if re.fullmatch(d.IAP_FIRMWARE, firmware):
        print("\nREFUSING: device is in IAP/bootloader mode. This script does "
              "not flash. Power-cycle the device back to APP firmware.")
        return 2
    if not re.fullmatch(d.VALID_FIRMWARE, firmware):
        print(f"\nREFUSING: unexpected firmware {firmware!r}; not a known APP "
              "build. Aborting to stay safe.")
        return 2

    if not args.provision:
        print("\n[dry run] Plan if you re-run with --provision:")
        print("  - firmware stays at the version above (NO erase, NO reflash)")
        print("  - " + ("PSK already known; provisioning would be skipped"
                         if valid_psk else
                         "write the known zero-key PSK blob to the MCU"))
        print("  - with --capture: open TLS-PSK channel and write fingerprint.pgm")
        print("\nNo changes were made.")
        return 0

    # --- provisioning (the one persistent write) ---
    if valid_psk:
        print("\nPSK already matches the known key; skipping write.")
    else:
        print("\nProvisioning known PSK on CURRENT firmware (no reflash)...")
        if not d.write_psk(device):
            print("write_psk FAILED. The MCU rejected the PSK write in APP "
                  "mode, or the response was invalid. Nothing was flashed.")
            return 1
        print("PSK written and verified.")

    if not args.capture:
        print("\nProvisioning done. Re-run with --capture to grab an image.")
        return 0

    print("\nRunning capture sequence (reverse-engineered against 10019; "
          "this is where 10034 differences, if any, will surface)...")
    d.run_driver(device)
    print("\nCapture sequence completed. See fingerprint.pgm / clear-*.pgm.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
