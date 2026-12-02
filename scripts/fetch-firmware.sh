#!/usr/bin/env bash
# Download ASUS's official fingerprint driver for the GA401QM and extract the
# sensor's app firmware (GFUSB_GM168SEC_APP_10034) from it. The firmware is
# proprietary, so it is not shipped in this repository.
#
#   driver/fetch-firmware.sh [OUT]     (default: firmware/GFUSB_GM168SEC_APP_10034.bin)
#
# Needs curl and 7z (Ubuntu: apt install curl 7zip). Every stage is checked
# against a SHA-256 pin: the installer, the driver DLL and the extracted image.
# 10034 is the newest app firmware ASUS ships for this sensor and the version
# these sensors come with, so pairing never downgrades.
set -euo pipefail

url=https://dlcdnets.asus.com/pub/ASUS/GamingNB/Image/Driver/BiometricAuthentication/28602/FingerprintWBFUSB_ROG_Goodix_Z_V3.0.21.290_28602_2.exe
exe_sha=bd62ba4b631bb5060fa1fefbe000242646ed7378ff3beddde26f056a37c6e5fb
dll_sha=a6357a78c14fe1b82e4bad495fdf39d9fbe4af93193a14ee23a250e3f544553d
fw_sha=0bec6b5292e0a64029cb0f624ae3bfc2a6e6e4ec642e50fd3bd4b60cf574312e
payload_off=$((0x415cc8))   # 7z archive appended to the Inno Setup installer
fw_off=$((0xe7d70))         # {ptr,len} descriptor in Wbdi.dll .data points here
fw_len=26049

here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$(dirname "$here")/firmware/GFUSB_GM168SEC_APP_10034.bin}

die() { echo "error: $*" >&2; exit 1; }
check() { echo "$2  $1" | sha256sum --check --quiet - || die "$1: checksum mismatch"; }
for t in curl 7z sha256sum; do command -v "$t" >/dev/null || die "$t not found"; done

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "downloading ASUS Fingerprint Driver V3.0.21.290 (5 MB)..."
curl -fL --proto '=https' --tlsv1.2 -o "$tmp/setup.exe" "$url"
check "$tmp/setup.exe" "$exe_sha"

tail -c +$((payload_off + 1)) "$tmp/setup.exe" > "$tmp/pkg.7z"
7z e -y -o"$tmp" "$tmp/pkg.7z" Wbdi.dll >/dev/null
check "$tmp/Wbdi.dll" "$dll_sha"

dd if="$tmp/Wbdi.dll" of="$tmp/fw.bin" bs=1 skip="$fw_off" count="$fw_len" status=none
check "$tmp/fw.bin" "$fw_sha"

mkdir -p "$(dirname "$out")"
install -m 0644 "$tmp/fw.bin" "$out"
echo "firmware: $out (sha256 verified)"
