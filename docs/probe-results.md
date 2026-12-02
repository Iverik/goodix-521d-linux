# Probe results: current device state

Output of `capture/probe_firmware.py` against the real sensor (read-only).

## Device

- USB id: `27c6:521d`, bus 3, "FingerPrint" / "Goodix"
- Endpoints: IN `0x83`, OUT `0x01`, interface 0

## Firmware

- **Current firmware: `GFUSB_GM168SEC_APP_10034`**
- Upstream driver pins to `GFUSB_GM168SEC_APP_10019`; ours is newer but the
  **same `GFUSB_GM168SEC_APP_100xx` family**.
- The sensor answered `nop()`, `firmware_version()` and `preset_psk_read()` on
  this stock firmware with no errors.

**=> The protocol works on current firmware. No firmware rollback is required to
communicate with the device.** The upstream reflash exists only to install a
known firmware blob + provision a known PSK; neither is needed for comms.

## PSK / encrypted channel

- `preset_psk_read(0xbb020001, 32, 0)` returned 32 bytes:
  `95fdd62ba60a66d1c5b7f70dff8312d35ad798c425546b287cd36e3970848fd3`
- This is a **hash of the device's PMK**, not the plaintext PSK. It does **not**
  match the known/provisioned hash upstream checks for
  (`66687aad…f2925`), confirming the device holds its **factory PSK**.
- The plaintext factory PSK is **not recoverable** from this hash.
- Note: `66687aad…` is also not `sha256(raw_pmk)` of the all-zero PSK
  (that is `a3a39d63…`), so the device-side PMK derivation is not the naive one;
  exact derivation TBD from capture.

## Consequence: the one remaining problem

Image frames stream over a TLS-PSK channel (host side is an `openssl s_server`
in the upstream code). Both ends must share the PSK. We have only the factory
PSK's hash, so we cannot key the host side of that channel as-is.

To drive the sensor on current firmware **without modifying the device**, we
must learn how the factory encrypted channel is keyed. Candidate mechanisms to
distinguish via capture of the Windows driver:

1. **Fixed vendor PSK** baked into the Windows Goodix driver binary
   -> extract it statically, no device interaction needed.
2. **Per-device PSK derived** from OTP / chip-id / device data
   -> replicate the derivation in our code.
3. **Negotiated** during an initial handshake
   -> replay the handshake.

This is the precise target of the Windows USBPcap capture.

## Non-interference note

`preset_psk_write` could install a *known* PSK on current firmware (possibly
without reflashing), which would also solve the channel: but it **overwrites
the factory PSK** and would likely break Windows Hello until Windows
re-provisions. That violates the "don't interfere with anything else" goal, so
it is a fallback, not the primary path. The primary path keeps the device
untouched and learns the factory keying.
