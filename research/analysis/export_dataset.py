#!/usr/bin/env python3
"""Export a collect_dataset.py capture to a flat binary for the C++ eval tool.

Format (little-endian): b"G521DS01", u32 n_presses, u32 pixels (5120), then
per press: u8 label index, float32[pixels] mean of that press's finger frames
(full 64x80 raw frame, row stride 64). Label names go to <out>.labels.

  uv run --with numpy analysis/export_dataset.py captures/dataset-X.json out.bin
"""

import json
import struct
import sys
from pathlib import Path

import numpy as np


def main() -> int:
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])
    r = json.loads(src.read_text())
    names = list(dict.fromkeys(p["finger"] for p in r["presses"]))
    with dst.open("wb") as f:
        f.write(b"G521DS01")
        f.write(struct.pack("<II", len(r["presses"]), 5120))
        for p in r["presses"]:
            f.write(struct.pack("<B", names.index(p["finger"])))
            f.write(np.mean(np.array(p["frames"], np.float32), 0).astype("<f4").tobytes())
    dst.with_suffix(dst.suffix + ".labels").write_text("\n".join(names) + "\n")
    print(f"{len(r['presses'])} presses, labels {names} -> {dst}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
