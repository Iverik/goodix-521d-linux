"""Pair the 27c6:521d with a private TLS key (replaces the public zero key).

    uv run capture/provision_psk.py              dry run: read-only status + plan
    uv run capture/provision_psk.py --commit     do it (DESTRUCTIVE, see below)
    uv run capture/provision_psk.py --commit --zero
                                                 restore the public zero key

The MCU accepts a new key only in IAP mode, and entering IAP (0xA4, the same
command as "erase app") destroys the app, so --commit always ends with a
reflash of the byte-exact APP 10034 image (same version: no downgrade):

  1. key: reuse secrets/psk.bin (or $G521D_PSK), else generate 32 random
     bytes and save them (0600) BEFORE touching the device
  2. APP 10034 -> mcu_erase_app(50) -> IAP        (skipped if already in IAP)
  3. preset_psk_write(white-box blob) -> verify MCU hash == sha256(key)
  4. write reframed 10034 + check_firmware(HMAC keyed from the NEW key)
  5. reset -> verify APP 10034 + hash == sha256(key)

Interrupted at any point, the device is either untouched or in IAP; rerun
the same command to resume from IAP. --zero recovers the June state.
Never writes the IAP/bootloader region.
"""

import argparse
import hashlib
import hmac
import os
import re
import struct
import sys
import time
from pathlib import Path

import usb.util

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import flash_10034_v3 as fl  # noqa: E402  (sets up the upstream import path)
import whitebox_psk as wb  # noqa: E402
import driver_52xd as d  # noqa: E402

TARGET = fl.TARGET
FW_SHA256 = "0bec6b5292e0a64029cb0f624ae3bfc2a6e6e4ec642e50fd3bd4b60cf574312e"


def release(device):
    """Drop our USB handle so the device can be reopened in-process
    (otherwise: 'Resource busy' after erase/reset)."""
    try:
        usb.util.dispose_resources(device.protocol.device)
    except Exception:  # noqa: BLE001
        pass


def open_device():
    """Open, then drain stale replies left by an earlier session."""
    dev = fl.open_device()
    dev.empty_buffer()
    dev.nop()
    return dev


def query(device, fn, tries=5):
    """Read-only query with drain-and-retry on protocol desync (the sensor
    may still be streaming finger-detect events from an earlier session).
    Never used for erase/write commands, which are sent exactly once."""
    last = None
    for _ in range(tries):
        try:
            return fn()
        except Exception as exc:  # noqa: BLE001
            last = exc
            device.empty_buffer()
            device.nop()
            time.sleep(0.3)
    raise SystemError(f"device not responding cleanly: {last!r}")


def fw_hmac(psk: bytes, buf: bytes) -> bytes:
    """CHECK_FIRMWARE HMAC, keyed from the PSK the MCU currently holds.

    pmk = SHA-256 of the RFC 4279 TLS-PSK premaster secret
    (u16 N || N zero bytes || u16 N || psk). Upstream writes this as
    (u16 N || psk) * 2, which is the same thing only for the zero key."""
    mod = bytes(range(1, 65))
    n = struct.pack(">H", len(psk))
    pmk = hashlib.sha256(n + bytes(len(psk)) + n + psk).digest()
    return hmac.new(hmac.new(pmk, mod, hashlib.sha256).digest(), buf, hashlib.sha256).digest()


def get_key(zero: bool, create: bool) -> tuple[bytes, str]:
    if zero:
        return wb.ZERO_PSK, "public zero key"
    p = wb.key_file()
    if p.exists():
        return wb.load_psk(), f"existing {p}"
    if not create:
        return b"", f"new random key -> {p}"
    p.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    psk = os.urandom(wb.PSK_LEN)
    fd = os.open(p, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, "wb") as f:
        f.write(psk)
        f.flush()
        os.fsync(f.fileno())
    return psk, f"generated {p}"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--commit", action="store_true", help="enter IAP, write key, reflash (destructive)")
    ap.add_argument("--zero", action="store_true", help="provision the public zero key instead")
    args = ap.parse_args()

    image = fl.FW_BIN.read_bytes()
    if hashlib.sha256(image).hexdigest() != FW_SHA256:
        print(f"REFUSING: {fl.FW_BIN} is not the byte-exact 10034 image"); return 2
    B = fl.build_buffer(image)
    assert B[:12].hex() == "f8b92ed9a46500000f7ee18d"

    device = open_device()
    fw = query(device, device.firmware_version)
    in_iap = bool(re.fullmatch(d.IAP_FIRMWARE, fw))
    if fw != TARGET and not in_iap:
        print(f"REFUSING: unexpected firmware {fw!r}"); return 2
    current = query(device, lambda: wb.read_device_hash(device))
    print(f"\nfirmware: {fw}   sensor key hash: {current.hex()[:16]}… "
          f"({'public zero key' if current == wb.psk_hash(wb.ZERO_PSK) else 'non-zero key'})")

    psk, how = get_key(args.zero, create=args.commit)
    print(f"key: {how}")
    if not args.commit:
        print("\n[DRY RUN] --commit would: "
              + ("" if in_iap else "mcu_erase_app(50) -> IAP -> ")
              + "write white-box key -> verify hash -> reflash 10034 signed "
                "with the new key -> reset -> verify. No writes made.")
        return 0
    if fw == TARGET and current == wb.psk_hash(psk):
        print("Sensor already holds this key; nothing to do."); return 0

    if not in_iap:
        print("\n[2] mcu_erase_app(50): APP -> IAP ...")
        device.mcu_erase_app(50, True)
        release(device)
        time.sleep(0.5)
        device = open_device()
        fw = query(device, device.firmware_version)
        if not re.fullmatch(d.IAP_FIRMWARE, fw):
            print(f"  expected IAP, got {fw!r}; stopping"); return 1
        print(f"  now in {fw}")

    print("[3] write key ...")
    if not wb.write_psk(device, psk):
        print("  preset_psk_write rejected; device stays in IAP (rerun, or --zero)"); return 1
    if not query(device, lambda: wb.check_psk(device, psk)):
        print("  hash mismatch after write; device stays in IAP (rerun, or --zero)"); return 1
    print("  MCU reports sha256(key): ok")

    print(f"[4] write 10034 ({len(B)} B) + check_firmware ...")
    for i in range(0, len(B), 256):
        if not device.write_firmware(i, B[i:i + 256], 2):
            print(f"  write_firmware failed at {i}; still IAP, rerun"); return 1
    ok = device.check_firmware(None, None, None, fw_hmac(psk, B))
    print(f"  check_firmware -> {ok!r}")

    print("[5] reset + verify ...")
    try:
        device.reset(False, True, 50)
    except Exception as exc:  # noqa: BLE001  (re-enumeration)
        print(f"  reset raised (expected on re-enumerate): {exc!r}")
    release(device)
    time.sleep(1.0)
    device = open_device()
    fw2 = query(device, device.firmware_version)
    good = fw2 == TARGET and query(device, lambda: wb.check_psk(device, psk))
    print("\n" + "=" * 60)
    print(f"firmware {fw2!r}, key verified: {good}")
    print("SUCCESS" if good else "NOT COMPLETE: rerun to resume, or --zero to recover")
    print("=" * 60)
    return 0 if good else 1


if __name__ == "__main__":
    raise SystemExit(main())
