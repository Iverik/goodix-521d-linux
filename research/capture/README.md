# Capture workbench

Goal: observe how the sensor is driven on **current/stock firmware** so we can
reproduce the encrypted-channel handshake without the rollback path. The prize
capture is the **Windows Goodix driver** talking to the device on its factory
firmware + factory PSK.

## Approaches, in order of value

1. **Linux `usbmon` capture of the Windows driver**: not directly possible
   (Windows driver runs on Windows). Two realistic ways to capture it:
   - **USBPcap on the Windows install** (this is a dual-boot ASUS): capture the
     Goodix service during Windows login, save the `.pcapng`, analyse on Linux.
   - **Pass the USB device through to a Windows VM** (KVM/QEMU USB passthrough of
     `27c6:521d`) and capture on the Linux host with `usbmon` + Wireshark while
     Windows drives it. Cleanest, but needs the host to release the device.

2. **Linux `usbmon` capture of our own read-only probes**: safe, immediate.
   Watch `nop`/`firmware_version`/`check_psk` traffic to validate our decode of
   the Goodix protocol framing against `_upstream/goodix-fp-dump/protocol.py`.

3. **Linux `usbmon` capture of the upstream driver** (only if we ever accept a
   one-time rollback on a *test* basis): shows the full known-good `run_driver`
   sequence end to end. Out of scope while "no rollback" holds.

## Host capture mechanics (Linux)

```sh
sudo modprobe usbmon                       # load the capture module
# 521d sits on bus 3 (from `lsusb`): /sys/kernel/debug/usb/usbmon/3u
# In Wireshark, capture interface: usbmon3   (filter: usb.idVendor == 0x27c6)
```

The device enumerates on **bus 003** on this machine (`27c6:521d`), so the
relevant usbmon interface is `usbmon3` / node `3u`.

## Safety / isolation rules for the workbench

- Capture is passive; it does not modify the device.
- Our own probe scripts must remain **read-only** (no `erase_firmware`,
  `write_firmware`, `write_psk`).
- Captures may contain device secrets (PSK material, OTP): `*.pcapng` and
  `captures/` are git-ignored. Never commit them.
