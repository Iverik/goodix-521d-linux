#!/usr/bin/env python3
"""Finalize/commit probe: mark the already-flashed 10034 app bootable.

The --flash run wrote the 10034 image + PSK and the device ACKed the upstream
HMAC-only check_firmware, but the app never became bootable (stays in IAP after
reset/reboot). wrapless.py shows the REAL firmware-commit for this family is a
CRC32-MPEG2 check_firmware (cmd 0xf4) with a structured payload and a 0x01 flag:

    [00 00][len & 0xFFFF : <H][crc32_mpeg2 : 4 LE][01][len >> 16 : <H]

driver_52xd never sent this. The 10034 bytes are still in flash (non-volatile),
so this probe re-sends the proper commit on the existing image, then resets and
checks whether the device boots APP 10034: no reflash.

  sudo uv run capture/finalize_probe.py            # finalize only
  sudo uv run capture/finalize_probe.py --reflash  # reflash then finalize

Safe: only CHECK_FIRMWARE (+ optional re-write of the same image) and reset.
Recovery on any failure: boot Windows. Refuses unless device is in IAP.
"""

import argparse
import re
import struct
import sys
import time
from pathlib import Path

import crccheck.crc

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


def send_finalize(device, firmware: bytes):
    """wrapless-style CRC32-MPEG2 firmware-commit via COMMAND_CHECK_FIRMWARE."""
    flen = len(firmware)
    crc = crccheck.crc.Crc32Mpeg2.calc(firmware)
    payload = (b"\x00\x00"
               + struct.pack("<H", flen & 0xFFFF)
               + crc.to_bytes(4, "little")
               + b"\x01"
               + struct.pack("<H", (flen >> 16) & 0xFFFF))
    print(f"  finalize payload: {payload.hex(' ')}  (len={flen}, crc32mpeg2={hex(crc)})")

    device.protocol.write(
        goodix.encode_message_pack(
            goodix.encode_message_protocol(payload, goodix.COMMAND_CHECK_FIRMWARE)))

    # ack frame, then result frame
    frames = []
    for _ in range(2):
        try:
            raw = goodix.check_message_pack(device.protocol.read())
            body, cmd, _ = goodix.decode_message_protocol(raw)
            frames.append((cmd, bytes(body)))
        except Exception as exc:  # noqa: BLE001
            frames.append(("err", repr(exc).encode()))
    for cmd, body in frames:
        tag = f"0x{cmd:02x}" if isinstance(cmd, int) else cmd
        print(f"    reply cmd={tag} hex={body.hex()}")
    # the CHECK_FIRMWARE result: payload[0] == 1 means accepted
    for cmd, body in frames:
        if isinstance(cmd, int) and cmd == goodix.COMMAND_CHECK_FIRMWARE and body:
            return body[0] == 0x01
    return None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--reflash", action="store_true",
                    help="re-write PSK + image before finalize (same session)")
    args = ap.parse_args()

    firmware = FW_BIN.read_bytes()
    device = open_device()
    fw = device.firmware_version()
    print(f"firmware now: {fw!r}")
    if not re.fullmatch(d.IAP_FIRMWARE, fw):
        if fw == TARGET:
            print("Already on APP 10034: nothing to do.")
            return 0
        print(f"REFUSING: not in IAP ({fw!r}).")
        return 2

    try:
        print(f"PSK valid: {d.check_psk(device)}")
    except Exception as exc:  # noqa: BLE001
        print(f"PSK check error: {exc!r}")

    if args.reflash:
        print("\n[reflash] writing PSK ...")
        if not d.write_psk(device):
            print("  write_psk FAILED"); return 1
        print("[reflash] writing image ...")
        for i in range(0, len(firmware), 256):
            if not device.write_firmware(i, firmware[i:i + 256], 2):
                print(f"  write_firmware failed at {i}"); return 1
        print("  image written.")

    print("\n[finalize] sending CRC32-MPEG2 commit ...")
    ok = send_finalize(device, firmware)
    print(f"  finalize accepted: {ok!r}")

    print("\n[reset] reset(False, True, 50) ...")
    try:
        device.reset(False, True, 50)
    except Exception as exc:  # noqa: BLE001
        print(f"  reset raised (ok on re-enumerate): {exc!r}")
    time.sleep(1.0)

    device = open_device()
    fw2 = device.firmware_version()
    print(f"\nfirmware after finalize+reset: {fw2!r}")
    print("=" * 60)
    if fw2 == TARGET:
        print("SUCCESS: app booted! The CRC32-MPEG2 commit was the missing step.")
    elif re.fullmatch(d.IAP_FIRMWARE, fw2 or ""):
        print("Still IAP. Finalize-only insufficient; try --reflash, else USB capture.")
    else:
        print(f"Unexpected: {fw2!r}.")
    print("=" * 60)
    try:
        device.disconnect()
    except Exception:  # noqa: BLE001
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
