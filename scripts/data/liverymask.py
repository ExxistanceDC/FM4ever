#!/usr/bin/env python3
"""Livery masks (vinyl sides) for a car port, made from the car's own body.

    python liverymask.py build <cars dir> [<cars dir> ...] [--out DIR] [--jobs N]
                                         each car's liverymasks\\ (masks.xml + one picture per side), in place
                                         or into --out\\<media>\\; cars side by side (--jobs, default the cores)
    python liverymask.py compare <cars dir> <masks dir>
                                         the generated masks against a set made by hand (an FM4 car's own):
                                         rectangles and how much of each side's mask they share
    python liverymask.py selftest [rounds]
                                         the C (setup\\native\\fm4livery.c) against this Python on random inputs

<cars dir> is a car's media folder in FM4's form (<media>.carbin, <media>_lod0.carbin), e.g. a build's
stage\\media\\cars\\<media>.

How FM4 uses the masks (own analysis, FM4's disc cars):
  - FM4 draws each side's vinyls flat into the body sheet's UV0 layout, inside that side's rectangle and mask, so a
    car whose painted triangles are laid out as flat views (left / right side, top, front, back, a wing) takes
    vinyls when the masks describe where each view lies. Every FM4 disc car's layout is such a set of orthographic
    projections (fit error 0 on the 1971 Hemi 'Cuda, 184 canvas units per metre).
  - masks.xml: per side, valid, the rectangle (left / right / top / bottom in canvas units: column = 512 + x,
    row = 512 - y on a 1024 canvas; top is the smaller y) and its centre (xorigin / yorigin), the axes (the model
    axis that grows along canvas +x / +y, z counted toward the front) and a display rotation. All 313 disc cars
    use one set for almost every side (front -x +y 0, back +x +y 0, top -z +x 0, left -z +y 0, right -z -y 180,
    wing -z +x 90).
  - <side>.tga: 1024 x 1024, 32-bit run-length TGA, bottom-up; RGB white over the side's rectangle, alpha 255 where
    the side's vinyls may draw (FM4's are hand-drawn outlines of the painted panels; texels outside the alpha are
    never drawn even inside the rectangle). Runs of at most 127, no run across a row, no footer.

What this makes, from the car's own geometry:
  - the painted triangles (PAINT) of both model files, every LOD, each given the view whose projection its UV0
    follows (a fit of its 3D edges to its UV edges against each view's axes, VIEWS); triangles that fit no view
    take their chart's majority (charts = triangles joined by shared vertices), and charts with no fitting triangle
    the view whose texels they lie on;
  - per view, the texels its triangles cover, grown by DILATE texels into free texels (never onto another view's
    triangles nor onto a texel two views grow into), less every texel that a triangle of a material reading the
    car's sheet (SHEET_MATERIALS: badges, emblems, trim) samples - so vinyls stay off glass, lamps, grilles, badges
    and chrome as on FM4's own cars (those materials lie on texels outside the painted charts or on their own
    textures);
  - the rectangle = the box of that mask; the axes and rotation FM4's standard set (a view laid out otherwise is
    left out and reported).

The rasteriser, the masks and the TGA writer have a C twin (fm4livery.c in the fm4native library, bound here
through ctypes); this Python stays the reference and the fallback, and both give the same bytes. FM4_LIVERY_PURE
skips the C; FM4_LIVERY_CHECK=1 runs both and stops on any difference.
"""
import argparse
import math
import os
import re
import struct
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import carbin  # noqa: E402
import hzmodelfix  # noqa: E402

SIZE = 1024
DILATE = 2                   # texels a view's mask grows past its triangles (bilinear and mip footprint at 1024)
NATIVE_VERSION = 1
CHECK = bool(os.environ.get("FM4_LIVERY_CHECK"))

# FM4's painted materials: the ones whose UV0 lies inside FM4's own masks (45 disc cars, every 7th,
# body 0.96, body_2 0.93, body_3 1.00, headlight_paint 1.00 of their texels inside the masks' alpha).
PAINT = {"body", "body_2", "body_3", "headlight_paint"}
# Materials that read the car's sheet over UV0 and that FM4's masks keep vinyls off (the same survey: share of their
# texels inside the masks emblem 0.001, misc 0.001, interior 0.003, liverybadge 0.007, matte_colors 0.010,
# bottom 0.023, badge 0.029, defrost_lines 0, weatherstrip 0, badge_chrome 0, plastic2 0.108, frame 0.167 - FM4's
# outlines are coarse). The other materials (glass, lamps, rims, tyres, chrome, black, carbon_fiber, ...) overlap
# the masks at random (0.25-0.57): they read textures of their own, so their UV0 says nothing about the sheet.
SHEET_MATERIALS = {"emblem", "misc", "interior", "liverybadge", "matte_colors", "bottom", "badge", "badge_chrome",
                   "defrost_lines", "weatherstrip", "plastic2", "frame"}
# a trim triangle covering this many times the paint's texels per square metre or more is a sliver (a mapping left
# over, too thin to see), not a part sampling the paint's texels
SLIVER_DENSITY = 64.0

# side, file name, canvas (x, y) per carbin model axis (x, y, z) - the projection the view's charts follow
# (FM4's 1971 Hemi 'Cuda: top x = +z, y = +x; left x = +z, y = +y at x < 0; right x = +z, y = -y; front x = -x,
# y = +y at z < 0; back x = +x, y = +y) - and the axes / rotation FM4's masks.xml gives such a view (masks.xml counts
# z the other way: its -z is the carbin's +z).
VIEWS = (
    ("Front", "front", ((-1, 0, 0), (0, 1, 0)), "-x", "+y", "0"),
    ("Back", "back", ((1, 0, 0), (0, 1, 0)), "+x", "+y", "0"),
    ("Top", "top", ((0, 0, 1), (1, 0, 0)), "-z", "+x", "0"),
    ("Left", "left", ((0, 0, 1), (0, 1, 0)), "-z", "+y", "0"),
    ("Right", "right", ((0, 0, 1), (0, -1, 0)), "-z", "-y", "180"),
    ("Wing", "wing", ((0, 0, 1), (1, 0, 0)), "-z", "+x", "90"),
)
WING = 5
TOP = 2
# the side of the car a view's triangles lie on: (model axis, sign) - front z < 0, back z > 0, left x < 0, right x > 0
# (a coarse LOD's mirrored bumper can follow the opposite view's axes)
SIDE_OF_CAR = {0: (2, -1), 1: (2, 1), 3: (0, -1), 4: (0, 1)}
TRIM_BIT = 6
FIT_RESIDUAL = 0.15          # a triangle fits a view when its UV edges are this close to the view's projection
FIT_SCALE = 0.2              # ... at the layout's own texels per metre, within this share
FIT_FACING = 0.2             # ... and its face is turned at least this much toward the view
PROJECTION_TOLERANCE = 4.0   # canvas units a LOD0 / LOD1 corner may lie off its view's projection
DISPLACED_RESIDUAL = 0.3     # assign(displaced=True): a left-out chart joins a view when its triangles fit its axes so,
DISPLACED_SCALE = 0.15       # ... at the layout's scale within this share,
DISPLACED_MIN_TEXELS = 200   # ... and it covers at least this many texels


# ---------------------------------------------------------------------------------------------------- C binding --

_lib = None


def lib():
    """The bound C library (fm4native's fm4livery), or None."""
    global _lib
    if _lib is None:
        _lib = False
        import fzip
        native = None if os.environ.get("FM4_LIVERY_PURE") else fzip.load_native()
        if native is not None:
            import ctypes as C
            try:
                native.fm4livery_version.restype = C.c_int
                native.fm4livery_version.argtypes = []
                if native.fm4livery_version() == NATIVE_VERSION:
                    p, i, i64 = C.c_void_p, C.c_int, C.c_int64
                    native.fm4livery_raster.restype = C.c_int
                    native.fm4livery_raster.argtypes = [p, p, i64, i, p]
                    native.fm4livery_masks.restype = C.c_int
                    native.fm4livery_masks.argtypes = [p, i, i, p, p]
                    native.fm4livery_tga.restype = i64
                    native.fm4livery_tga.argtypes = [p, p, i, p, i64]
                    _lib = native
            except AttributeError:
                pass
    return _lib or None


def _buf(a):
    import ctypes
    return a.ctypes.data_as(ctypes.c_void_p)


# ------------------------------------------------------------------------------------------------- the rasteriser --

def raster_py(corners, bits, size, out):
    """OR bits[i] into every texel of `out` (size x size, uint8) whose centre lies inside triangle i (corners: (n, 6)
    float64, x0 y0 x1 y1 x2 y2 in texels; edges included; corners in either winding; zero-area triangles skipped)."""
    for k in range(len(corners)):
        x0, y0, x1, y1, x2, y2 = (float(v) for v in corners[k])
        area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0)
        if area == 0.0 or area != area:
            continue
        if area < 0.0:
            x1, y1, x2, y2 = x2, y2, x1, y1
        lo_x, hi_x = min(x0, x1, x2), max(x0, x1, x2)
        lo_y, hi_y = min(y0, y1, y2), max(y0, y1, y2)
        i0 = max(0, math.ceil(lo_x - 0.5))
        i1 = min(size - 1, math.floor(hi_x - 0.5))
        j0 = max(0, math.ceil(lo_y - 0.5))
        j1 = min(size - 1, math.floor(hi_y - 0.5))
        if i0 > i1 or j0 > j1:
            continue
        px = np.arange(i0, i1 + 1, dtype=np.float64)[None, :] + 0.5
        py = np.arange(j0, j1 + 1, dtype=np.float64)[:, None] + 0.5
        e0 = (x1 - x0) * (py - y0) - (y1 - y0) * (px - x0)
        e1 = (x2 - x1) * (py - y1) - (y2 - y1) * (px - x1)
        e2 = (x0 - x2) * (py - y2) - (y0 - y2) * (px - x2)
        inside = (e0 >= 0.0) & (e1 >= 0.0) & (e2 >= 0.0)
        if inside.any():
            sub = out[j0:j1 + 1, i0:i1 + 1]
            sub[inside] |= np.uint8(bits[k])


def raster(corners, bits, size=SIZE, out=None):
    corners = np.ascontiguousarray(corners, np.float64).reshape(-1, 6)
    bits = np.ascontiguousarray(bits, np.uint8)
    if out is None:
        out = np.zeros((size, size), np.uint8)
    L = lib()
    if L is not None:
        mine = out.copy() if CHECK else None
        if L.fm4livery_raster(_buf(corners), _buf(bits), len(corners), size, _buf(out)) != 0:
            raise RuntimeError("fm4livery_raster refused its input")
        if CHECK:
            raster_py(corners, bits, size, mine)
            if not np.array_equal(mine, out):
                raise RuntimeError("fm4livery_raster differs from raster_py")
        return out
    raster_py(corners, bits, size, out)
    return out


def _dilate(m, r):
    """m grown by r texels (a square neighbourhood), within the picture."""
    out = m.copy()
    h, w = m.shape
    for dy in range(-r, r + 1):
        for dx in range(-r, r + 1):
            if dx == 0 and dy == 0:
                continue
            ys, yd = (slice(0, h - dy), slice(dy, h)) if dy >= 0 else (slice(-dy, h), slice(0, h + dy))
            xs, xd = (slice(0, w - dx), slice(dx, w)) if dx >= 0 else (slice(-dx, w), slice(0, w + dx))
            out[yd, xd] |= m[ys, xs]
    return out


def masks_py(cov, dilate):
    """cov: (size, size) uint8, bit v = view v's triangles, bit 6 = sheet trim. Returns (alpha (6, size, size) uint8
    0 / 255, rects (6, 4) int32 col0 row0 col1 row1 inclusive, -1 when empty)."""
    size = cov.shape[0]
    trim = (cov & (1 << TRIM_BIT)) != 0
    raw = [(cov & (1 << v)) != 0 for v in range(6)]
    cand = []
    for v in range(6):
        other = np.zeros_like(trim)
        for o in range(6):
            if o != v:
                other |= raw[o]
        cand.append(_dilate(raw[v], dilate) & ~other & ~trim)
    count = np.zeros(cov.shape, np.uint8)
    for v in range(6):
        count += cand[v]
    alpha = np.zeros((6, size, size), np.uint8)
    rects = np.full((6, 4), -1, np.int32)
    for v in range(6):
        final = (raw[v] & ~trim) | (cand[v] & (count < 2))
        alpha[v][final] = 255
        if final.any():
            ys, xs = np.nonzero(final)
            rects[v] = (xs.min(), ys.min(), xs.max(), ys.max())
    return alpha, rects


def masks(cov, dilate=DILATE):
    cov = np.ascontiguousarray(cov, np.uint8)
    size = cov.shape[0]
    L = lib()
    if L is not None:
        alpha = np.zeros((6, size, size), np.uint8)
        rects = np.zeros((6, 4), np.int32)
        if L.fm4livery_masks(_buf(cov), size, dilate, _buf(alpha), _buf(rects)) != 0:
            raise RuntimeError("fm4livery_masks refused its input")
        if CHECK:
            a2, r2 = masks_py(cov, dilate)
            if not (np.array_equal(a2, alpha) and np.array_equal(r2, rects)):
                raise RuntimeError("fm4livery_masks differs from masks_py")
        return alpha, rects
    return masks_py(cov, dilate)


def tga_py(alpha, rect):
    """FM4's mask picture: 32-bit run-length TGA, bottom-up, BGRA; white over the rectangle (rect: col0 row0 col1
    row1, inclusive; -1 = none), alpha 255 where `alpha` is set (inside the rectangle). Runs of at most 127 pixels,
    raw packets of at most 128, none across a row."""
    size = alpha.shape[0]
    out = bytearray(bytes([0, 0, 10, 0, 0, 0, 0, 0, 0, 0, 0, 0]) + struct.pack("<HH", size, size) + bytes([32, 0]))
    c0, r0, c1, r1 = (int(v) for v in rect)
    for fr in range(size):
        row = size - 1 - fr
        px = [0] * size
        if r0 <= row <= r1:
            a = alpha[row]
            for col in range(c0, c1 + 1):
                px[col] = 0xFFFFFF00 | (0xFF if a[col] else 0)    # B G R A as one number, A in the low byte
        x = 0
        while x < size:
            n = 1
            while x + n < size and n < 127 and px[x + n] == px[x]:
                n += 1
            if n >= 2:
                out.append(0x80 | (n - 1))
                out += _bgra(px[x])
                x += n
                continue
            s = x
            x += 1
            while x < size and x - s < 128 and not (x + 1 < size and px[x + 1] == px[x]):
                x += 1
            out.append(x - s - 1)
            for k in range(s, x):
                out += _bgra(px[k])
    return bytes(out)


def _bgra(v):
    return bytes(((v >> 24) & 0xFF, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF))


def tga(alpha, rect):
    alpha = np.ascontiguousarray(alpha, np.uint8)
    rect = np.ascontiguousarray(rect, np.int32)
    L = lib()
    if L is not None:
        size = alpha.shape[0]
        cap = 18 + size * (size // 128 + 1) * 5 + size * size * 4
        out = np.zeros(cap, np.uint8)
        n = L.fm4livery_tga(_buf(alpha), _buf(rect), size, _buf(out), cap)
        if n <= 0:
            raise RuntimeError("fm4livery_tga refused its input")
        data = out[:n].tobytes()
        if CHECK and data != tga_py(alpha, rect):
            raise RuntimeError("fm4livery_tga differs from tga_py")
        return data
    return tga_py(alpha, rect)


# --------------------------------------------------------------------------------------------- the car's triangles --

class Tris:
    """The triangles of a car's two model files (every LOD): positions P (n, 3, 3) in model space, UV0 (n, 3, 2),
    material class (1 paint, 2 sheet trim), chart key per corner (a vertex id unique over the files), the part's name
    index and whether the part is a wing."""

    def __init__(self):
        self.P, self.UV, self.cls, self.keys, self.wing, self.lod, self.part = [], [], [], [], [], [], []
        self.part_names = []
        self.next_key = 0

    def add_file(self, path):
        c = carbin.Carbin.parse(Path(path).read_bytes())
        for p in c.model.parts:
            fl = struct.unpack(">9f", p.xform)
            hm = math.sqrt(sum(x * x for x in fl[6:9]))
            wing = p.name.lower().startswith("wing")
            if p.name not in self.part_names:
                self.part_names.append(p.name)
            part = self.part_names.index(p.name)
            for pool, lod0 in ((p.pool_lod0, True), (p.pool_lod, False)):
                if pool.count == 0:
                    continue
                q = np.frombuffer(pool.data, dtype=">i2").reshape(pool.count, pool.stride // 2)
                s = q[:, 3].astype(np.float64) / 32767 * hm / 32767
                pos = np.stack([fl[0] + q[:, 0] * s, fl[1] + q[:, 1] * s, fl[2] + q[:, 2] * s], 1)
                uvraw = np.frombuffer(pool.data, dtype=">u2").reshape(pool.count, pool.stride // 2)[:, 4:6]
                uvraw = uvraw.astype(np.float64)
                for sub in p.subs:
                    if (sub.lod == 0) != lod0:
                        continue
                    mat = sub.material.lower()
                    cls = 1 if mat in PAINT else 2 if mat in SHEET_MATERIALS else 0
                    if not cls:
                        continue
                    tr = struct.unpack(">8f", sub.uvx)
                    uv = np.stack([tr[0] + uvraw[:, 0] / 65535 * tr[1], tr[2] + uvraw[:, 1] / 65535 * tr[3]], 1)
                    t = [t for t in hzmodelfix.tris(sub) if max(t) < pool.count]
                    if not t:
                        continue
                    t = np.array(t, np.int64)
                    self.P.append(pos[t])
                    self.UV.append(uv[t])
                    self.cls.append(np.full(len(t), cls, np.uint8))
                    self.keys.append(t + self.next_key)
                    self.wing.append(np.full(len(t), wing, bool))
                    self.lod.append(np.full(len(t), sub.lod, np.int8))
                    self.part.append(np.full(len(t), part, np.int32))
                self.next_key += pool.count

    def done(self):
        self.P = np.concatenate(self.P) if self.P else np.zeros((0, 3, 3))
        self.UV = np.concatenate(self.UV) if self.UV else np.zeros((0, 3, 2))
        self.cls = np.concatenate(self.cls) if self.cls else np.zeros(0, np.uint8)
        self.keys = np.concatenate(self.keys) if self.keys else np.zeros((0, 3), np.int64)
        self.wing = np.concatenate(self.wing) if self.wing else np.zeros(0, bool)
        self.lod = np.concatenate(self.lod) if self.lod else np.zeros(0, np.int8)
        self.part = np.concatenate(self.part) if self.part else np.zeros(0, np.int32)
        return self


def car_files(cars_dir, media=None):
    cars_dir = Path(cars_dir)
    media = (media or cars_dir.name).lower()
    files = [cars_dir / f"{media}_lod0.carbin", cars_dir / f"{media}.carbin"]
    missing = [str(f) for f in files if not f.is_file()]
    if missing:
        raise SystemExit(f"liverymask: missing {', '.join(missing)}")
    return files


def charts(keys):
    """Chart id per triangle: triangles joined by shared corners (union-find over corner keys)."""
    n = int(keys.max()) + 1 if len(keys) else 0
    parent = list(range(n))

    def find(a):
        while parent[a] != a:
            parent[a] = parent[parent[a]]
            a = parent[a]
        return a
    for a, b, c in keys.tolist():
        ra = find(a)
        rb = find(b)
        if rb != ra:
            parent[rb] = ra
        rc = find(c)
        if rc != ra:
            parent[rc] = ra
    return np.array([find(a) for a in keys[:, 0].tolist()], np.int64)


def fit_views(P, UV):
    """Per triangle: (best view 0..4 or -1, residual, scale (canvas units per metre), facing, the runner-up's
    residual). The view is judged on the triangle's own edges: its UV edges (canvas units, y up) against the view's
    projection of its 3D edges; a view only counts on its own side of the car (SIDE_OF_CAR)."""
    e1 = P[:, 1] - P[:, 0]
    e2 = P[:, 2] - P[:, 0]
    f1 = np.stack([(UV[:, 1, 0] - UV[:, 0, 0]) * SIZE, -(UV[:, 1, 1] - UV[:, 0, 1]) * SIZE], 1)
    f2 = np.stack([(UV[:, 2, 0] - UV[:, 0, 0]) * SIZE, -(UV[:, 2, 1] - UV[:, 0, 1]) * SIZE], 1)
    ff = (f1 * f1).sum(1) + (f2 * f2).sum(1)
    n = np.cross(e1, e2)
    nl = np.linalg.norm(n, axis=1)
    best = np.full(len(P), -1, np.int64)
    best_r = np.full(len(P), np.inf)
    best_s = np.zeros(len(P))
    best_f = np.zeros(len(P))
    second = np.full(len(P), np.inf)
    centre = P.mean(1)
    for v in range(5):
        T = np.array(VIEWS[v][2], np.float64)
        g1 = e1 @ T.T
        g2 = e2 @ T.T
        gg = (g1 * g1).sum(1) + (g2 * g2).sum(1)
        s = np.where(gg > 0, ((f1 * g1).sum(1) + (f2 * g2).sum(1)) / np.where(gg > 0, gg, 1), 0.0)
        d1 = f1 - s[:, None] * g1
        d2 = f2 - s[:, None] * g2
        r = np.sqrt(((d1 * d1).sum(1) + (d2 * d2).sum(1)) / np.where(ff > 0, ff, 1))
        drop = int(np.flatnonzero((np.abs(T).sum(0)) == 0)[0])
        facing = np.abs(n[:, drop]) / np.where(nl > 0, nl, 1)
        side = SIDE_OF_CAR.get(v)
        here = np.ones(len(P), bool) if side is None else (np.sign(centre[:, side[0]]) == side[1])
        valid = (s > 0) & (ff > 0) & here
        r = np.where(valid, r, np.inf)
        ok = r < best_r
        second = np.where(ok, best_r, np.minimum(second, r))
        best = np.where(ok, v, best)
        best_r = np.where(ok, r, best_r)
        best_s = np.where(ok, s, best_s)
        best_f = np.where(ok, facing, best_f)
    return best, best_r, best_s, best_f, second


def _centre_texels(UV):
    """the texel (column, row) under each triangle's UV centroid, inside the picture"""
    c = UV.mean(1) * SIZE
    return (np.clip(np.floor(c[:, 0]), 0, SIZE - 1).astype(np.int64),
            np.clip(np.floor(c[:, 1]), 0, SIZE - 1).astype(np.int64))


def _view_raster(UV, view, idx):
    out = np.zeros((SIZE, SIZE), np.uint8)
    if len(idx):
        raster(UV[idx].reshape(-1, 6) * SIZE, (1 << view[idx]).astype(np.uint8), SIZE, out)
    return out


def _median(a):
    """the median of a 1-D float64 array (the lower middle value for an even count: no averaging)"""
    a = np.sort(a)
    return float(a[(len(a) - 1) // 2])


def _line_fit(a, x):
    """least squares x = k a + c over 1-D arrays: (k, c)"""
    am = float(a.mean())
    xm = float(x.mean())
    da = a - am
    var = float((da * da).sum())
    k = float((da * (x - xm)).sum()) / var if var > 0 else 0.0
    return k, xm - k * am


class Projection:
    """One view's projection: canvas x = sx a + cx, y = sy b + cy, a / b the view's axes of the model position
    (FM4's own layouts use one scale for every view and both axes; Forza Horizon's are within a few per cent of that,
    some squeezed a little in height)."""

    def __init__(self, v, P, X, Y, pick):
        self.v = v
        Tm = np.array(VIEWS[v][2], np.float64)
        self.ta, self.tb = Tm[0], Tm[1]
        a, b = P @ self.ta, P @ self.tb
        da1, da2 = a[:, 1] - a[:, 0], a[:, 2] - a[:, 0]
        db1, db2 = b[:, 1] - b[:, 0], b[:, 2] - b[:, 0]
        dx1, dx2 = X[:, 1] - X[:, 0], X[:, 2] - X[:, 0]
        dy1, dy2 = Y[:, 1] - Y[:, 0], Y[:, 2] - Y[:, 0]
        ga, gb = da1 * da1 + da2 * da2, db1 * db1 + db2 * db2
        ka, kb = pick & (ga > 1e-4), pick & (gb > 1e-4)
        self.sx = _median(((dx1 * da1 + dx2 * da2) / np.where(ga > 0, ga, 1))[ka]) if ka.any() else 0.0
        self.sy = _median(((dy1 * db1 + dy2 * db2) / np.where(gb > 0, gb, 1))[kb]) if kb.any() else 0.0
        self.cx = _median((X.mean(1) - self.sx * a.mean(1))[pick])
        self.cy = _median((Y.mean(1) - self.sy * b.mean(1))[pick])

    def error(self, P, X, Y):
        """per triangle, the largest distance (canvas units) of a corner's UV from the projection of its position"""
        ex = X - (self.sx * (P @ self.ta) + self.cx)
        ey = Y - (self.sy * (P @ self.tb) + self.cy)
        return np.sqrt(ex * ex + ey * ey).max(1)

    def refit(self, P, X, Y, members):
        """least squares over the corners of the member triangles"""
        self.sx, self.cx = _line_fit((P[members] @ self.ta).reshape(-1), X[members].reshape(-1))
        self.sy, self.cy = _line_fit((P[members] @ self.tb).reshape(-1), Y[members].reshape(-1))


def assign(T, report, displaced=False):
    """View per paint triangle (-1: none). Returns (view (n,), scale).

    A view is one projection (Projection). The LOD0 / LOD1 triangles (the hood and other parts have no LOD0) that fit
    a view's axes on their own edges, on their own side of the car, and no second view as well, give each view's
    scales and offset (medians), refined over the triangles whose corners then lie within PROJECTION_TOLERANCE canvas
    units of it. A chart (triangles joined by shared corners) belongs to the view holding most of its area within
    that tolerance, so a panel whose layout bends a little stays whole; a chart with none (parts laid out with a
    view's axes elsewhere on the sheet: mirror caps beside the front, a sill strip inside the side's region) belongs
    to no view, as on FM4's own cars. The coarse LODs (LOD2-5, shapes of the same charts) take the view whose LOD0 /
    LOD1 triangles lie under their centre. Top-view triangles of a part named wing* are the Wing view."""
    paint = np.flatnonzero(T.cls == 1)
    P, UV = T.P[paint], T.UV[paint]
    fine = T.lod[paint] <= 1
    wing = T.wing[paint]
    X = UV[:, :, 0] * SIZE - 512
    Y = 512 - UV[:, :, 1] * SIZE
    uvarea = np.abs((UV[:, 1, 0] - UV[:, 0, 0]) * (UV[:, 2, 1] - UV[:, 0, 1])
                    - (UV[:, 1, 1] - UV[:, 0, 1]) * (UV[:, 2, 0] - UV[:, 0, 0])) * (SIZE * SIZE / 2)
    best, r, s, facing, second = fit_views(P, UV)
    good = fine & (best >= 0) & (r < FIT_RESIDUAL) & (facing > 0.5) & (uvarea > 0.5)
    if not good.any():
        raise SystemExit("liverymask: no painted triangle follows a flat view: the car has no livery layout")
    scale = _median(s[good])
    # a triangle two views fit alike (a 45-degree slope between the side and the top) gives no estimate
    conf = (fine & (best >= 0) & (r < FIT_RESIDUAL) & (second >= FIT_RESIDUAL) & (np.abs(s / scale - 1) < FIT_SCALE)
            & (facing > FIT_FACING) & (uvarea > 0))
    centre = P.mean(1)
    projections = {}
    err = np.full((6, len(paint)), np.inf)
    for v in range(6):
        allowed = fine & (uvarea > 0)
        side = SIDE_OF_CAR.get(v)
        if side is not None:
            allowed &= np.sign(centre[:, side[0]]) == side[1]
        if v == WING:
            allowed &= wing
        elif v == TOP:
            allowed &= ~wing
        pick = conf & allowed & (best == (TOP if v == WING else v))
        if pick.sum() < 3:
            continue
        pr = Projection(v, P, X, Y, pick)
        for _ in range(2):
            e = pr.error(P, X, Y)
            members = allowed & (e < PROJECTION_TOLERANCE)
            if members.sum() < 3:
                break
            pr.refit(P, X, Y, members)
        projections[v] = pr
        err[v] = np.where(allowed, pr.error(P, X, Y), np.inf)
    member_view = np.argmin(err, 0)
    member = err[member_view, np.arange(len(paint))] < PROJECTION_TOLERANCE
    # charts: the view holding most of a chart's area within the tolerance
    ch = charts(T.keys[paint])
    votes = {}
    for c, v, a in zip(ch[member].tolist(), member_view[member].tolist(), uvarea[member].tolist()):
        d = votes.setdefault(c, {})
        d[v] = d.get(v, 0.0) + a
    major = {c: max(sorted(d), key=lambda k: d[k]) for c, d in votes.items()}
    view = np.array([major.get(c, -1) for c in ch.tolist()], np.int64)
    view = np.where(fine & (uvarea > 0), view, -1)
    # ... on its own side of the car (a chart spanning both sides keeps each half to its side's view)
    for v, (axis, sign) in SIDE_OF_CAR.items():
        view = np.where((view == v) & (np.sign(centre[:, axis]) != sign), -1, view)
    displaced_n = 0
    if displaced:
        # per-car choice (registry flag livery-masks-displaced): a chart left out that follows one view's axes at the
        # layout's scale (80 % of its area), laid out elsewhere on the sheet, joins that view where it lies - the
        # 'Cuda's body-colour bumper bars, below its front and back views
        inside = np.all((UV >= 0) & (UV <= 1), axis=(1, 2))
        fits = (best >= 0) & (r < DISPLACED_RESIDUAL) & (np.abs(s / scale - 1) < DISPLACED_SCALE)
        free = fine & (view < 0) & (uvarea > 0) & inside
        area_of, fit_of = {}, {}
        for c, v, a, f in zip(ch[free].tolist(), best[free].tolist(), uvarea[free].tolist(), fits[free].tolist()):
            area_of[c] = area_of.get(c, 0.0) + a
            if f:
                d = fit_of.setdefault(c, {})
                d[v] = d.get(v, 0.0) + a
        join = {}
        for c, a in area_of.items():
            d = fit_of.get(c)
            if a >= DISPLACED_MIN_TEXELS and d:
                v = max(sorted(d), key=lambda k: d[k])
                if d[v] >= 0.8 * a:
                    join[c] = v
        if join:
            jv = np.array([join.get(c, -1) for c in ch.tolist()], np.int64)
            add = free & (jv >= 0)
            for v, (axis, sign) in SIDE_OF_CAR.items():
                add &= ~((jv == v) & (np.sign(centre[:, axis]) != sign))
            view = np.where(add, jv, view)
            displaced_n = int(add.sum())
    # the coarse LODs: the view of the LOD0 / LOD1 triangles under their centre (one view only)
    col, row = _centre_texels(UV)
    fine_cov = _view_raster(UV, view, np.flatnonzero(fine & (view >= 0)))
    grown = np.zeros_like(fine_cov)
    for v in range(6):
        grown |= np.where(_dilate((fine_cov & (1 << v)) != 0, DILATE), np.uint8(1 << v), np.uint8(0))
    g = grown[row, col]
    one = (g != 0) & ((g & (g - 1)) == 0)
    lowbit = np.zeros(len(g), np.int64)
    for v in range(6):
        lowbit = np.where(g == (1 << v), v, lowbit)
    coarse = ~fine & (uvarea > 0)
    view = np.where(coarse, np.where(one, lowbit, -1), view)
    out = np.full(len(T.cls), -1, np.int64)
    out[paint] = view
    report.append(f"painted triangles {len(paint)} ({int(fine.sum())} at LOD0 / LOD1), about {scale:.1f} canvas units per "
                  f"metre" + (f"; {displaced_n} LOD0 / LOD1 triangles of charts laid out apart joined their side "
                              f"(livery-masks-displaced)" if displaced else ""))
    nofit = (view < 0) & (uvarea > 0)
    report.append(f"  on a view: LOD0 / LOD1 {int((fine & (view >= 0)).sum())} (within {PROJECTION_TOLERANCE:g} units of "
                  f"its projection {int((fine & member & (view == member_view)).sum())}), coarse "
                  f"{int((~fine & (view >= 0)).sum())}; on none (no vinyl): LOD0 / LOD1 {int((fine & nofit).sum())} "
                  f"triangles {uvarea[fine & nofit].sum():.0f} texels, coarse {int((~fine & nofit).sum())}")
    for v in range(6):
        k = view == v
        if k.any():
            pr = projections[v]
            c = centre[k].mean(0)
            e = err[v][k & fine]
            report.append(f"  {VIEWS[v][0]:5s}: {int(k.sum())} triangles, centre x {c[0]:+.2f} y {c[1]:+.2f} z {c[2]:+.2f} m; "
                          f"x = {pr.sx:.1f} a {pr.cx:+.1f}, y = {pr.sy:.1f} b {pr.cy:+.1f}; corner error median "
                          f"{_median(e):.2f}, over {PROJECTION_TOLERANCE:g}: {int((e >= PROJECTION_TOLERANCE).sum())}")
    if (fine & nofit).any():
        parts = T.part[paint]
        by = {}
        for pi, a in zip(parts[fine & nofit].tolist(), uvarea[fine & nofit].tolist()):
            by[pi] = by.get(pi, 0.0) + a
        top = sorted(by.items(), key=lambda kv: (-kv[1], kv[0]))[:8]
        report.append("  left out (LOD0 / LOD1), texels by part: " +
                      ", ".join(f"{T.part_names[pi]} {a:.0f}" for pi, a in top))
    return out, scale

def coverage(T, view, scale):
    """The coverage picture: bit v = view v's painted triangles, bit 6 = the sheet trim's triangles."""
    paint = np.flatnonzero(view >= 0)
    corners = [T.UV[paint].reshape(-1, 6) * SIZE]
    bits = [(1 << view[paint]).astype(np.uint8)]
    trim = np.flatnonzero(T.cls == 2)
    if len(trim):
        UV, P = T.UV[trim], T.P[trim]
        inside = np.all((UV >= 0) & (UV <= 1), axis=(1, 2))
        uvarea = np.abs((UV[:, 1, 0] - UV[:, 0, 0]) * (UV[:, 2, 1] - UV[:, 0, 1])
                        - (UV[:, 1, 1] - UV[:, 0, 1]) * (UV[:, 2, 0] - UV[:, 0, 0])) * (SIZE * SIZE / 2)
        area3 = np.linalg.norm(np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0]), axis=1) / 2
        sliver = uvarea > SLIVER_DENSITY * scale * scale * area3
        keep = trim[inside & ~sliver]
        corners.append(T.UV[keep].reshape(-1, 6) * SIZE)
        bits.append(np.full(len(keep), 1 << TRIM_BIT, np.uint8))
    return raster(np.concatenate(corners), np.concatenate(bits), SIZE)


def masks_xml(rects):
    lines = ['<?xml version="1.0" ?>', "<LiveryMasks >"]
    for v, (tag, _, _, xa, ya, rot) in enumerate(VIEWS):
        c0, r0, c1, r1 = (int(x) for x in rects[v])
        if c0 < 0:
            lines.append(f'\t<{tag} valid="false" />')
            continue
        left, right = c0 - 512, c1 - 512
        top, bottom = 512 - r1, 512 - r0
        lines.append(f'\t<{tag} valid="true" xorigin="{(left + right) / 2:f}" yorigin="{(top + bottom) / 2:f}" '
                     f'top="{top:f}" bottom="{bottom:f}" left="{left:f}" right="{right:f}" xAxis="{xa}" yAxis="{ya}" '
                     f'xScale="1" yScale="1" rotation="{rot}" />')
    lines.append("</LiveryMasks>")
    return ("\r\n".join(lines) + "\r\n").encode("latin-1")


def generate(cars_dir, media=None, displaced=False):
    """(files {name: bytes} for liverymasks\\, report lines) for one car: masks.xml and a picture per valid side;
    displaced: charts laid out apart from their view join it (assign)."""
    report = []
    T = Tris()
    for f in car_files(cars_dir, media):
        T.add_file(f)
    T.done()
    view, scale = assign(T, report, displaced)
    cov = coverage(T, view, scale)
    alpha, rects = masks(cov, DILATE)
    files = {"masks.xml": masks_xml(rects)}
    trim = int(((cov & (1 << TRIM_BIT)) != 0).sum())
    for v, (tag, name, *_) in enumerate(VIEWS):
        if rects[v][0] < 0:
            continue
        files[f"{name}.tga"] = tga(alpha[v], rects[v])
        c0, r0, c1, r1 = (int(x) for x in rects[v])
        report.append(f"  {tag:5s} mask {int((alpha[v] != 0).sum())} texels, rectangle columns {c0}-{c1} rows {r0}-{r1}")
    overlap = 0
    raw = [(cov & (1 << v)) != 0 for v in range(6)]
    for a in range(6):
        for b in range(a + 1, 6):
            overlap += int((raw[a] & raw[b]).sum())
    report.append(f"  sheet trim texels kept clear {trim}; texels two views' triangles share {overlap}")
    return files, report


def write(cars_dir, files, out_dir=None):
    """Replace the car's liverymasks\\ pictures and masks.xml with `files` (a picture of a side left out is removed)."""
    folder = Path(out_dir) if out_dir else Path(cars_dir) / "liverymasks"
    folder.mkdir(parents=True, exist_ok=True)
    for p in folder.iterdir():
        if p.is_file() and p.suffix.lower() in (".tga", ".xds") and p.name.lower() not in files:
            p.unlink()
    for name, data in files.items():
        (folder / name).write_bytes(data)


def _build_one(job):
    cars_dir, out, displaced = job
    files, report = generate(cars_dir, None, displaced)
    write(cars_dir, files, Path(out) / Path(cars_dir).name if out else None)
    return str(cars_dir), report


def cmd_build(args):
    jobs = [(d, args.out, args.displaced) for d in args.cars]
    n = args.jobs or os.cpu_count() or 1
    if n > 1 and len(jobs) > 1:
        with ProcessPoolExecutor(min(n, len(jobs))) as ex:
            results = list(ex.map(_build_one, jobs))
    else:
        results = [_build_one(j) for j in jobs]
    for d, report in results:
        print(d)
        for line in report:
            print("  " + line)


def cmd_compare(args):
    from PIL import Image
    files, report = generate(args.cars, args.media, args.displaced)
    print("\n".join(report))
    theirs = (Path(args.masks) / "masks.xml").read_text(encoding="latin-1")
    mine = files["masks.xml"].decode("latin-1")
    for tag, name, *_ in VIEWS:
        a = re.search(rf'<{tag}\s[^>]*>', theirs)
        b = re.search(rf'<{tag}\s[^>]*>', mine)
        print(f"{tag}: theirs {a.group(0) if a else '-'}\n{'':{len(tag)}}  mine   {b.group(0) if b else '-'}")
        p = Path(args.masks) / f"{name}.tga"
        if p.exists() and f"{name}.tga" in files:
            import io
            ta = np.asarray(Image.open(p).convert("RGBA"))[..., 3] > 0
            ma = np.asarray(Image.open(io.BytesIO(files[f"{name}.tga"])).convert("RGBA"))[..., 3] > 0
            inter = int((ta & ma).sum())
            print(f"{'':{len(tag)}}  alpha: theirs {int(ta.sum())}, mine {int(ma.sum())}, shared {inter} "
                  f"({inter / max(1, int(ta.sum())):.2f} of theirs, {inter / max(1, int(ma.sum())):.2f} of mine)")


def cmd_selftest(args):
    import random
    L = lib()
    if L is None:
        raise SystemExit("selftest: the C library (fm4native with fm4livery) is not there")
    rng = random.Random(371)
    for r in range(args.rounds):
        size = rng.choice((16, 37, 64, 128))
        n = rng.randint(0, 60)
        corners = np.array([[rng.uniform(-4, size + 4) for _ in range(6)] for _ in range(n)], np.float64).reshape(-1, 6)
        if n and rng.random() < 0.3:
            corners[0] = corners[0].round()            # corners on texel edges / centres
        bits = np.array([1 << rng.randint(0, 6) for _ in range(n)], np.uint8)
        a = np.zeros((size, size), np.uint8)
        b = np.zeros((size, size), np.uint8)
        L.fm4livery_raster(_buf(corners), _buf(bits), len(corners), size, _buf(a))
        raster_py(corners, bits, size, b)
        if not np.array_equal(a, b):
            raise SystemExit(f"selftest round {r}: raster differs")
        d = rng.randint(0, 3)
        ac = np.zeros((6, size, size), np.uint8)
        rc = np.zeros((6, 4), np.int32)
        L.fm4livery_masks(_buf(a), size, d, _buf(ac), _buf(rc))
        ap, rp = masks_py(a, d)
        if not (np.array_equal(ac, ap) and np.array_equal(rc, rp)):
            raise SystemExit(f"selftest round {r}: masks differ")
        for v in range(6):
            if tga(ac[v], rc[v]) != tga_py(ac[v], rc[v]):
                raise SystemExit(f"selftest round {r}: tga differs (view {v})")
    print(f"selftest: {args.rounds} rounds, C = Python")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build")
    b.add_argument("cars", nargs="+")
    b.add_argument("--out")
    b.add_argument("--jobs", type=int, default=0)
    b.add_argument("--displaced", action="store_true", help="charts laid out apart from their side join it (assign)")
    c = sub.add_parser("compare")
    c.add_argument("cars")
    c.add_argument("masks")
    c.add_argument("--media", help="the car's media name when its folder is named otherwise")
    c.add_argument("--displaced", action="store_true")
    s = sub.add_parser("selftest")
    s.add_argument("rounds", nargs="?", type=int, default=200)
    args = ap.parse_args()
    return {"build": cmd_build, "compare": cmd_compare, "selftest": cmd_selftest}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
