"""sign_patch.py - a picture as a lossless patch over a plain resample of the player's own texture.

FM4ever Setup ships none of FM1's pixels. FM1's signs at twice the size (Real-ESRGAN's pictures, not run on the player's
PC: its output differs per machine) ship as residuals: picture - baseline, modulo
256 per channel, where the baseline is FM1's texture from the player's own disc resized with Pillow's BICUBIC, 2x for the
signs, 4x for the brake boards' sheets (alpha: nearest). baseline + patch gives the picture back, pixel for pixel. Alone a patch holds no colours or fills, only
a high-pass sketch of the sign's edges (the player accepted that).

A sheet with a part drawn from scratch (the brake boards' left halves, FM4ever's own drawing) keeps that part as it is:
`keep` columns from the left hold the picture itself, the rest the residual.

numpy + PIL only.
"""
import hashlib
from pathlib import Path

import numpy as np
from PIL import Image

INDEX = "patches.json"


def sha1(a):
    return hashlib.sha1(np.ascontiguousarray(a).tobytes()).hexdigest()


def resample(rgb, alpha, factor=2):
    """The baseline: RGB (h, w, 3) and alpha (h, w) uint8 at `factor` times the size as RGBA uint8; alpha 0 / 255."""
    h, w = rgb.shape[:2]
    big = np.asarray(Image.fromarray(rgb).resize((factor * w, factor * h), Image.BICUBIC))
    a = np.asarray(Image.fromarray(np.uint8(np.asarray(alpha) >= 128) * 255).resize((factor * w, factor * h), Image.NEAREST))
    return np.dstack([big, np.where(a > 0, 255, 0).astype(np.uint8)])


def make(picture, base, keep=0):
    """The patch of `picture` over `base` (same shape, uint8), as an array: RGB when the alpha needs no change."""
    if picture.shape != base.shape:
        raise ValueError(f"{picture.shape} over {base.shape}: not a pixel patch")
    res = (picture.astype(np.int16) - base.astype(np.int16)).astype(np.uint8)
    if keep:
        res[:, :keep] = picture[:, :keep]
    if res.shape[2] == 4 and not res[..., 3].any():
        res = res[..., :3]
    return res


def apply(base, patch, keep=0):
    """`base` (uint8) + the patch: the picture, the same shape as `base`."""
    res = np.asarray(patch)
    if res.ndim == 3 and res.shape[2] == 3 and base.shape[2] == 4:
        res = np.dstack([res, np.zeros(res.shape[:2], np.uint8)])
    if res.shape != base.shape:
        raise ValueError(f"a {res.shape} patch over {base.shape}")
    out = (base.astype(np.int16) + res.astype(np.int16)).astype(np.uint8)
    if keep:
        out[:, :keep] = res[:, :keep]
    return out


def save(res, path):
    """The patch as an optimized PNG, written only when its pixels changed (an unchanged patch keeps its file and time)."""
    path = Path(path)
    if path.is_file():
        old = np.asarray(Image.open(path))
        if old.shape == res.shape and (old == res).all():
            return False
    path.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray(res).save(path, "PNG", optimize=True)
    return True


def load(path):
    return np.asarray(Image.open(path))
