#!/usr/bin/env python3
"""Read-only probe: can we read app firmware off the device in APP mode?

If `read_firmware` (command 0xf2) works without entering IAP, we can dump the
device's current 10034 app firmware as a perfect same-version recovery/reflash
blob: no downloads, no rollback. If the MCU gates flash reads to IAP (like the
PSK write), this returns a rejection and we learn that, harmlessly.

This sends only `read_firmware` reads. It never erases, writes, or flashes.

    sudo uv run capture/read_firmware_probe.py
"""

import struct
import sys
from pathlib import Path

UPSTREAM = Path(__file__).resolve().parent.parent / "_upstream" / "goodix-fp-dump"
sys.path.insert(0, str(UPSTREAM))

import goodix  # noqa: E402
import protocol  # noqa: E402

PRODUCT = 0x521D


def try_read(device, offset, length):
    """Send read_firmware and dump raw reply frames (ack + result)."""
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


def main() -> int:
    device = goodix.Device(PRODUCT, protocol.USBProtocol)
    device.nop()
    print("firmware:", device.firmware_version())

    print("\n-- read_firmware(offset=0, length=0x40) --")
    for cmd, body in try_read(device, 0, 0x40):
        tag = (f"0x{cmd:02x}" if isinstance(cmd, int) else cmd)
        print(f"  frame cmd={tag} len={len(body)} hex={body.hex()}")
        if isinstance(cmd, int) and cmd == goodix.COMMAND_READ_FIRMWARE:
            ascii_ = "".join(chr(b) if 32 <= b < 127 else "." for b in body)
            print(f"        ascii: {ascii_}")

    # If offset 0 looked like the firmware header, also peek where the app
    # version string usually lives. Kept tiny + read-only.
    print("\n-- read_firmware(offset=0x200, length=0x40) --")
    for cmd, body in try_read(device, 0x200, 0x40):
        tag = (f"0x{cmd:02x}" if isinstance(cmd, int) else cmd)
        print(f"  frame cmd={tag} len={len(body)} hex={body.hex()}")
        if isinstance(cmd, int) and cmd == goodix.COMMAND_READ_FIRMWARE:
            ascii_ = "".join(chr(b) if 32 <= b < 127 else "." for b in body)
            print(f"        ascii: {ascii_}")

    try:
        device.disconnect()
    except Exception:  # noqa: BLE001
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
