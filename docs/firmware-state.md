# Firmware state machine of the upstream `521d` driver

Analysis of `goodix-fp-dump/driver_52xd.py` (used by `run_521d.py` via
`driver_52xd.main(0x521d)`). This documents exactly what the existing driver
does to the device, so we know what we must *avoid* and what we must *replace*
to meet the "no rollback" goal.

## Firmware identifiers

```python
TARGET_FIRMWARE = "GFUSB_GM168SEC_APP_10019"        # the blob it force-flashes
IAP_FIRMWARE    = "MILAN_GM168SEC_IAP_10007"        # bootloader / in-app-prog mode
VALID_FIRMWARE  = "GFUSB_GM168SEC_APP_100[0-9]{2}"  # any APP 10000-10099
```

The bundled blob lives at `firmware/52xd/GFUSB_GM168SEC_APP_10019.bin`
(`firmware/` is a git submodule -> `goodix-firmware` repo).

## The `main()` state machine

Loops reading `device.firmware_version()` and branches:

1. **Already on `APP_10019` and PSK valid** -> `run_driver()` (capture). Done.
2. **On `APP_10019` but PSK invalid** -> `erase_firmware()` and loop
   (drops device into IAP mode so PSK can be re-provisioned on next pass).
3. **On any other `APP_100xx`** -> `erase_firmware()` and loop.
   *This is the rollback*: your stock firmware is wiped to reach IAP mode.
4. **In `IAP` mode** -> if PSK invalid, `write_psk()` (writes a known
   "white box" PSK), then `update_firmware()` flashes the bundled `10019`
   blob -> re-init -> loop.
5. **Anything else** -> abort ("Invalid firmware").

Net effect for a normal user on stock firmware: **path 3 -> 4 -> 1**, i.e. erase
current firmware, provision a known PSK, flash the `10019` blob, then capture.

## The two things the driver changes on the device

1. **Firmware**: replaced with the bundled `10019` blob. This is the rollback
   we want to eliminate.
2. **PSK (pre-shared key)**: `write_psk()` installs `PSK_WHITE_BOX`; the TLS
   image channel in `run_driver()` is then driven by an `openssl s_server`
   using `PSK = 0x00…00` (32 zero bytes). `check_psk()` verifies the device's
   key by comparing a stored hash against `PMK_HASH`.

## Why "no rollback" is really a PSK problem

`run_driver()` itself (the part that captures fingerprints) is a long but
firmware-version-agnostic sequence of MCU commands: upload `DEVICE_CONFIG`,
switch FDT modes, read OTP/chip-id, and `mcu_get_image()` frames pushed through
the TLS-PSK socket. There is little reason this sequence would *not* work on a
newer `APP_100xx` firmware: the protocol surface looks stable across the family.

The blocker is the **encrypted channel**: image frames travel over TLS-PSK, and
both ends must share the PSK. The upstream flow only obtains a *known* PSK by
re-provisioning the device in IAP mode (which requires erasing firmware). On
stock firmware the device holds a **factory PSK we do not know**, so we cannot
stand up the `openssl s_server` side of the channel.

### Open questions for the capture workbench

- How does the **Windows driver** establish the TLS-PSK channel on stock
  firmware? Does it read a per-device PSK from OTP, derive it, or negotiate it?
- Can the PSK be (re)written **in place on current firmware**, without the
  erase/IAP path? (`preset_psk_write` / `preset_psk_read` exist: under what
  firmware state do they succeed?)
- Is the `DEVICE_CONFIG` / calibration data version-specific, or reusable as-is?
- What is *our* device's current firmware version and PSK state? (read-only,
  safe to probe: see `capture/` plan.)

## Safe, read-only probes (no device modification)

`device.firmware_version()` and `check_psk()` are reads. A minimal script that
only does `nop()` -> `firmware_version()` -> `check_psk()` and then exits , 
never calling `erase_firmware`, `write_psk`, or `update_firmware`: tells us our
starting state without touching the device. This is the first diagnostic before
any capture work.
