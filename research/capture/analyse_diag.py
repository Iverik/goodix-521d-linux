#!/usr/bin/env python3
"""Render a diag_frames.py capture to PNGs (offline, no device/sudo).

Key fact: the 7680-byte frame decodes to 5120 px laid out 64 COLUMNS x 80 ROWS
(row stride 64), with a 1-px dead border. Upstream's 80x64 label shears it.

  uv run --with numpy --with pillow capture/analyse_diag.py [captures/diag-X.json] [outdir]
"""

import glob
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image

H, W = 80, 64


def frame(r, phase, variant):
    a = np.array(r[phase]["frames"][variant], float).mean(0).reshape(H, W)
    return a[1:-1, 1:-1]  # drop dead border


def norm(a):
    lo, hi = np.percentile(a, 1), np.percentile(a, 99)
    return np.clip((a - lo) / (hi - lo + 1e-9) * 255, 0, 255).astype(np.uint8)


def save(out, name, a, scale=6):
    img = Image.fromarray(norm(a))
    img.resize((a.shape[1] * scale, a.shape[0] * scale), Image.NEAREST).save(
        out / f"{name}.png")


def main() -> int:
    src = sys.argv[1] if len(sys.argv) > 1 else sorted(glob.glob("captures/diag-*.json"))[-1]
    out = Path(sys.argv[2] if len(sys.argv) > 2 else "captures/png")
    out.mkdir(parents=True, exist_ok=True)
    r = json.loads(Path(src).read_text())
    clear = frame(r, "clear", "clear_up")
    for v in ("finger_up", "finger_ours"):
        f = frame(r, "finger", v)
        save(out, f"{v}_raw", f)
        flat = f - f.mean(0, keepdims=True)
        save(out, f"{v}_rowcol", flat - flat.mean(1, keepdims=True))
        save(out, f"{v}_over_clear", f / (clear + 1))
    print(f"{src} -> {out}/")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
