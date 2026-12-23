<div align="center">

# goodix-521d-linux

**Fingerprint login on Linux for the Goodix `27c6:521d` sensor.**
A libfprint driver that works with stock fprintd, on the sensor's current firmware, with its own private encryption key.

[![CI](https://github.com/Iverik/goodix-521d-linux/actions/workflows/ci.yml/badge.svg)](https://github.com/Iverik/goodix-521d-linux/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/Iverik/goodix-521d-linux?include_prereleases&sort=semver)](https://github.com/Iverik/goodix-521d-linux/releases/latest)
[![License: LGPL-2.1+](https://img.shields.io/badge/license-LGPL--2.1--or--later-blue)](LICENSE)
[![Ubuntu 26.04](https://img.shields.io/badge/Ubuntu-26.04-E95420?logo=ubuntu&logoColor=white)](#requirements)
[![libfprint TOD](https://img.shields.io/badge/libfprint-TOD%20module-4c1)](https://gitlab.freedesktop.org/3v1n0/libfprint/-/tree/tod)
[![Firmware](https://img.shields.io/badge/firmware-APP%2010034%2C%20no%20downgrade-success)](#firmware)
[![Status](https://img.shields.io/badge/status-beta-orange)](#status)

<img src="docs/img/enroll-verify.svg" alt="fprintd-enroll and fprintd-verify with the goodix521d driver" width="640">

</div>

## Status

Beta. On the one machine it has been built for (ASUS ROG Zephyrus G14, GA401QM, Ubuntu 26.04) it enrols, verifies and unlocks `sudo`, polkit, the SDDM login and the Plasma lock screen through the distro's own `fprintd`. It has not been tested on any other unit yet. If you have a `27c6:521d` in a different laptop, a report (working or not) is the most useful thing you can send.

```
$ lsusb | grep 27c6
Bus 003 Device 002: ID 27c6:521d Shenzhen Goodix Technology Co.,Ltd. FingerPrint
```

## Why another driver

The `521d` is a "match on host" sensor. It sends raw 64×80 images over a TLS-PSK channel and leaves matching to the PC. Stock libfprint has no driver for it. The existing community driver, [goodix-fp-dump](https://github.com/goodix-fp-linux-dev/goodix-fp-dump), works by flashing an older firmware (`10019`) and the public all-zero key that ships with it, and its own README calls it very unstable.

This driver differs in three ways:

- **No downgrade.** It runs on `GFUSB_GM168SEC_APP_10034`, the firmware these sensors ship with and the newest one ASUS has released.
- **No public key.** Pairing writes a random 32-byte key into the sensor. With the all-zero key, anything that can talk USB can pose as the sensor and feed fprintd images; with a private key it cannot complete the TLS handshake.
- **Nothing replaced.** The driver is a [TOD](https://gitlab.freedesktop.org/3v1n0/libfprint/-/tree/tod) module that the distro's libfprint loads from `/usr/local`. No distro package is modified, and PAM is only changed when you choose to.

## Requirements

- `27c6:521d` sensor (check with `lsusb`)
- Ubuntu 26.04 or another distro with libfprint built with TOD support (`libfprint-2-tod1`) and fprintd
- About 2 minutes: the installer erases and reflashes the sensor's app firmware once, to pair it

## Install

### From a release

```sh
sudo apt install fprintd libfprint-2-tod1 libgusb2a curl 7zip
curl -LO https://github.com/Iverik/goodix-521d-linux/releases/latest/download/goodix521d-ubuntu26.04-amd64.tar.gz
tar xf goodix521d-ubuntu26.04-amd64.tar.gz && cd goodix521d-*/
sudo scripts/install.sh
```

### From source

```sh
sudo apt install meson ninja-build pkg-config gcc libgio-2.0-dev libgusb-dev libssl-dev \
  libfprint-2-dev libfprint-2-tod-dev fprintd curl 7zip
git clone https://github.com/Iverik/goodix-521d-linux && cd goodix-521d-linux
meson setup build && meson compile -C build && meson test -C build
sudo scripts/install.sh
```

`install.sh` walks through four steps and asks before the one that writes to the sensor:

1. Installs the module to `/usr/local/lib/goodix521d/`, the tools to `/usr/local/sbin/`, and a systemd drop-in that points fprintd at the module.
2. Downloads ASUS's driver package, extracts firmware `10034` and checks it against a SHA-256 pin ([details](#firmware)).
3. Pairs the sensor: erase app, write a new random key, reflash `10034`, verify. The key lives in `/var/lib/fprint/goodix521d/psk.bin` (root, 0600).
4. Calibrates: 20 touches, rotating through 3 or 4 different fingers. This measures the sensor's fixed-pattern noise, which is per unit and too strong to ignore at this resolution.

Then enrol as your normal user:

```sh
fprintd-enroll -f right-index-finger
fprintd-verify
```

Enrolment takes 16 touches. The first 8 should land in the same spot. After that the driver only accepts touches that add new area and asks you to move your finger slightly otherwise (fprintd prints `enroll-remove-and-retry`). The sensing area is about 3×4 mm, so coverage is what makes verification reliable later.

<img src="docs/img/pair-capture.svg" alt="g521d-pair status and an encrypted capture session" width="560">

## Fingerprint for sudo and login

```sh
sudo pam-auth-update --enable fprintd
```

That covers `sudo`, `su`, polkit, SDDM and the lock screen. With the default `max-tries=1 timeout=10`, PAM waits 10 seconds for a finger and then falls back to your password.

On **KDE Plasma** also run:

```sh
sudo scripts/kde-lockscreen.sh enable      # undo: disable
```

Ubuntu 26.04's `kde-fingerprint` PAM file blocks after a successful match until you press Enter ([LP #2172578](https://bugs.launchpad.net/ubuntu/+source/kscreenlocker/+bug/2172578)), and the password field scans for a finger a second time. The script writes `/etc/pam.d` overrides that fix both and touches nothing else. Run `show` first to see exactly what it writes.

Two limits come from the desktop, not the driver. SDDM only starts PAM when you submit, so at the login screen you press Enter and then touch the sensor. KWallet can only be unlocked by a typed password, so type it at the first login of the day.

## How it works

<img src="docs/img/architecture.svg" alt="Architecture: PAM and fprintd load the module, which talks TLS-PSK over USB to the sensor MCU" width="820">

Most of this had to be reverse engineered from ASUS's Windows driver (`Wbdi.dll`, V3.0.21.290) and the sensor itself. The findings worth knowing:

**Frame geometry.** Upstream decodes frames as 80×64. They are 64 columns × 80 rows with a one-pixel dead border, 62×78 active. Decoded the wrong way round, ridges shear into noise, which is why earlier attempts concluded the image was unusable.

**Scan modes and calibration.** Finger mode saturates with no finger present (97% clipped) and is in range with one, so an empty-sensor baseline is useless. Fixed-pattern noise is instead estimated as the mean log-frame over many presses of several different fingers, which averages the ridges away.

**Matching.** 62×78 px is too small for minutiae, so whole images are compared: two presses are laid over each other in every shift and rotation, and the alignment with the best correlation is scored by how well the phases of the ridges agree there. Correlation alone is not enough, because parallel ridges line up on any finger.

**Key wrapping.** The MCU accepts a new key only in IAP (update) mode, wrapped in what the Windows driver calls a "white-box" format. Emulating `SecWhiteEncrypt` under Unicorn showed it is ordinary crypto with constants embedded in the DLL:

```
blob = IV ‖ AES-128-CBC(K, IV, psk ‖ pkcs7) ‖ HMAC-SHA256(K ‖ K2, ciphertext)
```

The MCU then reports `sha256(psk)`, so a write can be verified without reading the key back.

**Entering IAP erases the app.** Command `0xA4 00 32` is both "set IAP" and "erase app". A soft reset does not bring the app back, so pairing is always followed by a reflash.

**Firmware signature.** The Windows driver does not flash the image as shipped. It strips the version header and trailer, prepends `crc32mpeg2(subheader) ‖ u32 bodylen ‖ crc32mpeg2(body)`, and the final `0xF4` check is an HMAC over that buffer. The HMAC key derives from the TLS-PSK premaster secret of the key the sensor *currently* holds (RFC 4279: `u16 N ‖ 0^N ‖ u16 N ‖ psk`). Upstream writes this as `(u16 N ‖ psk) × 2`, which happens to give the same bytes for the all-zero key and nothing else. That bug is why nobody had paired a private key before.

The RE notes are in [`docs/`](docs/), and the Python prototypes, emulator and analysis scripts are in [`research/`](research/).

## Firmware

The firmware is proprietary, so this repository does not include it. [`scripts/fetch-firmware.sh`](scripts/fetch-firmware.sh) downloads the official ASUS package and extracts it, checking three SHA-256 pins on the way:

| Stage | File | SHA-256 |
|---|---|---|
| ASUS installer | `FingerprintWBFUSB_ROG_Goodix_Z_V3.0.21.290_28602_2.exe` | `bd62ba4b…37c6e5fb` |
| Driver DLL inside it | `Wbdi.dll` | `a6357a78…f544553d` |
| App firmware | `GFUSB_GM168SEC_APP_10034` (26,049 bytes) | `0bec6b52…f574312e` |

`g521d-pair` refuses any other image and any sensor that is not on `10034` or in its IAP bootloader. It never writes the bootloader region.

## Matching performance

The accept threshold comes from public fingerprints: 80 fingers of FVC2000, 2002 and 2004, cut to this sensor's area. The same touches were given to the SIFT matcher that versions up to 0.1.2 used:

| | Now | Up to 0.1.2 |
|---|---|---|
| Touches of another finger accepted | 8 of 130,338 (1 in 16,000) | 77 of 130,338 (1 in 1,700) |
| Touches of the right finger recognised | 52% | 31% |

Those databases contain deliberately difficult prints. On a sensor (one person, a Zephyrus G15 GA503QM, two enrolments 90 minutes apart, every touch compared with both):

- Right finger: 46 of 52 comparisons accepted, 39 with the SIFT matcher.
- Wrong finger: none of 76 accepted. The highest score is 22.7, the threshold 26.5.
- Not measured yet: several people, other days, dry or wet fingers.
- Misses happen when a touch lands outside the enrolled area. Touches that cover less than 92% of the sensor are rejected and retried before matching.

No liveness detection. A fake finger moulded from a lifted print would probably work, as it does on most laptop readers.

## Security

Pairing stops a fake USB device from impersonating the sensor and stops passive sniffing of fingerprint images. It does not stop root, fake fingers, or anyone with raw USB access erasing the sensor (a denial of service, fixed by re-pairing). Before release, the code was reviewed in a fresh session that did not see how it was written. Nothing Critical or High was found, and the two Medium and five Low findings are fixed.

The full threat model, the findings and what is still open are in [`docs/security.md`](docs/security.md). Report vulnerabilities privately through GitHub's security advisory form.

## Uninstall

```sh
fprintd-delete "$USER"
sudo pam-auth-update --disable fprintd          # if you enabled it
sudo scripts/kde-lockscreen.sh disable          # if you enabled it
sudo scripts/install.sh uninstall --unpair      # also restores the stock all-zero key
```

Without `--unpair` the sensor stays paired with the key in `/var/lib/fprint/goodix521d/psk.bin` and `g521d-pair` is left installed. With it, the sensor goes back to the key Windows and goodix-fp-dump expect.

## Roadmap

- [ ] Reports from other laptops with a `521d`, and calibration tuning if other units differ.
- [ ] Submit upstream to libfprint as a native driver. The matcher no longer needs OpenCV, which was the main obstacle.
- [ ] Package as a `.deb` with a postinst that runs pairing and calibration.
- [ ] Upgrade path for sensors already flashed to `10019` by goodix-fp-dump (`10034` is newer, so this is an upgrade, not a downgrade).
- [ ] Recalibration in the background from accepted verify touches, and template updates from them.
- [ ] Fuzzing the message parser against a malicious USB device.
- [ ] Check other Goodix `52xd` sensors that use the same MCU family.

## How this was built

This project was built with heavy use of Claude (Anthropic) as a coding and reverse-engineering assistant. Claude did most of the reverse engineering (disassembly, emulating the Windows driver's key wrapping, the firmware signing format) and wrote most of the code in this repository under my direction. I set the constraints (no downgrade, nothing replaced, nothing written to the sensor without my explicit go-ahead), made the decisions, ran every hardware test on my own machine, and reviewed the results. The commit history was squashed for publication.

If you are deciding whether to trust a tool that erases and reflashes your sensor, weigh that accordingly: read `src/g521d-pair.c` and `tools/g521d-pair.c` (about 600 lines together) before you run it.

## Contributing

Work happens on `dev`; `main` only changes through pull requests that pass CI, and releases are built and published by CI from a tag. See [CONTRIBUTING.md](CONTRIBUTING.md) and the [changelog](CHANGELOG.md).

## Thanks

- [goodix-fp-linux-dev/goodix-fp-dump](https://github.com/goodix-fp-linux-dev/goodix-fp-dump) for the protocol framing and the original `52xd` work this builds on.
- [libfprint](https://fprint.freedesktop.org/) and Marco Trevisan's [TOD](https://gitlab.freedesktop.org/3v1n0/libfprint/-/tree/tod) branch, which make out-of-tree drivers possible.

## License

[LGPL-2.1-or-later](LICENSE), the same as libfprint. Not affiliated with Goodix or ASUS.
