"""Replay presses dumped by the driver (G521D_DUMP_DIR) offline.

Prints keypoint counts and the pairwise SIFT score matrix under a given
log-domain FPN, plus how well today's presses' FPN agrees with the stored
calibration (fixed-pattern drift check).

  uv run --with numpy --with scipy --with opencv-python-headless \
      analysis/replay_presses.py [captures/presses] [captures/calibration-dataset.bin]
"""
import glob
import json
import sys
from pathlib import Path

import numpy as np
from scipy import ndimage

sys.path.insert(0, str(Path(__file__).parent))
from eval_matcher import sift_feats, sift_score  # noqa: E402
from preprocess import normalise, to_img  # noqa: E402

AR, AC = 78, 62


def load_presses(d):
    files = sorted(glob.glob(f"{d}/press-*.f32"), key=lambda p: int(Path(p).stem[6:]))
    t = np.array([int(Path(p).stem[6:]) / 1e6 for p in files])
    L = np.array([np.log(to_img(np.fromfile(p, np.float32)) + 1) for p in files])
    return t, L


def load_cal(p):
    b = Path(p).read_bytes()
    assert b[:8] == b"G521DC01"
    return np.frombuffer(b[12:], np.float32).reshape(AR, AC).astype(float)


def hp(x):
    return x - ndimage.gaussian_filter(x, 3)


def corr(a, b):
    return np.corrcoef(hp(a).ravel(), hp(b).ravel())[0, 1]


def scores(L, fpn):
    feats = [sift_feats(normalise(x - fpn)) for x in L]
    n = len(L)
    S = np.zeros((n, n), int)
    for i in range(n):
        for j in range(i + 1, n):
            S[i, j] = S[j, i] = max(sift_score(feats[i], feats[j]), sift_score(feats[j], feats[i]))
    return [len(f[0]) for f in feats], S


def show(name, kp, S, t):
    print(f"\n== {name}")
    print("    dt  kp |" + "".join(f"{j:3d}" for j in range(len(S))))
    for i in range(len(S)):
        dt = t[i] - t[i - 1] if i else 0
        print(f"{i:2d} {dt:4.1f} {kp[i]:3d} |" + "".join(
            "  ." if i == j else f"{S[i, j]:3d}" for j in range(len(S))))


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else "captures/presses"
    cal = sys.argv[2] if len(sys.argv) > 2 else "captures/calibration-dataset.bin"
    t, L = load_presses(d)
    old = load_cal(cal)

    # drift: in the old dataset, mean of one finger's presses vs mean of the
    # others correlates at X with the same-day FPN; compare today's mean.
    r = json.loads(Path(sorted(glob.glob("captures/dataset-*.json"))[-1]).read_text())
    P = r["presses"]
    DL = np.array([np.log(np.mean([to_img(x) for x in p["frames"]], 0) + 1) for p in P])
    labs = np.array([p["finger"] for p in P])
    for f in sorted(set(labs)):
        print(f"same-day baseline: {f:12s} mean vs other fingers' mean: "
              f"corr={corr(DL[labs == f].mean(0), DL[labs != f].mean(0)):.3f}")
    print(f"today (all {len(L)} presses) mean vs stored calibration:   corr={corr(L.mean(0), old):.3f}")

    kp, S = scores(L, old)
    show("stored calibration (dataset day)", kp, S, t)
    np.save(Path(d) / "scores-oldcal.npy", S)


if __name__ == "__main__":
    main()
