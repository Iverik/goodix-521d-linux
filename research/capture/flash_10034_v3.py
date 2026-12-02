#!/usr/bin/env python3
"""Corrected 10034 reflash from IAP: reframed buffer + HMAC over it.

Static RE of Wbdi.dll's flash routine (fn 0x180071f44) showed the driver does
NOT write the raw image. It reframes it into a 12-byte-header buffer B and the
CHECK_FIRMWARE (0xf4) HMAC is computed over B (keyed by the PSK-derived key):

  verlen   = image[0] + 1            # 25: 0x18 len byte + "GFUSB_GM168SEC_APP_10034"
  bodylen  = len(image) - verlen - 4 # 26020: strip version header AND 4-byte trailer
  body     = image[verlen : verlen+bodylen]
  subhdr   = u32(bodylen) + u32(CRC32MPEG2(body))
  B        = u32(CRC32MPEG2(subhdr)) + subhdr + body          # 26032 bytes

  flash:   write_firmware(B, chunks of 256, number=2)
  finalize: check_firmware(hmac=HMAC_SHA256(pmk_hmac, B))     # 0xf4, 32-byte HMAC

Upstream driver_52xd wrote the RAW image and HMAC'd the raw image -> device
ACKed (0x01) but the MCU's integrity check on the body failed silently and the
app never booted. This fixes both: write B, HMAC over B.

  sudo uv run capture/flash_10034_v3.py            # DRY RUN (build B only)
  sudo uv run capture/flash_10034_v3.py --flash    # write B + finalize + reset

Device must be in IAP. Recovery if it still fails: re-run (app region is freely
re-flashable; IAP is never touched).
"""

import argparse
import hashlib
import hmac
import re
import struct
import sys
import time
from pathlib import Path

from crccheck.crc import Crc32Mpeg2

UPSTREAM = Path(__file__).resolve().parent.parent / "_upstream" / "goodix-fp-dump"
sys.path.insert(0, str(UPSTREAM))

import goodix  # noqa: E402
import protocol  # noqa: E402
import driver_52xd as d  # noqa: E402

PRODUCT = 0x521D
TARGET = "GFUSB_GM168SEC_APP_10034"
FW_BIN = UPSTREAM / "firmware" / "52xd" / f"{TARGET}.bin"


def build_buffer(image: bytes) -> bytes:
    verlen = image[0] + 1
    bodylen = len(image) - verlen - 4
    body = image[verlen:verlen + bodylen]
    subhdr = struct.pack("<I", bodylen) + struct.pack("<I", Crc32Mpeg2.calc(body))
    return struct.pack("<I", Crc32Mpeg2.calc(subhdr)) + subhdr + body


def fw_hmac_over(buf: bytes) -> bytes:
    """driver_52xd PSK-derived key (pmk_hmac), HMAC-SHA256 over buf."""
    mod = b"".join(struct.pack("<B", i) for i in range(1, 65))
    raw_pmk = (struct.pack(">H", len(d.PSK)) + d.PSK) * 2
    pmk = hashlib.sha256(raw_pmk).digest()
    pmk_hmac = hmac.new(pmk, mod, hashlib.sha256).digest()
    return hmac.new(pmk_hmac, buf, hashlib.sha256).digest()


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


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--flash", action="store_true", help="write B + finalize + reset")
    ap.add_argument("--capture", action="store_true", help="capture an image after boot")
    args = ap.parse_args()

    image = FW_BIN.read_bytes()
    B = build_buffer(image)
    print(f"image {len(image)} B -> reframed buffer B {len(B)} B "
          f"(header {B[:12].hex(' ')})")
    assert B[:12].hex() == "f8b92ed9a46500000f7ee18d", "buffer B header mismatch!"
    print(f"HMAC(B) = {fw_hmac_over(B).hex()}")

    if not args.flash:
        print("\n[DRY RUN] would: write_psk -> write_firmware(B) -> "
              "check_firmware(HMAC over B) -> reset -> verify. No writes made.")
        return 0

    device = open_device()
    fw = device.firmware_version()
    print(f"\nfirmware now: {fw!r}")
    if fw == TARGET:
        print("Already on APP 10034."); return 0
    if not re.fullmatch(d.IAP_FIRMWARE, fw):
        print(f"REFUSING: not in IAP ({fw!r})."); return 2

    print("\n[1] write_psk ...")
    if not d.write_psk(device):
        print("  write_psk FAILED"); return 1
    print("  PSK ok.")

    print(f"[2] write_firmware(B): {len(B)} bytes in 256-byte chunks ...")
    for i in range(0, len(B), 256):
        if not device.write_firmware(i, B[i:i + 256], 2):
            print(f"  write_firmware failed at {i}"); return 1
    print("  image (B) written.")

    print("[3] check_firmware(HMAC over B) ...")
    ok = device.check_firmware(None, None, None, fw_hmac_over(B))
    print(f"  check_firmware -> {ok!r}")

    print("[4] reset + verify ...")
    try:
        device.reset(False, True, 50)
    except Exception as exc:  # noqa: BLE001
        print(f"  reset raised (ok on re-enumerate): {exc!r}")
    time.sleep(1.0)
    device = open_device()
    fw2 = device.firmware_version()
    psk_ok = None
    try:
        psk_ok = d.check_psk(device)
    except Exception:  # noqa: BLE001
        pass
    print(f"\n  firmware after flash: {fw2!r}   PSK valid: {psk_ok}")
    print("=" * 60)
    if fw2 == TARGET:
        print("SUCCESS: app booted to 10034! The reframed buffer was the fix.")
    elif re.fullmatch(d.IAP_FIRMWARE, fw2 or ""):
        print("Still IAP. Buffer/HMAC right per RE, but boot didn't latch: "
              "investigate the post-check 0xc4 step / reset params.")
    else:
        print(f"Unexpected: {fw2!r}.")
    print("=" * 60)

    if fw2 == TARGET and args.capture:
        print("\n[capture] running run_driver ...")
        import os
        os.chdir(UPSTREAM)
        d.run_driver(device)
        print("capture done: see fingerprint.pgm")
    try:
        device.disconnect()
    except Exception:  # noqa: BLE001
        pass
    return 0 if fw2 == TARGET else 1


if __name__ == "__main__":
    raise SystemExit(main())
