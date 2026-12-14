#!/usr/bin/env python3
"""Triangle-level edits of converted FM4 car models (.carbin, FM4 revision): drop
connected pieces or triangles out of shared strip subsections, clip a mesh along
a surface, add generated geometry, and the per-car recipes the build applies (an
open-top car made from a closed one; a car's race-kit and wheel-cap fixes).

    python carcut.py list                                   the recipes
    python carcut.py apply <recipe> <in dir> <out dir>      apply a recipe to the FM4 .carbin files of one
                                                            car (a folder as fm3conv.py / hzcar.py write)

A recipe is applied on every build of the car (hzcar.py build --model-cut,
from the registry's `model_cut`), to the models fm3conv.convert_car has just
converted: nothing of the donor game ships, the rule does. Stdlib only.
Written from the project's own analysis (section 6 "Build"; no code copied).

Model facts used (carbin.py's grammar; fm3conv.py's vertex layout):
  - a subsection's index buffer is a triangle strip with restarts (0xFFFF for 16-bit indices, the Xenos's
    24-bit 0x00FFFFFF for 32-bit ones) or a list; strip triangle k of a run is (s[k], s[k+1], s[k+2]),
    the first two swapped for odd k.  Re-emitted strips keep each kept stretch of a run as it was; a
    stretch that starts on an odd triangle gets its first index twice (one degenerate triangle) so the
    winding of every triangle is unchanged.  Clipped and added triangles are runs of their own.
  - FM4 vertex, 32 bytes: position 4 x SHORT4N (unit direction from the part offset, length / |max|),
    UV0 / UV1 2 x USHORT2N in the subsection's UV transform, tangent-frame quaternion 4 x SHORT4N
    (columns normal, tangent x normal, tangent), SH 4 x SHORT4N; parts with damage keep a 4-byte word per
    vertex in a second pool of the same count.
  - every subsection of one LOD range shares the part's pool: added vertices are appended to it (16-bit
    buffers stay below the restart index), unreferenced vertices stay (as carbin.drop_subsections leaves
    them).  Vertices made by clipping interpolate the edge's two vertices (position, UVs, frame, SH;
    the damage word of the nearer one).
"""
import argparse
import math
import struct
import sys
from collections import Counter, OrderedDict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import carbin                                     # noqa: E402
from carbin import CarbinError                    # noqa: E402

RESTART = {2: 0xFFFF, 4: 0x00FFFFFF}
RESTARTS = {2: (0xFFFF,), 4: (0x00FFFFFF, 0xFFFFFFFF)}
WELD = 2000.0                                     # positions welded to 0.5 mm when finding connected pieces


# ----------------------------------------------------------------------------------------------
# small vector helpers

def _sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def _add(a, b):
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def _mul(a, k):
    return (a[0] * k, a[1] * k, a[2] * k)


def _dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def _cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def _len(a):
    return math.sqrt(_dot(a, a))


def _norm(a):
    n = _len(a)
    return (a[0] / n, a[1] / n, a[2] / n) if n > 1e-20 else None


def _lerp(a, b, t):
    return (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t)


def s16(v):
    return max(-32767, min(32767, int(round(v * 32767.0))))


def frame_quaternion(n, t):
    """As fm3conv.frame_quaternion (columns n, t x n, t; Shepperd's method, chosen component positive)."""
    import fm3conv
    return fm3conv.frame_quaternion(n, t)


def any_perpendicular(n):
    import fm3conv
    return fm3conv.any_perpendicular(n)


def quat_frame(q):
    """(normal, tangent) of a tangent-frame quaternion (x, y, z, w)."""
    x, y, z, w = q
    n = (1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w))
    t = (2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y))
    return n, t


# SH of generated vertices: FM4's per-vertex ambient transfer (Sloan's order c00, c1-1, c10, c11) as a
# cosine lobe around the normal, the form fm3conv gives FM3's brakes (FM4's open surfaces: c00 about 0.84,
# |L1| = c00 x 1.155).  Generated panels sit in a recess or under a lip: c00 0.70.
SH_C00 = 0.70


def sh_lobe(n, c00=SH_C00):
    k = c00 * 1.1547
    return struct.pack(">4h", s16(c00), s16(-k * n[1]), s16(k * n[2]), s16(-k * n[0]))


# ----------------------------------------------------------------------------------------------
# vertex pools

class VPool:
    """One vertex pool of a part (LOD0 or LOD1-5) with decoded positions; vertices can be appended."""

    def __init__(self, part, lod0):
        self.part = part
        self.attr = "pool_lod0" if lod0 else "pool_lod"
        self.auxattr = "aux_lod0" if lod0 else "aux_lod"
        pool = getattr(part, self.attr)
        aux = getattr(part, self.auxattr)
        if pool.count and pool.stride != 32:
            raise CarbinError(f"{part.name}: vertex stride {pool.stride} (FM4's is 32)")
        f = part.floats()
        self.off = f[0:3]
        self.hm = math.sqrt(sum(v * v for v in f[6:9]))
        self.data = bytearray(pool.data)
        self.n = pool.count
        self.n0 = pool.count
        self.aux = bytearray(aux.data) if aux.count and aux.count == pool.count else None
        self.aux_stride = aux.stride if self.aux is not None else 0
        self.pos = []
        k = self.hm / (32767.0 * 32767.0)
        for i in range(self.n):
            q = struct.unpack_from(">4h", self.data, i * 32)
            s = q[3] * k
            self.pos.append((self.off[0] + q[0] * s, self.off[1] + q[1] * s, self.off[2] + q[2] * s))
        self.limit = None                               # set by the 16-bit index buffers that use the pool

    def frame(self, i):
        q = [v / 32767.0 for v in struct.unpack_from(">4h", self.data, i * 32 + 16)]
        return quat_frame(q)

    def _append(self, p, n, t, uvraw, sh, dmg):
        if self.limit is not None and self.n + 1 >= self.limit:
            raise CarbinError(f"{self.part.name}: more than {self.limit - 1} vertices for 16-bit indices")
        loc = _sub(p, self.off)
        ln = _len(loc)
        if ln > self.hm * 1.0001:
            raise CarbinError(f"{self.part.name}: new vertex {p} lies outside the part's extent ({ln:.3f} > {self.hm:.3f})")
        v = bytearray(32)
        if ln > 0:
            struct.pack_into(">4h", v, 0, s16(loc[0] / ln), s16(loc[1] / ln), s16(loc[2] / ln), s16(min(1.0, ln / self.hm)))
        v[8:16] = uvraw
        n = _norm(n) or (0.0, 1.0, 0.0)
        struct.pack_into(">4h", v, 16, *(s16(c) for c in frame_quaternion(n, t)))
        v[24:32] = sh if sh is not None else sh_lobe(n)
        self.data += v
        if self.aux is not None:
            if dmg is None:
                dmg = b"\x00\x00\x03\xff" + bytes(self.aux_stride - 4)   # FM3's "does not deform" word
            self.aux += dmg
        # the stored position is what the game reads back: keep the decoded one
        q = struct.unpack_from(">4h", v, 0)
        s = q[3] * self.hm / (32767.0 * 32767.0)
        self.pos.append((self.off[0] + q[0] * s, self.off[1] + q[1] * s, self.off[2] + q[2] * s))
        self.n += 1
        return self.n - 1

    def add(self, p, n, uvraw, t=None, sh=None, dmg=None):
        """Append a generated vertex: position, normal, the 8 UV bytes (UV0, UV1 as stored), optional
        tangent / SH bytes / damage word.  Returns its index."""
        return self._append(p, n, t, uvraw, sh, dmg)

    def lerp(self, i, j, t):
        """A new vertex on the edge i -> j at parameter t (clipping)."""
        a, b = self.data[i * 32:i * 32 + 32], self.data[j * 32:j * 32 + 32]
        p = _lerp(self.pos[i], self.pos[j], t)
        ua, ub = struct.unpack_from(">4H", a, 8), struct.unpack_from(">4H", b, 8)
        uv = struct.pack(">4H", *(max(0, min(65535, int(round(x + (y - x) * t)))) for x, y in zip(ua, ub)))
        na, ta = self.frame(i)
        nb, tb = self.frame(j)
        n = _norm(_lerp(na, nb, t)) or na
        tt = _norm(_lerp(ta, tb, t)) or ta
        sa, sb = struct.unpack_from(">4h", a, 24), struct.unpack_from(">4h", b, 24)
        sh = struct.pack(">4h", *(int(round(x + (y - x) * t)) for x, y in zip(sa, sb)))
        dmg = None
        if self.aux is not None:
            k = i if t < 0.5 else j
            dmg = bytes(self.aux[k * self.aux_stride:(k + 1) * self.aux_stride])
        return self._append(p, n, tt, uv, sh, dmg)

    def translate(self, indices, d):
        """Move vertices by d (positions only)."""
        for i in sorted(set(indices)):
            loc = _sub(_add(self.pos[i], d), self.off)
            ln = _len(loc)
            if ln > self.hm * 1.0001:
                raise CarbinError(f"{self.part.name}: moved vertex outside the part's extent")
            o = i * 32
            if ln > 0:
                struct.pack_into(">4h", self.data, o, s16(loc[0] / ln), s16(loc[1] / ln), s16(loc[2] / ln),
                                 s16(min(1.0, ln / self.hm)))
            q = struct.unpack_from(">4h", self.data, o)
            sc = q[3] * self.hm / (32767.0 * 32767.0)
            self.pos[i] = (self.off[0] + q[0] * sc, self.off[1] + q[1] * sc, self.off[2] + q[2] * sc)
        self.turned = True

    def rotate(self, indices, origin, axis, angle):
        """Turn vertices about an axis through `origin` (Rodrigues): positions and tangent frames; SH
        becomes a lobe about the new normal (the baked ambient no longer fits).  UVs stay."""
        k = _norm(axis)
        c, s = math.cos(angle), math.sin(angle)

        def rot(v):
            return _add(_add(_mul(v, c), _mul(_cross(k, v), s)), _mul(k, _dot(k, v) * (1 - c)))
        for i in sorted(set(indices)):
            n, t = self.frame(i)
            n, t = rot(n), rot(t)
            p = _add(origin, rot(_sub(self.pos[i], origin)))
            loc = _sub(p, self.off)
            ln = _len(loc)
            if ln > self.hm * 1.0001:
                raise CarbinError(f"{self.part.name}: turned vertex {p} outside the part's extent")
            o = i * 32
            if ln > 0:
                struct.pack_into(">4h", self.data, o, s16(loc[0] / ln), s16(loc[1] / ln), s16(loc[2] / ln),
                                 s16(min(1.0, ln / self.hm)))
            struct.pack_into(">4h", self.data, o + 16, *(s16(q) for q in frame_quaternion(n, t)))
            self.data[o + 24:o + 32] = sh_lobe(n)
            q = struct.unpack_from(">4h", self.data, o)
            sc = q[3] * self.hm / (32767.0 * 32767.0)
            self.pos[i] = (self.off[0] + q[0] * sc, self.off[1] + q[1] * sc, self.off[2] + q[2] * sc)
        self.turned = True                             # data changed: commit() writes the pool back

    def commit(self):
        if self.n == self.n0 and not getattr(self, "turned", False):
            return 0
        pool = getattr(self.part, self.attr)
        pool.data = bytes(self.data)
        pool.count = self.n
        if self.aux is not None:
            aux = getattr(self.part, self.auxattr)
            aux.data = bytes(self.aux)
            aux.count = self.n
        return self.n - self.n0


# ----------------------------------------------------------------------------------------------
# subsection views

class SubView:
    """The triangles of one subsection, each droppable; clipped / generated triangles appended."""

    def __init__(self, model, pi, si, vpool):
        self.pi, self.si = pi, si
        self.part = model.parts[pi]
        self.sub = self.part.subs[si]
        self.material = self.sub.material
        self.lod = self.sub.lod
        self.vp = vpool
        ib = self.sub.ib
        if ib.size == 2:
            vpool.limit = min(vpool.limit or 0xFFFF, 0xFFFF)
        rs = RESTARTS[ib.size]
        idx = ib.indices()
        self.strip = self.sub.prim == 6
        if not self.strip and self.sub.prim != 4:
            raise CarbinError(f"{self.part.name}/{self.material}: primitive type {self.sub.prim}")
        self.runs = []
        self.tris = []                                  # (a, b, c) in drawing order
        self.where = []                                 # (run, k) for strips
        if self.strip:
            run = []
            for v in list(idx) + [rs[0]]:
                if v in rs:
                    if run:
                        r = len(self.runs)
                        self.runs.append(run)
                        for k in range(len(run) - 2):
                            a, b, c = run[k], run[k + 1], run[k + 2]
                            if k & 1:
                                a, b = b, a
                            self.tris.append((a, b, c))
                            self.where.append((r, k))
                    run = []
                else:
                    run.append(v)
        else:
            for k in range(0, len(idx) - 2, 3):
                self.tris.append(tuple(idx[k:k + 3]))
        n = vpool.n
        self.real = [a != b and b != c and a != c and max(a, b, c) < n for (a, b, c) in self.tris]
        self.keep = [True] * len(self.tris)
        self.n_orig = len(self.tris)                    # triangles after these were clipped / generated
        self.changed = False

    # selection -------------------------------------------------------------------------------
    def ids(self):
        """Indices of the kept, non-degenerate triangles."""
        return [t for t in range(len(self.tris)) if self.keep[t] and self.real[t]]

    def points(self, t):
        a, b, c = self.tris[t]
        P = self.vp.pos
        return P[a], P[b], P[c]

    def centroid(self, t):
        a, b, c = self.points(t)
        return ((a[0] + b[0] + c[0]) / 3, (a[1] + b[1] + c[1]) / 3, (a[2] + b[2] + c[2]) / 3)

    def pieces(self):
        """Connected pieces of the kept triangles (vertices welded by position): lists of triangle ids,
        largest first."""
        ids = self.ids()
        key = {}
        parent = []

        def vid(i):
            p = self.vp.pos[i]
            k = (round(p[0] * WELD), round(p[1] * WELD), round(p[2] * WELD))
            j = key.get(k)
            if j is None:
                j = key[k] = len(parent)
                parent.append(j)
            return j

        def find(x):
            r = x
            while parent[r] != r:
                r = parent[r]
            while parent[x] != r:
                parent[x], x = r, parent[x]
            return r
        tv = []
        for t in ids:
            a, b, c = (vid(i) for i in self.tris[t])
            tv.append(a)
            ra, rb, rc = find(a), find(b), find(c)
            parent[rb] = ra
            parent[find(rc)] = ra
        groups = OrderedDict()
        for t, a in zip(ids, tv):
            groups.setdefault(find(a), []).append(t)
        return sorted(groups.values(), key=len, reverse=True)

    def bbox(self, tids):
        lo = [1e9] * 3
        hi = [-1e9] * 3
        for t in tids:
            for p in self.points(t):
                for k in range(3):
                    if p[k] < lo[k]:
                        lo[k] = p[k]
                    if p[k] > hi[k]:
                        hi[k] = p[k]
        return lo, hi

    def drop(self, tids):
        n = 0
        for t in tids:
            if self.keep[t]:
                self.keep[t] = False
                n += 1
        if n:
            self.changed = True
        return n

    # clipping --------------------------------------------------------------------------------
    def cut_region(self, fns, tids=None):
        """Remove the region where every fn(p) > 0 (fns: functions of a position); triangles crossing
        its boundary are clipped (new vertices on the crossing edges, shared between neighbours).
        Returns (triangles dropped, triangles added)."""
        eps = 1e-7
        vals = {}
        edge = {}
        P = self.vp.pos

        def val(i, k):
            key = (i, k)
            v = vals.get(key)
            if v is None:
                v = fns[k](P[i])
                if abs(v) < eps:
                    v = -eps
                vals[key] = v
            return v

        def split(poly, k):
            out, inn = [], []
            m = len(poly)
            for j in range(m):
                a, b = poly[j], poly[(j + 1) % m]
                va, vb = val(a, k), val(b, k)
                (inn if va > 0 else out).append(a)
                if (va > 0) != (vb > 0):
                    key = (min(a, b), max(a, b), k)
                    c = edge.get(key)
                    if c is None:
                        lo, hi = key[0], key[1]
                        vl, vh = val(lo, k), val(hi, k)
                        c = edge[key] = self.vp.lerp(lo, hi, vl / (vl - vh))
                    out.append(c)
                    inn.append(c)
            return out, inn
        dropped = added = 0
        for t in (tids if tids is not None else self.ids()):
            tri = self.tris[t]
            inside_all = True
            outside_any = False
            for k in range(len(fns)):
                v = [val(i, k) for i in tri]
                if all(x <= 0 for x in v):
                    outside_any = True
                    break
                if not all(x > 0 for x in v):
                    inside_all = False
            if outside_any:
                continue
            self.keep[t] = False
            self.changed = True
            dropped += 1
            if inside_all:
                continue
            poly = list(tri)
            for k in range(len(fns)):
                out, poly = split(poly, k)
                for j in range(1, len(out) - 1):
                    tr = (out[0], out[j], out[j + 1])
                    if len(set(tr)) == 3:
                        self.add_tri(*tr)
                        added += 1
                if len(poly) < 3:
                    break
        return dropped, added

    # generated geometry ----------------------------------------------------------------------
    def donor_uv(self, pred=None):
        """The 8 UV bytes (UV0, UV1) at the UV centroid of the largest-in-UV kept triangle of this
        subsection (optionally among those whose centroid passes pred): a texel inside the art the
        material already shows."""
        best, area = None, -1.0
        for t in self.ids():
            if pred is not None and not pred(self.centroid(t)):
                continue
            uv = [struct.unpack_from(">4H", self.vp.data, i * 32 + 8) for i in self.tris[t]]
            a = abs((uv[1][0] - uv[0][0]) * (uv[2][1] - uv[0][1]) - (uv[2][0] - uv[0][0]) * (uv[1][1] - uv[0][1]))
            if a > area:
                best, area = uv, a
        if best is None:
            raise CarbinError(f"{self.part.name}/{self.material}: no triangle to take a UV from")
        return struct.pack(">4H", *(int(round(sum(u[k] for u in best) / 3)) for k in range(4)))

    def add_backfaces(self, tids):
        """Give one-sided triangles a back side: reversed copies on new vertices with the normal flipped
        (same position, UVs; SH a lobe around the new normal).  Returns the triangle count added."""
        new = {}

        def flip(i):
            if i not in new:
                n, t = self.vp.frame(i)
                nn = (-n[0], -n[1], -n[2])
                uv = bytes(self.vp.data[i * 32 + 8:i * 32 + 16])
                dmg = None
                if self.vp.aux is not None:
                    dmg = bytes(self.vp.aux[i * self.vp.aux_stride:(i + 1) * self.vp.aux_stride])
                new[i] = self.vp.add(self.vp.pos[i], nn, uv, t=t, sh=sh_lobe(nn), dmg=dmg)
            return new[i]
        n = 0
        for t in list(tids):
            a, b, c = self.tris[t]
            self.add_tri(flip(a), flip(c), flip(b))
            n += 1
        return n

    def add_tri(self, a, b, c):
        self.tris.append((a, b, c))
        self.keep.append(True)
        self.real.append(True)
        self.changed = True

    # output ----------------------------------------------------------------------------------
    def emit(self):
        """Rewrite the index buffer; returns the new index count (0 = the subsection is empty)."""
        if not self.changed:
            return self.sub.ib.count
        ib = self.sub.ib
        rs = RESTART[ib.size]
        out = []
        extra = [self.tris[t] for t in range(self.n_orig, len(self.tris)) if self.keep[t]]
        if self.strip:
            seqs = []
            keepk = {}
            for t, (r, k) in enumerate(self.where):
                keepk[(r, k)] = (self.keep[t], self.real[t])
            for r, run in enumerate(self.runs):
                n = len(run) - 2
                k = 0
                while k < n:
                    kp, real = keepk[(r, k)]
                    if not kp or not real:
                        k += 1
                        continue
                    k0 = k1 = k
                    while k1 + 1 < n and keepk[(r, k1 + 1)][0]:
                        k1 += 1
                    while k1 > k0 and not keepk[(r, k1)][1]:
                        k1 -= 1
                    s = run[k0:k1 + 3]
                    if k0 & 1:
                        s = [run[k0]] + s
                    seqs.append(s)
                    k = k1 + 1
            seqs += [list(t) for t in extra]
            for j, s in enumerate(seqs):
                if j:
                    out.append(rs)
                out += s
        else:
            for t in range(self.n_orig):
                if self.keep[t]:
                    out += self.tris[t]
            for tri in extra:
                out += tri
        ib.count = len(out)
        ib.data = struct.pack(">%d%s" % (len(out), "H" if ib.size == 2 else "I"), *out)
        return ib.count


# ----------------------------------------------------------------------------------------------
# one model file

class ModelEdit:
    """Edits of one parsed FM4 model file; commit() writes them back and checks the result."""

    def __init__(self, c, name=""):
        self.c = c
        self.name = name
        self.pools = {}
        self.views = {}
        self.gone_parts = set()

    def part_index(self, name):
        for i, p in enumerate(self.c.model.parts):
            if p.name == name:
                return i
        return None

    def pool(self, pi, lod0):
        key = (pi, lod0)
        if key not in self.pools:
            self.pools[key] = VPool(self.c.model.parts[pi], lod0)
        return self.pools[key]

    def subs(self, part, materials=None, lods=None):
        """SubViews of a part's subsections (by material names / LODs)."""
        pi = self.part_index(part)
        if pi is None:
            return []
        out = []
        for si, s in enumerate(self.c.model.parts[pi].subs):
            if materials is not None and s.material not in materials:
                continue
            if lods is not None and s.lod not in lods:
                continue
            key = (pi, si)
            if key not in self.views:
                self.views[key] = SubView(self.c.model, pi, si, self.pool(pi, s.lod == 0))
            out.append(self.views[key])
        return out

    def lods(self, part):
        pi = self.part_index(part)
        return sorted({s.lod for s in self.c.model.parts[pi].subs}) if pi is not None else []

    def drop_parts(self, names):
        self.gone_parts |= {n for n in names if self.part_index(n) is not None}

    def new_sub(self, like, material):
        """A new, empty subsection of the same part and LOD as SubView `like`, sharing its pool and UV
        transform, with another material; entered in that LOD's draw list (relist() sorts its class)."""
        import copy
        s = like.sub
        t = carbin.Subsection()
        t.offset = None
        t.head5, t.uvx, t.raw36, t.lod, t.prim = s.head5, s.uvx, s.raw36, s.lod, s.prim
        t.raw24, t.raw32, t.tail4 = s.raw24, s.raw32, s.tail4
        t.material = material
        ib = copy.copy(s.ib)
        ib.count, ib.data, ib.offset = 0, b"", None
        t.ib = ib
        part = self.c.model.parts[like.pi]
        part.subs.append(t)
        si = len(part.subs) - 1
        m = self.c.model
        k = len(m.lists) // 2
        lods = sorted({x.lod for p in m.parts for x in p.subs})
        m.lists[k + lods.index(t.lod)].append((like.pi << 16) | si)
        v = SubView(m, like.pi, si, like.vp)
        self.views[(like.pi, si)] = v
        return v

    def move_tris(self, src, tids, material):
        """Move triangles of SubView `src` to a new subsection with another material."""
        dst = self.new_sub(src, material)
        for t in tids:
            if src.keep[t] and src.real[t]:
                dst.add_tri(*src.tris[t])
        src.drop(tids)
        return dst

    def commit(self, report):
        m = self.c.model
        empty = set()
        for (pi, si), v in self.views.items():
            before = v.sub.ib.count
            if v.emit() == 0:
                empty.add(id(v.sub))
            if v.sub.ib.count != before:
                report[f"{self.name}: index buffers rewritten"] += 1
        for vp in self.pools.values():
            n = vp.commit()
            if n:
                report[f"{self.name}: vertices added (clipped edges, generated geometry)"] += n
        if empty:
            n = carbin.drop_subsections(m, lambda s: id(s) in empty)
            report[f"{self.name}: subsections emptied and dropped"] += n
        if self.gone_parts:
            keep = [i for i, p in enumerate(m.parts) if p.name not in self.gone_parts]
            remap = {old: new for new, old in enumerate(keep)}
            m.lists = [[(remap[e >> 16] << 16) | (e & 0xFFFF) for e in lst if (e >> 16) in remap] for lst in m.lists]
            m.parts = [m.parts[i] for i in keep]
            report[f"{self.name}: parts dropped ({', '.join(sorted(self.gone_parts))})"] += 1
        carbin.relist(m)
        self.views.clear()
        self.pools.clear()


def triangle_count(c):
    """Non-degenerate triangles per (part, material, lod) of a parsed file."""
    out = Counter()
    for p in c.model.parts:
        for s in p.subs:
            pool = p.pool_lod0 if s.lod == 0 else p.pool_lod
            rs = RESTARTS[s.ib.size]
            idx = s.ib.indices()
            n = 0
            if s.prim == 4:
                for k in range(0, len(idx) - 2, 3):
                    a, b, cc = idx[k:k + 3]
                    n += a != b and b != cc and a != cc
            else:
                run = []
                for v in list(idx) + [rs[0]]:
                    if v in rs:
                        for k in range(len(run) - 2):
                            a, b, cc = run[k:k + 3]
                            n += a != b and b != cc and a != cc
                        run = []
                    else:
                        run.append(v)
            out[(p.name, s.material, s.lod)] += n
    return out


# ----------------------------------------------------------------------------------------------
# big subsections split as FM4's own cars are built

PIECE_LIMIT = 20000          # FM4 draws a subsection of more indices in chunks of 20,000 (+ 2 overlap): a chunk that
                             # starts inside a strip run on an odd triangle flips the winding of the rest of that run,
                             # which is then culled (holes). FM4's own cars stay at or under 20,002.


def oriented_triangles(s):
    """Counter of a subsection's non-degenerate triangles, each as its index triple rotated to start at the smallest
    index (winding kept)."""
    rs = RESTARTS[s.ib.size]
    idx = s.ib.indices()
    out = Counter()

    def add(a, b, cc):
        if a != b and b != cc and a != cc:
            t = (a, b, cc)
            i = t.index(min(t))
            out[t[i:] + t[:i]] += 1
    if s.prim == 4:
        for k in range(0, len(idx) - 2, 3):
            add(*idx[k:k + 3])
        return out
    run = []
    for v in list(idx) + [rs[0]]:
        if v in rs:
            for k in range(len(run) - 2):
                a, b, cc = run[k:k + 3]
                add(*((b, a, cc) if k & 1 else (a, b, cc)))
            run = []
        else:
            run.append(v)
    return out


def _strip_pieces(idx, rs, limit):
    """A strip's index list cut into pieces of at most `limit` indices: at the last restart inside the window when
    there is one (the next piece starts a run), else inside the run on an even triangle of it with the two indices
    of the cut repeated, so every triangle keeps its winding and appears exactly once."""
    out = []
    s, n = 0, len(idx)
    while s < n and idx[s] in rs:
        s += 1
    while n > s and idx[n - 1] in rs:
        n -= 1
    while n - s > limit:
        w = s + limit
        r = next((i for i in range(w, s, -1) if idx[i] in rs), None)
        if r is not None:
            e = r
            while e > s and idx[e - 1] in rs:
                e -= 1
            out.append(idx[s:e])
            s = r + 1
            while s < n and idx[s] in rs:
                s += 1
            continue
        start = s                                       # the run starts at s (a run start or an even cut)
        c = w - 2
        if (c - start) & 1:
            c -= 1
        out.append(idx[s:c + 2])
        s = c
    if n > s:
        out.append(idx[s:n])
    return out


def split_pieces(c, limit=PIECE_LIMIT, report=None, name=""):
    """Every subsection of more than `limit` indices of a parsed model split into subsections of at most `limit` (the
    same part, LOD, material, UV transform and vertices; each new one entered in the draw list right after the one
    it came from). The file's oriented triangles per part / LOD / material are checked unchanged. Returns the
    number of subsections added."""
    import copy
    m = c.model
    before = Counter()
    for pi, p in enumerate(m.parts):
        for s in p.subs:
            for t, k in oriented_triangles(s).items():
                before[(pi, s.lod, s.material, t)] += k
    added = 0
    for pi, p in enumerate(m.parts):
        for si in range(len(p.subs)):
            s = p.subs[si]
            if s.ib.count <= limit:
                continue
            idx = s.ib.indices()
            if s.prim == 4:
                step = limit - limit % 3
                pieces = [idx[k:k + step] for k in range(0, len(idx), step)]
            elif s.prim == 6:
                pieces = _strip_pieces(idx, RESTARTS[s.ib.size], limit)
            else:
                raise CarbinError(f"{name}: {p.name}/{s.material}: primitive type {s.prim}")
            code = "H" if s.ib.size == 2 else "I"

            def pack(seq):
                return struct.pack(">%d%s" % (len(seq), code), *seq)
            s.ib.count, s.ib.data = len(pieces[0]), pack(pieces[0])
            entry = (pi << 16) | si
            lst = next(x for x in m.lists if entry in x)
            at = lst.index(entry)
            for piece in pieces[1:]:
                t = carbin.Subsection()
                t.offset = None
                t.head5, t.uvx, t.raw36, t.lod, t.prim = s.head5, s.uvx, s.raw36, s.lod, s.prim
                t.raw24, t.raw32, t.tail4, t.material = s.raw24, s.raw32, s.tail4, s.material
                t.ib = copy.copy(s.ib)
                t.ib.count, t.ib.data, t.ib.offset = len(piece), pack(piece), None
                p.subs.append(t)
                at += 1
                lst.insert(at, (pi << 16) | (len(p.subs) - 1))
                added += 1
            if report is not None:
                report[f"{name}: pieces over {limit:,} indices split"] += 1
                report[f"{name}: subsections added by the split"] += len(pieces) - 1
    after = Counter()
    for pi, p in enumerate(m.parts):
        for s in p.subs:
            if s.ib.count > limit:
                raise CarbinError(f"{name}: {p.name}/{s.material}: {s.ib.count} indices after the split")
            for t, k in oriented_triangles(s).items():
                after[(pi, s.lod, s.material, t)] += k
    if before != after:
        raise CarbinError(f"{name}: the split changed the triangles ({sum((before - after).values())} lost, "
                          f"{sum((after - before).values())} gained)")
    return added


# ----------------------------------------------------------------------------------------------
# measuring and generating helpers

def wkey(p):
    return (round(p[0] * WELD), round(p[1] * WELD), round(p[2] * WELD))


def boundary_points(view, tids, step=0.005):
    """Points along the open edges (edges of exactly one of the given triangles, vertices welded),
    sampled every `step` metres."""
    cnt = Counter()
    rep = {}
    for t in tids:
        tri = view.tris[t]
        ks = [wkey(view.vp.pos[i]) for i in tri]
        for i, k in zip(tri, ks):
            rep[k] = view.vp.pos[i]
        for u, v in ((0, 1), (1, 2), (2, 0)):
            cnt[(min(ks[u], ks[v]), max(ks[u], ks[v]))] += 1
    out = []
    for (u, v), n in cnt.items():
        if n == 1:
            a, b = rep[u], rep[v]
            k = max(1, int(_len(_sub(b, a)) / step))
            out += [_lerp(a, b, j / k) for j in range(k + 1)]
    return out


def inside(lo, hi, box):
    """Bounding box (lo, hi) lies in box (x0, x1, y0, y1, z0, z1)."""
    return all(box[2 * k] <= lo[k] and hi[k] <= box[2 * k + 1] for k in range(3))


class Curve:
    """Piecewise-linear function of one variable through sorted samples, constant beyond them."""

    def __init__(self, xs, ys):
        pts = sorted(zip(xs, ys))
        self.xs = [p[0] for p in pts]
        self.ys = [p[1] for p in pts]

    def __call__(self, x):
        xs, ys = self.xs, self.ys
        if x <= xs[0]:
            return ys[0]
        if x >= xs[-1]:
            return ys[-1]
        lo, hi = 0, len(xs) - 1
        while hi - lo > 1:
            mid = (lo + hi) // 2
            if xs[mid] <= x:
                lo = mid
            else:
                hi = mid
        t = (x - xs[lo]) / ((xs[hi] - xs[lo]) or 1.0)
        return ys[lo] + (ys[hi] - ys[lo]) * t


def smooth(vals, w=2):
    out = []
    for i in range(len(vals)):
        seg = vals[max(0, i - w):i + w + 1]
        out.append(sum(seg) / len(seg))
    return out


def resample(pts, n):
    """n points evenly spaced by plan (x, z) arc length along an open polyline."""
    d = [0.0]
    for a, b in zip(pts, pts[1:]):
        d.append(d[-1] + math.hypot(b[0] - a[0], b[2] - a[2]))
    out = []
    j = 0
    for i in range(n):
        s = d[-1] * i / (n - 1)
        while j < len(d) - 2 and d[j + 1] < s:
            j += 1
        t = (s - d[j]) / ((d[j + 1] - d[j]) or 1.0)
        out.append(_lerp(pts[j], pts[j + 1], min(1.0, max(0.0, t))))
    return out


def plan_nearest(poly, x, z):
    """(distance, y) of the point of a polyline nearest to (x, z) in plan."""
    best = (1e9, 0.0)
    for a, b in zip(poly, poly[1:]):
        dx, dz = b[0] - a[0], b[2] - a[2]
        L = dx * dx + dz * dz
        t = 0.0 if L == 0 else max(0.0, min(1.0, ((x - a[0]) * dx + (z - a[2]) * dz) / L))
        px, pz = a[0] + dx * t, a[2] + dz * t
        dd = math.hypot(x - px, z - pz)
        if dd < best[0]:
            best = (dd, a[1] + (b[1] - a[1]) * t)
    return best


def point_in_plan(poly, x, z):
    """(x, z) inside the closed polygon of a polyline's points in plan (even-odd rule)."""
    inside_ = False
    n = len(poly)
    for i in range(n):
        a, b = poly[i], poly[(i + 1) % n]
        if (a[2] > z) != (b[2] > z):
            xc = a[0] + (z - a[2]) * (b[0] - a[0]) / (b[2] - a[2])
            if x < xc:
                inside_ = not inside_
    return inside_


def winding(view):
    """+1 if the subsection's triangles turn counter-clockwise about their stored normals
    (cross(b - a, c - a) along the normal), -1 if clockwise."""
    s = 0.0
    for t in view.ids()[:4000]:
        a, b, c = view.tris[t]
        P = view.vp.pos
        g = _cross(_sub(P[b], P[a]), _sub(P[c], P[a]))
        n = _add(_add(view.vp.frame(a)[0], view.vp.frame(b)[0]), view.vp.frame(c)[0])
        s += math.copysign(1.0, _dot(g, n)) if _len(g) > 1e-12 else 0.0
    return 1 if s >= 0 else -1


class Mesh:
    """Generated geometry: positions, triangles (counter-clockwise seen from the visible side), then
    per-vertex normals averaged over the triangles of each vertex (corners split by the caller)."""

    def __init__(self):
        self.p = []
        self.t = []

    def v(self, p):
        self.p.append(tuple(p))
        return len(self.p) - 1

    def tri(self, a, b, c):
        self.t.append((a, b, c))

    def quad(self, a, b, c, d):
        """a b c d counter-clockwise from the visible side."""
        self.tri(a, b, c)
        self.tri(a, c, d)

    def normals(self):
        acc = [(0.0, 0.0, 0.0)] * len(self.p)
        for a, b, c in self.t:
            g = _cross(_sub(self.p[b], self.p[a]), _sub(self.p[c], self.p[a]))
            for i in (a, b, c):
                acc[i] = _add(acc[i], g)
        return [_norm(n) or (0.0, 1.0, 0.0) for n in acc]

    def emit(self, view, uvraw, sh_c00=SH_C00):
        """Append to a subsection view (its pool, its UV bytes); returns the triangle count."""
        nrm = self.normals()
        w = winding(view)
        idx = [view.vp.add(p, n, uvraw, t=any_perpendicular(n), sh=sh_lobe(n, sh_c00)) for p, n in zip(self.p, nrm)]
        for a, b, c in self.t:
            if w > 0:
                view.add_tri(idx[a], idx[b], idx[c])
            else:
                view.add_tri(idx[a], idx[c], idx[b])
        return len(self.t)


# ----------------------------------------------------------------------------------------------
# recipe: the 2003 Porsche Boxster S (FM3's POR_BoxsterS_03) with its top down
#
# Measured on the converted model (model space +x right, +y up, front -z, metres). FM3
# modelled the car with its hardtop: in _lod0 the roof is a connected piece of its own in
# body/body (4,064 triangles, z -0.15..0.98, y 0.70..1.11), the rear window is part glassR,
# its seals pieces of body/rubber_trim and body/chrome; in _cockpit the roof is two side
# rails of a_pillar/body (1,423 each), with door-glass seals (a_pillar/rubber_trim, black)
# running up the A-pillars and along the roof; interior/headliner lines the whole roof (one
# piece, 1,122 triangles, from the A-pillar trims to the rear window), interior/mottled
# holds the roof panel and the rear shelf, interior/solid the rear-window frame; door glass
# glassLF / glassRF; in the lower-LOD file the roof is welded to the body shell (LOD1: one
# piece of 3,386 triangles) and interior is one sheet. The open car: roof, rear window,
# door glass, roof liner and seals behind the windscreen header go; the windscreen with its
# frame and header, the sun visors and mirror, the hoops and seats stay; a black deck cover
# closes the opening behind the hoops (to the black rubber rim FM3 modelled for the
# hardtop, body/black in _lod0) and a ribbed black seal closes the header's open back.

ROOF_BOX = (-0.80, 0.80, 0.69, 1.20, -0.16, 1.25)     # pieces wholly in it: roof, rails, rear-window seals
ROOF_INT_BOX = (-0.80, 0.80, 0.86, 1.20, -0.12, 1.25)  # cockpit interior pieces in the roof (liner panel,
                                                       # dome light ...)
REAR_INT_BOX = (-0.80, 0.80, 0.745, 1.20, 0.70, 1.25)  # ... and above the deck behind the hoops (rear-window
                                                       # frame and surround)
HEADER_KEEP = (-0.62, 0.62, 0.88, 1.08, -0.32, 0.07)  # interior pieces kept at the header: sun visors (two
                                                       # headliner pieces of 91 triangles, z -0.10..0.05), their
                                                       # clips, the mirror and its mount
DEFLECTOR_BOX = (-0.30, 0.30, 0.70, 0.95, 0.60, 0.70)  # interior/glass between the hoops (24 triangles)
TUCK_IN, TUCK_OUT, TUCK_GAP = 0.0015, 0.006, 0.0008  # the cove's top ledge under the skin's top edge: from
                                                     # TUCK_IN to TUCK_OUT outboard of it, TUCK_GAP under the skin
DOOR_TOP_Y = 0.700    # the door card's / outer skin's top line at the door's rear end (y 0.691 / 0.695)
SAIL_BACK_Z = -0.24    # the sail panel behind the mirror ends here ...
# ... its top edge (z -> y): the topmost open-edge points of the _lod0 frame / mirror-base pieces at |x| > 0.6
SAIL_TOP = Curve([-0.50, -0.45, -0.40, -0.35, -0.30, -0.25], [0.685, 0.708, 0.721, 0.757, 0.787, 0.808])
HEADER_SEAL_BOX =(-0.62, 0.62, 0.96, 1.07, -0.165, -0.095)   # the hardtop's seal on the header top
SHELF_BOX =(-0.66, 0.66, 0.66, 0.77, 0.60, 1.08)     # the rear shelf under the cover
VISOR_FITTINGS = (0.12, 0.52, 0.94, 1.03, -0.20, 0.06)   # |x| from, to; y; z: the visors' fittings on the header
BELT_Y = 0.712          # door tops / beltline y 0.69..0.70: seals above it behind the header go
COVER_FRONT_Z = 0.685   # deck cover front edge: behind the hoop bulkhead's top (z 0.62..0.69) and the
                        # rear shelf's front (interior/mottled from z 0.62, y 0.70)
COVER_SKIRT_Y = 0.600  # the cover's front skirt reaches down
                        # past the door-corner cove's base
COVER_DROP = 0.015      # cover surface below the rim's inner edge (the reference: just below the edge)
COVER_TUCK = 0.004      # cover edge pushed under the rim (outward) so no gap shows at its inner edge
HEADER_HALF = 0.60      # the black edge's header part: x -0.60..0.60 (measured from the windscreen frame) ...
PILLAR_LIFT = 0.003     # the edge's half-round lifted off the slot on the pillars (see edge_bead_mesh)
PILLAR_X = 0.61         # ... its pillar parts from |x| 0.61 out, up each A-pillar's back edge from the door top


def _find(files, suffix):
    """The model file of a car with this suffix ("" = the lower-LOD body file <media>.carbin)."""
    for n in files:
        low = n.lower()
        if suffix and low.endswith(suffix):
            return n
    for n in files:
        low = n.lower()
        if not suffix and not any(low.endswith(s) for s in ("_lod0.carbin", "_cockpit.carbin")) and \
                "_caliper" not in low and "_rotor" not in low and low.endswith(".carbin"):
            return n
    raise CarbinError(f"no model file *{suffix or '.carbin'} in the car")


def measure_rim(e, report):
    """The deck opening's rim: the inner edge of the black rubber rim FM3 modelled for the hardtop
    (_lod0 body/black, y > 0.66 behind z 0.5), ordered right front -> rear -> left front; (x, y, z)."""
    v = e.subs("body", ["black"], [0])[0]
    # (behind z 1.2 the same subsection holds the third brake light's black surround, z 1.32..1.34)
    pts = [p for p in boundary_points(v, v.ids()) if p[1] > 0.66 and 0.5 < p[2] < 1.2 and abs(p[0]) < 0.8]
    zc = 0.72
    bins = {}
    for p in pts:
        a = math.degrees(math.atan2(p[0], p[2] - zc))
        r = math.hypot(p[0], p[2] - zc)
        k = int(math.floor(a / 1.5))
        if k not in bins or r < bins[k][0]:
            bins[k] = (r, p)
    loop = [bins[k][1] for k in sorted(bins, reverse=True)]       # +x (right) first
    loop = [p for p in loop if p[2] >= COVER_FRONT_Z - 0.03]
    xs, ys, zs = smooth([p[0] for p in loop]), smooth([p[1] for p in loop]), smooth([p[2] for p in loop])
    loop = list(zip(xs, ys, zs))
    if len(loop) < 40 or max(p[2] for p in loop) < 1.0:
        raise CarbinError(f"deck rim not found ({len(loop)} points)")
    report["boxster: deck rim points (inner edge of the black rim)"] = len(loop)
    return loop


def measure_header(e, report):
    """The windscreen header's top-back edge (where the hardtop sat): per 2 cm of x, the rearmost
    point of the top 2 cm of the _lod0 windscreen frame (body/body piece z -0.54..-0.10) and its seals
    (body/rubber_trim and chrome pieces in front of z -0.1).  Returns (z(x), y(x)) curves."""
    cols = {}
    for mat, small in (("body", False), ("rubber_trim", True), ("chrome", True)):
        for v in e.subs("body", [mat], [0]):
            for piece in v.pieces():
                lo, hi = v.bbox(piece)
                if not (lo[2] > -0.62 and hi[2] < -0.05 and hi[1] > 1.0):
                    continue
                if not small and hi[0] - lo[0] < 1.0:
                    continue
                for t in piece:
                    a, b, c = v.points(t)
                    for u, w in ((a, b), (b, c), (c, a)):           # edges sampled every quarter
                        for s in (0.0, 0.25, 0.5, 0.75):
                            p = _lerp(u, w, s)
                            if abs(p[0]) > HEADER_HALF + 0.03:
                                continue
                            k = int(math.floor(p[0] / 0.02))
                            cols.setdefault(k, []).append(p)
    xs, zs, ys = [], [], []
    for k in sorted(cols):
        ps = cols[k]
        top = max(p[1] for p in ps)
        back = max((p for p in ps if p[1] > top - 0.02), key=lambda p: p[2])
        xs.append((k + 0.5) * 0.02)
        zs.append(back[2])
        ys.append(top)
    if len(xs) < 40:
        raise CarbinError(f"windscreen header not found ({len(xs)} columns)")
    report["boxster: header columns measured"] = len(xs)
    return Curve(xs, smooth(zs, 2)), Curve(xs, smooth(ys, 2))


def fit_surface(pts):
    """Least-squares y = a + b z + c x^2 + d z^2 + e x^2 z through points; returns f(x, z)."""
    basis = lambda x, z: (1.0, z, x * x, z * z, x * x * z)   # noqa: E731
    n = 5
    A = [[0.0] * n for _ in range(n)]
    B = [0.0] * n
    for x, y, z in pts:
        f = basis(x, z)
        for i in range(n):
            B[i] += f[i] * y
            for j in range(n):
                A[i][j] += f[i] * f[j]
    for i in range(n):                                   # Gauss-Jordan with partial pivoting
        p = max(range(i, n), key=lambda r: abs(A[r][i]))
        A[i], A[p] = A[p], A[i]
        B[i], B[p] = B[p], B[i]
        for r in range(n):
            if r != i and A[i][i]:
                k = A[r][i] / A[i][i]
                for c in range(i, n):
                    A[r][c] -= k * A[i][c]
                B[r] -= k * B[i]
    coef = [B[i] / A[i][i] for i in range(n)]
    return lambda x, z: sum(c * f for c, f in zip(coef, basis(x, z)))


def cover_drop(z):
    """How far the cover sits below the rim's inner edge: 4 mm at the front corners (the shelf's front
    lies at y 0.70 there), 15 mm from z 0.80 back."""
    t = max(0.0, min(1.0, (z - 0.70) / 0.10))
    return 0.004 + (COVER_DROP - 0.004) * t


def cover_mesh(rim, n_rim, rings, n_front, skirt=True):
    """The deck cover: a panel inside the rim (its outline the rim's inner edge pushed COVER_TUCK under
    the rim, cover_drop below it), front edge straight across at COVER_FRONT_Z, filled by rings toward
    its centre; a skirt from under the rim down to the panel's edge (and below the front edge) closes
    the side view of the gap."""
    loop = [p for p in rim if p[2] >= COVER_FRONT_Z]
    loop = resample(loop, n_rim)
    cx = 0.0
    cz = sum(p[2] for p in loop) / len(loop)

    def out(p, d):
        dx, dz = p[0] - cx, p[2] - cz
        n = math.hypot(dx, dz) or 1.0
        return (p[0] + dx / n * d, p[1], p[2] + dz / n * d)
    edge = []                                           # outline, right front -> rear -> left front -> front
    for p in loop:
        q = out(p, COVER_TUCK)
        edge.append((q[0], p[1] - cover_drop(p[2]), q[2]))
    a, b = edge[-1], edge[0]                            # left front corner -> right front corner
    for i in range(1, n_front):
        t = i / n_front
        edge.append((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, COVER_FRONT_Z))
    edge = [(p[0], p[1], COVER_FRONT_Z) if p[2] < COVER_FRONT_Z else p for p in edge]
    # inside the outline the panel follows a smooth surface fitted to the outline's heights
    # (y = a + b z + c x^2 + d z^2 + e x^2 z, symmetric in x) so it reads as one flat-ish lid
    surf = fit_surface(edge)
    m = Mesh()
    ring_ids = []
    for s in (1.0,) + tuple(rings):
        row = []
        for p in edge:
            x, z = cx + (p[0] - cx) * s, cz + (p[2] - cz) * s
            row.append(m.v((x, p[1] if s == 1.0 else surf(x, z), z)))
        ring_ids.append(row)
    cy = surf(cx, cz)
    centre = m.v((cx, cy, cz))
    K = len(edge)
    # the outline runs clockwise seen from above (+x first, then rear = +z): faces wound so that they
    # turn counter-clockwise seen from above
    for r in range(len(ring_ids) - 1):
        A, B = ring_ids[r], ring_ids[r + 1]
        for i in range(K):
            j = (i + 1) % K
            m.quad(A[i], B[i], B[j], A[j])
    last = ring_ids[-1]
    for i in range(K):
        m.tri(last[i], centre, last[(i + 1) % K])
    if _cross_y(m) < 0:
        m.t = [(a, c, b) for a, b, c in m.t]
    if skirt:
        # rim skirt (visible from inside the opening: faces toward the centre)
        tops = []
        bots = []
        for p in loop:
            q = out(p, COVER_TUCK)
            tops.append(m.v((q[0], p[1] - 0.002, q[2])))
            bots.append(m.v((q[0], p[1] - cover_drop(p[2]) - 0.002, q[2])))
        for i in range(len(loop) - 1):
            _quad_facing(m, tops[i], tops[i + 1], bots[i + 1], bots[i], (cx, cy, cz))
        # front skirt: from the front edge down below the shelf's front (y 0.69)
        fr = [edge[len(loop) - 1]] + edge[len(loop):] + [edge[0]]
        ft = [m.v((p[0], p[1] - 0.001, p[2] + 0.001)) for p in fr]
        fb = [m.v((p[0], COVER_SKIRT_Y, p[2] + 0.001)) for p in fr]
        for i in range(len(fr) - 1):
            _quad_facing(m, ft[i], ft[i + 1], fb[i + 1], fb[i], (0.0, 0.70, COVER_FRONT_Z - 0.5))
    return m


def _cross_y(m):
    """Sum of the y components of the face normals (orientation test for the cover)."""
    s = 0.0
    for a, b, c in m.t:
        s += _cross(_sub(m.p[b], m.p[a]), _sub(m.p[c], m.p[a]))[1]
    return s


def _quad_facing(m, a, b, c, d, toward):
    """A quad wound so that its face normal points toward a point."""
    P = m.p
    g = _cross(_sub(P[b], P[a]), _sub(P[c], P[a]))
    mid = _mul(_add(_add(P[a], P[b]), _add(P[c], P[d])), 0.25)
    if _dot(g, _sub(toward, mid)) >= 0:
        m.quad(a, b, c, d)
    else:
        m.quad(a, d, c, b)


def measure_edge_path(L0, CK, hz, hy, report):
    """The open edge the hardtop left round the windscreen frame, from each door top up the A-pillar's
    back edge, round the corner and across the header: pairs (S, T) of the outer skin's open edge (S:
    `_lod0` windscreen frame piece; on the pillars per 1.5 cm of height its rearmost open-edge point, on the
    header the measured top-back edge) and the inner trim's open edge nearest to it (T: the kept cockpit
    headliner, no further forward than S).  Between them the frame is open: on the pillars a 3-4 cm strip on
    the outer back side (FM3's door-glass seal sat there), on the header its 4-5 cm high back."""
    v = L0.subs("body", ["body"], [0])[0]
    frame = None
    for piece in v.pieces():
        lo, hi = v.bbox(piece)
        if lo[2] > -0.62 and hi[2] < -0.05 and hi[1] > 1.0 and hi[0] - lo[0] > 1.0:
            frame = piece
    if frame is None:
        raise CarbinError("windscreen frame piece not found")
    pts = boundary_points(v, frame, 0.004)
    pillars = []
    for sgn in (-1.0, 1.0):
        bins = {}
        for p in pts:
            if p[0] * sgn >= PILLAR_X and BELT_Y <= p[1] <= 0.95 and p[2] > -0.5:
                k = int(math.floor(p[1] / 0.015))
                if k not in bins or p[2] > bins[k][2]:
                    bins[k] = p
        side = [bins[k] for k in sorted(bins)]
        if len(side) < 10:
            raise CarbinError(f"A-pillar back edge not found ({len(side)} points)")
        pillars.append(side)
    header = [(x, hy(x), hz(x)) for x in [-HEADER_HALF + 0.02 * i for i in range(int(round(2 * HEADER_HALF / 0.02)) + 1)]]
    S = pillars[0] + header + pillars[1][::-1]
    S = list(zip(smooth([p[0] for p in S], 2), smooth([p[1] for p in S], 2), smooth([p[2] for p in S], 2)))
    # inner trim edge: the largest kept headliner piece's open edges (the visors are pieces of their own)
    hv = CK.subs("interior", ["headliner"])[0]
    trim = max(hv.pieces(), key=len)
    cand = boundary_points(hv, trim, 0.004)
    T = []
    for s in S:
        best, bd = None, 0.09
        for c in cand:
            if c[2] < s[2] - 0.01:
                continue
            d = _len(_sub(c, s))
            if d < bd:
                best, bd = c, d
        T.append(best if best is not None else (s[0], s[1] - 0.04, s[2]))
    T = list(zip(smooth([p[0] for p in T], 1), smooth([p[1] for p in T], 1), smooth([p[2] for p in T], 1)))
    report["boxster: header / pillar edge stations measured"] = len(S)
    return S, T


def boundary_loop(view, tids):
    """The open edges of a set of triangles chained into one closed loop of positions (the longest loop)."""
    cnt = Counter()
    rep = {}
    for t in tids:
        ks = [wkey(view.vp.pos[i]) for i in view.tris[t]]
        for i, k in zip(view.tris[t], ks):
            rep[k] = view.vp.pos[i]
        for u, w in ((0, 1), (1, 2), (2, 0)):
            cnt[(min(ks[u], ks[w]), max(ks[u], ks[w]))] += 1
    nb = {}
    for (u, w), n in cnt.items():
        if n == 1:
            nb.setdefault(u, []).append(w)
            nb.setdefault(w, []).append(u)
    best = []
    seen = set()
    for start in nb:
        if start in seen:
            continue
        loop, prev, cur = [start], None, start
        seen.add(start)
        while True:
            nxt = [x for x in nb[cur] if x != prev and x not in seen]
            if not nxt:
                break
            prev, cur = cur, nxt[0]
            seen.add(cur)
            loop.append(cur)
        if len(loop) > len(best):
            best = loop
    return [rep[k] for k in best]


def tube_mesh(loop, r, k):
    """A closed tube of radius r (k sides) along a closed loop of positions (a frame round a pane)."""
    m = Mesh()
    n = len(loop)
    rings = []
    cen = _mul(tuple(sum(p[a] for p in loop) for a in range(3)), 1.0 / n)
    for i in range(n):
        tan = _norm(_sub(loop[(i + 1) % n], loop[i - 1])) or (1.0, 0.0, 0.0)
        out = _sub(loop[i], cen)
        out = _norm(_sub(out, _mul(tan, _dot(out, tan)))) or (0.0, 1.0, 0.0)
        side = _norm(_cross(tan, out)) or (0.0, 0.0, 1.0)
        rings.append([m.v(_add(loop[i], _add(_mul(out, r * math.cos(2 * math.pi * j / k)),
                                             _mul(side, r * math.sin(2 * math.pi * j / k))))) for j in range(k)])
    for i in range(n):
        A, B = rings[i], rings[(i + 1) % n]
        mid = loop[i]
        for j in range(k):
            j2 = (j + 1) % k
            quad_mid = _mul(_add(_add(m.p[A[j]], m.p[B[j]]), _add(m.p[B[j2]], m.p[A[j2]])), 0.25)
            _quad_facing(m, A[j], B[j], B[j2], A[j2], _add(quad_mid, _mul(_sub(quad_mid, mid), 2.0)))
    return m


def corner_slope_mesh(side, nz=24, nu=6, x_out=0.724, x_in=0.640, x_base=0.580, y_top=0.700, y_base=0.630,
                      y_low=0.500, z0=0.534, z1=0.700, clamp=None):
    """The door's rear top corner, the player's sketch (player-sketch-door-fill.png): a cove filling the
    corner between the body side and a flat base, extruded from the door card's rear end (z0, 1 mm into
    its end face) to the hoop / deck cover (z1). Section (|x|, y): a wall just under the body's inner
    edge (x_out) up to the door-top line, a quarter-round cove down to the base at x_in (steep at the
    top, flat at the bottom, facing up and inboard), the flat base on to x_base under FM3's round piece.
    Built as a closed solid down to y_low (an inboard skirt at x_base, a floor, the outboard wall): the
    hollow rear quarter under it showed the ground through the corner from outside and through the door
    card's end from inside. clamp(z, y) -> the largest |x| allowed (inboard of the body skin's inner
    side: the wall otherwise showed through the rear wing, the skin curving inboard toward its top edge)."""
    prof = [(x_out, y_low + (y_top - y_low) * j / 8) for j in range(8)]
    prof.append((x_out + 0.001, y_top))                       # the ledge's outboard end (placed under the skin)
    for j in range(nu + 1):
        th = 0.5 * math.pi * j / nu
        prof.append((x_in + (x_out - x_in) * math.cos(th), y_top - (y_top - y_base) * math.sin(th)))
    prof += [(x_base, y_base), (x_base, y_low)]
    area = sum(prof[k][0] * prof[(k + 1) % len(prof)][1] - prof[(k + 1) % len(prof)][0] * prof[k][1]
               for k in range(len(prof)))
    sg = 1.0 if area > 0 else -1.0
    m = Mesh()
    rows = []
    for i in range(nz + 1):
        z = z0 + (z1 - z0) * i / nz
        row = []
        for x, y in prof:
            if clamp and y >= y_top - 1e-6:
                # the cove's top is a ledge tucked under the skin's top edge: from just
                # outboard of the edge's inner lip to TUCK_OUT beyond it, TUCK_GAP under
                # the skin's surface all the way (hidden from outside and from above;
                # standing 6 mm off it left a see-through slit along the door-top line)
                ex, ey = clamp.edge(z)
                x = ex + (TUCK_OUT if x > x_out else TUCK_IN)
                s = clamp.under(z, x)
                y = (s if s is not None else ey) - TUCK_GAP
            elif clamp:
                x = min(x, clamp(z, y))
            row.append(m.v((side * x, y, z)))
        rows.append(row)
    K = len(prof)
    for i in range(nz):
        A, B = rows[i], rows[i + 1]
        for k in range(K):
            k2 = (k + 1) % K
            (x1, y1), (x2, y2) = prof[k], prof[k2]
            nrm = (side * sg * (y2 - y1), -sg * (x2 - x1), 0.0)       # outward in the section
            mid = _mul(_add(_add(m.p[A[k]], m.p[A[k2]]), _add(m.p[B[k2]], m.p[B[k]])), 0.25)
            _quad_facing(m, A[k], A[k2], B[k2], B[k], _add(mid, nrm))
    cx = x_out - 0.012
    cy = y_low + 0.012
    for r, dz in ((0, -1.0), (nz, 1.0)):                        # end caps, fanned from inside the solid
        row = rows[r]
        z = m.p[row[0]][2]
        c = m.v((side * cx, cy, z))
        for k in range(K):
            a_, b_ = row[k], row[(k + 1) % K]
            g = _cross(_sub(m.p[a_], m.p[c]), _sub(m.p[b_], m.p[c]))
            if abs(_len(g)) < 1e-12:
                continue
            m.tri(c, a_, b_) if g[2] * dz >= 0 else m.tri(c, b_, a_)
    return m

def measure_skin_inner(L0, margin=0.006):
    """clamp(z, y): the largest |x| a generated piece may reach at the door's rear corner, `margin` inboard of
    the body skin (_lod0 body/body, both sides alike), measured per 1 cm of z and 5 mm of y from the skin's
    sections: the rear wing bulges out lower down and curls inboard toward its top edge."""
    v = L0.subs("body", ["body"], [0])[0]
    tris = [v.points(t) for t in v.ids()]
    tris = [t for t in tris if max(p[2] for p in t) > 0.48 and min(p[2] for p in t) < 0.74 and
            max(abs(p[0]) for p in t) > 0.66 and max(p[1] for p in t) > 0.40]
    zs = [0.49 + 0.01 * i for i in range(25)]
    ys = [0.40 + 0.005 * j for j in range(64)]
    grid = {}
    top = {}
    for zi, z in enumerate(zs):
        for t in tris:
            d = [p[2] - z for p in t]
            for a, b in ((0, 1), (1, 2), (2, 0)):
                if (d[a] <= 0 < d[b]) or (d[b] <= 0 < d[a]):
                    k = d[a] / (d[a] - d[b])
                    p = _lerp(t[a], t[b], k)
                    if abs(p[0]) < 0.66:
                        continue
                    if p[1] > top.get(zi, (0.0, -1.0))[1]:
                        top[zi] = (abs(p[0]), p[1])
                    yi = int(round((p[1] - ys[0]) / 0.005))
                    if 0 <= yi < len(ys):
                        key = (zi, yi)
                        grid[key] = min(grid.get(key, 9.0), abs(p[0]))
    # the door top as seen from outside: every material of _lod0's body part (the skin's inner lip is a separate
    # trim piece in places, with a notch between it and the paint at z ~0.66)
    top_tris = []
    for sv in L0.subs("body", None, [0]):
        for t in sv.ids():
            p3 = sv.points(t)
            if max(p[2] for p in p3) > 0.50 and min(p[2] for p in p3) < 0.72 and \
                    max(abs(p[0]) for p in p3) > 0.66 and max(p[1] for p in p3) > 0.66:
                top_tris.append(p3)

    def section(z):
        """The door top's section at exactly z, as (|x|, y) segments outboard of |x| 0.66."""
        segs = []
        for t in top_tris:
            d = [p[2] - z for p in t]
            pts = []
            for a, b in ((0, 1), (1, 2), (2, 0)):
                if (d[a] <= 0 < d[b]) or (d[b] <= 0 < d[a]):
                    p = _lerp(t[a], t[b], d[a] / (d[a] - d[b]))
                    pts.append((abs(p[0]), p[1]))
            if len(pts) == 2 and max(p[0] for p in pts) >= 0.66 and max(p[1] for p in pts) > 0.66:
                segs.append(pts)
        return segs

    def edge(z):
        """The skin's top inner edge at z: its highest section point outboard of |x| 0.66 (the door-top line)."""
        pts = [p for s in section(z) for p in s if p[0] >= 0.66]
        if not pts:
            zi = min(len(zs) - 1, max(0, int(round((z - zs[0]) / 0.01))))
            near = [top[k] for k in (zi, zi - 1, zi + 1) if k in top]
            return near[0] if near else (0.720, 0.703)
        return max(pts, key=lambda p: p[1])

    def under(z, ax):
        """The lowest height of the door top's surface within 3 mm of z and 2 mm of |x| ax (its highest crossing
        at each sample: the paint, the inner trim lip and the steps between them); None if nothing spans ax."""
        low = None
        for zz in (z - 0.003, z, z + 0.003):
            segs = section(zz)
            for xx in (ax - 0.002, ax, ax + 0.002):
                best = None
                for (x1, y1), (x2, y2) in segs:
                    if min(x1, x2) <= xx <= max(x1, x2) and x1 != x2:
                        y = y1 + (y2 - y1) * (xx - x1) / (x2 - x1)
                        best = y if best is None else max(best, y)
                if best is not None:
                    low = best if low is None else min(low, best)
        return low

    def clamp(z, y):
        zi = min(len(zs) - 1, max(0, int(round((z - zs[0]) / 0.01))))
        yi = min(len(ys) - 1, max(0, int(round((y - ys[0]) / 0.005))))
        best = 9.0
        for dz in (-1, 0, 1):
            for dy in (-1, 0, 1):
                best = min(best, grid.get((zi + dz, yi + dy), 9.0))
        return best - margin
    clamp.edge = edge
    clamp.under = under
    return clamp

def door_end_mesh(side, z=0.536, flip=False, clamp=None):
    """A flat black face closing the door card's open rear end (FM3 modelled the door as an open shell:
    from behind, past the cut roof lining). Section (|x|, y): 3-4 mm under the door card's top as
    measured at z 0.53 (flush with it, its edge showed above the door from outside), down its inner
    face, across under the skin; flip = the other side of the face (it is seen from both)."""
    outline = [(0.720, 0.698), (0.710, 0.693), (0.695, 0.690), (0.680, 0.682), (0.665, 0.657), (0.657, 0.620),
               (0.657, 0.450), (0.830, 0.450), (0.830, 0.560), (0.790, 0.630)]
    m = Mesh()
    if clamp:
        outline = [(min(x, clamp(z, y)), y) for x, y in outline]
    pts = [m.v((side * x, y, z)) for x, y in outline]
    cx = sum(x for x, _ in outline) / len(outline)
    cy = sum(y for _, y in outline) / len(outline)
    c = m.v((side * cx, cy, z))
    want = -1.0 if flip else 1.0                               # +z (toward the cabin's rear) or -z
    for i in range(len(pts)):
        a_, b_ = pts[i], pts[(i + 1) % len(pts)]
        g = _cross(_sub(m.p[a_], m.p[c]), _sub(m.p[b_], m.p[c]))
        m.tri(c, a_, b_) if g[2] * want >= 0 else m.tri(c, b_, a_)
    return m

def resample_pairs(S, T, n):
    """n stations evenly spaced along S's arc length, T interpolated at the same parameters."""
    d = [0.0]
    for a, b in zip(S, S[1:]):
        d.append(d[-1] + _len(_sub(b, a)))
    outS, outT = [], []
    j = 0
    for i in range(n):
        s = d[-1] * i / (n - 1)
        while j < len(d) - 2 and d[j + 1] < s:
            j += 1
        t = min(1.0, max(0.0, (s - d[j]) / ((d[j + 1] - d[j]) or 1.0)))
        outS.append(_lerp(S[j], S[j + 1], t))
        outT.append(_lerp(T[j], T[j + 1], t))
    return outS, outT


def edge_bead_mesh(S, T, n, k, h=0.010, ov=-0.004, ov_in=0.012):
    """The black rubber edge round the windscreen frame (the corner reference: one continuous
    rounded edge): at each station a half-round from 4 mm inside the skin edge S across to 12 mm beyond the
    trim edge T (lapping over the trim's clipped edge), standing `h` proud, closed by a flat base just inside
    the opening (a tube: nothing shows through it); swept from one door top over the header to the other, its
    ends rounded off and capped.  The skin-side foot stops short of the skin: lapping onto it (the first build:
    3 mm) laid the bead's flank in the skin's own plane along the pillars, and in game the body colour fought
    through it."""
    S, T = resample_pairs(S, T, n)
    m = Mesh()
    rows, outs = [], []
    for i in range(n):
        s, t_ = S[i], T[i]
        along = _sub(t_, s)
        w = _len(along)
        along = _norm(along) or (0.0, -1.0, 0.0)
        tan = _norm(_sub(S[min(n - 1, i + 1)], S[max(0, i - 1)])) or (1.0, 0.0, 0.0)
        out = _norm(_cross(tan, along)) or (0.0, 0.0, 1.0)
        # the skin wraps round each pillar just outboard of S, so there a bead standing outward
        # from the slot lay in the skin's own surface and the body colour fought through it in
        # game; on the pillars the whole half-round is lifted PILLAR_LIFT off the slot (the
        # tube's base stays in it) and laps 3 mm onto the skin, on the header its foot stops 4
        # mm short of the top-back edge (there its first facets lay in the header top's plane)
        ramp = max(0.0, min(1.0, (abs(s[0]) - 0.615) / 0.03))        # header -> pillar, round the corner
        rough = (math.copysign(0.7, s[0]) if abs(s[0]) > PILLAR_X - 0.05 else 0.0, 0.3, 1.0)
        if _dot(out, rough) < 0:
            out = _mul(out, -1.0)
        ovs = ov * (1 - ramp) + 0.003 * ramp
        lift = PILLAR_LIFT * ramp
        e = min(i, n - 1 - i)
        hh = h * (0.35, 0.75)[e] if e < 2 else h            # the ends rounded off over two stations
        prof = []
        for j in range(k + 1):
            th = math.pi * j / k
            prof.append((-ovs + (w + ovs + ov_in) * (1 - math.cos(th)) / 2, lift + hh * math.sin(th)))
        prof += [(w + ov_in, -0.005), (-ovs, -0.005)]
        rows.append([m.v(_add(_add(s, _mul(along, a)), _mul(out, o))) for a, o in prof])
        area = sum(prof[q][0] * prof[(q + 1) % len(prof)][1] - prof[(q + 1) % len(prof)][0] * prof[q][1]
                   for q in range(len(prof)))
        sg = 1.0 if area > 0 else -1.0
        oo = []
        for q in range(len(prof)):
            (a1, o1), (a2, o2) = prof[q], prof[(q + 1) % len(prof)]
            oo.append(_add(_mul(along, sg * (o2 - o1)), _mul(out, -sg * (a2 - a1))))
        outs.append(oo)
    for r in range(n - 1):
        A, B = rows[r], rows[r + 1]
        for q in range(len(A)):
            q2 = (q + 1) % len(A)
            mid = _mul(_add(_add(m.p[A[q]], m.p[B[q]]), _add(m.p[B[q2]], m.p[A[q2]])), 0.25)
            _quad_facing(m, A[q], B[q], B[q2], A[q2], _add(mid, _add(outs[r][q], outs[r + 1][q])))
    for r, nb in ((0, 1), (n - 1, n - 2)):                    # end caps, facing away from the path
        row = rows[r]
        c = _mul(tuple(sum(m.p[q][a] for q in row) for a in range(3)), 1.0 / len(row))
        away = _sub(S[r], S[nb])
        ci = m.v(c)
        for q in range(len(row)):
            a_, b_ = row[q], row[(q + 1) % len(row)]
            g = _cross(_sub(m.p[a_], c), _sub(m.p[b_], c))
            if _dot(g, away) >= 0:
                m.tri(ci, a_, b_)
            else:
                m.tri(ci, b_, a_)
    return m


def boxster986_roadster(files, report):
    n0, nck, nlo = _find(files, "_lod0.carbin"), _find(files, "_cockpit.carbin"), _find(files, "")
    L0 = ModelEdit(files[n0], n0)
    CK = ModelEdit(files[nck], nck)
    LO = ModelEdit(files[nlo], nlo)
    rim = measure_rim(L0, report)
    hz, hy = measure_header(L0, report)

    def behind_header(p):
        return p[2] - hz(p[0])

    def above_belt(p):
        return p[1] - BELT_Y
    counts = Counter()

    def drop_pieces(e, part, mats, box, lods=None, keep_box=None, what=""):
        for v in e.subs(part, mats, lods):
            for piece in v.pieces():
                lo, hi = v.bbox(piece)
                if inside(lo, hi, box) and not (keep_box and inside(lo, hi, keep_box)):
                    counts[f"{e.name}: {what or part} triangles dropped"] += v.drop(piece)

    def cut(e, part, mats, fns, lods=None, what=""):
        for v in e.subs(part, mats, lods):
            d, a = v.cut_region(fns)
            counts[f"{e.name}: {what or part} triangles dropped / clipped"] += d
            counts[f"{e.name}: {what or part} triangles made by clipping"] += a

    # --- _lod0: roof piece, rear window, its seals; door / roof seals behind the header
    L0.drop_parts(["glassR"])
    drop_pieces(L0, "body", None, ROOF_BOX, what="body roof / rear-window pieces")
    # (body/black also holds the deck's rubber rim, which stays)
    cut(L0, "body", ["rubber_trim", "chrome"], [behind_header, above_belt], what="body seals behind the header")

    # --- _cockpit: door glass, roof rails, seals, liner behind the header, rear-window frame
    CK.drop_parts(["glassLF", "glassRF"])
    drop_pieces(CK, "a_pillar", None, ROOF_BOX, what="a_pillar roof rails")
    cut(CK, "a_pillar", ["rubber_trim", "black", "chrome"], [behind_header, above_belt], what="a_pillar seals behind the header")
    # FM3's small clear wind deflector between the hoops (interior/glass,
    # 24 triangles) goes; FM4 drew its `glass` not at all
    drop_pieces(CK, "interior", ["glass"], DEFLECTOR_BOX, what="interior wind deflector")
    others = [s.material for s in CK.c.model.parts[CK.part_index("interior")].subs if s.material != "headliner"]
    drop_pieces(CK, "interior", others, ROOF_INT_BOX, keep_box=HEADER_KEEP, what="interior roof pieces")
    drop_pieces(CK, "interior", others, REAR_INT_BOX, what="interior rear-window surround")
    # the rear shelf (one mottled piece of 14 triangles, y 0.68..0.75) lies almost in the deck cover's
    # surface, which hides it: it would show through in patches
    drop_pieces(CK, "interior", ["mottled"], SHELF_BOX, what="interior rear shelf (under the cover)")
    for v in CK.subs("interior", ["headliner"]):
        keep = set()
        for piece in v.pieces():
            lo, hi = v.bbox(piece)
            if inside(lo, hi, HEADER_KEEP) and len(piece) < 300:
                keep |= set(piece)                                  # the sun visors
        # kept below the door-top line ahead of the hoop bulkhead: the
        # body-side trim at the door's rear corner (the C-pillar lining's
        # foot), which closes the cabin side behind the door card
        d, a = v.cut_region([lambda p: p[2] - (hz(p[0]) - 0.003),
                             lambda p: max(p[1] - DOOR_TOP_Y, p[2] - COVER_FRONT_Z)],
                            [t for t in v.ids() if t not in keep])
        counts[f"{CK.name}: interior headliner triangles dropped / clipped"] += d
        counts[f"{CK.name}: interior headliner triangles made by clipping"] += a
        # the clipped trim's point at the top of each A-pillar (outside |x| 0.625 above y 0.90) would poke
        # out past the black edge that closes the corner
        d, a = v.cut_region([lambda p: abs(p[0]) - 0.625, lambda p: p[1] - 0.90, lambda p: p[2] + 0.13],
                            [t for t in v.ids() if t not in keep])
        counts[f"{CK.name}: interior headliner triangles dropped / clipped"] += d
        # the sun visors go: the two headliner pieces, and
        # their fittings on the header (VISOR_FITTINGS: hinge sleeves, labels, the outer pivot brackets
        # with their screws, the inner clips; the rear-view mirror and its mount at |x| < 0.11 stay)
        counts[f"{CK.name}: sun visors triangles dropped"] += v.drop(sorted(keep))
    for w in CK.subs("interior", ["plastic", "badge", "metal"]):
        for pc in w.pieces():
            plo, phi = w.bbox(pc)
            if len(pc) <= 80 and min(abs(plo[0]), abs(phi[0])) >= VISOR_FITTINGS[0] and \
                    max(abs(plo[0]), abs(phi[0])) <= VISOR_FITTINGS[1] and plo[0] * phi[0] > 0 and \
                    inside(plo, phi, (-1.0, 1.0) + VISOR_FITTINGS[2:]):
                counts[f"{CK.name}: sun visor fittings triangles dropped"] += w.drop(pc)
    # FM3's centre roof console (over the mirror, |x| < 0.11: plastic shell, metal mount, dome-light lens)
    # ran back onto the hardtop's lining, to z -0.04: clipped at the header's back edge
    for w in CK.subs("interior", ["plastic", "metal", "reflector"]):
        for pc in w.pieces():
            plo, phi = w.bbox(pc)
            if max(abs(plo[0]), abs(phi[0])) < 0.12 and plo[1] > 0.95 and phi[2] > -0.15:
                d, a_ = w.cut_region([lambda p: p[2] - hz(p[0])], pc)
                counts[f"{CK.name}: roof console behind the header triangles dropped / clipped"] += d

    # --- lower-LOD file: glass parts; the roof welded into body cut along the header's back and the
    # deck rim (the rim line carried forward along the beltline, y 0.70, to the header); the one-sheet
    # cabin's roof lining, side linings and rear-window surround
    LO.drop_parts(["glassR", "glassLF", "glassRF"])
    shelf_uv = {v.lod: v.donor_uv(lambda q: q[2] > 0.62 and 0.65 < q[1] < 0.8 and abs(q[0]) < 0.45)  # the rear shelf
                for v in LO.subs("interior", ["interior"])}
    ext_rim =[(rim[0][0] + 0.01, 0.698, -0.20), (rim[0][0] + 0.01, 0.698, rim[0][2] - 0.02)] + list(rim) + \
              [(rim[-1][0] - 0.01, 0.698, rim[-1][2] - 0.02), (rim[-1][0] - 0.01, 0.698, -0.20)]

    def above_rim(p):
        return p[1] - (plan_nearest(ext_rim, p[0], p[2])[1] + 0.006)

    def within_rim(p):
        """> 0 inside the opening in plan or within 4 cm outside its edge (the rim the roof sat on);
        the deck and engine lid beyond stay whatever their height."""
        d = plan_nearest(ext_rim, p[0], p[2])[0]
        return 0.04 + d if point_in_plan(ext_rim, p[0], p[2]) else 0.04 - d

    def above_cover(p):
        return p[1] - (plan_nearest(rim, p[0], p[2])[1] - COVER_DROP + 0.004)
    cut(LO, "body", None, [behind_header, above_rim, within_rim], what="body roof (welded)")
    # (the hoops: |x| <= 0.57, z 0.58..0.73, up to y 0.95; the seats are parts of their own)
    for fns, lods, what in (
            ([behind_header, above_belt, lambda p: abs(p[0]) - 0.58], None, "interior side linings"),
            ([behind_header, lambda p: 0.56 - p[2], lambda p: p[1] - 0.86], None, "interior roof lining"),
            ([behind_header, lambda p: p[1] - 0.958], None, "interior roof lining"),
            # beside the hoops (LOD1-4 hoops: |x| < 0.49 above y 0.86; LOD5's coarse ones are wider)
            ([lambda p: p[2] - 0.50, lambda p: 0.80 - p[2], lambda p: abs(p[0]) - 0.52, lambda p: p[1] - 0.86],
             [1, 2, 3, 4], "interior side linings"),
            ([behind_header, lambda p: p[1] - 0.80], [5], "interior LOD5 cabin box above the deck"),   # no hoops there
            ([lambda p: p[2] - 0.75, above_cover], None, "interior rear-window surround")):
        cut(LO, "interior", ["interior"], fns, lods=lods, what=what)

    # --- FM3's door-glass seals up the A-pillars' back edges (pieces running along the door tops to
    # z 0.57, |x| 0.63..0.75): their parts above the beltline go, the generated edge takes their place
    # (the door-top waist seals stay)
    def pillar_seals(e, part, mats, lods=None, what=""):
        for v in e.subs(part, mats, lods):
            for piece in v.pieces():
                lo, hi = v.bbox(piece)
                if (lo[0] > 0.55 or hi[0] < -0.55) and hi[2] > 0.2 and lo[2] < -0.2:
                    # kept at the front: the channel along the sail (the
                    # triangle behind the mirror, whose top rises from the door
                    # top to y 0.81); cutting it left the door top open there
                    d, a = v.cut_region([lambda p: p[1] - (BELT_Y + 0.002),
                                         lambda p: max(p[2] - SAIL_BACK_Z, p[1] - (SAIL_TOP(p[2]) + 0.012))], piece)
                    counts[f"{e.name}: {what} triangles dropped / clipped"] += d
                    # at the door's rear end (z 0.54-0.57) the seal's clipped foot stood ~1 cm above the door
                    # top as a thin stick (the player's ingame-5 shot): clipped flush with the door top there
                    d, a = v.cut_region([lambda p: p[1] - 0.702, lambda p: p[2] - 0.50],
                                        [t for t in v.ids() if t in set(piece) or t >= v.n_orig])
                    counts[f"{e.name}: {what} triangles dropped / clipped"] += d
    # FM3's hardtop seal on the header's top (small rubber_trim pieces, y 0.97..1.06, z -0.16..-0.10): the
    # generated edge covers that line; left alone their ends hook out past it
    for e, part in ((L0, "body"), (CK, "a_pillar")):
        drop_pieces(e, part, ["rubber_trim", "chrome"], HEADER_SEAL_BOX, what="hardtop seal on the header")
    pillar_seals(L0, "body", ["rubber_trim", "chrome", "black"], what="door-glass seals up the A-pillars")
    pillar_seals(CK, "a_pillar", ["rubber_trim", "chrome", "black"], what="door-glass seals up the A-pillars")
    pillar_seals(CK, "interior", ["rubber"], what="inner door-glass seals up the A-pillars")
    pillar_seals(LO, "body", ["rubber_trim", "chrome", "black"], what="door-glass seals up the A-pillars")
    S, T = measure_edge_path(L0, CK, hz, hy, report)
    # the kept lining (A-pillar trims, the header's underside) from `headliner` to `plastic`: FM4's own open
    # cars use no headliner material at all (Z8, Corvette '60, 250 GT, SLR, Cobra: their pillar trims are
    # leather / plastic / rubber), and in the game's garage the Boxster's pillar trim showed as bare body
    # paint with dark bits through it [I: not drawn there]
    for v in CK.subs("interior", ["headliner"]):
        n = len(CK.move_tris(v, v.ids(), "plastic").tris)
        counts[f"{CK.name}: lining moved from headliner to plastic triangles"] += n
    # --- generated pieces: deck cover and the black edge round the windscreen frame, in the cabin parts
    # both the near car and the cockpit view draw (_cockpit interior/rubber) and in the lower-LOD cabin
    # (interior/interior, the shelf's texel), each LOD with fewer segments
    vr = CK.subs("interior", ["rubber"])[0]
    uv = vr.donor_uv()
    counts[f"{CK.name}: deck cover triangles (generated)"] += cover_mesh(rim, 44, (0.75, 0.5, 0.25), 14).emit(vr, uv)
    counts[f"{CK.name}: windscreen frame edge triangles (generated)"] += edge_bead_mesh(S, T, 96, 8).emit(vr, uv)
    # the door's rear top corner: from above a slot stays open between the body's top edge and the kept
    # lining, from the door card's end to the deck cover (vertical rays: |x| 0.645-0.71, z 0.55-0.685):
    # closed by a cove fill to the player's sketch (... "as if you were looking at the fill piece from the
    # side"; picked over stretching FM3's round piece: "B is the way to go"); FM3's round piece sits on its
    # base the Porsche crest on the steering wheel's hub is FM3's steering_wheel/metal (126 triangles, the
    # only metal there); FM4's default cockpit_metal PaintScale (0.002) drew it a blank dark shield (which
    # first blamed the texel alpha: that shader never reads it). Moved to `badge` (FM4's cockpit decals:
    # drawn where the texel alpha is high, here 255), same texels; kept there with fm4-metal-paint set
    for v in CK.subs("steering_wheel", ["metal"]):
        counts[f"{CK.name}: steering-wheel crest moved from metal to badge triangles"] += \
            len(CK.move_tris(v, v.ids(), "badge").ids())
    skin_in = measure_skin_inner(L0)
    vp_ = CK.subs("interior", ["plastic"])[0]
    uvp = vp_.donor_uv()
    for side in (-1.0, 1.0):
        counts[f"{CK.name}: door corner cove fill triangles (generated)"] += corner_slope_mesh(side, clamp=skin_in).emit(vp_, uvp)
        for flip in (False, True):
            counts[f"{CK.name}: door card's open rear end closed triangles (generated)"] += \
                door_end_mesh(side, flip=flip, clamp=skin_in).emit(vp_, uvp)
    detail = {1: (24, (0.6,), 8, 32, 4), 2: (18, (0.5,), 6, 22, 3), 3: (12, (), 4, 14, 2), 4: (10, (), 4, 10, 2),
              5: (8, (), 3, 8, 2)}
    for v in LO.subs("interior", ["interior"]):
        if v.lod not in detail:
            continue
        nr, rings, nf, ne, ke = detail[v.lod]
        uvl = shelf_uv[v.lod]
        counts[f"{LO.name}: deck cover triangles (generated, LOD1-5)"] += \
            cover_mesh(rim, nr, rings, nf, skirt=v.lod <= 2).emit(v, uvl)
        counts[f"{LO.name}: windscreen frame edge triangles (generated, LOD1-5)"] += edge_bead_mesh(S, T, ne, ke).emit(v, uvl)

    report.update(counts)
    return {n0: L0, nck: CK, nlo: LO}, dict(rim=rim, hz=hz, hy=hy)


# ----------------------------------------------------------------------------------------------
# FM3's 2006 Cayman S: its race front bumper's lip, the stock wing under the race wing, the wheel's centre cap
# (GitHub issue 63; only this recipe changes the car)

# The race front bumper's lower lip (bumperFrace / matte_colors) is the stock bumper's lip (bumperFa /
# matte_colors) corner for corner at LOD0-2 (every vertex within 0.7 mm of one; the stock lip's cell is near
# black, (16, 14, 16)), but FM3 mapped the race one onto the sheet's chrome swatch, pure white (255): matte_colors
# (FM3's and FM4's defaults alike: PaintColor 0, SpecularAmount 0.75, SpecularPower 20) drew it a flat bright
# white strip. The UVs are FM3's own (the source's FLOAT16 UVs read the same). A contrasting lip is right: the
# real 987's sport package has a silver one, so the lip keeps matte_colors on a grey cell. The sheet's uniform 197
# grey (the hood button's ground, u 0.66 v 0.31) still read nearly white in FM4's shop (lip pixels 190-205); the
# lip takes the grey of the wheels' spokes. In that F10, replayed, the near front wheel's spokes read 86-96
# (neutral) and the lip beside them 166 today; a flat grey texel g draws the lip's near end at about 0.93 g - 17,
# so the spokes' grey is a texel of about 111-122. Neither sheet has a large flat cell of it, and the two sheets'
# layouts differ there, so CAYMAN_LIP_GREY_UV is per LOD: on nodamage_lod0 a flat (115, 114, 115) patch in the
# grille's top band (texels x 756-759, y 268-269; the point at its middle, 1 texel from its sides, half a texel
# from its top and bottom), on nodamage a flat (115, 113, 115) patch (texels x 534-536, y 165-167; the point at
# its middle texel's centre). Every lip vertex of a LOD shares the one UV, so the lip samples that point at the
# base level (16-bit UVs: under 0.03 texel off). The F10 replayed with it: the lip's near end 91 against the
# spokes' 86-96. Each LOD's box round the chrome swatch (LOD0 on nodamage_lod0, u 0.678-0.687 v 0.90-0.99; LOD1-4
# on nodamage, u 0.037-0.071 v 0.214-0.216; no other matte_colors vertex of the part lies in them):
CAYMAN_LIP_CHROME_UV = {0: (0.670, 0.895, 0.695, 0.995), 1: (0.030, 0.210, 0.078, 0.220),
                        2: (0.030, 0.210, 0.078, 0.220), 3: (0.030, 0.210, 0.078, 0.220),
                        4: (0.030, 0.210, 0.078, 0.220)}
CAYMAN_LIP_GREY_UV = {0: (758 / 2048, 269 / 2048), 1: (535.5 / 1024, 166.5 / 1024), 2: (535.5 / 1024, 166.5 / 1024),
                      3: (535.5 / 1024, 166.5 / 1024), 4: (535.5 / 1024, 166.5 / 1024)}


def _f32(v):
    return struct.unpack(">f", struct.pack(">f", v))[0]


def _u16(v):
    return max(0, min(65535, int(round(v * 65535.0))))


def set_uvs(view, new_uv, what):
    """New UV0s {pool vertex: (u, v)} for vertices of SubView `view`. A pool vertex keeps one encoding, so the
    subsections sharing vertices with this one (fm3conv's UV groups: the LOD1-5 pool's same material over several
    LODs) share one UV0 transform: it is refitted over all their vertices (fm3conv's rule: offset = min, scale =
    max - min, as float32), every one of them re-encoded and the transform set on each."""
    sub, vp = view.sub, view.vp
    rs = RESTARTS[sub.ib.size]
    pool = [s for s in view.part.subs if (s.lod == 0) == (sub.lod == 0)]
    verts = {id(s): {i for i in s.ib.indices() if i not in rs and i < vp.n0} for s in pool}
    group, own = [sub], set(verts[id(sub)])
    grew = True
    while grew:
        grew = False
        for s in pool:
            if s not in group and own & verts[id(s)]:
                group.append(s)
                own |= verts[id(s)]
                grew = True
    tr = struct.unpack(">8f", sub.uvx)
    if any(s.uvx[:16] != sub.uvx[:16] for s in group):
        raise CarbinError(f"{view.part.name}/{view.material} LOD{view.lod}: subsections sharing vertices have "
                          f"different UV transforms; {what} cannot refit them")
    uv = {}
    for i in own:
        ru, rv = struct.unpack_from(">2H", vp.data, i * 32 + 8)
        uv[i] = new_uv.get(i, (tr[0] + ru / 65535.0 * tr[1], tr[2] + rv / 65535.0 * tr[3]))
    fit = []
    for k in (0, 1):
        lo = min(p[k] for p in uv.values())
        hi = max(p[k] for p in uv.values())
        fit.append((_f32(lo), _f32(hi - lo)))
    for i, p in uv.items():
        struct.pack_into(">2H", vp.data, i * 32 + 8,
                         *(0 if sc == 0 else _u16((p[k] - off) / sc) for k, (off, sc) in enumerate(fit)))
    for s in group:
        s.uvx = struct.pack(">4f", fit[0][0], fit[0][1], fit[1][0], fit[1][1]) + s.uvx[16:]
    vp.turned = True                                   # data changed: commit() writes the pool back
    return len(new_uv)


def grow_part_box(part, points, vp=None):
    """The part's box grown to hold `points`, symmetric about the part's offset as FM4's own parts' boxes are (min =
    -max on every axis). FM4 scales a part by its bounding radius max(|min|, |max|) (the paint shader's per-part
    c144.w) while the stored positions are a direction x length / |max| (VPool): a box grown on the min side only
    made FM4 draw the whole part scaled about its centre (the Cayman S '06's race wing, ~6 %). When the radius grows,
    the stored lengths of the part's open pool `vp` are re-encoded (vertices move by under 0.02 mm); the part's other,
    unopened pool must be empty."""
    f = list(part.floats())
    off, mn, mx = f[0:3], f[3:6], f[6:9]
    ext = [max([abs(mn[k]), abs(mx[k])] + [abs(p[k] - off[k]) + 1e-6 for p in points]) for k in range(3)]
    old_r = math.sqrt(sum(x * x for x in mx))
    r = math.sqrt(sum(x * x for x in ext))
    if r > old_r * (1 + 1e-9):
        if vp is None:
            raise CarbinError(f"{part.name}: the box's radius grows and no vertex pool to re-encode was given")
        other = part.pool_lod if vp.attr == "pool_lod0" else part.pool_lod0
        if other.count:
            raise CarbinError(f"{part.name}: the box's radius grows and its other vertex pool is not open")
        for i in range(vp.n):
            o = i * 32 + 6
            w = struct.unpack_from(">h", vp.data, o)[0]
            struct.pack_into(">h", vp.data, o, max(-32767, min(32767, int(round(w * old_r / r)))))
        vp.hm = r
        vp.turned = True
    part.xform = struct.pack(">9f", *off, *[-x for x in ext], *ext)
    check_part_radius(part)


def check_part_radius(part):
    """Raises if FM4 would draw the part scaled: its bounding radius max(|min|, |max|) above |max|, the radius the
    stored positions are encoded against."""
    f = part.floats()
    rmin = math.sqrt(sum(x * x for x in f[3:6]))
    rmax = math.sqrt(sum(x * x for x in f[6:9]))
    if rmin > rmax * (1 + 1e-6):
        raise CarbinError(f"{part.name}: FM4 would draw it scaled by {rmin / rmax:.5f} (|box min| {rmin:.4f} > "
                          f"|box max| {rmax:.4f})")


def copy_part_into(e, src, dst, lods, what, counts):
    """The triangles of part `src` at these LODs added to part `dst`, one new subsection per source subsection (same
    material and UV transform; the vertices re-encoded in dst's position frame with their UVs, tangent frame, ambient
    and damage word). FM4 draws only the fitted part of a kit slot, so a stock piece a kit part stands on has to be
    in that kit part."""
    for lod in lods:
        svs = e.subs(src, None, [lod])
        dvs = e.subs(dst, None, [lod])
        if not svs or not dvs:
            raise CarbinError(f"{e.name}: {what}: no {src} / {dst} at LOD{lod}")
        sp, dp = svs[0].vp, dvs[0].vp
        made = {}
        for sv in svs:
            nv = e.new_sub(dvs[0], sv.material)
            nv.sub.uvx = sv.sub.uvx
            for t in sv.ids():
                tri = []
                for i in sv.tris[t]:
                    key = (i, sv.sub.uvx)
                    if key not in made:
                        n, tg = sp.frame(i)
                        dmg = bytes(sp.aux[i * sp.aux_stride:(i + 1) * sp.aux_stride]) if sp.aux is not None else None
                        made[key] = dp.add(sp.pos[i], n, bytes(sp.data[i * 32 + 8:i * 32 + 16]), t=tg,
                                           sh=bytes(sp.data[i * 32 + 24:i * 32 + 32]), dmg=dmg)
                    tri.append(made[key])
                nv.add_tri(*tri)
                counts[f"{e.name}: {what} triangles (LOD{lod})"] += 1
        grow_part_box(e.c.model.parts[e.part_index(dst)], [dp.pos[v] for v in made.values()], vp=dp)


def cayman987_kits(files, report):
    n0, nlo = _find(files, "_lod0.carbin"), _find(files, "")
    L0 = ModelEdit(files[n0], n0)
    LO = ModelEdit(files[nlo], nlo)
    counts = Counter()
    # --- the race front bumper's lip: each vertex on the chrome swatch onto the spokes' grey
    for e in (L0, LO):
        for v in e.subs("bumperFrace", ["matte_colors"]):
            box = CAYMAN_LIP_CHROME_UV.get(v.lod)
            if box is None:
                continue
            tr = struct.unpack(">8f", v.sub.uvx)
            new = {}
            for i in sorted({i for t in v.ids() for i in v.tris[t]}):
                ru, rv = struct.unpack_from(">2H", v.vp.data, i * 32 + 8)
                u, w = tr[0] + ru / 65535.0 * tr[1], tr[2] + rv / 65535.0 * tr[3]
                if box[0] <= u <= box[2] and box[1] <= w <= box[3]:
                    new[i] = CAYMAN_LIP_GREY_UV[v.lod]
            if new:
                counts[f"{e.name}: race bumper lip vertices off the chrome swatch (LOD{v.lod})"] += \
                    set_uvs(v, new, "the race lip's UVs")
    # --- the stowed stock wing under the race wing. The race wing's feet stand on the stowed blade (their foot at
    # y 0.591, the blade's top 0.595), so it is an add-on; FM4 hides winga when WingRace is fitted, which left the
    # blade's recess open under the race wing (the issue's "dark smudge" on the deck). winga copied into wingrace.
    copy_part_into(L0, "winga", "wingrace", [0], "stock wing blade under the race wing", counts)
    copy_part_into(LO, "winga", "wingrace", [1, 2, 3, 4, 5], "stock wing blade under the race wing", counts)
    report.update(counts)
    return {n0: L0, nlo: LO}, {}


RECIPES = {
    # the open-top Boxster: models, and carattribs <General OpenCockpit="1"/> (FM4's only open-car flag:
    # its 20 open disc cars, the Z8, Cobra, 250 GT California ... have 1)
    "boxster986_roadster": dict(models=boxster986_roadster, carattribs={"General": {"OpenCockpit": "1"}},
                                what="FM3's 2003 Boxster S with its top down"),
    # the Cayman S's race kit and wheel cap. The wheel: FM4's wheel_emblem draws the cap's picture flat
    # and bright (light grey 210 read white in the shop); FM3 drew it silver (the issue's FM3 capture: the cap about
    # 1.6 x the spokes' brightness, FM4 today about 3 x). The car's LOD1-5 already draw the same cap on `rim` from
    # wheel.xds; on `rim` at LOD0 too, the cap is the spokes' polished metal over its own picture (texel 210 against the
    # spokes' 150), and its alpha 255 keeps FM4's rim paint off it (the rim shader ignores the tint at alpha 255)
    "cayman987_kits": dict(models=cayman987_kits, wheel_materials={0: {"wheel_emblem": "rim"}},
                           what="FM3's 2006 Cayman S: race bumper lip, stock wing under the race wing, wheel cap"),
}


def recipe(name):
    r = RECIPES.get(name)
    if r is None:
        raise CarbinError(f"no model-cut recipe {name!r} (known: {', '.join(sorted(RECIPES))})")
    return r


def apply(name, models, report=None, known=None):
    """{file name: FM4 .carbin bytes} of one car -> the same with the recipe applied (body files edited,
    brakes untouched).  Every edited file must walk with FM4's strict grammar.  report: a Counter."""
    if report is None:
        report = Counter()
    r = recipe(name)
    parsed = OrderedDict()
    for n, data in models.items():
        low = n.lower()
        if low.endswith(".carbin") and "_caliper" not in low and "_rotor" not in low:
            parsed[n] = carbin.Carbin.parse(data)
    before = {n: triangle_count(c) for n, c in parsed.items()}
    edits, _ = r["models"](parsed, report)
    out = OrderedDict(models)
    for n, e in edits.items():
        e.commit(report)
        b = parsed[n].to_bytes()
        probs = carbin.check(carbin.Carbin.parse(b), strict_rev=carbin.FM4, known_materials=known)
        if probs:
            raise CarbinError(f"{name}: {n} fails FM4's checks after the cut: {probs[:3]}")
        after = triangle_count(parsed[n])
        report[f"{n}: triangles {sum(before[n].values()):,} -> {sum(after.values()):,}"] += 1
        out[n] = b
    return out


def apply_wheel(name, models, report=None, known=None):
    """{file name: FM4 .carbin bytes} of the car's own converted wheel -> the same with the recipe's wheel material
    renames (`wheel_materials` {LOD: {old: new}}). A recipe without them returns the models as given."""
    ren = recipe(name).get("wheel_materials")
    if not ren:
        return models
    if report is None:
        report = Counter()
    out = OrderedDict(models)
    for n, data in models.items():
        if not n.lower().endswith(".carbin"):
            continue
        c = carbin.Carbin.parse(data)
        hits = 0
        for p in c.model.parts:
            for s in p.subs:
                new = ren.get(s.lod, {}).get(s.material)
                if new:
                    report[f"{n}: LOD{s.lod} {s.material} -> {new}"] += 1
                    s.material = new
                    hits += 1
        if not hits:
            continue
        carbin.relist(c.model)
        b = c.to_bytes()
        probs = carbin.check(carbin.Carbin.parse(b), strict_rev=carbin.FM4, known_materials=known)
        if probs:
            raise CarbinError(f"{name}: wheel {n} fails FM4's checks: {probs[:3]}")
        out[n] = b
    return out


def carattribs(name, text, report=None):
    """carattribs.xml text with the recipe's attributes set (<Tag Attr="..."/> on existing elements)."""
    import re
    for tag, attrs in recipe(name).get("carattribs", {}).items():
        for attr, val in attrs.items():
            pat = re.compile(r'(<%s\b[^>]*\b%s=")[^"]*(")' % (re.escape(tag), re.escape(attr)))
            if not pat.search(text):
                raise CarbinError(f"{name}: carattribs.xml has no <{tag} {attr}=...>")
            text = pat.sub(lambda m: m.group(1) + val + m.group(2), text, count=1)
            if report is not None:
                report[f"carattribs <{tag} {attr}=\"{val}\">"] += 1
    return text


# ----------------------------------------------------------------------------------------------
# command line

def cmd_list(args):
    for n, r in sorted(RECIPES.items()):
        print(f"{n:24} {r['what']}")
    return 0


def cmd_apply(args):
    src, dst = Path(args.src), Path(args.dst)
    models = OrderedDict((f.name, f.read_bytes()) for f in sorted(src.glob("*.carbin")))
    rep = Counter()
    out = apply(args.recipe, models, rep)
    dst.mkdir(parents=True, exist_ok=True)
    for n, b in out.items():
        (dst / n).write_bytes(b)
    ca = src / "carattribs.xml"
    if ca.is_file():
        (dst / "carattribs.xml").write_bytes(carattribs(args.recipe, ca.read_bytes().decode("latin-1"), rep)
                                             .encode("latin-1"))
    for k, v in sorted(rep.items()):
        print(f"  {k}: {v:,}")
    print(f"{len(out)} files -> {dst}")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list").set_defaults(fn=cmd_list)
    p = sub.add_parser("apply")
    p.add_argument("recipe")
    p.add_argument("src", help="folder with the car's converted FM4 .carbin files (and carattribs.xml)")
    p.add_argument("dst")
    p.set_defaults(fn=cmd_apply)
    args = ap.parse_args()
    try:
        return args.fn(args) or 0
    except CarbinError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
