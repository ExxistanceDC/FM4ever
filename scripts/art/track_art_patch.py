"""track_art_patch.py - the player's repaints of FM3 art as patches over FM3's own pixels.

FM4ever Setup ships no FM3 art. A repaint (data\\art\\fm3tracks\\<env>\\replacements\\_0x<id>.png, drawn over
FM3's texture) ships as a patch that holds only what the player changed; the build puts it over the texture
exported from the player's own FM3 files (fm3env.py ensure_art) and gets the player's PNG back, pixel for pixel.

    python track_art_patch.py make <base.png> <result.png> <patch dir> <name>
    python track_art_patch.py apply <base.png> <patch dir> <name> <out.png>

A patch, per image <name> (the replacement's file name without .png):
  <name>.select.png   8-bit grey: two bits per channel (R bits 0-1, G 2-3, B 4-5, A 6-7):
                      0 FM3's value kept, 1 FM3's value + a small step, 2 the player's value
  <name>.values.png   the image's own mode (RGB / RGBA): per channel the step + 128 (selector 1), the player's
                      value (selector 2), 0 (selector 0)
  and its line in the folder's patches.json: mode, size, the SHA-1 of the base's RGBA pixels and of the result's
  pixels (both checked when it is applied).
A channel that differs from FM3's by at most NEAR (Photoshop's alpha rounded by one, a re-saved edge) is a step,
which shows nothing of FM3's picture; a channel the player painted is the player's value. Unchanged pixels hold
nothing. So the patch is the player's paint and some faint steps: no FM3 picture can be read from it.
numpy + PIL only.
"""
import hashlib
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image

NEAR = 8
KEEP, STEP, VALUE = 0, 1, 2
INDEX = "patches.json"


def sha1(a):
    return hashlib.sha1(np.ascontiguousarray(a).tobytes()).hexdigest()


def make(base, result):
    """base: H x W x 4 uint8 (FM3's pixels, RGBA); result: the player's image (PIL, RGB or RGBA, base's size).
    Returns (values image, select image, meta)."""
    mode = result.mode if result.mode in ("RGB", "RGBA") else "RGBA"
    r = np.asarray(result.convert(mode))
    n = len(mode)
    if r.shape[:2] != base.shape[:2]:
        raise ValueError(f"{result.size[0]}x{result.size[1]}, FM3's {base.shape[1]}x{base.shape[0]}: not a pixel patch")
    d = r.astype(np.int16) - base[..., :n].astype(np.int16)
    sel = np.where(d == 0, KEEP, np.where(np.abs(d) <= NEAR, STEP, VALUE)).astype(np.uint8)
    values = np.where(sel == STEP, d + 128, np.where(sel == VALUE, r, 0)).astype(np.uint8)
    packed = np.zeros(r.shape[:2], np.uint8)
    for c in range(n):
        packed |= sel[..., c] << (2 * c)
    meta = {"mode": mode, "size": [r.shape[1], r.shape[0]], "base_sha1": sha1(base), "sha1": sha1(r),
            "pixels": int((sel != KEEP).any(axis=2).sum()), "painted": int((sel == VALUE).any(axis=2).sum())}
    return Image.fromarray(values, mode), Image.fromarray(packed, "L"), meta


def apply(base, values, select, meta):
    """The player's image (PIL, meta's mode) from FM3's pixels `base` (H x W x 4 uint8) and a patch."""
    if sha1(base) != meta["base_sha1"]:
        raise ValueError("FM3's texture under the patch is not the one it was made on")
    mode = meta["mode"]
    n = len(mode)
    v = np.asarray(values.convert(mode)).astype(np.int16)
    s = np.asarray(select.convert("L"))
    b = base[..., :n].astype(np.int16)
    out = b.copy()
    for c in range(n):
        sc = (s >> (2 * c)) & 3
        out[..., c] = np.where(sc == STEP, b[..., c] + v[..., c] - 128, np.where(sc == VALUE, v[..., c], b[..., c]))
    out = out.astype(np.uint8)
    if sha1(out) != meta["sha1"]:
        raise ValueError("the patched image is not the player's")
    return Image.fromarray(out, mode)


def _save(img, path):
    """PNG written only when its pixels or size changed (an unchanged patch keeps its file and time)."""
    path = Path(path)
    if path.is_file():
        old = Image.open(path)
        if old.mode == img.mode and old.size == img.size and old.tobytes() == img.tobytes():
            return False
    path.parent.mkdir(parents=True, exist_ok=True)
    img.save(path)
    return True


def write(pdir, name, base, result, extra=None):
    """The patch of `result` over `base` into pdir (<name>.values.png, <name>.select.png); returns its meta (for
    patches.json). The patch is applied once here and must give `result` back."""
    values, select, meta = make(base, result)
    if extra:
        meta.update(extra)
    back = apply(base, values, select, meta)
    if back.tobytes() != result.convert(meta["mode"]).tobytes():
        raise ValueError(f"{name}: the patch does not give the image back")
    _save(values, Path(pdir) / f"{name}.values.png")
    _save(select, Path(pdir) / f"{name}.select.png")
    return meta


def read(pdir, name, base, meta):
    pdir = Path(pdir)
    return apply(base, Image.open(pdir / f"{name}.values.png"), Image.open(pdir / f"{name}.select.png"), meta)


def load_index(pdir):
    p = Path(pdir) / INDEX
    return json.loads(p.read_text(encoding="utf-8")) if p.is_file() else {}


def save_index(pdir, index):
    p = Path(pdir) / INDEX
    text = json.dumps(index, indent=1, sort_keys=True) + "\n"
    if not p.is_file() or p.read_text(encoding="utf-8") != text:
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text, encoding="utf-8", newline="\n")


def main(argv):
    if len(argv) == 5 and argv[0] == "make":
        base = np.asarray(Image.open(argv[1]).convert("RGBA"))
        meta = write(argv[3], argv[4], base, Image.open(argv[2]))
        index = load_index(argv[3])
        index[argv[4]] = meta
        save_index(argv[3], index)
        print(f"{argv[4]}: {meta['pixels']} pixels differ from the base, {meta['painted']} painted")
        return 0
    if len(argv) == 5 and argv[0] == "apply":
        base = np.asarray(Image.open(argv[1]).convert("RGBA"))
        read(argv[2], argv[3], base, load_index(argv[2])[argv[3]]).save(argv[4])
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
