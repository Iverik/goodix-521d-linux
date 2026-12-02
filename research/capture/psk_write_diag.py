#!/usr/bin/env python3
"""Diagnostic: capture the MCU's full reply to a PSK-write attempt.

The provision experiment showed preset_psk_write() returning failure on current
firmware. write_psk() only exposes `reply[0] == 0x00`, discarding the rest. This
re-sends the SAME write request (which the MCU already rejected once, harmlessly
,  no state change) and dumps every reply frame so we can read the rejection
status/reason and decide whether the block is mode-related (needs IAP), a
missing setup step, or wrong parameters.

It does NOT erase or flash. It sends one PSK-write request and reads the replies.

    sudo uv run capture/psk_write_diag.py
"""

import struct
import sys
from pathlib import Path

UPSTREAM = Path(__file__).resolve().parent.parent / "_upstream" / "goodix-fp-dump"
sys.path.insert(0, str(UPSTREAM))

import goodix  # noqa: E402
import protocol  # noqa: E402
import driver_52xd as d  # noqa: E402  (for the exact PSK_WHITE_BOX + flags)

PRODUCT = 0x521D


def dump(label: str, raw: bytes) -> None:
    print(f"\n{label}: {len(raw)} bytes")
    print("  hex: " + raw.hex())


def main() -> int:
    device = goodix.Device(PRODUCT, protocol.USBProtocol)
    device.nop()
    print("firmware:", device.firmware_version())

    # Rebuild the exact payload write_psk() sends (driver_52xd.write_psk):
    #   preset_psk_write(0xbb010003, PSK_WHITE_BOX, 114, 0, "56a5bb956b7c8d9e0000")
    flags = 0xBB010003
    payload = d.PSK_WHITE_BOX
    pre_flags = bytes.fromhex("56a5bb956b7c8d9e0000")
    length, offset = 114, 0

    data = pre_flags + struct.pack("<I", flags) + struct.pack("<I", len(payload)) + payload
    total_length = len(data)
    data = (struct.pack("<I", total_length) + struct.pack("<I", length)
            + struct.pack("<I", offset) + data[offset:offset + length])
    print(f"\nsending PRESET_PSK_WRITE_R (0xe0), payload {len(data)} bytes")

    device.protocol.write(
        goodix.encode_message_pack(
            goodix.encode_message_protocol(data, goodix.COMMAND_PRESET_PSK_WRITE_R)))

    # Frame 1: expected ACK (0xb0). Frame 2: the 0xe0 result.
    for i in (1, 2):
        try:
            raw_pack = goodix.check_message_pack(device.protocol.read())
            dump(f"reply frame {i} (protocol payload)", raw_pack)
            try:
                decoded = goodix.decode_message_protocol(raw_pack)
                cmd = decoded[1]
                body = decoded[0]
                print(f"  command byte: 0x{cmd:02x}")
                print(f"  body hex    : {bytes(body).hex()}")
                if cmd == goodix.COMMAND_ACK:
                    ack = goodix.decode_ack(raw_pack)
                    print(f"  ACK decodes to: {ack}")
                elif cmd == goodix.COMMAND_PRESET_PSK_WRITE_R:
                    print(f"  >>> status byte: 0x{body[0]:02x} "
                          f"({'success' if body[0] == 0 else 'REJECTED'})")
                    if len(body) > 1:
                        print(f"  >>> extra/error bytes: {bytes(body[1:]).hex()}")
            except Exception as exc:  # noqa: BLE001
                print(f"  (decode failed: {exc})")
        except Exception as exc:  # noqa: BLE001
            print(f"reply frame {i}: read/decode error: {exc}")

    device.disconnect()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
