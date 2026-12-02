"""Frame preprocessing for the 521d (64 cols x 80 rows, 1-px dead border).

Pipeline: flat-field against the clear-mode reference (removes per-pixel gain
FPN), then local contrast normalisation (removes pressure/illumination drift).
"""

import numpy as np
from scipy import ndimage

ROWS, COLS = 80, 64


def to_img(frame):
    return np.asarray(frame, float).reshape(ROWS, COLS)[1:-1, 1:-1]


def flatfield(frames, clear_refs):
    f = np.mean([to_img(x) for x in frames], axis=0)
    c = np.mean([to_img(x) for x in clear_refs], axis=0)
    return f / np.maximum(c, 1.0)


def rowcol(frames):
    f = np.mean([to_img(x) for x in frames], axis=0)
    f = f - f.mean(0, keepdims=True)
    return f - f.mean(1, keepdims=True)


def normalise(img, sigma=4.0):
    """Local mean/variance normalisation -> float image, ridges dark-ish."""
    m = ndimage.gaussian_filter(img, sigma)
    d = img - m
    s = np.sqrt(ndimage.gaussian_filter(d * d, sigma)) + 1e-6
    return d / s


def to_u8(img, lo_pct=1, hi_pct=99):
    lo, hi = np.percentile(img, lo_pct), np.percentile(img, hi_pct)
    return np.clip((img - lo) / (hi - lo + 1e-9) * 255, 0, 255).astype(np.uint8)


def preprocess(frames, clear_refs, upscale=2):
    img = normalise(flatfield(frames, clear_refs))
    img = ndimage.gaussian_filter(img, 0.7)
    if upscale > 1:
        img = ndimage.zoom(img, upscale, order=3)
    return to_u8(img)
