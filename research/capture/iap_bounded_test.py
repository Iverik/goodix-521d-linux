#!/usr/bin/env python3
"""Bounded IAP test for the Goodix 27c6:521d: THE COMMIT POINT.

Answers the one open question that only the device can answer: does
`0xA4 / 00 32` (`mcu_erase_app(50)` == Windows `setiap`) PHYSICALLY ERASE the
app (-> reflash mandatory) or merely RESET into IAP with the app intact
(-> a plain reset recovers it)?

SAFETY / IRREVERSIBILITY
------------------------
Sending `0xA4` is the point of no easy return. Evidence leans destructive.
There is currently NO validated recovery blob staged on disk, so if this is
destructive the device may be left in a non-working state until a valid
`10019`/`10034` image is reconstructed. The user explicitly accepted this risk.

Because of that, this script is HARD-GATED:

    sudo uv run capture/iap_bounded_test.py
        -> DRY RUN. Reads firmware + PSK state, prints the exact sequence it
           WOULD send, then exits. Sends nothing destructive.

    sudo uv run capture/iap_bounded_test.py --commit-iap
        -> Sends 0xA4/00 32, probes flash in IAP, soft-resets, re-reads the
           firmware version, and prints a verdict. IRREVERSIBLE.

The dry run additionally requires the device to be in normal APP mode; it
refuses to arm if the device is already in IAP or on an unexpected build.
"""

import argparse
import struct
import sys
import time
from pathlib import Path

UPSTREAM = Path(__file__).resolve().parent.parent / "_upstream" / "goodix-fp-dump"
sys.path.insert(0, str(UPSTREAM))

import goodix  # noqa: E402
import protocol  # noqa: E402
import driver_52xd as d  # noqa: E402  (constants: TARGET/IAP/VALID_FIRMWARE)

PRODUCT = 0x521D
APP_10034 = "GFUSB_GM168SEC_APP_10034"


def open_device(retries: int = 8, delay: float = 0.5):
    """(Re)open the USB device, tolerating re-enumeration after IAP/reset."""
    last = None
    for attempt in range(retries):
        try:
            dev = goodix.Device(PRODUCT, protocol.USBProtocol)
            dev.nop()
            return dev
        except Exception as exc:  # noqa: BLE001
            last = exc
            time.sleep(delay)
    raise SystemError(f"could not (re)open device after {retries} tries: {last!r}")


def raw_read_firmware(device, offset, length):
    """read_firmware without the strict length assertion; dump raw frames."""
    device.protocol.write(
        goodix.encode_message_pack(
            goodix.encode_message_protocol(
                struct.pack("<I", offset) + struct.pack("<I", length),
                goodix.COMMAND_READ_FIRMWARE)))
    frames = []
    for _ in range(2):
        try:
            raw = goodix.check_message_pack(device.protocol.read())
            payload, cmd, _ = goodix.decode_message_protocol(raw)
            frames.append((cmd, bytes(payload)))
        except Exception as exc:  # noqa: BLE001
            frames.append(("err", repr(exc).encode()))
    return frames


def show_frames(label, frames):
    print(f"  {label}:")
    got_data = None
    for cmd, body in frames:
        tag = f"0x{cmd:02x}" if isinstance(cmd, int) else cmd
        asc = "".join(chr(b) if 32 <= b < 127 else "." for b in body)
        print(f"    cmd={tag} len={len(body)} hex={body.hex()}")
        print(f"        ascii: {asc}")
        if isinstance(cmd, int) and cmd == goodix.COMMAND_READ_FIRMWARE:
            got_data = body
    return got_data


def classify(blob: bytes | None) -> str:
    if not blob:
        return "no-data (timeout/reject)"
    if all(b == 0xFF for b in blob):
        return "ERASED (all 0xFF)"
    if all(b == 0x00 for b in blob):
        return "ERASED (all 0x00)"
    return "non-empty (looks like real flash content)"


def report_state(device, when: str) -> str:
    fw = device.firmware_version()
    print(f"\n[{when}] firmware = {fw!r}")
    return fw


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--commit-iap", action="store_true",
                    help="ACTUALLY send 0xA4/00 32 (irreversible). Omit for dry run.")
    args = ap.parse_args()

    device = open_device()
    fw = report_state(device, "start")
    try:
        psk = d.check_psk(device)
    except Exception as exc:  # noqa: BLE001
        psk = f"<error: {exc!r}>"
    print(f"[start] PSK known = {psk}")

    in_app = bool(__import__("re").fullmatch(d.VALID_FIRMWARE, fw))

    if not args.commit_iap:
        print("\n[DRY RUN] With --commit-iap this script would, in order:")
        print("  1. mcu_erase_app(50, reply=True)   -> 0xA4 payload 00 32  [COMMIT]")
        print("  2. firmware_version()              -> expect IAP build if alive")
        print("  3. read_firmware(0, 0x40) + (0x200, 0x40) in IAP")
        print("  4. reset(False, True, 50)          -> soft MCU reset")
        print("  5. re-open + firmware_version()    -> final verdict")
        print(f"\n  Device is in APP mode: {in_app}")
        if not in_app:
            print("  NOTE: device is NOT on a known APP build; arming would refuse.")
        print("\nNo destructive command was sent.")
        return 0

    # --- armed path ---
    if not in_app:
        print("\nREFUSING to commit: device is not on a known APP build "
              f"({fw!r}). Power-cycle to APP first.")
        return 2

    print("\n" + "=" * 60)
    print("COMMIT: sending 0xA4 / 00 32  (mcu_erase_app(50)).")
    print("=" * 60)
    reply = device.mcu_erase_app(50, True)
    print(f"  mcu_erase_app reply byte = {reply!r}")

    # Step 2: version in IAP (may need re-open if it re-enumerated).
    time.sleep(0.5)
    try:
        fw_iap = report_state(device, "post-0xA4 (same handle)")
    except Exception:  # noqa: BLE001
        device = open_device()
        fw_iap = report_state(device, "post-0xA4 (re-opened)")

    # Step 3: can we read flash now (IAP-gated read should work in IAP)?
    print("\n[post-0xA4] probing flash via read_firmware:")
    blob0 = show_frames("read_firmware(0, 0x40)", raw_read_firmware(device, 0, 0x40))
    blob2 = show_frames("read_firmware(0x200, 0x40)",
                        raw_read_firmware(device, 0x200, 0x40))
    print(f"\n  offset 0x000 verdict: {classify(blob0)}")
    print(f"  offset 0x200 verdict: {classify(blob2)}")

    # Step 4 + 5: soft reset and re-read.
    print("\n[reset] reset(False, True, 50): soft MCU reset back toward APP")
    try:
        device.reset(False, True, 50)
    except Exception as exc:  # noqa: BLE001
        print(f"  reset raised (expected on re-enumerate): {exc!r}")
    time.sleep(1.0)
    device = open_device()
    fw_final = report_state(device, "final")

    # --- verdict ---
    print("\n" + "=" * 60)
    print("VERDICT")
    print("=" * 60)
    read_worked = bool(blob0) and "ERASED" not in classify(blob0)
    if fw_final == APP_10034:
        print("  Final firmware is APP 10034 -> the app SURVIVED.")
        if read_worked:
            print("  read_firmware returned real data in IAP -> 0xA4 is "
                  "NON-DESTRUCTIVE and we can now dump 10034 read-only. CLEAN PATH.")
        else:
            print("  App survived but flash-read was empty/rejected; entering IAP "
                  "did not erase. Re-examine read offsets.")
    elif __import__("re").fullmatch(d.IAP_FIRMWARE, fw_final or ""):
        print(f"  Final firmware is IAP ({fw_final!r}) -> stuck in IAP.")
        print("  Reflash REQUIRED to restore an app. No validated blob is staged.")
    else:
        print(f"  Final firmware = {fw_final!r} (unexpected). Inspect carefully.")
        if "ERASED" in classify(blob0):
            print("  Flash read came back erased -> 0xA4 was DESTRUCTIVE.")

    try:
        device.disconnect()
    except Exception:  # noqa: BLE001
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
