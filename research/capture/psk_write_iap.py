#!/usr/bin/env python3
"""Write the PSK while the device is in IAP: confirms the IAP-gating theory.

Background: in APP mode, `preset_psk_write` is rejected by the MCU with status
`0x01` (verified in psk_write_diag.py). Windows' `ProcessPsk` switches to IAP
before writing the PSK. The bounded IAP test left the device in IAP
(`MILAN_GM168SEC_IAP_10007`). This script writes the known white-box PSK there
and re-reads the hash to see whether IAP accepts it.

This performs ONE device write (a TLS channel key, not firmware). It is part of
the user-approved "full flow". A Windows boot reflashes/overwrites it anyway.
Refuses to run unless the device is actually in IAP.

    sudo uv run capture/psk_write_iap.py
"""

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


def open_device(retries: int = 8, delay: float = 0.5):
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
    device = open_device()
    fw = device.firmware_version()
    print(f"firmware: {fw!r}")

    if not re.fullmatch(d.IAP_FIRMWARE, fw):
        print(f"\nREFUSING: device is not in IAP ({fw!r}). This test only makes "
              "sense in IAP. Re-enter IAP first if you intend to write the PSK.")
        return 2

    try:
        before = d.check_psk(device)
    except Exception as exc:  # noqa: BLE001
        before = f"<error: {exc!r}>"
    print(f"PSK matches known zero-key hash BEFORE: {before}")

    print("\nWriting white-box PSK in IAP (preset_psk_write, flags 0xbb010003)...")
    ok = device.preset_psk_write(0xbb010003, d.PSK_WHITE_BOX, 114, 0,
                                 bytes.fromhex("56a5bb956b7c8d9e0000"))
    print(f"  preset_psk_write returned: {ok!r}")

    try:
        after = d.check_psk(device)
    except Exception as exc:  # noqa: BLE001
        after = f"<error: {exc!r}>"
    print(f"PSK matches known zero-key hash AFTER:  {after}")

    print("\n" + "=" * 60)
    if ok and after is True:
        print("RESULT: PSK write SUCCEEDED in IAP and the hash now matches.")
        print("  -> Confirms the IAP-gating theory: PSK write works in IAP,")
        print("     was rejected (0x01) in APP. The channel key is now set.")
        print("  (A working app still requires a flash, which we cannot do")
        print("   without a valid firmware blob. Boot Windows to restore.)")
    else:
        print("RESULT: PSK write did NOT take (returned/verify above).")
    print("=" * 60)

    try:
        device.disconnect()
    except Exception:  # noqa: BLE001
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
