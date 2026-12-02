#!/usr/bin/env python3
"""Collect a matcher-evaluation dataset: N presses for each of several fingers.

Finger detection is done in software: finger-mode frames are ~92% saturated
with nothing on the sensor and ~0% saturated under a finger. For each press we
wait for contact, let it settle, grab FRAMES frames, then wait for the lift.

Vary placement slightly between presses (like real use): that's what the
matcher must cope with.

  uv run capture/collect_dataset.py [--presses 10] [fingers...]
  e.g. uv run capture/collect_dataset.py right-thumb right-index left-thumb

Output: captures/dataset-<timestamp>.json (git-ignored).
Non-destructive (volatile registers + config upload only).
"""

import argparse
import json
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from session import CLEAR_MODE, FINGER_MODE, REPO, Session, sat_fraction  # noqa: E402

FRAMES = 2
PRESENT, LIFTED = 0.02, 0.60  # saturated-fraction thresholds
TIMEOUT = 20.0


def wait_for(s, want_present):
    t0 = time.monotonic()
    stable = 0
    while time.monotonic() - t0 < TIMEOUT:
        f = s.grab(FINGER_MODE)
        sat = sat_fraction(f)
        ok = sat <= PRESENT if want_present else sat >= LIFTED
        stable = stable + 1 if ok else 0
        if stable >= (3 if want_present else 2):
            return True
    return False


def banner(msg):
    print(f"\n{'=' * 60}\n>>> {msg}\n{'=' * 60}", flush=True)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--presses", type=int, default=10)
    ap.add_argument("fingers", nargs="*", default=["right-thumb", "right-index"])
    args = ap.parse_args()

    out = {"fingers": args.fingers, "presses": []}
    with Session() as s:
        out["firmware"], out["otp"] = s.firmware, s.otp.hex()
        banner("Keep the sensor CLEAR: capturing reference frames")
        time.sleep(2)
        if not wait_for(s, False):
            print("sensor doesn't look clear; continuing anyway")
        out["clear_ref"] = [s.grab(CLEAR_MODE) for _ in range(4)]
        out["finger_ref"] = [s.grab(FINGER_MODE) for _ in range(2)]

        for finger in args.fingers:
            banner(f"Next finger: {finger.upper()} ({args.presses} presses)")
            time.sleep(2)
            for k in range(args.presses):
                print(f"  [{finger} {k + 1}/{args.presses}] TOUCH ...", end="", flush=True)
                if not wait_for(s, True):
                    print(" timeout, skipping")
                    continue
                frames = [s.grab(FINGER_MODE) for _ in range(FRAMES)]
                clear = s.grab(CLEAR_MODE)
                out["presses"].append(
                    {"finger": finger, "k": k, "frames": frames, "clear": clear})
                print(" captured: LIFT", end="", flush=True)
                wait_for(s, False)
                print(" ok", flush=True)

    path = REPO / "captures" / f"dataset-{time.strftime('%Y%m%d-%H%M%S')}.json"
    path.parent.mkdir(exist_ok=True)
    path.write_text(json.dumps(out))
    print(f"\nwrote {path} ({len(out['presses'])} presses)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
