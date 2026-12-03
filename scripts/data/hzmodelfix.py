#!/usr/bin/env python3
"""Model fixes a port needs where FM4
draws a donor game's model differently.

    python hzmodelfix.py survey [--out data\\mods\\horizon]      ports that need a fix, from their staged models
    python hzmodelfix.py smallrim <in.carbin> <rim inches> <out.carbin>   one wheel, for a look
    python hzmodelfix.py underside <in.carbin> <mat,mat> <out.carbin>     one body file, for a look

1. Small template rims.  A template rim's LOD0 is modelled at 14" (lip radius about 0.194) with a
   per-vertex 24" target in its two 16-byte pools (part flag 1).  FM4 morphs it by
   (inches - 14) / 10 but not below 14": a 10" or 12" rim is drawn at 14", with FM4's generic tyre at
   its own size, so the tyre stands about 4-6 cm below the car's floor (the 1965 Mini, 10"; the
   Fiat 595, 12").  FM4's own template rims go down to 13" (two cars).  `fit_small_rim` turns such a
   wheel into FM4's real-scale kind (flag 0, no pools, as 147 of FM4's 420 wheels): the LOD0 shape at
   the stock size from the morph (the same extrapolation lands the 595's 12" lip on its LOD1 rim,
   0.1685 against 0.1684), fitted to the LOD1 rim radius; head floats 8 and 10 the new LOD0 radius.
   The car then ships FM4's generic tyre templates remapped radially onto the wheel's own LOD1 tyre
   (`remap_tyre_template`), as media\\wheels\\Tire<A|B|C><MediaName>\\.
2. Undersides.  FM4's drop shadow (car select, dealership, races) is not cast by the car paint or
   the grille material: the 1945 Willys MB (FH2) builds its underside from `body` and `grille1`, so
   only its tyres and axles cast.  Every FM4 disc car but one has `undercarriage` at LOD0 (312 of 313;
   the AMR Lola's underside is carbon fibre).  `underside` moves the triangles of the given materials that face down and
   are the lowest surface where they are into an `undercarriage` subsection (registry
   `underside_from`).

Stdlib only.  Uses carbin.py (models).  Vertex frames as fm3conv.py writes them (tangent-frame
quaternion, normal in column 0, tangent in column 2).
"""
import argparse
import json
import math
import struct
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import carbin                                    # noqa: E402
from fzip import FZip                            # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
TEMPLATE_RIM_MIN_IN = 13          # FM4's smallest stock template rim (FOR_MustangKingCobra_78, BMW_2002Turbo_73)
MORPH_BASE_IN, MORPH_SPAN_IN = 14, 10      # FM4's morph weight (inches - 14) / 10
UNDERSIDE_MATERIAL = "undercarriage"
CELL = 0.03                       # top-down grid for "the lowest surface here" (m)
LOWEST_TOLERANCE = 0.02           # a triangle within this of the lowest surface of its cell is underside
DOWN_FACING = -0.3                # normalised normal y below this faces down


# ----------------------------------------------------------------------------------------------
# Vertices

def s16(v):
    return max(-32767, min(32767, int(round(v * 32767.0))))


def part_scale(p):
    fl = p.floats()
    return fl[0:3], math.sqrt(sum(v * v for v in fl[6:9]))


def read_pos(pool, i, off, hm):
    q = struct.unpack_from(">4h", pool.data, i * pool.stride)
    s = q[3] / 32767 * hm / 32767
    return (off[0] + q[0] * s, off[1] + q[1] * s, off[2] + q[2] * s)


def write_pos(buf, i, stride, pos, off, hm):
    px, py, pz = pos[0] - off[0], pos[1] - off[1], pos[2] - off[2]
    L = math.sqrt(px * px + py * py + pz * pz)
    q = (s16(px / L), s16(py / L), s16(pz / L), s16(L / hm)) if L > 1e-12 else (0, 0, 0, 0)
    struct.pack_into(">4h", buf, i * stride, *q)


def quat_frame(q):
    """(normal, tangent) of a tangent-frame quaternion (x, y, z, w): columns 0 and 2 of its matrix."""
    x, y, z, w = q
    return ((1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)),
            (2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)))


def _norm(v):
    n = math.sqrt(sum(c * c for c in v))
    return tuple(c / n for c in v) if n > 1e-20 else None


def frame_quaternion(n, t):
    """The quaternion of the frame with normal n (column 0), t x n (column 1), tangent t (column 2):
    Gram-Schmidt keeps n; Shepperd's method with the chosen component positive (fm3conv.py's rule)."""
    n = _norm(n) or (0.0, 1.0, 0.0)
    if t is not None:
        d = sum(a * b for a, b in zip(t, n))
        t = _norm(tuple(a - d * b for a, b in zip(t, n)))
    if t is None:
        for a in ((1.0, 0.0, 0.0), (0.0, 0.0, 1.0)):
            d = sum(x * y for x, y in zip(a, n))
            t = _norm(tuple(x - d * y for x, y in zip(a, n)))
            if t is not None and abs(d) < 0.95:
                break
    b = (t[1] * n[2] - t[2] * n[1], t[2] * n[0] - t[0] * n[2], t[0] * n[1] - t[1] * n[0])
    m00, m10, m20 = n
    m01, m11, m21 = b
    m02, m12, m22 = t
    tr = m00 + m11 + m22
    if tr > 0:
        s = math.sqrt(tr + 1.0) * 2
        return ((m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25 * s)
    if m00 > m11 and m00 > m22:
        s = math.sqrt(1.0 + m00 - m11 - m22) * 2
        return (0.25 * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s)
    if m11 > m22:
        s = math.sqrt(1.0 + m11 - m00 - m22) * 2
        return ((m01 + m10) / s, 0.25 * s, (m12 + m21) / s, (m02 - m20) / s)
    s = math.sqrt(1.0 + m22 - m00 - m11) * 2
    return ((m02 + m20) / s, (m12 + m21) / s, 0.25 * s, (m10 - m01) / s)


def radial_frame(buf, i, stride, y, z, kr, kt):
    """Re-encode vertex i's tangent frame for a map scaling the radial direction (about the x axle,
    at the vertex's (y, z)) by kr and the circumferential one by kt; x unchanged."""
    q = [v / 32767 for v in struct.unpack_from(">4h", buf, i * stride + 16)]
    n, t = quat_frame(q)
    r = math.hypot(y, z)
    if r < 1e-9:
        return
    ur, ut = (y / r, z / r), (-z / r, y / r)

    def comp(v):
        return v[0], v[1] * ur[0] + v[2] * ur[1], v[1] * ut[0] + v[2] * ut[1]

    def back(x, a, b):
        return (x, a * ur[0] + b * ut[0], a * ur[1] + b * ut[1])
    nx, nr, nt = comp(n)
    tx, tr, tt = comp(t)
    fq = frame_quaternion(back(nx, nr / kr, nt / kt), back(tx, tr * kr, tt * kt))
    struct.pack_into(">4h", buf, i * stride + 16, *(s16(v) for v in fq))


def tris(sub):
    """(a, b, c) of every triangle of a subsection, in its facing order."""
    idx = sub.ib.indices()
    if sub.prim == 4:
        for i in range(0, len(idx) - 2, 3):
            yield idx[i], idx[i + 1], idx[i + 2]
        return
    restart = (0xFFFF,) if sub.ib.size == 2 else (0xFFFFFF, 0xFFFFFFFF)
    run = []
    for v in idx:
        if v in restart:
            run = []
            continue
        run.append(v)
        if len(run) >= 3:
            a, b, c = run[-3:]
            if a != b and b != c and a != c:
                yield (a, b, c) if (len(run) - 3) % 2 == 0 else (b, a, c)


# ----------------------------------------------------------------------------------------------
# 1. Small template rims

def _h2f(h):
    return struct.unpack(">e", struct.pack(">H", h))[0]


def morph_entry(aux, i):
    """(24" target, base) of LOD0 vertex i, relative to the part offset: FLOAT16 (y, x, length, z)."""
    out = []
    for o in (i * 16, i * 16 + 8):
        y, x, l, z = (_h2f(v) for v in struct.unpack_from(">4H", aux.data, o))
        out.append((x * l, y * l, z * l))
    return out


def is_template_rim(c):
    return (c.kind == carbin.KIND_WHEEL and any(p.flag == 1 and p.aux_lod0.stride == 16 and p.aux_lod0.count
                                                == p.pool_lod0.count for p in c.model.parts))


def wheel_head(c):
    return list(struct.unpack(">I17f", c.head))


def tyre_radii(c):
    """(inner, outer) radius of the wheel's LOD1 'tire' subsections."""
    lo, hi = 9.0, 0.0
    for p in c.model.parts:
        off, hm = part_scale(p)
        for s in p.subs:
            if s.lod == 1 and s.material.lower() == "tire":
                for i in {i for i in s.ib.indices() if i < p.pool_lod.count}:
                    x, y, z = read_pos(p.pool_lod, i, off, hm)
                    r = math.hypot(y, z)
                    lo, hi = min(lo, r), max(hi, r)
    if hi == 0.0:
        raise ValueError("wheel has no LOD1 'tire' subsection")
    return lo, hi


def fit_small_rim(c, rim_in, log=print):
    """A template rim smaller than FM4 draws it, made real-scale (see the module text).  Returns the
    (inner, outer) radii of its LOD1 tyre for the tyre templates, or None when nothing was done."""
    if rim_in is None or rim_in >= TEMPLATE_RIM_MIN_IN or not is_template_rim(c):
        return None
    head = wheel_head(c)
    lod1_rim = head[15]                                  # float 9: LOD1 rim radius (without the tyre)
    w = (rim_in - MORPH_BASE_IN) / MORPH_SPAN_IN
    for p in c.model.parts:
        pool, aux = p.pool_lod0, p.aux_lod0
        if not pool.count:
            continue
        off, hm = part_scale(p)
        pts = []
        for i in range(pool.count):
            tgt, base = morph_entry(aux, i)
            pts.append(tuple(off[k] + base[k] + w * (tgt[k] - base[k]) for k in range(3)))
        rmax = max(math.hypot(y, z) for _, y, z in pts)
        fit = lod1_rim / rmax
        base_r = max(math.hypot(y, z) for _, y, z in (read_pos(pool, i, off, hm) for i in range(pool.count)))
        log(f"  {p.name}: template rim (14\" LOD0, morph to 24\") at the stock {rim_in:g}\": LOD0 radius "
            f"{base_r:.4f} -> morph {rmax:.4f} -> {lod1_rim:.4f} (the LOD1 rim, x{fit:.4f}); real-scale, "
            f"flag 0, morph pools dropped")
        buf = bytearray(pool.data)
        for i, (x, y, z) in enumerate(pts):
            ox, oy, oz = read_pos(pool, i, off, hm)
            r0, r1 = math.hypot(oy, oz), math.hypot(y, z) * fit
            k = r1 / r0 if r0 > 1e-9 else fit
            write_pos(buf, i, pool.stride, (x, oy * k, oz * k), off, hm)
            radial_frame(buf, i, pool.stride, oy, oz, k, k)
        pool.data = bytes(buf)
        p.flag = 0
        for ap in (p.aux_lod, p.aux_lod0):
            ap.count, ap.stride, ap.data = 0, 0, b""
    lod0_r = 0.0
    for p in c.model.parts:
        off, hm = part_scale(p)
        for i in range(p.pool_lod0.count):
            x, y, z = read_pos(p.pool_lod0, i, off, hm)
            lod0_r = max(lod0_r, math.hypot(y, z))
    head[14] = head[16] = lod0_r                         # floats 8 / 10: the real-scale rule (8.2)
    c.head = struct.pack(">I17f", *head)
    return tyre_radii(c)


def remap_tyre_template(t, r_in2, r_out2, log=print):
    """A tyre template (tread and sidewall around the axle x, radius 0.194 to 0.287 in FM4's) with its
    radii mapped linearly onto [r_in2, r_out2]; the width (x) unchanged."""
    rs = []
    for p in t.model.parts:
        off, hm = part_scale(p)
        for pool in (p.pool_lod, p.pool_lod0):
            rs += [math.hypot(y, z) for _, y, z in (read_pos(pool, i, off, hm) for i in range(pool.count))]
    r_in, r_out = min(rs), max(rs)
    b = (r_out2 - r_in2) / (r_out - r_in)
    for p in t.model.parts:
        off, hm = part_scale(p)
        moved = {}
        for key, pool in (("lod", p.pool_lod), ("lod0", p.pool_lod0)):
            arr = []
            for i in range(pool.count):
                x, y, z = read_pos(pool, i, off, hm)
                r = math.hypot(y, z)
                r2 = r_in2 + (r - r_in) * b
                k = r2 / r if r > 1e-9 else 1.0
                arr.append((x, y * k, z * k, y, z, k))
            moved[key] = arr
        allp = moved["lod"] + moved["lod0"]
        mn = [min(v[a] for v in allp) for a in range(3)]
        mx = [max(v[a] for v in allp) for a in range(3)]
        off2 = [(mn[a] + mx[a]) / 2 for a in range(3)]
        ext = [(mx[a] - mn[a]) / 2 for a in range(3)]
        hm2 = math.sqrt(sum(v * v for v in ext))
        p.xform = struct.pack(">9f", *off2, *[-e for e in ext], *ext)
        for key, pool in (("lod", p.pool_lod), ("lod0", p.pool_lod0)):
            buf = bytearray(pool.data)
            for i, (x, y, z, oy, oz, k) in enumerate(moved[key]):
                write_pos(buf, i, pool.stride, (x, y, z), off2, hm2)
                radial_frame(buf, i, pool.stride, oy, oz, b, k)
            pool.data = bytes(buf)
    log(f"    radii {r_in:.4f}..{r_out:.4f} -> {r_in2:.4f}..{r_out2:.4f}")
    return t


# ----------------------------------------------------------------------------------------------
# 2. Undersides

def lowest_surfaces(c, lod):
    """{cell: lowest y} over every triangle of one LOD (the body file's 'wheel' part left out)."""
    low = {}
    for p in c.model.parts:
        if p.name == "wheel":
            continue
        off, hm = part_scale(p)
        pool = p.pool_lod0 if lod == 0 else p.pool_lod
        P = [read_pos(pool, i, off, hm) for i in range(pool.count)]
        for s in p.subs:
            if s.lod != lod:
                continue
            for a, b, cc in tris(s):
                if max(a, b, cc) >= len(P):
                    continue
                _raster(P[a], P[b], P[cc], low)
    return low


def _raster(A, B, C, low, tri_low=None):
    """Lower `low[cell]` to the triangle's height over each cell centre it covers."""
    det = (B[0] - A[0]) * (C[2] - A[2]) - (C[0] - A[0]) * (B[2] - A[2])
    if abs(det) < 1e-12:
        return
    xs, zs = (A[0], B[0], C[0]), (A[2], B[2], C[2])
    for gz in range(int(math.floor(min(zs) / CELL)), int(math.floor(max(zs) / CELL)) + 1):
        pz = (gz + 0.5) * CELL
        for gx in range(int(math.floor(min(xs) / CELL)), int(math.floor(max(xs) / CELL)) + 1):
            px = (gx + 0.5) * CELL
            l1 = ((B[0] - px) * (C[2] - pz) - (C[0] - px) * (B[2] - pz)) / det
            l2 = ((C[0] - px) * (A[2] - pz) - (A[0] - px) * (C[2] - pz)) / det
            l3 = 1 - l1 - l2
            if l1 >= 0 and l2 >= 0 and l3 >= 0:
                y = l1 * A[1] + l2 * B[1] + l3 * C[1]
                if (gx, gz) not in low or y < low[(gx, gz)]:
                    low[(gx, gz)] = y


def underside_share(c, lod, materials):
    """{material: share of the top-down footprint whose lowest surface it is} for one LOD."""
    low, mat = {}, {}
    for p in c.model.parts:
        if p.name == "wheel":
            continue
        off, hm = part_scale(p)
        pool = p.pool_lod0 if lod == 0 else p.pool_lod
        P = [read_pos(pool, i, off, hm) for i in range(pool.count)]
        for s in p.subs:
            if s.lod != lod:
                continue
            for a, b, cc in tris(s):
                if max(a, b, cc) >= len(P):
                    continue
                cells = {}
                _raster(P[a], P[b], P[cc], cells)
                for k, y in cells.items():
                    if k not in low or y < low[k]:
                        low[k], mat[k] = y, s.material.lower()
    n = len(low) or 1
    cnt = Counter(mat.values())
    return {m: v / n for m, v in cnt.most_common()} if materials is None else \
        {m: cnt.get(m, 0) / n for m in materials}


def underside(c, materials, log=print, target=UNDERSIDE_MATERIAL):
    """Move the down-facing triangles of `materials` that are the lowest surface of their top-down cell
    into a new `target` subsection beside each source subsection (same vertices, UV transform and
    header; triangles as restart-separated strips).  Returns the number of triangles moved."""
    if c.kind != carbin.KIND_BODY:
        return 0
    mats = {m.lower() for m in materials}
    m = c.model
    lods = sorted({s.lod for p in m.parts for s in p.subs})
    k = len(m.lists) // 2
    total = 0
    for li, lod in enumerate(lods):
        low = lowest_surfaces(c, lod)
        moved_lod = Counter()
        for pi, p in enumerate(m.parts):
            if p.name == "wheel":
                continue
            off, hm = part_scale(p)
            pool = p.pool_lod0 if lod == 0 else p.pool_lod
            P = None
            new_subs = []
            for s in p.subs:
                if s.lod != lod or s.material.lower() not in mats:
                    continue
                if P is None:
                    P = [read_pos(pool, i, off, hm) for i in range(pool.count)]
                keep, move = [], []
                for a, b, cc in tris(s):
                    if max(a, b, cc) >= len(P):
                        continue
                    A, B, C = P[a], P[b], P[cc]
                    u = [B[i] - A[i] for i in range(3)]
                    v = [C[i] - A[i] for i in range(3)]
                    n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
                    ln = math.sqrt(sum(x * x for x in n))
                    cy = (A[1] + B[1] + C[1]) / 3
                    cell = (int(math.floor((A[0] + B[0] + C[0]) / 3 / CELL)), int(math.floor((A[2] + B[2] + C[2]) / 3 / CELL)))
                    if ln > 1e-12 and n[1] / ln < DOWN_FACING and cy <= low.get(cell, -1e9) + LOWEST_TOLERANCE:
                        move.append((a, b, cc))
                    else:
                        keep.append((a, b, cc))
                if not move:
                    continue
                restart = 0xFFFF if s.ib.size == 2 else 0xFFFFFF
                s.ib.data = _strip_bytes(keep, s.ib.size, restart)
                s.ib.count = len(s.ib.data) // s.ib.size
                ns = carbin.Subsection()
                for f in ("head5", "uvx", "raw36", "lod", "prim", "raw24", "raw32", "tail4"):
                    setattr(ns, f, getattr(s, f))
                ns.material = target
                ns.offset = None
                ib = carbin.IndexBuffer()
                ib.version, ib.extra, ib.size = s.ib.version, s.ib.extra, s.ib.size
                ib.data = _strip_bytes(move, s.ib.size, restart)
                ib.count = len(ib.data) // ib.size
                ib.offset = None
                ns.ib = ib
                new_subs.append(ns)
                moved_lod[s.material.lower()] += len(move)
            for ns in new_subs:
                p.subs.append(ns)
                m.lists[k + li].append((pi << 16) | (len(p.subs) - 1))      # an opaque subsection
        if moved_lod:
            total += sum(moved_lod.values())
            log(f"    LOD{lod}: {sum(moved_lod.values())} underside triangles -> {target} "
                f"({', '.join(f'{a} {b}' for a, b in sorted(moved_lod.items()))})")
    return total


def _strip_bytes(triangles, size, restart):
    """Triangles as strips of three indices separated by the restart index (the first triangle of a
    strip keeps its winding)."""
    out = []
    for i, (a, b, c) in enumerate(triangles):
        if i:
            out.append(restart)
        out += (a, b, c)
    return struct.pack(f">{len(out)}{'H' if size == 2 else 'I'}", *out)


# ----------------------------------------------------------------------------------------------
# Survey and command line

def survey(args):
    import sqlite3
    reg = json.loads((Path(__file__).resolve().parent / "horizon_ports.json").read_text(encoding="utf-8"))["cars"]
    out = Path(args.out)
    for car in reg:
        media = car["media"]
        stage = out / media / "stage" / "media"
        patch = next((stage / "db" / "patch").glob("*.slt"), None) if (stage / "db" / "patch").is_dir() else None
        if patch is None:
            continue
        fd, rd = sqlite3.connect(patch).execute("SELECT FrontWheelDiameterIN, RearWheelDiameterIN FROM Data_Car").fetchone()
        wheel = stage / "wheels" / media / f"{media.lower()}.carbin"
        notes = []
        if wheel.is_file():
            w = carbin.load(wheel)
            if is_template_rim(w) and min(fd, rd) < TEMPLATE_RIM_MIN_IN:
                notes.append(f"template rim at {min(fd, rd):g}\" (below {TEMPLATE_RIM_MIN_IN}\")")
        body = stage / "cars" / media / f"{media.lower()}_lod0.carbin"
        if body.is_file():
            share = underside_share(carbin.load(body), 0, None)
            cast = sum(v for mm, v in share.items() if mm not in ("body", "body_2", "grille1", "grille2", "grille3"))
            if cast < 0.5:
                top = ", ".join(f"{mm} {v:.0%}" for mm, v in list(share.items())[:4])
                notes.append(f"LOD0 underside mostly paint / grille ({top})")
        if notes:
            print(f"{car['car_id']:5d} {media:32s} " + "; ".join(notes))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("survey")
    s.add_argument("--out", default=str(ROOT / "data" / "mods" / "horizon"))
    r = sub.add_parser("smallrim")
    r.add_argument("src")
    r.add_argument("inches", type=float)
    r.add_argument("dst")
    u = sub.add_parser("underside")
    u.add_argument("src")
    u.add_argument("materials")
    u.add_argument("dst")
    args = ap.parse_args()
    if args.cmd == "survey":
        return survey(args)
    c = carbin.load(args.src)
    if args.cmd == "smallrim":
        print(fit_small_rim(c, args.inches))
    else:
        print(underside(c, args.materials.split(",")))
    data = c.to_bytes()
    probs = carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4)
    for p in probs:
        print("PROBLEM", p)
    Path(args.dst).write_bytes(data)
    return 1 if probs else 0


if __name__ == "__main__":
    sys.exit(main())
