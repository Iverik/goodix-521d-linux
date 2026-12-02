# Research tooling

The reverse-engineering trail that led to the driver. Kept for transparency
and reproducibility; none of it is needed to use the driver.

| Path | What |
|---|---|
| `capture/` | Python device scripts (pyusb + upstream `goodix-fp-dump` protocol code). `session.py` is the reference TLS-PSK session; `flash_10034_v3.py`, `whitebox_psk.py` and `provision_psk.py` are the reflash / key-wrap / pairing prototypes the C code was ported from. Most of the rest are one-off probes kept as a lab notebook. |
| `analysis/` | Matcher evaluation (`eval_matcher.py`), dataset export, press replay. |
| `re/` | Static and dynamic RE helpers for the Windows driver: PE string xrefs, RIP-relative xref scan, capstone disassembly, and the Unicorn emulator that recovered the "white-box" key wrapping from `Wbdi.dll`. |
| `udev/` | uaccess rule that lets the logged-in user talk to the raw sensor. **Development only**: it also lets any process in your session erase the sensor's firmware. Do not install it on a machine you use the driver on day to day. |

```sh
cd research
git clone --recurse-submodules https://github.com/goodix-fp-linux-dev/goodix-fp-dump _upstream/goodix-fp-dump
uv sync
uv run capture/probe_firmware.py         # read-only
```

Scripts that write to the device (`flash_*`, `provision_*`, `iap_*`, `psk_write_*`)
are gated behind explicit flags and were run one step at a time with the
device owner's consent. The C tool `g521d-pair` supersedes them.
