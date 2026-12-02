#!/usr/bin/env python3
"""Offline matcher feasibility on a collect_dataset.py capture.

FPN model: per-pixel fixed pattern = mean log-frame over many presses. For a
fair test, each finger's FPN estimate uses only the OTHER fingers' presses.

Matchers:
  sift  - SIFT + ratio test + RANSAC partial-affine; score = inlier count
  corr  - rotation search (+-30 deg) x normalised cross-correlation peak

  uv run --with numpy --with scipy --with opencv-python-headless \
      analysis/eval_matcher.py [captures/dataset-X.json]
"""

import glob
import itertools
import json
import sys
from pathlib import Path

import cv2
import numpy as np
from scipy import ndimage

sys.path.insert(0, str(Path(__file__).parent))
from preprocess import normalise, to_img, to_u8  # noqa: E402


def load(path):
    r = json.loads(Path(path).read_text())
    P = r["presses"]
    L = np.array([np.log(np.mean([to_img(x) for x in p["frames"]], 0) + 1) for p in P])
    labels = [p["finger"] for p in P]
    imgs = []
    for i, lab in enumerate(labels):
        others = [j for j, l2 in enumerate(labels) if l2 != lab]
        imgs.append(normalise(L[i] - L[others].mean(0)))
    return labels, imgs


SIFT = cv2.SIFT_create(contrastThreshold=0.01, edgeThreshold=20)
BF = cv2.BFMatcher(cv2.NORM_L2)


def sift_feats(img):
    u8 = to_u8(ndimage.zoom(ndimage.gaussian_filter(img, 0.7), 3, order=3))
    return SIFT.detectAndCompute(u8, None)


def sift_score(fa, fb):
    (ka, da), (kb, db) = fa, fb
    if da is None or db is None or len(ka) < 3 or len(kb) < 3:
        return 0
    good = [m for m, n in BF.knnMatch(da, db, k=2) if m.distance < 0.8 * n.distance]
    if len(good) < 3:
        return 0
    src = np.float32([ka[m.queryIdx].pt for m in good])
    dst = np.float32([kb[m.trainIdx].pt for m in good])
    M, inl = cv2.estimateAffinePartial2D(src, dst, method=cv2.RANSAC,
                                          ransacReprojThreshold=6.0)
    if M is None:
        return 0
    scale = np.hypot(M[0, 0], M[1, 0])
    if not 0.85 < scale < 1.15:  # same sensor: no scale change
        return 0
    return int(inl.sum())


def corr_score(a, b, min_overlap=0.35):
    best = 0.0
    h, w = a.shape
    for ang in range(-30, 31, 5):
        rb = ndimage.rotate(b, ang, reshape=False, order=1, mode="constant", cval=np.nan)
        valid = ~np.isnan(rb)
        rb = np.nan_to_num(rb)
        # FFT cross-correlation, normalised by overlap
        pad = (2 * h, 2 * w)
        fa = np.fft.rfft2(a, pad)
        num = np.fft.irfft2(fa * np.conj(np.fft.rfft2(rb, pad)), pad)
        ov = np.fft.irfft2(np.fft.rfft2(np.ones_like(a), pad) *
                           np.conj(np.fft.rfft2(valid.astype(float), pad)), pad)
        ov = np.round(ov)
        ok = ov >= min_overlap * h * w
        if ok.any():
            best = max(best, float((num[ok] / ov[ok]).max()))
    return best


def report(name, labels, scores):
    gen, imp = [], []
    for (i, j), s in scores.items():
        (gen if labels[i] == labels[j] else imp).append(s)
    gen, imp = np.array(gen), np.array(imp)
    print(f"\n== {name}: genuine n={len(gen)} impostor n={len(imp)}")
    print(f"   genuine  pctl 5/25/50: {np.percentile(gen, [5, 25, 50]).round(3)}")
    print(f"   impostor max / 99 / 95: {imp.max():.3f} / "
          f"{np.percentile(imp, 99):.3f} / {np.percentile(imp, 95):.3f}")
    thr = imp.max()
    print(f"   at threshold > impostor max ({thr:.3f}): FRR(pairwise) = "
          f"{(gen <= thr).mean() * 100:.1f}%")
    # verify vs a 9-press enrolled template: accept if best of N enrolled > thr
    fr = []
    for i in range(len(labels)):
        enr = [s for (a, b), s in scores.items()
               if i in (a, b) and labels[a] == labels[b]]
        fr.append(max(enr) <= thr)
    print(f"   FRR vs best-of-9 enrolled template at that threshold: "
          f"{np.mean(fr) * 100:.1f}%")
    return gen, imp


def main() -> int:
    path = sys.argv[1] if len(sys.argv) > 1 else sorted(glob.glob("captures/dataset-*.json"))[-1]
    labels, imgs = load(path)
    pairs = list(itertools.combinations(range(len(imgs)), 2))
    feats = [sift_feats(x) for x in imgs]
    print("SIFT keypoints per image:", [len(f[0]) for f in feats])
    report("sift (RANSAC inliers)", labels,
           {(i, j): max(sift_score(feats[i], feats[j]), sift_score(feats[j], feats[i]))
            for i, j in pairs})
    report("corr (rotation x NCC)", labels,
           {(i, j): corr_score(imgs[i], imgs[j]) for i, j in pairs})
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
