#!/usr/bin/env python3
"""Model fixes a port needs where FM4
draws a donor game's model differently.

    python hzmodelfix.py survey [--out data\\mods\\horizon]      ports that need a fix, from their staged models
    python hzmodelfix.py smallrim <in.carbin> <rim inches> <out.carbin>   one wheel, for a look
    python hzmodelfix.py underside <in.carbin> <mat,mat> <out.carbin>     one body file, for a look

1. Small template rims. A template rim's LOD0 is modelled at 14" (lip radius about 0.194) with a
   per-vertex 24" target in its two 16-byte pools (part flag 1). FM4 morphs it by (inches - 14)
   / 10 but not below 14": a 10" or 12" rim is drawn at 14", with FM4's generic tyre at its own
   size, so the tyre stands about 4-6 cm below the car's floor (the 1965 Mini, 10"; the Fiat
   595, 12"). FM4's own template rims go down to 13" (two cars). `fit_small_rim` turns such a
   wheel into FM4's real-scale kind (flag 0, no pools, as 147 of FM4's 420 wheels): the LOD0
   shape at the stock size from the morph (the same extrapolation lands the 595's 12" lip on its
   LOD1 rim, 0.1685 against 0.1684), fitted to the LOD1 rim radius; head floats 8 and 10 the new
   LOD0 radius. The car then ships FM4's generic tyre templates remapped radially onto the
   wheel's own LOD1 tyre (`remap_tyre_template`), as media\\wheels\\Tire<A|B|C><MediaName>\\.
   Aftermarket rims (FM4 draws them at 14" at least) are drawn at the car's own size by the
   game's small_rim hook, which the car asks for with a loose SMALL_RIM_MARKER listing each shop
   rim's depth factor (`small_rim_xml`, from small_rim_depth.json: `depthtable`), so the rim's
   face sits flush with the tyre; the hook's rim morph below 14" reaches the tyre too, so the
   tyre's rim channel is made neutral (`neutral_rim_channel`). A stock wheel whose face stands
   out past the tyre gets the same flush depth in its model (`flush_factor`, `scale_lod0_x`).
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
SMALL_RIM_MARKER = "SmallRim.xml"  # loose, Media\Wheels\<car>\: fm4\src\game\small_rim.cpp (small_rim_xml)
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


def _f2h(v):
    return struct.unpack(">H", struct.pack(">e", v))[0]


def neutral_rim_channel(t, log=print):
    """A tyre template's rim-size channel made neutral: the second half of each
    LOD0 vertex's 16-byte morph entry (the target the tyre shader moves the vertex toward by c120.x, the rim weight) set
    to the vertex's own position, so the tyre keeps its shape whatever rim weight it is drawn with.  The game's small_rim
    hook gives the rim weight negative values (a shop rim below 14") on the cars that ask for it.  Nothing changes at
    weight 0, the only weight FM4 itself gives a tyre under a rim of 14 inches or less."""
    n = 0
    for p in t.model.parts:
        if not (p.flag == 1 and p.aux_lod0.stride == 16 and p.aux_lod0.count == p.pool_lod0.count):
            continue
        off, hm = part_scale(p)
        buf = bytearray(p.aux_lod0.data)
        for i in range(p.pool_lod0.count):
            x, y, z = read_pos(p.pool_lod0, i, off, hm)
            rx, ry, rz = x - off[0], y - off[1], z - off[2]
            length = math.sqrt(rx * rx + ry * ry + rz * rz)
            d = (rx / length, ry / length, rz / length) if length > 1e-12 else (0.0, 0.0, 0.0)
            struct.pack_into(">4H", buf, i * 16 + 8, _f2h(d[1]), _f2h(d[0]), _f2h(length), _f2h(d[2]))
            n += 1
        p.aux_lod0.data = bytes(buf)
    log(f"    rim channel neutral ({n} vertices)")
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
# 1b. A wheel face standing out past the tyre
#
# FM4 widens a wheel by tyre width / (head float 7 - float 5) and its LOD0 tyre template (1 m wide) by tyre width,
# centred on the wheel's LOD1 tyre mid-line; a rim whose LOD0 face lies outboard (-x) of float 5 stands out past the
# tyre's sidewall.  The flush factor scales the wheel's depth (x) so its outermost point sits on the sidewall; it does
# not depend on the tyre width.

DEPTH_TABLE = Path(__file__).resolve().parent / "small_rim_depth.json"
FLUSH_SKIP = ("wheel_black",)     # the placement ring, drawn under the tyre's bead


def wheel_head_x(c):
    """(float 5, float 7): the x extent of the wheel's LOD1 tyre, which FM4 sizes the wheel by."""
    h = wheel_head(c)
    return h[6 + 5], h[6 + 7]


def face_out(c, weight=0.0):
    """The smallest (outboard) x of the wheel's LOD0 surfaces at a rim-morph weight (P + w (24" target - P) on a
    template rim), the spinning-wheel stand-ins and the placement ring left out."""
    best = 9.0
    for p in c.model.parts:
        off, hm = part_scale(p)
        used = set()
        for s in p.subs:
            m = s.material.lower()
            if s.lod == 0 and "blur" not in m and m not in FLUSH_SKIP:
                used.update(i for i in s.ib.indices() if i < p.pool_lod0.count)
        morph = p.flag == 1 and p.aux_lod0.stride == 16 and p.aux_lod0.count == p.pool_lod0.count and weight
        for i in used:
            x = read_pos(p.pool_lod0, i, off, hm)[0]
            if morph:
                t, _ = morph_entry(p.aux_lod0, i)
                x = x + weight * (off[0] + t[0] - x)
            best = min(best, x)
    return best


def tyre_xmin(t):
    """The outboard x of a tyre template's LOD0 (FM4's: -0.5001; remap keeps it, being radial)."""
    best = 9.0
    for p in t.model.parts:
        off, hm = part_scale(p)
        for i in range(p.pool_lod0.count):
            best = min(best, read_pos(p.pool_lod0, i, off, hm)[0])
    return best


def flush_factor(c, tyre_x, weight=0.0):
    """The depth factor (< 1) that puts the wheel's outermost LOD0 point on the tyre's outer sidewall, or None when it
    is flush or inside already.  In units of the wheel model: the tyre's sidewall lies at
    tyre_x * (f7 - f5) + (f5 + f7) / 2."""
    f5, f7 = wheel_head_x(c)
    side = tyre_x * (f7 - f5) + (f5 + f7) / 2
    out = face_out(c, weight)
    if out >= side - 1e-5:
        return None
    return side / out


def scale_lod0_x(c, k, log=print):
    """A real-scale wheel's LOD0 depth (x) scaled by k about the axle's origin, tangent frames through the scale, and
    the head's LOD0 x floats (0, 2, 4, 6) recomputed; LOD1-5 (whose own tyre FM4 draws at a distance) untouched."""
    for p in c.model.parts:
        if p.flag == 1:
            raise ValueError("scale_lod0_x: a template rim (its morph pools would need the same scale)")
        pool = p.pool_lod0
        if not pool.count:
            continue
        off, hm = part_scale(p)
        buf = bytearray(pool.data)
        for i in range(pool.count):
            x, y, z = read_pos(pool, i, off, hm)
            write_pos(buf, i, pool.stride, (x * k, y, z), off, hm)
            q = [v / 32767 for v in struct.unpack_from(">4h", buf, i * pool.stride + 16)]
            n, t = quat_frame(q)
            fq = frame_quaternion((n[0] / k, n[1], n[2]), (t[0] * k, t[1], t[2]))
            struct.pack_into(">4h", buf, i * pool.stride + 16, *(s16(v) for v in fq))
        pool.data = bytes(buf)
    head = wheel_head(c)
    xs = {"all": [], "wheel_black": []}
    for p in c.model.parts:
        off, hm = part_scale(p)
        for s in p.subs:
            if s.lod != 0:
                continue
            for i in {i for i in s.ib.indices() if i < p.pool_lod0.count}:
                x = read_pos(p.pool_lod0, i, off, hm)[0]
                xs["all"].append(x)
                if s.material.lower() == "wheel_black":
                    xs["wheel_black"].append(x)
    black = xs["wheel_black"] or xs["all"]
    head[6 + 0], head[6 + 2] = min(black), max(xs["all"])          # floats 0 / 2 / 4 / 6
    head[6 + 4], head[6 + 6] = min(black), max(black)
    c.head = struct.pack(">I17f", *head)
    log(f"  wheel depth x{k:.4f} at LOD0 (its face flush with the tyre's sidewall)")
    return c


def small_rim_xml(factors):
    """The loose SmallRim.xml of a car whose shop rims the game's small_rim hook draws at its own size: one Rim line
    per shop rim whose face stands out past the car's tyre, with its depth factor."""
    lines = ['<?xml version="1.0" encoding="utf-8"?>',
             "<!-- Aftermarket rims on this car are drawn at its own rim size; these sit flush with its tyres. -->",
             "<SmallRim>"]
    lines += [f'  <Rim Name="{name}" Depth="{k:.4f}"/>' for name, k in sorted(factors.items())]
    lines.append("</SmallRim>")
    return ("\r\n".join(lines) + "\r\n").encode("utf-8")


def depth_table(args):
    """small_rim_depth.json: every FM4 shop rim's flush factor at the given stock rim sizes (FM4's generic tyre's
    sidewall, which remap keeps), from disc 1's List_Wheels (Price != 0, maker != 0) and media\\Wheels."""
    import sqlite3
    from concurrent.futures import ProcessPoolExecutor
    disc = ROOT / "data" / "extracted" / "disc1" / "media"
    con = sqlite3.connect(f"file:{disc / 'db' / 'gamedb.slt'}?mode=ro", uri=True)
    rims = sorted(r[0] for r in con.execute("SELECT MediaName FROM List_Wheels WHERE Price != 0 AND "
                                            "PartManufacturerID != 0"))
    con.close()
    z = FZip(disc / "wheels" / "tirea.zip")
    tx = tyre_xmin(carbin.Carbin.parse(z.read(next(i for i in z.infos() if i.filename.lower().endswith(".carbin")))))
    z.close()
    sizes = [int(s) for s in args.sizes.split(",")]
    jobs = [(str(disc / "wheels" / f"{r}.zip"), tx, sizes) for r in rims]
    with ProcessPoolExecutor(args.jobs or None) as ex:
        res = list(ex.map(_depth_one, jobs))
    table = {"about": "Per FM4 shop rim and stock rim size (inches), the depth factor that puts "
                      "the rim's LOD0 face on the sidewall of FM4's generic tyre (outboard x"
                      f"{tx:.4f}); rims flush or inside left out.  hzmodelfix.py depthtable --write",
             "sizes": {str(s): {} for s in sizes}}
    for rim, per in zip(rims, res):
        for s, k in per.items():
            if k is not None and round(k, 4) < 1.0:
                table["sizes"][str(s)][rim] = round(k, 4)
    text = json.dumps(table, indent=1, sort_keys=True) + "\n"
    if args.write:
        DEPTH_TABLE.write_text(text, encoding="utf-8", newline="\n")
    for s in sizes:
        d = table["sizes"][str(s)]
        print(f'{s}": {len(d)} of {len(rims)} rims stand out; factors {min(d.values()):.3f}..{max(d.values()):.3f}')
    return 0


def _depth_one(job):
    zp, tx, sizes = job
    z = FZip(zp)
    want = f"{Path(zp).stem.lower()}.carbin"      # the wheel's model (not its low-detail <name>_s.carbin)
    data = z.read(next(i for i in z.infos() if i.filename.split("/")[-1].lower() == want))
    z.close()
    c = carbin.Carbin.parse(data)
    return {s: flush_factor(c, tx, (s - MORPH_BASE_IN) / MORPH_SPAN_IN) for s in sizes}


def depth_factors(rim_in):
    """{shop rim MediaName: depth factor} for a stock rim size, from the committed table."""
    table = json.loads(DEPTH_TABLE.read_text(encoding="utf-8"))
    key = f"{rim_in:g}"
    if key not in table["sizes"]:
        raise SystemExit(f"{DEPTH_TABLE.name} has no {key}-inch column: python hzmodelfix.py depthtable "
                         f"--sizes {','.join(sorted(set(table['sizes']) | {key}))} --write")
    return table["sizes"][key]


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
    d = sub.add_parser("depthtable")
    d.add_argument("--sizes", default="10,12", help="stock rim sizes in inches")
    d.add_argument("--jobs", type=int, default=0)
    d.add_argument("--write", action="store_true", help=f"write {DEPTH_TABLE.name}")
    args = ap.parse_args()
    if args.cmd == "survey":
        return survey(args)
    if args.cmd == "depthtable":
        return depth_table(args)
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
