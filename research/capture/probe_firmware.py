#!/usr/bin/env python3
"""Read-only probe of the Goodix 27c6:521d sensor.

Reports the device's CURRENT firmware version and PSK provisioning state by
reusing the upstream protocol implementation. This is the first diagnostic for
the "no rollback" goal: it tells us what firmware we are actually starting from
and whether the sensor answers the Goodix protocol on that firmware.

SAFETY: this script is strictly read-only. It calls only nop(),
firmware_version() and preset_psk_read(). It NEVER calls erase_firmware,
write_firmware, update_firmware, write_psk, or reset-to-IAP. It does not modify
the device or the system; the USB interface is released on exit.

Requires raw USB access, so run it with sudo (or via a udev rule):

    sudo uv run capture/probe_firmware.py
"""

import hashlib
import sys
from pathlib import Path

# Reuse the upstream reverse-engineered protocol (kept under _upstream/).
UPSTREAM = Path(__file__).resolve().parent.parent / "_upstream" / "goodix-fp-dump"
if not (UPSTREAM / "goodix.py").exists():
    sys.exit(f"upstream goodix-fp-dump not found at {UPSTREAM}")
sys.path.insert(0, str(UPSTREAM))

import goodix  # noqa: E402
import protocol  # noqa: E402

PRODUCT = 0x521D

# Hash the upstream code compares against to decide whether the device carries
# the known ("white box") PSK. A stock device is expected NOT to match this.
KNOWN_PMK_HASH = bytes.fromhex(
    "66687aadf862bd776c8fc18b8e9f8e20089714856ee233b3902a591d0d5f2925"
)


def main() -> int:
    print(f"== Probing Goodix 27c6:{PRODUCT:04x} (read-only) ==\n")

    try:
        device = goodix.Device(PRODUCT, protocol.USBProtocol)
    except Exception as exc:  # noqa: BLE001 - report any open failure plainly
        print(f"Failed to open device: {exc}")
        print(
            "\nHints: run with sudo; ensure no other process holds the device; "
            "the 521d should be on USB bus 003 per lsusb."
        )
        return 1

    try:
        device.nop()

        firmware = device.firmware_version()
        print(f"\nCurrent firmware version : {firmware!r}")

        # Read (do not write) the PSK hash currently stored on the device.
        psk_known = None
        try:
            reply = device.preset_psk_read(0xBB020001, len(KNOWN_PMK_HASH), 0)
            ok, flags, data = reply[0], reply[1], reply[2]
            if ok and flags == 0xBB020001:
                psk_known = data == KNOWN_PMK_HASH
                print(f"PSK readback (hex)       : {bytes(data).hex()}")
        except Exception as exc:  # noqa: BLE001
            print(f"PSK readback failed      : {exc}")

        print(
            "PSK matches known key    : "
            + ("unknown" if psk_known is None else str(psk_known))
        )

        print("\n-- interpretation --")
        print(f"  TARGET_FIRMWARE upstream pins to: 'GFUSB_GM168SEC_APP_10019'")
        if firmware.startswith("GFUSB_GM168SEC_APP_"):
            print("  -> same protocol family; capture path is viable.")
        else:
            print("  -> unexpected family; note this for protocol analysis.")
        if psk_known is False:
            print(
                "  -> device holds a NON-known (factory) PSK, as expected. "
                "Establishing the TLS-PSK image channel without re-provisioning "
                "is THE open problem."
            )
    finally:
        try:
            device.disconnect()
        except Exception:  # noqa: BLE001
            pass

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
