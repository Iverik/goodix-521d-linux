# Static RE of the official ASUS/Goodix Windows driver

Source: `FINGERPRINTWBFUSB_ROG_GOODIX_Z_V3.0.21.260` (ASUS CDN), the official
driver for `USB\Vid_27C6&Pid_521D` on this laptop. Obtained and analysed
entirely on Linux: no Windows install required. Driver build path strings show
`d:\project\asus_gu603l\winfpcode2\driver\...`.

## Components

| File | Role |
|------|------|
| `Wbdi.dll` | UMDF user-mode driver: USB transport, TLS-PSK channel, PSK provisioning, firmware update |
| `GoodixEngineAdapter.dll` | WinBio engine adapter: host-side image matching |
| `WbdiUsb.inf` | binds `Vid_27C6&Pid_521D`, WinUSB/UMDF + SessionService |

## Key finding 1: the encrypted channel is TLS-PSK over mbedTLS

`Wbdi.dll` statically links mbedTLS. Strings include `mbedtls_ssl_set_bio`,
`mbedtls_ssl_conf_psk`, `mbedtls_ssl_psk_derive_premaster`,
`bad server key exchange message (psk_identity_hint length)`, AES-128/192/256
CBC/ECB, ECDHE. This matches the upstream Linux approach (an `openssl s_server
-psk` bridge): fingerprint image frames are streamed over a TLS-PSK tunnel whose
key is the PSK stored on the MCU.

## Key finding 2: the PSK is HOST-PROVISIONED, not an immutable factory secret

`Wbdi.dll` / `pskunify.c` provisioning sequence (ordered log strings):

```
0.generate random psk
1.seal psk by sgx
2.encrypt psk by wb              # "wb" = white box
3.write psk to mcu(times:%d)
4.write psk successfully ,check again
1.get sgx[psk] from mcu
3.get hash of psk from mcu
mcu lost power or sgx lost,fetch psk...
```

The driver **generates its own random PSK**, white-box-encrypts it, **writes it
to the MCU**, and caches it host-side (SGX-sealed). The MCU simply stores
whatever PSK the host last wrote; on power loss it is re-written from the host
cache. Helper symbols: `GeneratePsk`, `PresetPskWriteR/G`, `PresetPskReadR/G`,
`PresetPskIsValidR`, `McuProcessPsk`, `CleanPskCache`.

Consequence: the `95fdd62b…` hash we read from our device is just the last PSK
some host wrote. The plaintext is unrecoverable (random + sealed), so there is
no "read the factory PSK" path. The correct approach is to **write a known PSK**
,  which is the normal operation.

## Key finding 3: PSK write is independent of firmware update

`Wbdi.dll` has a *separate* firmware subsystem (`updatefirmware.c`):

```
2.check if in iap or app
firmware version not equal, update firmware app!!!
do not upgrade
IAP is equal, write APP
erase APP...
MILAN_GM168SEC_IAP_10007 / _20003
```

Firmware update only happens *"if firmware version not equal"* to the driver's
bundled target, and there is an explicit `do not upgrade` path. PSK provisioning
(`PresetPskWriteR`, command `0xe0`) is a normal protocol command, **not** gated
behind IAP/bootloader mode. Upstream `goodix-fp-dump` only writes the PSK from
IAP mode because it happens to already be there mid-reflash: the coupling is
incidental, not required.

## Consequence: the no-rollback path

On the device's current firmware (`GFUSB_GM168SEC_APP_10034`), with **no erase
and no reflash**:

1. `write_psk()`: provision the known zero-key white-box PSK blob
   (`PSK_WHITE_BOX` in `driver_52xd.py`; its `wb`-encrypted plaintext is 32 zero
   bytes, used as the TLS PSK).
2. `check_psk()`: confirm the MCU now reports the known PMK hash
   (`66687aad…`).
3. `run_driver()`: establish the TLS-PSK tunnel (PSK = zeros) and capture.

### Remaining empirical unknowns (what the experiment tests)

- Does `preset_psk_write` succeed in **APP mode** on firmware `10034`? (RE says
  yes; not yet proven on our device.)
- Does the `run_driver` capture sequence (the `DEVICE_CONFIG` upload + FDT-mode
  command bytes, reverse-engineered against `10019`) work unmodified on `10034`?

### Reversibility / interference

Writing our PSK overwrites the previously stored PSK. We cannot restore the
exact prior key (only its hash is knowable), but this is functionally harmless:
the PSK is only a channel key, and any driver: including a future Windows
reinstall: simply generates and writes its own. Nothing else on this system
uses the sensor, and the system `libfprint`/`fprintd`/PAM stack is untouched.
Firmware is never modified.
