# Security

This driver sits on the authentication path: with `pam_fprintd` enabled, an accepted fingerprint is enough for `sudo`, polkit and login. Read this before you enable it.

To report a vulnerability, use GitHub's private advisory form (Security tab, "Report a vulnerability") rather than a public issue.

## Threat model

The driver runs inside fprintd as root. It trusts the host's filesystem (root-owned key and calibration under `/var/lib/fprint/goodix521d`, mode 0700) and nothing that arrives over USB.

What pairing protects against: a device that is not the paired sensor. The 521d sends images inside TLS 1.2 (`PSK-AES128-CBC-SHA256`, host is the TLS server). With a private random key, a USB gadget that claims to be `27c6:521d` cannot finish the handshake, so it cannot feed images to the matcher, and a passive USB sniffer cannot read the images.

What it does not protect against:

- **Root.** Root can read the key, the templates and the calibration, or simply replace the module.
- **Fake fingers.** There is no liveness detection. A mould made from a lifted print would probably be accepted.
- **Denial of service.** The sensor's erase command (`0xA4`) needs no authentication. Anything with raw USB access can erase the app and break fingerprint login until you re-pair. By default only root has raw access; the development udev rule in `research/udev/` extends it to the logged-in user, which is why it is not part of the install.
- **The pairing moment.** The key travels to the sensor wrapped with constants that are public (they are in ASUS's driver and in this repository), so the key-write message is effectively plaintext. Pair when no untrusted USB device or sniffer is attached.
- **Recorded traffic after a key leak.** Plain PSK has no forward secrecy: anyone holding `psk.bin` and a USB capture can decrypt it.

The firmware reports `sha256(key)` in plaintext before the handshake. The driver compares it with the configured key to give a clear error on mismatch, but it is not authentication, because a fake device can replay a hash. The TLS handshake is the check that matters.

## Matching

- The accept threshold is a score of more than 26.5. On public fingerprints cut to this sensor's area, 8 of 130,338 touches of another finger pass it, about 1 in 16,000 against 15 stored touches. Two of the 80 fingers look alike in one spot and account for 3 of the 8, so for an unlucky pair of people the rate is higher.
- Verify takes the best score over 16 enrolled presses. Identify takes the best over all enrolled prints. So the per-attempt false-accept rate is higher than the per-pair rate, and it grows with the number of fingers you enrol.
- The driver does no rate limiting of its own. It relies on `pam_fprintd` (`max-tries=1` on Ubuntu) and the desktop's retry behaviour.
- Templates are contrast-normalised images of the enrolled presses (4.8 KB each), stored by fprintd under `/var/lib/fprint/<user>/`, which only root can read. They are biometric data: whoever reads them sees the ridges.

## Review, December 2026

Before release, the driver was reviewed in a fresh session that did not see the reasoning behind the code. It covered memory safety on everything parsed from the device, authentication bypass, key handling, the installers and the PAM script. Every finding below is fixed in the first public release unless marked otherwise.

| Severity | Finding | Status |
|---|---|---|
| Medium | A missing key file made the module fall back to the public all-zero key, which a fake device can use. | Fixed. A missing key is now an error. The zero key needs an explicit file of 32 zero bytes and logs a warning on every session. |
| Medium | The old R&D installer deleted the installed key when run without a source copy. | Fixed. `install.sh` never deletes the key. Only `uninstall --unpair` does, after restoring the stock key on the sensor. |
| Low | The KDE PAM script inlined `common-auth` minus `pam_fprintd` without adjusting `[success=N]` jumps, which could misroute a customised stack. | Fixed. It writes a fixed password-only stack and refuses if `common-auth` contains modules it does not know. |
| Low | A C++ exception escaping the matcher (corrupt template, OpenCV error) would abort fprintd. | Fixed. The matcher is now plain C, and a template of the wrong size or without its magic scores 0. |
| Low | Calibration tool: out-of-bounds read on a short dataset, NaN output with `--presses 0`, file and directory created world-readable. | Fixed. The length is checked first, at least 10 presses are required, and the file is 0600 in a 0700 directory. The driver also rejects non-finite calibration values. |
| Low | The udev `uaccess` rule lets any process in your session erase the sensor. | Development only. Moved to `research/udev/` with a warning; not installed. |
| Low | A user-readable copy of the key (the R&D `secrets/` directory) gives the key to anything running as that user. | Documented. The installer generates the key directly into the root-only directory. |
| Info | `g521d_pack_encode` returned NULL for oversize input and the caller dereferenced it. Host-generated input only, not reachable from the device. | Fixed. |
| Info | TLS renegotiation relied on OpenSSL defaults. | Fixed. `SSL_OP_NO_RENEGOTIATION` is set explicitly. |
| Info | `FP_TOD_DRIVERS_DIR` replaces libfprint's default TOD directory, so other installed TOD drivers stopped loading. | Fixed. The installer links any distro TOD drivers into the module directory. |

Checked and found sound:

- **Device parsers.** Pack and protocol lengths are bounded before use, the ACK and key-hash replies are length-checked, USB reads are capped at 64 KiB, and the image record must be exactly 7,684 decrypted bytes into a fixed buffer.
- **No plaintext image path.** Images are only accepted from `SSL_read` on the encrypted channel. A truncated or closed stream is an error.
- **Errors fail closed.** Bad templates score 0, captures with hardly any ridge contrast are retried, and no error path accepts a match.
- **`g521d-pair` file and firmware handling.**
  - It creates the key with `O_EXCL|O_NOFOLLOW`, mode 0600, and fsyncs it before touching the device.
  - It checks the firmware's SHA-256 before anything is erased.
  - Key material is wiped from memory after use.

Still open (see the roadmap): fuzzing the parsers against a malicious USB device, and binding enrolled prints to one physical sensor (prints currently carry device id `0`, so they would be offered to any `27c6:521d`).
