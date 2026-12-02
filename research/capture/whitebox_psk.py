"""Goodix "white-box" PSK wrapping for the 27c6:521d, and key-file handling.

The MCU does not accept a raw TLS pre-shared key: preset_psk_write (flags
0xbb010003) takes a blob that only its firmware can unwrap. Recovered from the
ASUS V3.0.21.290 Wbdi.dll (SecWhiteEncrypt @ 0x180001830, SecCipher.c) by
emulating it under Unicorn and hooking mbedTLS; cross-checked against the
emulated DLL on random keys and against upstream's zero-key blob:

    blob = IV || C || HMAC-SHA256(K || K2, C)        (96 bytes for a 32-byte key)
    C    = AES-128-CBC(K, IV, psk || PKCS#7 padding)

K, K2 and IV are fixed constants of the Windows driver. The MCU reports
SHA-256 of the key it holds (flags 0xbb020001); for the all-zero key that is
66687aad..., upstream's PMK_HASH.
"""

import hashlib
import hmac
import os
from pathlib import Path

from Crypto.Cipher import AES

PSK_LEN = 32
WB_KEY = bytes.fromhex("b7e7f234c4e98b9eef95bfe665bacad2")
WB_MAC_KEY = WB_KEY + bytes.fromhex("b80a0a33ed2dde8a98be21f02942ad7f")
WB_IV = bytes.fromhex("ec35ae3abb45ed3f12c4751f1e5c2cc0")

WRITE_FLAGS = 0xBB010003
READ_FLAGS = 0xBB020001
WRITE_PRE_FLAGS = bytes.fromhex("56a5bb956b7c8d9e0000")

ZERO_PSK = bytes(PSK_LEN)
REPO = Path(__file__).resolve().parent.parent
# User-readable copy for the R&D tools (git-ignored). fprintd reads the
# root-only copy that driver/install-fprintd.sh installs.
DEFAULT_KEY_FILE = REPO / "secrets" / "psk.bin"


def wrap_psk(psk: bytes) -> bytes:
    """White-box blob for preset_psk_write."""
    if len(psk) != PSK_LEN:
        raise ValueError("PSK must be 32 bytes")
    pad = 16 - len(psk) % 16
    c = AES.new(WB_KEY, AES.MODE_CBC, WB_IV).encrypt(psk + bytes([pad]) * pad)
    return WB_IV + c + hmac.new(WB_MAC_KEY, c, hashlib.sha256).digest()


def psk_hash(psk: bytes) -> bytes:
    """What the MCU reports for a provisioned key."""
    return hashlib.sha256(psk).digest()


def key_file() -> Path:
    env = os.environ.get("G521D_PSK")
    return Path(env) if env else DEFAULT_KEY_FILE


def load_psk() -> bytes:
    """Key for TLS: $G521D_PSK or secrets/psk.bin, else the public zero key."""
    p = key_file()
    if not p.exists():
        if "G521D_PSK" in os.environ:
            raise FileNotFoundError(p)
        return ZERO_PSK
    psk = p.read_bytes()
    if len(psk) != PSK_LEN:
        raise ValueError(f"{p}: expected {PSK_LEN} bytes")
    return psk


def read_device_hash(device) -> bytes:
    reply = device.preset_psk_read(READ_FLAGS, PSK_LEN, 0)
    if not reply[0] or reply[1] != READ_FLAGS:
        raise ValueError("PSK hash read failed")
    return reply[2]


def check_psk(device, psk: bytes) -> bool:
    return read_device_hash(device) == psk_hash(psk)


def write_psk(device, psk: bytes) -> bool:
    """Write the wrapped key (MCU accepts this only in IAP mode)."""
    blob = wrap_psk(psk)
    framed = len(WRITE_PRE_FLAGS) + 8 + len(blob)  # 114, as upstream
    return device.preset_psk_write(WRITE_FLAGS, blob, framed, 0, WRITE_PRE_FLAGS)


# Upstream's replayed zero-key blob: the reimplementation must reproduce it.
_UPSTREAM_ZERO_BLOB = bytes.fromhex(
    "ec35ae3abb45ed3f12c4751f1e5c2cc05b3c5452e9104d9f2a3118644f37a04b"
    "6fd66b1d97cf80f1345f76c84f03ff30bb51bf308f2a9875c41e6592cd2a2f9e"
    "60809b17b5316037b69bb2fa5d4c8ac31edb3394046ec06bbdacc57da6a756c5")
assert wrap_psk(ZERO_PSK) == _UPSTREAM_ZERO_BLOB, "white-box reimplementation broken"
assert psk_hash(ZERO_PSK).hex().startswith("66687aad")
