# PSK provisioning: root cause + the no-rollback mechanism

## Confirmed root cause (debugging result)

APP-mode `preset_psk_write` on firmware `10034` is **rejected by the MCU**.
`capture/psk_write_diag.py` captured the full reply:

```
sent : PRESET_PSK_WRITE_R (0xe0), 126-byte payload
ack  : b00300e00314                  -> MCU acknowledged the command
reply: e003000100c6  body=0100       -> status byte 0x01 = REJECTED
```

The command framing is correct (the MCU ACKs and parses it); it refuses with
status `0x01`. Cross-referenced with the Windows driver `ProcessPsk` routine
(`Wbdi.dll` / `pskunify.c`):

```
1.check psk if valid
2.check if in iap or app
   "Not in IAP/TESTIAP mode, call set iap API"
3.write psk to mcu
4.write psk successfully, check again
```

**PSK provisioning is mode-gated: it only succeeds in IAP/TESTIAP (bootloader)
mode.** Upstream only ever writes the PSK from IAP because it is mid-reflash; the
coupling to *erasing* firmware is incidental, not required by the PSK write.

## How IAP is entered: and the unresolved question (CORRECTION)

An earlier draft of this doc claimed the `"set iap"` routine was a *non-
destructive* IAP entry distinct from erase. Deeper disassembly disproves that:

- `setiap` at `0x180072da0` builds command **`0xA4`** with payload **`00 32`**
  and sends it via `0x180059884`.
- `0xA4` is **the only command `0xA4` sender in the whole driver**, and **all 14
  callers pass the identical parameter `0x32`**: including both the
  `"Not in IAP… call set iap API"` (PSK) paths *and* the `"erase APP"`
  (firmware-update) paths.
- Upstream `goodix-fp-dump` sends the byte-identical command for
  `mcu_erase_app(50)`: `0xA4` / `b"\x00" + bytes([50])` = `00 32`.

So **"set iap" and "erase app" are the same wire command.** Entering IAP to
provision a PSK is *the same operation* upstream uses to erase the app before a
reflash. The hopeful "soft, app-preserving IAP entry" does not exist as a
separate command.

### The one question static RE cannot answer

Does `0xA4 / 00 32` **physically erase the app from flash** (→ a reflash is
mandatory to recover), or merely **reset the MCU into IAP** with the app still in
flash (→ a normal reset boots it again)? That behaviour lives in the MCU
firmware, not the host driver, so the disassembly cannot settle it. Evidence
leans toward *destructive*:

- Upstream (who tested on hardware) named it `mcu_erase_app`, and after issuing
  it their device reports the **IAP** firmware version and they always reflash.
- Original research note: *"Booting Windows re-flashes the reader."*

…but it is not proven. Resolving it requires a bounded on-device test (enter
IAP, then attempt a plain reset back to APP and re-read the firmware version).

## Revised outlook on "no rollback"

- **Strict no-rollback (zero firmware change)** is likely **infeasible**: the
  encrypted channel needs a known PSK, the PSK write needs IAP, and IAP entry is
  (probably) destructive: so a reflash is required.
- **Achievable goal: "no *downgrade*"**: enter IAP → write PSK → reflash the
  **same `10034`** version → capture. This needs the `10034` firmware blob,
  which this 2020 driver does **not** ship (it embeds `10019` only: confirmed:
  `Wbdi.dll` contains `GFUSB_GM168SEC_APP_10019` but not `…10034`). A newer ASUS
  driver (e.g. `V3.0.21.290`) may carry `10034`.

## Safe sequencing before any device test

1. **Obtain a recovery firmware blob first**: ideally `10034` (no downgrade);
   `10019` is the emergency fallback. Without a recovery blob in hand, an IAP
   test that turns out destructive could strand the sensor in IAP.
2. Only then run the bounded IAP test (enter IAP → plain reset → re-read
   version) to determine empirically whether `0xA4` erased the app.
3. If non-destructive: clean-ish no-rollback is back on the table.
   If destructive: proceed with the "no-downgrade" reflash-`10034` flow.

## Risk + recovery (for the eventual device test)

Entering IAP is the riskiest step so far, because `0xA4` may erase the app.
Mitigations:
- We never write to the IAP/bootloader region itself; only the PSK store and
  (later) the app firmware + ephemeral capture state.
- **Pre-stage a recovery firmware blob before entering IAP.** If `0xA4` is
  destructive, the device will sit in IAP reporting the IAP version until an app
  is flashed. With a blob staged we flash `10034` (no downgrade); `10019` is the
  emergency fallback (a downgrade, last resort only).
- The bootloader (IAP) itself is not modified, so the device remains
  reflashable; bricking would require corrupting IAP, which we never write.

## Sourcing a 10034 recovery blob: both clean routes failed (catch-22)

To pre-stage `10034` so an IAP test can't force a downgrade, two routes were
tried:

1. **Dump it off the device (read-only).** `read_firmware` (`0xf2`) in APP mode
   is **ACK'd but never serviced**: the data frame times out
   (`capture/read_firmware_probe.py`). Flash reads are IAP-gated, like the PSK
   write. So we cannot dump `10034` without first entering IAP.
2. **Extract it from a newer driver.** The `V3.0.21.280` package is a newer
   InnoSetup variant that `innoextract 1.9` rejects; its only decompressable
   overlay chunk is the installer's own runtime, not the Goodix driver. The
   `V3.0.21.260` package we *can* extract embeds only `10019`.

**The catch-22:** our device runs `10034`, but `10034` appears only in the
device's own flash (likely delivered via a firmware/BIOS update, not the driver
package). Reading it needs IAP; entering IAP may erase it. So the only firmware
blob we currently hold is `10019` (a downgrade).

Implication: a strict no-downgrade guarantee before testing is currently
blocked. Remaining ways forward: (a) extract `10034` from the `.280`/newer
package by other means (updated `innoextract`, a manual InnoSetup chunk parser,
or running the installer under wine); or (b) accept `10019` as the emergency
fallback and run the bounded IAP test: the device stays recoverable to a
*working* (if downgraded) state, so it is not brickable, but the worst case is
the downgrade we wanted to avoid.
