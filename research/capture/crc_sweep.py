#!/usr/bin/env python3
"""Sweep finalize-CRC candidates on-device in a single session.

The finalize is COMMAND_CHECK_FIRMWARE (0xf4) with payload
    [00 00][len & 0xFFFF : <H][crc32 : 4 LE][01][len >> 16 : <H]
and the device replies 0xf4 <01=accept | 00=reject>. It is a non-destructive
validator, so after ONE image write we can try many candidate CRC values in the
same session and find the one the device accepts. Wbdi.dll carries both a
forward (poly 0x04C11DB7) and reflected (poly 0xEDB88320) CRC32 table, so we
sweep every init/xorout/reflect combination of those two polynomials (plus a few
named variants) over the flashed image.

On the first accepted CRC we stop, reset, and check whether the device boots
APP 10034.

  sudo uv run capture/crc_sweep.py

Safe: write the same 10034 image + CHECK_FIRMWARE probes + one reset. Never
touches IAP. Device is recoverable to APP only by a correct flash (no Windows
here), so getting this right IS the recovery.
"""

import re
import struct
import sys
import time
from pathlib import Path

import crccheck.crc
from crccheck.crc import Crc

UPSTREAM = Path(__file__).resolve().parent.parent / "_upstream" / "goodix-fp-dump"
sys.path.insert(0, str(UPSTREAM))

import goodix  # noqa: E402
import protocol  # noqa: E402
import driver_52xd as d  # noqa: E402

PRODUCT = 0x521D
TARGET = "GFUSB_GM168SEC_APP_10034"
FW_BIN = UPSTREAM / "firmware" / "52xd" / f"{TARGET}.bin"


def open_device(retries=12, delay=0.5):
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


def candidates(image: bytes):
    """(name, crc_value) pairs over the image for both DLL polynomials."""
    out = []
    for polyname, poly in (("fwd_04C11DB7", 0x04C11DB7), ("ref_EDB88320", 0xEDB88320)):
        reflect = (poly == 0xEDB88320)
        for init in (0xFFFFFFFF, 0x00000000):
            for xorout in (0x00000000, 0xFFFFFFFF):
                try:
                    c = Crc(width=32, poly=poly, initvalue=init,
                            reflect_input=reflect, reflect_output=reflect,
                            xor_output=xorout)
                    v = c.calc(image)
                    out.append((f"{polyname} init={init:#x} xor={xorout:#x}", v))
                except Exception:  # noqa: BLE001
                    pass
    # also a few named variants from crccheck, de-duped by value
    for nm in ("Crc32", "Crc32Mpeg2", "Crc32Bzip2", "Crc32Jamcrc", "Crc32Posix",
               "Crc32Xfer", "Crc32Autosar"):
        cls = getattr(crccheck.crc, nm, None)
        if cls:
            out.append((nm, cls.calc(image)))
    # de-dup keeping first name per value
    seen, uniq = set(), []
    for nm, v in out:
        if v not in seen:
            seen.add(v); uniq.append((nm, v))
    return uniq


def try_crc(device, flen, crc):
    # goodix.py 52xd CHECK_FIRMWARE format: [offset:4][length:4][checksum:4]
    payload = struct.pack("<I", 0) + struct.pack("<I", flen) + struct.pack("<I", crc)
    device.protocol.write(
        goodix.encode_message_pack(
            goodix.encode_message_protocol(payload, goodix.COMMAND_CHECK_FIRMWARE)))
    result = None
    for _ in range(2):
        try:
            raw = goodix.check_message_pack(device.protocol.read())
            body, cmd, _ = goodix.decode_message_protocol(raw)
            if cmd == goodix.COMMAND_CHECK_FIRMWARE and body:
                result = body[0]
        except Exception as exc:  # noqa: BLE001
            return ("err", repr(exc))
    return result


def write_image(device, image):
    if not d.write_psk(device):
        raise SystemError("write_psk failed")
    for i in range(0, len(image), 256):
        if not device.write_firmware(i, image[i:i + 256], 2):
            raise SystemError(f"write_firmware failed at {i}")


def main() -> int:
    image = FW_BIN.read_bytes()
    flen = len(image)
    cands = candidates(image)
    print(f"image {flen} bytes; {len(cands)} distinct CRC candidates")

    device = open_device()
    fw = device.firmware_version()
    print(f"firmware now: {fw!r}")
    if not re.fullmatch(d.IAP_FIRMWARE, fw):
        print(f"REFUSING: not in IAP ({fw!r}).")
        return 2

    print("\nwriting PSK + image (one session) ...")
    write_image(device, image)
    print("  done.\n")

    accepted = None
    for name, crc in cands:
        res = try_crc(device, flen, crc)
        tag = (f"0x{res:02x}" if isinstance(res, int) else res)
        print(f"  CRC {crc:#010x}  [{name}] -> {tag}")
        if res == 0x01:
            accepted = (name, crc)
            break
        if isinstance(res, tuple) and res[0] == "err":
            # device dropped the link; re-open + re-write to keep sweeping
            print("    link dropped, re-opening + re-writing ...")
            try:
                device = open_device(); write_image(device, image)
            except Exception as exc:  # noqa: BLE001
                print(f"    re-init failed: {exc!r}"); break

    print("\n" + "=" * 60)
    if not accepted:
        print("No candidate accepted. CRC range/encoding differs; need disasm or")
        print("range variants (padded flash region, header-excluded, etc.).")
        print("=" * 60)
        return 1

    name, crc = accepted
    print(f"ACCEPTED: {crc:#010x}  [{name}]  -> resetting to boot the app")
    print("=" * 60)
    try:
        device.reset(False, True, 50)
    except Exception as exc:  # noqa: BLE001
        print(f"reset raised (ok on re-enumerate): {exc!r}")
    time.sleep(1.0)
    device = open_device()
    fw2 = device.firmware_version()
    print(f"\nfirmware after finalize+reset: {fw2!r}")
    if fw2 == TARGET:
        print("SUCCESS: app booted! Finalize CRC =", name)
    else:
        print("CRC accepted but still", fw2, "- boot needs more; note the CRC algo.")
    try:
        device.disconnect()
    except Exception:  # noqa: BLE001
        pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
