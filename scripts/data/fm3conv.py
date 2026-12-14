#!/usr/bin/env python3
"""Convert Forza Motorsport 3 car models (.carbin, model revision 0xD) and textures (.xds) to Forza
Motorsport 4's formats.

    python fm3conv.py convert <in.carbin> <out.carbin> [--cockpit-flag 0|1]
        one model file (body, lower-LOD, cockpit, caliper, rotor or wheel); the damage flag of each
        part is then decided from this file alone (`car` decides it over the whole car, as FM4 does)
    python fm3conv.py car <fm3 car zip|dir> <out dir> [--wheel <fm3 wheel zip|dir>] [--media NAME]
        every model of a car (and its wheel) with car-level damage flags; brake files renamed to
        FM4's _caliperlf_lod0.carbin form; textures header-patched
    python fm3conv.py pair <fm3 file> <fm4 file> [-v]
        convert an FM3 file and compare it with FM4's re-export of the same car part by part
    python fm3conv.py validate [MediaName ...] [--out <report.txt>]
        every model and texture of cars both games ship (default:
        the four comparison cars) against FM4's own files
    python fm3conv.py wheelmorph [wheel ...]
        FM3 wheels with the rim-size morph that FM4 also ships: the converted morph against FM4's
    python fm3conv.py xds <in.xds> <out.xds>
        texture header patch: FM3's colour formats -> FM4's gamma-aware ones

Stdlib only.  Our own analysis (section "Model converter"), checked
on the cars both games ship, whose FM4 models are FM3's re-exported.  FM3's file grammar is
fm3carbin.py's, FM4's is carbin.py's (the output always walks with carbin.check).

Mapping, per element (FM3 -> FM4):
  file head      body: type 1 -> 2; FM3's 0x104 bytes (the type and four 0x40 slots) kept, then 0x4C
                 zero bytes and the dword at 0x150 (1 exterior, 0 cockpit unless told otherwise);
                 brake: unchanged (u32 1); wheel: type 2 -> 3, FM3's 0x18 bytes, then 12 floats FM4
                 computes from the wheel geometry (wheel_head_floats)
  model          0xD, 0xB -> 0x10, 0x10; the 0x8C records and draw lists unchanged; the block grows
                 0x1A8 -> 0x340: FM3's first 0x198 bytes (0x100 bytes of vectors, two dwords, four
                 0x24-byte records) + eleven default records + FM3's two floats (synthesised for
                 brakes, where FM3 writes zeros) + (1 body / 0 brake and wheel, 1, 0) + FM3's (4, 4)
  part           version 2 -> 5; offset/min/max kept (brakes: computed, FM3's are zero and its brake
                 positions absolute); 28 bytes: float 1.0 (FM3 0 or 1), the mean of the part's local
                 vertex positions (FM3's, recomputed for brakes), FM3's last 12 bytes; FM3's 8 bytes
                 -> 12 (a zero dword inserted after the first); then u32 1, the damage flag and the two
                 4-byte-per-vertex pools (FM3's vertex bytes 28..31, see below)
  subsection     version 2 -> 3, FM3's flag byte kept; FM3's dword (always 2) becomes the last dword of
                 FM4's 68 bytes: 8 floats UV0 / UV1 transforms (offset, scale per axis, computed from
                 the subsection's UVs) + 32 zero bytes; material names mapped (FM3_MATERIAL_MAP); the
                 rest (LOD, primitive, 24 + 32 bytes, index buffer v3, tail) unchanged
  vertex         FM3 body 40 bytes: position 4 x FLOAT16 (unit direction, length), UV0 / UV1
                 2 x FLOAT16, normal 11:11:10 @16, SH 4 x SHORT4N @20, damage word @28, unknown
                 word @32 (dropped), tangent 11:11:10 @36;
                 FM3 brake 16 bytes: position, UV0, normal @12;
                 FM3 wheel 44 bytes: position, UV0, normal @12, SH @16, the rim-size morph @24
                 (000003ff on real-scale rims and LOD1-5; wheel_morph_steps), then 0, 1.0f, 000003ff, 0
                 (a morphing wheel's part gets flag 1 and FM4's two 16-byte pools of target and base
                 positions, wheel_morph_pool; head floats 8 / 10 the 24-inch radii);
                 FM4 32 bytes: position 4 x SHORT4N (direction, length / |max|), UV0 / UV1 USHORT2N
                 in [0, 1] of the subsection's transform, tangent-frame quaternion 4 x SHORT4N
                 (columns normal, tangent x normal, tangent; Shepperd's method, the chosen
                 component positive), SH 4 x SHORT4N (Sloan's order c00, c1-1, c10, c11: the per-
                 vertex ambient transfer), plus the damage word in the part's per-vertex pool.
                 Brakes and wheels: tangent = -dP/dv from the UVs (as FM4's re-exports), UV1 zero;
                 brakes: SH synthesised as an open cosine lobe around the normal (FM3 has none).
"""
import argparse
import math
import re
import struct
import os
import sys
from collections import Counter, OrderedDict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import carbin                                     # noqa: E402
import car_native                                 # noqa: E402
import fm3carbin                                  # noqa: E402
from carbin import CarbinError                    # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
# FM4_DATA: another folder laid out like data\ (FM4ever Setup's staging on a player's PC);
# unset, data\ as always.
DATA = Path(os.environ["FM4_DATA"]) if os.environ.get("FM4_DATA") else ROOT / "data"

# FM3 material names FM4's models never use (4 of the 96 names in the corpus of 1,039 FM3 files) -> the
# FM4 material of the same role [I: no pairs; FM3's other 92 names are FM4 names, and on the four
# comparison cars 3,085 of 3,096 paired subsections keep their FM3 name in FM4].
FM3_MATERIAL_MAP = {
    "misc_noshadow": "misc",       # the Supra race cars' calipers and rotors (TOY_25_Supra_06, TOY_35_Supra_04)
    "body2": "body_2",             # FER_71_F430GT_08 front bumper; FM4's second body colour material
    "LOD1": "black",               # one LOD5 subsection of TOY_35_Supra_04's bumperFrameF (an exporter name)
}
MATERIAL_MAP_LOWER = {k.lower(): v for k, v in FM3_MATERIAL_MAP.items()}

KIND_BODY, KIND_BRAKE, KIND_WHEEL = carbin.KIND_BODY, carbin.KIND_BRAKE, carbin.KIND_WHEEL
NO_DAMAGE = b"\x00\x00\x03\xff"      # FM3's damage word of vertices that do not deform (all of FM4's
                                     # undeformable parts have an empty per-vertex pool instead)
DEFAULT_RECORD = struct.pack(">9f", 0, 0, 0, 0, 0, 1, 0, 0, 1)   # FM4's records 4..14 of the model block
FM3_RECORDS, FM4_RECORDS = 4, 15
# FM3 writes zeros for the model block's two floats in brake files; FM4's brakes have about
# (-0.33, 0.66).  Median over FM4's 40 brake files of the five extracted cars [V]; meaning unknown [U].
BRAKE_BLOCK_FLOATS = (-0.32709, 0.65841)
# FM4's per-vertex SH (ambient transfer, Sloan's order) of open surfaces is about c00 0.84 and
# |L1| 0.97 = c00 x 1.155 (a cosine lobe); FM4's own brakes average c00 0.70-0.80 (caliper 0.77, rotor
# 0.74 on the R8).  FM3's brakes have no SH: a cosine lobe around the normal with c00 0.75.
BRAKE_SH_C00 = 0.75
BRAKE_SH_L1 = BRAKE_SH_C00 * 1.1547
# Rim-size morph of template wheels.  Their
# LOD0 rim is modelled at 14 inches (lip radius about 0.194) and morphs radially toward a 24-inch shape
# (about 0.324); the game blends by (rim inches - 14) / 10 (vertex constant c120.x, 0.3 for 17", 0.5
# for 19") when the part has FM4's 16-byte per-vertex pools (c127.x = 1).  FM3 keeps the stretch per
# vertex in tail word 24 (wheel_morph_steps), FM4 an explicit target position.  One step in metres:
# least squares of FM4's target radius minus base radius against the steps, per wheel 1/506.2 ..
# 1/510.6, median 1/508.0 (FM3 / FM4 pairs NIS_23_GTR_08, DOD_23_ViperCC_03, FER_62_F430GT_06,
# FER_F40Competizione_89, VOL_TE37, ENK_RPF1, ADV_RGII; median error 0.4-0.6 mm).
WHEEL_MORPH_UNIT = 1.0 / 508.0

H2F = [struct.unpack(">e", struct.pack(">H", h))[0] for h in range(65536)]
# FLOAT16 infinities / NaNs (exponent 31) read as 0: some FM3 vertices carry them in UV1 (the 550
# Maranello GTS, unused channels); FM4's USHORT2N cannot hold them
H2F_FINITE = [0.0 if (h & 0x7C00) == 0x7C00 else v for h, v in enumerate(H2F)]


# ----------------------------------------------------------------------------------------------
# small vector helpers

def _dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def _cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def _norm(v):
    n = math.sqrt(_dot(v, v))
    return (v[0] / n, v[1] / n, v[2] / n) if n > 1e-20 else None


def dec_111110(w):
    """FM3's packed unit vectors: x 11 bits (low), y 11, z 10, signed normalised."""
    x, y, z = w & 0x7FF, (w >> 11) & 0x7FF, (w >> 22) & 0x3FF
    if x & 0x400:
        x -= 0x800
    if y & 0x400:
        y -= 0x800
    if z & 0x200:
        z -= 0x400
    return (x / 1023.0, y / 1023.0, z / 511.0)


def s16(v):
    return max(-32767, min(32767, int(round(v * 32767.0))))


def u16(v):
    return max(0, min(65535, int(round(v * 65535.0))))


def f32(v):
    return struct.unpack(">f", struct.pack(">f", v))[0]


def any_perpendicular(n):
    """Tangent where none is defined: +x made perpendicular to the normal (FM3's default tangent word
    is 000003ff = +x; FM4 gives the R8 rotor hub's UV-degenerate vertices +-x), else +z."""
    for a in ((1.0, 0.0, 0.0), (0.0, 0.0, 1.0)):
        d = _dot(a, n)
        t = _norm((a[0] - d * n[0], a[1] - d * n[1], a[2] - d * n[2]))
        if t is not None and abs(d) < 0.95:
            return t
    return _norm(_cross((0.0, 1.0, 0.0), n)) or (1.0, 0.0, 0.0)


def frame_quaternion(n, t):
    """Unit quaternion (x, y, z, w) of the rotation whose matrix columns are n, t x n, t (FM4's
    tangent frame: the normal is column 0, the tangent column 2).  Gram-Schmidt keeps n; Shepperd's
    method with the chosen component positive, as FM4's files have it (99.8 % of 141k vertices)."""
    n = _norm(n) or (0.0, 1.0, 0.0)
    if t is not None:
        d = _dot(t, n)
        t = _norm((t[0] - d * n[0], t[1] - d * n[1], t[2] - d * n[2]))
    if t is None:
        t = any_perpendicular(n)
    b = _cross(t, n)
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


def triangles(ib, prim):
    """Triangles of an index buffer (strip with restarts, or list), degenerate ones skipped."""
    idx = ib.indices()
    restart = (0xFFFF,) if ib.size == 2 else (0xFFFFFF, 0xFFFFFFFF)
    out = []
    if prim == 4:
        for i in range(0, len(idx) - 2, 3):
            a, b, c = idx[i:i + 3]
            if a != b and b != c and a != c:
                out.append((a, b, c))
        return out
    strip = []
    for v in list(idx) + [restart[0]]:
        if v in restart:
            for k in range(len(strip) - 2):
                a, b, c = strip[k], strip[k + 1], strip[k + 2]
                if k & 1:
                    a, b = b, a
                if a != b and b != c and a != c:
                    out.append((a, b, c))
            strip = []
        else:
            strip.append(v)
    return out


# ----------------------------------------------------------------------------------------------
# FM3 vertices

class Verts:
    """Decoded FM3 vertices of one pool: local positions (relative to the part offset), UVs, frames,
    SH and damage words; wheels: the rim-size morph (WHEEL_MORPH_UNIT steps, 0 = none)."""
    __slots__ = ("n", "pos", "uv0", "uv1", "normal", "tangent", "sh", "damage", "morph", "nonfinite")


def file_kind(c):
    """body / brake / wheel of a parsed FM3 file."""
    if c.type == 2:
        return KIND_WHEEL
    return KIND_BRAKE if c.head_len == 4 else KIND_BODY


def decode_pool(pool, kind, offset):
    v = Verts()
    v.nonfinite = 0
    v.n = n = pool.count
    st = pool.stride
    d = pool.data
    want = {KIND_BODY: 40, KIND_BRAKE: 16, KIND_WHEEL: 44}[kind]
    if n and st != want:
        raise CarbinError(f"{kind} vertex stride {st}, expected {want}")
    v.pos, v.uv0, v.uv1, v.normal, v.tangent, v.sh, v.damage, v.morph = [], [], [], [], [], [], [], []
    hf = H2F_FINITE
    for i in range(n):
        o = i * st
        hx = struct.unpack_from(">4H", d, o)
        w = hf[hx[3]]
        p = (hf[hx[0]] * w, hf[hx[1]] * w, hf[hx[2]] * w)
        if offset is not None:
            p = (p[0] - offset[0], p[1] - offset[1], p[2] - offset[2])
        v.pos.append(p)
        u = struct.unpack_from(">2H", d, o + 8)
        v.uv0.append((hf[u[0]], hf[u[1]]))
        if kind == KIND_BODY:
            u = u + struct.unpack_from(">2H", d, o + 12)
        for x in hx + u:
            if (x & 0x7C00) == 0x7C00:
                v.nonfinite += 1
        if kind == KIND_BODY:
            v.uv1.append((hf[u[2]], hf[u[3]]))
            v.normal.append(dec_111110(struct.unpack_from(">I", d, o + 16)[0]))
            v.tangent.append(dec_111110(struct.unpack_from(">I", d, o + 36)[0]))
            v.sh.append(d[o + 20:o + 28])
            v.damage.append(d[o + 28:o + 32])
        elif kind == KIND_BRAKE:
            v.uv1.append((0.0, 0.0))
            v.normal.append(dec_111110(struct.unpack_from(">I", d, o + 12)[0]))
            v.tangent.append(None)
            v.sh.append(None)
            v.damage.append(None)
        else:
            v.uv1.append((0.0, 0.0))
            v.normal.append(dec_111110(struct.unpack_from(">I", d, o + 12)[0]))
            v.tangent.append(None)
            v.sh.append(d[o + 16:o + 24])
            v.damage.append(None)
            v.morph.append(wheel_morph_steps(struct.unpack_from(">I", d, o + 24)[0]))
    return v


def wheel_morph_steps(w):
    """The rim-size morph of an FM3 wheel vertex (word 24 of its 44 bytes): the magnitude of the 11-bit
    field at bits 11..21, the radial stretch of the vertex at the largest rim, in WHEEL_MORPH_UNIT steps.
    000003ff (the packed unit vector (1, 0, 0)) means none: every LOD1-5 vertex and every real-scale
    rim.  The field's sign is the sign of cos(angle) of the vertex about the axle and bits 22..31 hold
    sin(angle) folded by it [V: 288-8,046 matched vertices of each of 8 wheels]; the direction is the
    vertex's own radial direction, as in FM4's morph targets, so only the magnitude is used."""
    if w == 0x3FF:
        return 0
    y = (w >> 11) & 0x7FF
    return abs(y - 0x800 if y & 0x400 else y)


def uv_tangents(v, subs):
    """FM4's tangent of re-exported brakes and wheels: -dP/dv (texture v), averaged over the
    triangles at each vertex (area-weighted directions), then made perpendicular to the normal.
    Checked on FM4's own files: median cosine -1.0 between dP/dv and FM4's column 2 (R8 caliper,
    wheel, lower-LOD body)."""
    acc = [[0.0, 0.0, 0.0] for _ in range(v.n)]
    for s in subs:
        for a, b, c in triangles(s.ib, s.prim):
            if max(a, b, c) >= v.n:
                continue
            pa, pb, pc = v.pos[a], v.pos[b], v.pos[c]
            e1 = (pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2])
            e2 = (pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2])
            ta, tb, tc = v.uv0[a], v.uv0[b], v.uv0[c]
            du1, dv1 = tb[0] - ta[0], tb[1] - ta[1]
            du2, dv2 = tc[0] - ta[0], tc[1] - ta[1]
            r = du1 * dv2 - du2 * dv1
            if abs(r) < 1e-20:
                continue
            bt = _norm(((e2[0] * du1 - e1[0] * du2) / r, (e2[1] * du1 - e1[1] * du2) / r,
                        (e2[2] * du1 - e1[2] * du2) / r))
            if bt is None:
                continue
            area = 0.5 * math.sqrt(_dot(_cross(e1, e2), _cross(e1, e2)))
            for i in (a, b, c):
                ac = acc[i]
                ac[0] -= bt[0] * area
                ac[1] -= bt[1] * area
                ac[2] -= bt[2] * area
    return [tuple(a) if any(a) else None for a in acc]


def uv_groups(subs, nverts):
    """Subsections of one pool grouped by shared vertices (one UV transform per group, so that a vertex
    two subsections share keeps one encoding; FM4's files never give a vertex two transforms)."""
    parent = list(range(len(subs)))

    def find(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i
    owner = {}
    used = []
    for si, s in enumerate(subs):
        idx = {i for i in s.ib.indices() if i < nverts}
        used.append(idx)
        for i in idx:
            j = owner.setdefault(i, si)
            if j != si:
                parent[find(si)] = find(j)
    groups = {}
    for si in range(len(subs)):
        groups.setdefault(find(si), []).append(si)
    return list(groups.values()), used


def uv_transform(vals):
    """(offset, scale) of one axis over a subsection group, as float32 (FM4: raw spans [0, 1])."""
    lo, hi = min(vals), max(vals)
    return f32(lo), f32(hi - lo)


def enc_uv(u, off, scale):
    return 0 if scale == 0 else u16((u - off) / scale)


# ----------------------------------------------------------------------------------------------
# conversion

# FM4 gives damage pools to the deformable exterior parts by kind, also when every damage word of the
# part is 000003ff [V: FM4 disc survey, every third car, 172 part names: body 208 of 211, hooda 202 of
# 203, bumpers, skirts, wings, exhausts, lamps and their glass / lexan covers, undercarriage 199 of 210
# flagged; steering_wheel, interior, seats, gauges, cage, a_pillar, wheel, side / front / rear windows,
# mirrors (160 of 203) not; winga_piston / winga_suspension (the R8's wing mechanism) not].
EXTERIOR_PARTS = re.compile(r"^(body|hood|trunk|bumper|skirt|wing(?!a_)|exhaust|headlight|taillight|"
                            r"glass[lr](tl|hl)|lexan[lr](tl|hl)|undercarriage)")


def damage_parts(fm3_files):
    """Names (lower case) of the parts FM4 gives per-vertex damage pools: the exterior part kinds FM4
    flags (EXTERIOR_PARTS), and any part with an FM3 damage word other than 000003ff in any body file
    of the car (the lower-LOD undercarriage of the R8 has only 000003ff there and damage words in _lod0;
    FM4 flags it in both)."""
    out = set()
    for c in fm3_files:
        if file_kind(c) != KIND_BODY:
            continue
        for p in c.model.parts:
            if EXTERIOR_PARTS.match(p.name.lower()):
                out.add(p.name.lower())
                continue
            for pool in (p.pool_lod, p.pool_lod0):
                if pool.stride == 40:
                    d = pool.data
                    for i in range(pool.count):
                        if d[i * 40 + 28:i * 40 + 32] != NO_DAMAGE:
                            out.add(p.name.lower())
                            break
    return out


def f16_position(p):
    """A position as FM4's wheel morph pool holds it: FLOAT16 unit direction and length, the two halves
    of each dword swapped (y, x, length, z), so that the GPU's 8-in-32 fetch reads (x, y, z, length)
    [V: FM4's pools against the same vertices' main-pool positions, 273 wheels]."""
    ln = math.sqrt(_dot(p, p))
    d = (p[0] / ln, p[1] / ln, p[2] / ln) if ln > 0 else (0.0, 0.0, 0.0)
    return struct.pack(">4e", d[1], d[0], ln, d[2])


def wheel_morph_target(p, steps):
    """The 24-inch position of a template-rim vertex: pushed out radially (about the axle, x) by
    steps x WHEEL_MORPH_UNIT; the axle coordinate is kept (FM4's targets: |dx| <= 2e-4, direction
    within 2e-7 of radial)."""
    r = math.hypot(p[1], p[2])
    if not steps or r < 1e-4:
        return p
    k = (r + steps * WHEEL_MORPH_UNIT) / r
    return (p[0], p[1] * k, p[2] * k)


def wheel_morph_pool(v, offset, lod0):
    """FM4's 16-byte per-vertex pool of a morphing wheel: per vertex the target position, then the
    base position, both in model space (part offset included) [V: all 273 FM4 wheels with the pool:
    LOD1-5 entries hold the base twice]."""
    out = bytearray()
    for i in range(v.n):
        base = tuple(offset[k] + v.pos[i][k] for k in range(3))
        tgt = wheel_morph_target(base, v.morph[i]) if lod0 else base
        out += f16_position(tgt) + f16_position(base)
    return bytes(out)


def wheel_morph_radii(c):
    """{LOD0 material: largest morph-target radius} of a converted wheel with morph pools, else {}."""
    out = {}
    for p in c.model.parts:
        a = p.aux_lod0
        if a.stride != 16 or not a.count:
            continue
        for s in p.subs:
            if s.lod != 0:
                continue
            m = s.material.lower()
            for i in {i for i in s.ib.indices() if i < a.count}:
                h = struct.unpack_from(">4e", a.data, i * 16)
                out[m] = max(out.get(m, 0.0), math.hypot(h[0] * h[2], h[3] * h[2]))
    return out


def wheel_head_floats(c):
    """The 12 floats FM4 keeps after a wheel file's head, from the converted wheel's geometry [V: all
    442 FM4 wheels of real scale reproduce from these rules within 2e-4; the four comparison wheels
    from FM3's geometry within 1.3e-4]:
      x min of LOD0 wheel_black, x min of LOD1 inner_rim, x max of LOD0, x max of LOD1 inner_rim,
      x min of LOD0 wheel_black, x min of LOD1 tire, x max of LOD0 wheel_black, x max of LOD1 tire,
      radius max of LOD0, radius max of LOD1 without tire, radius max of LOD0, radius max of LOD1 tire
    (the tyre template's placement).  A morphing (template-scale) wheel has the 24-inch radii instead:
    float 8 the largest LOD0 morph-target radius, float 10 that of wheel_black, else outer_rim, else rim
    [V: FM4's 273 wheels with morph pools: float 8 269 within 2e-4 (4 more within 3e-4), float 10 272]."""
    morph = wheel_morph_radii(c)
    st = {}                                            # (lod, material) -> [x min, x max, r min, r max]
    for p in c.model.parts:
        fl = p.floats()
        hm = math.sqrt(sum(x * x for x in fl[6:9]))
        for s in p.subs:
            pool = p.pool_lod0 if s.lod == 0 else p.pool_lod
            for i in {i for i in s.ib.indices() if i < pool.count}:
                q = struct.unpack_from(">4h", pool.data, i * 32)
                x = fl[0] + q[0] / 32767 * q[3] / 32767 * hm
                y = fl[1] + q[1] / 32767 * q[3] / 32767 * hm
                z = fl[2] + q[2] / 32767 * q[3] / 32767 * hm
                r = math.sqrt(y * y + z * z)
                e = st.setdefault((s.lod, s.material.lower()), [x, x, r, r])
                e[0], e[1], e[2], e[3] = min(e[0], x), max(e[1], x), min(e[2], r), max(e[3], r)

    def g(i, *keys):
        for k in keys:
            if k in st:
                return st[k][i]
        raise CarbinError(f"wheel has no {keys[0][1]} subsections at LOD{keys[0][0]} (FM4's tyre placement)")
    l0 = [v for (lod, _), v in st.items() if lod == 0]
    l1_rim = [v for (lod, m), v in st.items() if lod == 1 and m != "tire"]
    if not l0 or not l1_rim:
        raise CarbinError("wheel without LOD0 or LOD1 rim geometry")
    l0max_x, l0max_r = max(v[1] for v in l0), max(v[3] for v in l0)
    f8 = f10 = l0max_r
    if morph:
        f8 = max(morph.values())
        f10 = next((morph[m] for m in ("wheel_black", "outer_rim", "rim") if m in morph), f8)
    return [g(0, (0, "wheel_black"), (0, "outer_rim")), g(0, (1, "inner_rim"), (1, "rim")), l0max_x,
            g(1, (1, "inner_rim"), (1, "rim")), g(0, (0, "wheel_black"), (0, "outer_rim")), g(0, (1, "tire")),
            g(1, (0, "wheel_black"), (0, "outer_rim")), g(1, (1, "tire")),
            f8, max(v[3] for v in l1_rim), f10, g(3, (1, "tire"))]


KIND_CODE = {KIND_BODY: 0, KIND_BRAKE: 1, KIND_WHEEL: 2}


def convert_part(p, kind, damaged, report):
    """One FM3 part -> carbin.Part (FM4 revision). The vertex loops in C when fm4native is there (car_native):
    convert_part_c, the same bytes; this Python is the reference and runs a part the C declines."""
    L = car_native.lib()
    if L is not None:
        local = Counter()
        q = convert_part_c(L, p, kind, damaged, local)
        if q is not None:
            for k, v in local.items():
                report[k] += v
            return q
    return convert_part_py(p, kind, damaged, report)


def _pool_c(L, pool, kind, sub_zero):
    """decode_pool in C: a FlatVerts (flat arrays: pos 3n, uv0 / uv1 2n, normal / tangent 3n, damage bytes, morph)."""
    import array
    import ctypes
    v = FlatVerts()
    n = v.n = pool.count
    st = pool.stride
    want = {KIND_BODY: 40, KIND_BRAKE: 16, KIND_WHEEL: 44}[kind]
    if n and st != want:
        raise CarbinError(f"{kind} vertex stride {st}, expected {want}")
    v.pos, v.uv0, v.uv1 = array.array("d", bytes(24 * n)), array.array("d", bytes(16 * n)), array.array("d", bytes(16 * n))
    v.normal, v.tangent = array.array("d", bytes(24 * n)), array.array("d", bytes(24 * n))
    v.damage = bytearray(4 * n)
    v.morph = array.array("q", bytes(8 * n))
    v.data = pool.data
    if n:
        a = lambda arr: ctypes.c_void_p(arr.buffer_info()[0])     # noqa: E731
        v.nonfinite = L.fm4cars_fm3_decode(car_native.ro(pool.data), n, KIND_CODE[kind], 1 if sub_zero else 0,
                                           a(v.pos), a(v.uv0), a(v.uv1), a(v.normal), a(v.tangent),
                                           car_native.rw(v.damage), a(v.morph))
    else:
        v.nonfinite = 0
    v.has_tan = bytearray(b"\x01" * n) if kind == KIND_BODY else bytearray(n)
    return v


class FlatVerts:
    """One pool's decoded vertices as flat arrays (convert_part_c)."""
    __slots__ = ("n", "pos", "uv0", "uv1", "normal", "tangent", "has_tan", "damage", "morph", "nonfinite", "data")


def _uv_tangents_c(L, v, subs):
    """uv_tangents in C: v.tangent / v.has_tan."""
    import array
    import ctypes
    ibs = b"".join(s.ib.data for s in subs)
    offs, o = [], 0
    for s in subs:
        offs.append(o)
        o += len(s.ib.data)
    q = lambda xs: array.array("q", xs)                            # noqa: E731
    a_off, a_cnt, a_sz, a_pr = q(offs), q([s.ib.count for s in subs]), q([s.ib.size for s in subs]), q([s.prim for s in subs])
    a = lambda arr: ctypes.c_void_p(arr.buffer_info()[0]) if len(arr) else None   # noqa: E731
    L.fm4cars_uv_tangents(a(v.pos), a(v.uv0), v.n, ibs, a(a_off), a(a_cnt), a(a_sz), a(a_pr), len(subs),
                          a(v.tangent), car_native.rw(v.has_tan) if v.n else None)


def _wheel_morph_pool_flat(v, offset, lod0):
    """wheel_morph_pool on flat arrays (the same arithmetic)."""
    out = bytearray()
    P = v.pos
    for i in range(v.n):
        base = tuple(offset[k] + P[3 * i + k] for k in range(3))
        tgt = wheel_morph_target(base, v.morph[i]) if lod0 else base
        out += f16_position(tgt) + f16_position(base)
    return bytes(out)


def convert_part_c(L, p, kind, damaged, report):
    """convert_part with its vertex loops in C (fm4native's fm4cars: decode, brake / wheel tangents, the 32-byte
    encode); every other step as convert_part_py does it, in its order. None when the C declines (a value Python's
    round() would refuse): the caller then runs convert_part_py."""
    import array
    import ctypes
    q = carbin.Part()
    q.version = 5
    q.offset = None
    xf = list(p.xform)
    brake_abs = kind == KIND_BRAKE and not any(xf)
    pools = {}
    for which in ("pool_lod", "pool_lod0"):
        pools[which] = _pool_c(L, getattr(p, which), kind, not brake_abs)
        if pools[which].nonfinite:
            report["FM3 FLOAT16 infinities / NaNs read as 0 (positions, UVs)"] += pools[which].nonfinite
    morph = kind == KIND_WHEEL and any(pools["pool_lod0"].morph)
    if brake_abs:
        vs = list(pools.values())
        if any(v.n for v in vs):
            lo = [min(x for v in vs for x in v.pos[k::3]) for k in range(3)]
            hi = [max(x for v in vs for x in v.pos[k::3]) for k in range(3)]
            off = [f32((lo[k] + hi[k]) / 2) for k in range(3)]
            half = [f32((hi[k] - lo[k]) / 2) for k in range(3)]
            xf = off + [-h for h in half] + half
            for v in vs:
                P = v.pos
                v.pos = array.array("d", (P[i] - off[i % 3] for i in range(len(P))))
            report["brake offsets / extents computed (FM3's are zero)"] += 1
    q.xform = struct.pack(">9f", *xf)
    hm = math.sqrt(sum(x * x for x in xf[6:9]))
    main = pools["pool_lod0"] if pools["pool_lod0"].n else pools["pool_lod"]
    if any(p.xform):
        mean = p.raw28[4:16]
    else:
        n = main.n or 1
        mean = struct.pack(">3f", *(sum(main.pos[k::3]) / n for k in range(3)))
    q.raw28 = struct.pack(">f", 1.0) + mean + p.raw28[16:28]
    q.n16 = len(p.recs16) // 16
    q.recs16 = p.recs16
    q.raw4 = p.raw4
    q.m2 = len(p.recs2) // 2
    q.recs2 = p.recs2
    q.raw12 = p.raw8[:4] + b"\x00\x00\x00\x00" + p.raw8[4:8]
    q.name = p.name
    q.one = p.one
    q.subs = []
    for s in p.subs:
        t = carbin.Subsection()
        t.offset = None
        t.head5 = b"\x00\x00\x00\x03" + bytes([s.flag])
        t.raw36 = bytes(32) + struct.pack(">I", s.x)
        new = MATERIAL_MAP_LOWER.get(s.material.lower())
        if new:
            report[f"material {s.material} -> {new}"] += 1
        t.material = new or s.material
        t.lod, t.prim, t.raw24, t.raw32, t.ib, t.tail4 = s.lod, s.prim, s.raw24, s.raw32, s.ib, s.tail4
        t.uvx = bytes(32)
        q.subs.append(t)
    a = lambda arr: ctypes.c_void_p(arr.buffer_info()[0])         # noqa: E731
    for which, auxname in (("pool_lod", "aux_lod"), ("pool_lod0", "aux_lod0")):
        v = pools[which]
        subs = [(si, s) for si, s in enumerate(p.subs) if (s.lod == 0) == (which == "pool_lod0")]
        if v.n and kind != KIND_BODY:
            _uv_tangents_c(L, v, [s for _, s in subs])
        gid = array.array("i", [-1]) * v.n
        gtr = array.array("d")
        groups, used = uv_groups([s for _, s in subs], v.n)
        for g in groups:
            idx = sorted(set().union(*(used[k] for k in g)))
            if not idx:
                continue
            tr = []
            for uvl in (v.uv0, v.uv1):
                for axis in (0, 1):
                    tr += list(uv_transform([uvl[2 * i + axis] for i in idx]))
            for k in g:
                q.subs[subs[k][0]].uvx = struct.pack(">8f", *tr)
            gi = len(gtr) // 8
            gtr.extend(tr)
            for i in idx:
                gid[i] = gi
        out = bytearray(32 * v.n)
        if v.n:
            sh = None if kind == KIND_BRAKE else car_native.ro(v.data)
            outside = L.fm4cars_fm3_encode(v.n, a(v.pos), a(v.uv0), a(v.uv1), a(v.normal), a(v.tangent),
                                           car_native.rw(v.has_tan), sh, 44 if kind == KIND_WHEEL else 40,
                                           16 if kind == KIND_WHEEL else 20, a(gid),
                                           a(gtr) if len(gtr) else None, hm, BRAKE_SH_C00, BRAKE_SH_L1,
                                           car_native.rw(out))
            if outside < 0:
                return None
            if outside:
                report["vertices outside the part's extent (length clamped)"] += outside
        pool = carbin.Pool()
        pool.version, pool.count, pool.stride, pool.flag, pool.value, pool.offset = 2, v.n, 32 if v.n else 0, None, None, None
        pool.data = bytes(out)
        setattr(q, which, pool)
        aux = carbin.Pool()
        aux.version, aux.flag, aux.value, aux.offset = 2, None, None, None
        if damaged and v.n and kind == KIND_BODY:
            aux.count, aux.stride, aux.data = v.n, 4, bytes(v.damage)
        elif morph and v.n:
            aux.count, aux.stride, aux.data = v.n, 16, _wheel_morph_pool_flat(v, xf[:3], which == "pool_lod0")
        else:
            aux.count, aux.stride, aux.data = 0, 0, b""
        setattr(q, auxname, aux)
        if kind == KIND_BODY and v.n:
            report["vertices"] += v.n
        elif v.n:
            report[f"{kind} vertices (tangents from UVs" + (", SH synthesised)" if kind == KIND_BRAKE else ")")] += v.n
    q.one2 = 1
    q.flag = 1 if (damaged and kind == KIND_BODY) or morph else 0
    if q.flag and kind == KIND_BODY:
        report["parts with damage pools"] += 1
    elif morph:
        report["wheel parts with the 14-24 inch rim morph (FM4's 16-byte pools)"] += 1
    return q


def convert_part_py(p, kind, damaged, report):
    """convert_part in Python: the reference (FM4_NATIVE_PURE=1, and a part the C declines)."""
    q = carbin.Part()
    q.version = 5
    q.offset = None
    xf = list(p.xform)
    brake_abs = kind == KIND_BRAKE and not any(xf)
    # decode both pools (brakes: absolute positions, offset recomputed from their bounding box)
    pools = {}
    for which in ("pool_lod", "pool_lod0"):
        pools[which] = decode_pool(getattr(p, which), kind, None if brake_abs else (0.0, 0.0, 0.0))
        if pools[which].nonfinite:
            report["FM3 FLOAT16 infinities / NaNs read as 0 (positions, UVs)"] += pools[which].nonfinite
    # a template-scale rim (LOD0 vertices with a rim-size morph) gets FM4's morph pools and part flag 1
    morph = kind == KIND_WHEEL and any(pools["pool_lod0"].morph)
    if brake_abs:
        allp = [x for v in pools.values() for x in v.pos]
        if allp:
            lo = [min(x[k] for x in allp) for k in range(3)]
            hi = [max(x[k] for x in allp) for k in range(3)]
            off = [f32((lo[k] + hi[k]) / 2) for k in range(3)]
            half = [f32((hi[k] - lo[k]) / 2) for k in range(3)]
            xf = off + [-h for h in half] + half
            for v in pools.values():
                v.pos = [(x[0] - off[0], x[1] - off[1], x[2] - off[2]) for x in v.pos]
            report["brake offsets / extents computed (FM3's are zero)"] += 1
    q.xform = struct.pack(">9f", *xf)
    hm = math.sqrt(sum(x * x for x in xf[6:9]))
    # part fields
    main = pools["pool_lod0"] if pools["pool_lod0"].n else pools["pool_lod"]
    if any(p.xform):
        mean = p.raw28[4:16]
    else:
        n = main.n or 1
        mean = struct.pack(">3f", *(sum(x[k] for x in main.pos) / n for k in range(3)))
    q.raw28 = struct.pack(">f", 1.0) + mean + p.raw28[16:28]
    q.n16 = len(p.recs16) // 16
    q.recs16 = p.recs16
    q.raw4 = p.raw4
    q.m2 = len(p.recs2) // 2
    q.recs2 = p.recs2
    q.raw12 = p.raw8[:4] + b"\x00\x00\x00\x00" + p.raw8[4:8]
    q.name = p.name
    q.one = p.one
    # subsections (material names, then UV transforms per pool)
    q.subs = []
    for s in p.subs:
        t = carbin.Subsection()
        t.offset = None
        t.head5 = b"\x00\x00\x00\x03" + bytes([s.flag])
        t.raw36 = bytes(32) + struct.pack(">I", s.x)
        new = MATERIAL_MAP_LOWER.get(s.material.lower())
        if new:
            report[f"material {s.material} -> {new}"] += 1
        t.material = new or s.material
        t.lod, t.prim, t.raw24, t.raw32, t.ib, t.tail4 = s.lod, s.prim, s.raw24, s.raw32, s.ib, s.tail4
        t.uvx = bytes(32)
        q.subs.append(t)
    for which, auxname in (("pool_lod", "aux_lod"), ("pool_lod0", "aux_lod0")):
        v = pools[which]
        subs = [(si, s) for si, s in enumerate(p.subs) if (s.lod == 0) == (which == "pool_lod0")]
        if v.n and kind != KIND_BODY:
            v.tangent = uv_tangents(v, [s for _, s in subs])
        # UV transforms per group of subsections sharing vertices
        vt = [None] * v.n
        groups, used = uv_groups([s for _, s in subs], v.n)
        for g in groups:
            idx = sorted(set().union(*(used[k] for k in g)))
            if not idx:
                continue
            tr = []
            for uvl in (v.uv0, v.uv1):
                for axis in (0, 1):
                    tr += list(uv_transform([uvl[i][axis] for i in idx]))
            for k in g:
                q.subs[subs[k][0]].uvx = struct.pack(">8f", *tr)
            for i in idx:
                vt[i] = tr
        out = bytearray(32 * v.n)
        for i in range(v.n):
            o = i * 32
            x, y, z = v.pos[i]
            ln = math.sqrt(x * x + y * y + z * z)
            if ln > 0:
                if ln > hm * 1.0001:
                    report["vertices outside the part's extent (length clamped)"] += 1
                struct.pack_into(">4h", out, o, s16(x / ln), s16(y / ln), s16(z / ln), s16(min(1.0, ln / hm) if hm else 0.0))
            tr = vt[i]
            if tr is not None:
                struct.pack_into(">4H", out, o + 8, enc_uv(v.uv0[i][0], tr[0], tr[1]), enc_uv(v.uv0[i][1], tr[2], tr[3]),
                                 enc_uv(v.uv1[i][0], tr[4], tr[5]), enc_uv(v.uv1[i][1], tr[6], tr[7]))
            qt = frame_quaternion(v.normal[i], v.tangent[i])
            struct.pack_into(">4h", out, o + 16, *(s16(c) for c in qt))
            if v.sh[i] is not None:
                out[o + 24:o + 32] = v.sh[i]
            else:
                nn = _norm(v.normal[i]) or (0.0, 1.0, 0.0)
                struct.pack_into(">4h", out, o + 24, s16(BRAKE_SH_C00), s16(-BRAKE_SH_L1 * nn[1]),
                                 s16(BRAKE_SH_L1 * nn[2]), s16(-BRAKE_SH_L1 * nn[0]))
        pool = carbin.Pool()
        pool.version, pool.count, pool.stride, pool.flag, pool.value, pool.offset = 2, v.n, 32 if v.n else 0, None, None, None
        pool.data = bytes(out)
        setattr(q, which, pool)
        aux = carbin.Pool()
        aux.version, aux.flag, aux.value, aux.offset = 2, None, None, None
        if damaged and v.n and kind == KIND_BODY:
            aux.count, aux.stride, aux.data = v.n, 4, b"".join(v.damage)
        elif morph and v.n:
            aux.count, aux.stride, aux.data = v.n, 16, wheel_morph_pool(v, xf[:3], which == "pool_lod0")
        else:
            aux.count, aux.stride, aux.data = 0, 0, b""
        setattr(q, auxname, aux)
        if kind == KIND_BODY and v.n:
            report["vertices"] += v.n
        elif v.n:
            report[f"{kind} vertices (tangents from UVs" + (", SH synthesised)" if kind == KIND_BRAKE else ")")] += v.n
    q.one2 = 1
    q.flag = 1 if (damaged and kind == KIND_BODY) or morph else 0
    if q.flag and kind == KIND_BODY:
        report["parts with damage pools"] += 1
    elif morph:
        report["wheel parts with the 14-24 inch rim morph (FM4's 16-byte pools)"] += 1
    return q


def convert_model(m, kind):
    """The model block and header fields (everything but the parts)."""
    blk = m.block
    if len(blk) != fm3carbin.FM3_BLOCK:
        raise CarbinError(f"model block {len(blk):#x} bytes")
    head = blk[:0x108 + 0x24 * FM3_RECORDS]
    floats = blk[0x198:0x1A0]
    if floats == bytes(8):
        floats = struct.pack(">2f", *BRAKE_BLOCK_FLOATS)
    flag_a = 1 if kind == KIND_BODY else 0
    block = head + DEFAULT_RECORD * (FM4_RECORDS - FM3_RECORDS) + floats + struct.pack(">3I", flag_a, 1, 0) + blk[0x1A0:]
    assert len(block) == 0x340
    out = carbin.Model()
    out.offset = None
    out.version, out.a, out.b, out.n1, out.c = carbin.MODEL_VERSION[carbin.FM4], 0x10, m.b, m.n1, m.c
    out.recs8c = m.recs8c
    out.block = block
    out.lists = [list(x) for x in m.lists]
    out.d = m.d
    out.trailer = m.trailer
    return out


def convert(data, cockpit=False, cockpit_flag=None, damaged=None, report=None):
    """FM3 .carbin bytes -> parsed FM4-revision carbin.Carbin.  damaged: set of part names (lower case)
    that get damage pools (damage_parts over the whole car); None decides from this file alone."""
    if report is None:
        report = Counter()
    a = fm3carbin.Fm3Carbin.parse(data)
    kind = file_kind(a)
    if damaged is None:
        damaged = damage_parts([a])
    c = carbin.Carbin()
    c.kind, c.lights, c.size = kind, None, None
    m = convert_model(a.model, kind)
    m.parts = [convert_part(p, kind, p.name.lower() in damaged, report) for p in a.model.parts]
    c.model = m
    if kind == KIND_BODY:
        flag = (cockpit_flag if cockpit_flag is not None else 0) if cockpit else 1
        c.head = struct.pack(">I", carbin.BODY_TYPE[carbin.FM4]) + a.head[4:0x104] + bytes(0x4C) + struct.pack(">I", flag)
    elif kind == KIND_BRAKE:
        c.head = a.head
    else:
        c.head = struct.pack(">I", 3) + a.head[4:0x18] + bytes(0x30)
        c.head = c.head[:0x18] + struct.pack(">12f", *wheel_head_floats(c))
    if len(c.head) != {KIND_BODY: carbin.BODY_HEAD, KIND_BRAKE: carbin.BRAKE_HEAD, KIND_WHEEL: carbin.WHEEL_HEAD}[kind]:
        raise CarbinError(f"{kind} head {len(c.head):#x} bytes")
    n = carbin.relist(c.model)
    if n:
        report["draw-list entries moved (material class changed)"] += n
    return c


def checked_bytes(c, known=None):
    """Serialise and re-walk with FM4's strict grammar; returns (bytes, problems)."""
    out = c.to_bytes()
    probs = carbin.check(carbin.Carbin.parse(out), strict_rev=carbin.FM4, known_materials=known)
    return out, probs


def fm4_file_name(name, media=None, new_media=None):
    """FM3 car-folder file name -> FM4's: brake files gain _lod0 (FM3 _caliperlf.carbin, FM4
    _caliperlf_lod0.carbin); lower case as FM4's packs; optionally renamed to another MediaName."""
    low = name.lower()
    if media and new_media and low.startswith(media.lower()):
        low = new_media.lower() + low[len(media):]
    for part in ("_caliperlf", "_caliperlr", "_caliperrf", "_caliperrr", "_rotorlf", "_rotorlr", "_rotorrf", "_rotorrr"):
        if low.endswith(part + ".carbin"):
            return low[:-len(".carbin")] + "_lod0.carbin"
    return low


def convert_car(models, report=None, cockpit_flag=None, known=None):
    """{file name: FM3 bytes} of one car's models -> {FM4 file name: FM4 bytes}, with car-level damage
    flags.  Raises CarbinError when an output fails FM4's checks."""
    if report is None:
        report = Counter()
    parsed = {n: fm3carbin.Fm3Carbin.parse(d) for n, d in models.items()}
    dmg = damage_parts(parsed.values())
    out = OrderedDict()
    for name, data in models.items():
        c = convert(data, cockpit="_cockpit" in name.lower(), cockpit_flag=cockpit_flag, damaged=dmg, report=report)
        b, probs = checked_bytes(c, known)
        if probs:
            raise CarbinError(f"{name}: converted file fails FM4's checks: {probs[:3]}")
        out[fm4_file_name(name)] = b
    return out


# ----------------------------------------------------------------------------------------------
# textures

# FM3's colour maps are k_DXT4_5 (20) or k_DXT1 (18: lights, damagelights, wood, digital_gauge); FM4's
# are k_DXT4_5_AS_16_16_16_16 (53) / k_DXT1_AS_16_16_16_16 (51) with the X/Y/Z sign fields of dword 0
# set to 3 (gamma) [V: every colour map of the R8 and the Viper ACR equals FM4's fetch constant after
# the patch; FM4 disc survey: nodamage/damage/lights/interior 53 + gamma, wood/damagelights/badge 51 +
# gamma].  Normal maps (*_nrm) stay as FM3 has them: FM3 k_DXT1 with X in red, Y in green, Z in blue;
# FM4 re-made them as k_DXN (two channels, no gamma), whose red and green agree with FM3's (Viper
# leather2_nrm: mean absolute difference 6.1 / 1.3 of 255), so FM4's shader reads the same X / Y.
XDS_FORMAT_MAP = {20: 53, 18: 51, 19: 52, 6: 50}


def patch_xds(data, name=""):
    """FM3 .xds -> FM4 header (format and gamma fields of the fetch constant; texels unchanged).
    Returns (bytes, (old format, new format) or None)."""
    if "_nrm" in name.lower():
        return data, None
    d0, d1 = struct.unpack_from(">2I", data, 0x1C)
    fmt = d1 & 0x3F
    new = XDS_FORMAT_MAP.get(fmt)
    if new is None:
        return data, None
    d1 = (d1 & ~0x3F) | new
    d0 = (d0 & ~(0x3F << 2)) | (0x3F << 2)        # sign X, Y, Z = 3 (gamma), bits 2..7
    out = bytearray(data)
    struct.pack_into(">2I", out, 0x1C, d0, d1)
    return bytes(out), (fmt, new)


# ----------------------------------------------------------------------------------------------
# comparison with FM4's re-export

def q2m(q):
    x, y, z, w = q
    return [[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
            [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
            [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]]


def compare(conv, fm4, stats=None):
    """Compare a converted file with FM4's file of the same car: per shared part, structure equality and,
    for pools of equal size, per-vertex errors.  Returns the stats Counter / lists."""
    st = stats if stats is not None else {"n": Counter(), "pos": [], "normal": [], "tangent": [], "sh": [], "uv": []}
    n = st["n"]
    fp = {p.name.lower(): p for p in fm4.model.parts}
    n["parts"] += len(conv.model.parts)
    n["parts in FM4"] += len(fm4.model.parts)
    n["block equal"] += conv.model.block[:0x324] == fm4.model.block[:0x324]
    n["block tail equal"] += conv.model.block[0x32C:] == fm4.model.block[0x32C:]
    n["lists equal"] += conv.model.lists == fm4.model.lists
    if conv.kind == KIND_WHEEL:
        a = struct.unpack_from(">12f", conv.head, 0x18)
        b = struct.unpack_from(">12f", fm4.head, 0x18)
        st.setdefault("wheel head", []).append(max(abs(x - y) for x, y in zip(a, b)))
    for p in conv.model.parts:
        q = fp.get(p.name.lower())
        if q is None:
            n["parts not in FM4"] += 1
            continue
        n["shared parts"] += 1
        n["xform equal"] += p.xform == q.xform
        xa, xb = p.floats(), q.floats()
        st.setdefault("xform", []).append(max(abs(x - y) for x, y in zip(xa, xb)))
        n["raw28 equal"] += p.raw28 == q.raw28
        n["raw12 equal"] += p.raw12 == q.raw12
        n["n16/m2 recs equal"] += (p.recs16, p.recs2) == (q.recs16, q.recs2)
        n["flag equal"] += p.flag == q.flag
        n["subsection count equal"] += len(p.subs) == len(q.subs)
        n["material list equal"] += [(s.lod, s.material) for s in p.subs] == [(s.lod, s.material) for s in q.subs]
        ib_a = Counter((s.lod, s.ib.data) for s in p.subs)
        ib_b = Counter((s.lod, s.ib.data) for s in q.subs)
        n["subsections"] += len(p.subs)
        n["subsections with identical index data"] += sum((ib_a & ib_b).values())
        for s in p.subs:
            t = next((x for x in q.subs if x.lod == s.lod and x.ib.data == s.ib.data), None)
            if t is not None:
                n["  ... head5 / raw36 / raw24 / raw32 / tail equal"] += (s.head5, s.raw36, s.raw24, s.raw32, s.tail4) == \
                    (t.head5, t.raw36, t.raw24, t.raw32, t.tail4)
                n["  ... same material"] += s.material == t.material
                ua, ub = struct.unpack(">8f", s.uvx), struct.unpack(">8f", t.uvx)
                st.setdefault("uvx", []).append(max(abs(x - y) for x, y in zip(ua, ub)))
        hm = math.sqrt(sum(x * x for x in xb[6:9]))
        for which, auxn in (("pool_lod", "aux_lod"), ("pool_lod0", "aux_lod0")):
            pa, pb = getattr(p, which), getattr(q, which)
            if not pa.count:
                continue
            n["pools"] += 1
            if pa.count != pb.count:
                n["pools of different size"] += 1
                continue
            # same size but re-exported (FM4 moved vertices): not the same geometry, not compared
            far = 0
            for i in range(pa.count):
                c1, c2 = struct.unpack_from(">4h", pa.data, i * 32), struct.unpack_from(">4h", pb.data, i * 32)
                if max(abs(c1[k] * c1[3] - c2[k] * c2[3]) for k in range(3)) / 32767 / 32767 * hm > 2e-3:
                    far += 1
            if far > pa.count // 100:
                n["pools of equal size, re-exported by FM4 (other positions)"] += 1
                continue
            n["pools of equal size and geometry"] += 1
            aa, ab = getattr(p, auxn), getattr(q, auxn)
            n["aux pools equal"] += aa.data == ab.data and aa.count == ab.count
            if aa.data != ab.data and p.flag != q.flag:
                n["aux pools differing only by the part's flag"] += 1
            ux_a = {}
            ux_b = {}
            for subs, dst in ((p.subs, ux_a), (q.subs, ux_b)):
                for s in subs:
                    if (s.lod == 0) == (which == "pool_lod0"):
                        u = struct.unpack(">8f", s.uvx)
                        for i in s.ib.indices():
                            dst[i] = u
            for i in range(pa.count):
                va, vb = pa.data[i * 32:(i + 1) * 32], pb.data[i * 32:(i + 1) * 32]
                n["vertices compared"] += 1
                n["vertices byte-identical"] += va == vb
                n["position bytes identical"] += va[:8] == vb[:8]
                n["quaternion bytes identical"] += va[16:24] == vb[16:24]
                n["SH bytes identical"] += va[24:32] == vb[24:32]
                c1, c2 = struct.unpack_from(">4h", va, 0), struct.unpack_from(">4h", vb, 0)
                l1 = [c1[k] / 32767 * c1[3] / 32767 * hm for k in range(3)]
                l2 = [c2[k] / 32767 * c2[3] / 32767 * hm for k in range(3)]
                st["pos"].append(max(abs(x - y) for x, y in zip(l1, l2)))
                m1 = q2m([x / 32767 for x in struct.unpack_from(">4h", va, 16)])
                m2 = q2m([x / 32767 for x in struct.unpack_from(">4h", vb, 16)])
                tkey = "tangent" if conv.kind == KIND_BODY else "tangent from UVs (brakes, wheels)"
                for col, key in ((0, "normal"), (2, tkey)):
                    a3 = [m1[r][col] for r in range(3)]
                    b3 = [m2[r][col] for r in range(3)]
                    cs = _dot(a3, b3) / (math.sqrt(_dot(a3, a3) * _dot(b3, b3)) or 1)
                    st.setdefault(key, []).append(math.degrees(math.acos(max(-1.0, min(1.0, cs)))))
                s1, s2 = struct.unpack_from(">4h", va, 24), struct.unpack_from(">4h", vb, 24)
                st.setdefault("sh" if conv.kind != KIND_BRAKE else "sh synthesised (brakes)", []).append(
                    max(abs(x - y) for x, y in zip(s1, s2)) / 32767)
                ta, tb = ux_a.get(i), ux_b.get(i)
                if ta and tb:
                    r1 = struct.unpack_from(">4H", va, 8)
                    r2 = struct.unpack_from(">4H", vb, 8)
                    t1 = [ta[0] + r1[0] / 65535 * ta[1], ta[2] + r1[1] / 65535 * ta[3]]
                    t2 = [tb[0] + r2[0] / 65535 * tb[1], tb[2] + r2[1] / 65535 * tb[3]]
                    st["uv"].append(max(abs(x - y) for x, y in zip(t1, t2)))
    return st


def pct(xs, p):
    xs = sorted(xs)
    return xs[min(len(xs) - 1, int(p * len(xs)))] if xs else float("nan")


def print_stats(st, indent="  ", out=print):
    for k, v in sorted(st["n"].items()):
        out(f"{indent}{k}: {v:,}")
    for key, unit in (("pos", "m"), ("normal", "deg"), ("tangent", "deg"), ("tangent from UVs (brakes, wheels)", "deg"),
                      ("sh", ""), ("sh synthesised (brakes)", ""), ("uv", ""), ("uvx", ""), ("xform", ""), ("wheel head", "")):
        xs = st.get(key) or []
        if xs:
            out(f"{indent}{key} error {unit}: n {len(xs):,} median {pct(xs, .5):.3g} p99 {pct(xs, .99):.3g} max {max(xs):.3g}")


# ----------------------------------------------------------------------------------------------
# sources

def read_models(src):
    """{file name: bytes} of the .carbin files of an FM3 car or wheel (Forza zip or folder)."""
    from fzip import FZip
    src = Path(src)
    out = OrderedDict()
    if src.suffix.lower() == ".zip":
        z = FZip(src)
        for info in z.infos(["*.carbin"]):
            out[info.filename.split("/")[-1]] = z.read(info)
        z.close()
    else:
        for f in sorted(src.glob("*.carbin")):
            out[f.name] = f.read_bytes()
    return out


def read_files(src, pattern="*"):
    from fzip import FZip
    src = Path(src)
    out = OrderedDict()
    if src.suffix.lower() == ".zip":
        z = FZip(src)
        for info in z.infos([pattern]):
            out[info.filename] = z.read(info)
        z.close()
    else:
        for f in sorted(src.rglob(pattern)):
            if f.is_file():
                out[f.relative_to(src).as_posix()] = f.read_bytes()
    return out


def fm3_source(media, kind="cars"):
    """FM3 car / wheel source of a MediaName: disc zip, or a pack folder (cars_selected.json order)."""
    d = DATA / "fm3"
    z = d / "disc1" / "Media" / kind.capitalize() / f"{media}.zip"
    if z.is_file():
        return z
    for p in sorted((d / "packs").glob(f"*/media/{kind}/{media}")):
        if p.is_dir():
            return p
    for p in sorted((d / "packs").glob(f"*/[Mm]edia/[Cc]ars/{media}")) if kind == "cars" else []:
        return p
    return None


# ----------------------------------------------------------------------------------------------
# commands

def cmd_convert(args):
    rep = Counter()
    data = Path(args.src).read_bytes()
    c = convert(data, cockpit="_cockpit" in Path(args.src).name.lower(), cockpit_flag=args.cockpit_flag, report=rep)
    out, probs = checked_bytes(c)
    Path(args.dst).parent.mkdir(parents=True, exist_ok=True)
    Path(args.dst).write_bytes(out)
    print(f"{args.src} -> {args.dst}: {len(data):,} -> {len(out):,} bytes")
    for k, v in sorted(rep.items()):
        print(f"    {k}: {v:,}")
    for p in probs:
        print("    PROBLEM", p)
    return 1 if probs else 0


def cmd_car(args):
    rep = Counter()
    models = read_models(args.src)
    out = convert_car(models, rep, cockpit_flag=args.cockpit_flag)
    dst = Path(args.dst)
    dst.mkdir(parents=True, exist_ok=True)
    media = args.media
    old = Path(args.src).stem if Path(args.src).suffix.lower() == ".zip" else Path(args.src).name
    for name, b in out.items():
        (dst / fm4_file_name(name, old, media)).write_bytes(b)
    if args.wheel:
        wm = read_models(args.wheel)
        wdir = dst / "wheel"
        wdir.mkdir(exist_ok=True)
        for name, b in convert_car(wm, rep).items():
            (wdir / fm4_file_name(name, old, media)).write_bytes(b)
    for k, v in sorted(rep.items()):
        print(f"    {k}: {v:,}")
    print(f"{len(out)} models -> {dst}")
    return 0


def cmd_pair(args):
    a = Path(args.fm3).read_bytes()
    b = carbin.Carbin.parse(Path(args.fm4).read_bytes())
    rep = Counter()
    c = convert(a, cockpit="_cockpit" in Path(args.fm3).name.lower(), cockpit_flag=b.body_flag, report=rep)
    out, probs = checked_bytes(c)
    print(f"{args.fm3} -> {len(out):,} bytes (FM4's file {b.size:,})")
    for k, v in sorted(rep.items()):
        print(f"  conversion: {k}: {v:,}")
    for p in probs:
        print("  PROBLEM", p)
    st = compare(carbin.Carbin.parse(out), b)
    print_stats(st)
    return 1 if probs else 0


COMPARE_CARS = ["AUD_R8V10_10", "DOD_ViperSRT10ACR_08", "FER_12_333SP_98", "NIS_GTRSpecV_10"]


def cmd_validate(args):
    """Convert every model of shared cars and compare with FM4's files (and the textures' headers)."""
    from fzip import FZip
    import xds
    lines = []

    def out(s=""):
        lines.append(s)
        print(s)
    total = {"n": Counter(), "pos": [], "normal": [], "tangent": [], "sh": [], "uv": []}
    tex = Counter()
    for media in args.media or COMPARE_CARS:
        src = fm3_source(media)
        wsrc = fm3_source(media, "wheels")
        fz = DATA / "extracted" / "disc1" / "media" / "cars" / f"{media}.zip"
        wz = DATA / "extracted" / "disc1" / "media" / "wheels" / f"{media}.zip"
        if src is None or not fz.is_file():
            out(f"== {media}: missing FM3 ({src}) or FM4 ({fz}) files, skipped")
            continue
        out(f"== {media} (FM3 {src.relative_to(DATA)}, FM4 {fz.relative_to(DATA)})")
        rep = Counter()
        models = read_models(src)
        parsed = {n: fm3carbin.Fm3Carbin.parse(d) for n, d in models.items()}
        dmg = damage_parts(parsed.values())
        fm4m = {k.lower(): v for k, v in read_models(fz).items()}
        car_st = {"n": Counter(), "pos": [], "normal": [], "tangent": [], "sh": [], "uv": []}
        groups = [(models, fm4m, dmg)]
        if wsrc is not None and wz.is_file():
            wm = read_models(wsrc)
            groups.append((wm, {k.lower(): v for k, v in read_models(wz).items()}, set()))
        for mods, fm4files, damaged in groups:
            for name, data in mods.items():
                target = fm4_file_name(name)
                if target not in fm4files:
                    out(f"  {name}: no FM4 file {target}")
                    continue
                f4 = carbin.Carbin.parse(fm4files[target])
                c = convert(data, cockpit="_cockpit" in name.lower(), cockpit_flag=f4.body_flag, damaged=damaged, report=rep)
                b, probs = checked_bytes(c)
                for p in probs:
                    out(f"  PROBLEM {name}: {p}")
                st = compare(carbin.Carbin.parse(b), f4)
                fs = st["n"]
                out(f"  {name:36} {len(data):>9,} -> {len(b):>9,} (FM4 {len(fm4files[target]):>9,}); parts {fs['shared parts']}/"
                    f"{fs['parts']} shared (FM4 {fs['parts in FM4']}), xform equal {fs['xform equal']}, flag equal "
                    f"{fs['flag equal']}, subs identical-index {fs['subsections with identical index data']}/{fs['subsections']}, "
                    f"vertices {fs['vertices compared']:,} in equal pools; pos max {max(st['pos'] or [0]):.2g} m, "
                    f"normal max {max(st['normal'] or [0]):.2g} deg, SH median {pct(st['sh'], .5):.2g}")
                for k in ("pos", "normal", "tangent", "tangent from UVs (brakes, wheels)", "sh", "sh synthesised (brakes)",
                          "uv", "uvx", "xform", "wheel head"):
                    car_st.setdefault(k, []).extend(st.get(k, []))
                    total.setdefault(k, []).extend(st.get(k, []))
                car_st["n"].update(st["n"])
                total["n"].update(st["n"])
        print_stats(car_st, "    ", out)
        # textures: header patch against FM4's file of the same name
        f3x = read_files(src, "*.xds")
        f4z = FZip(fz)
        f4x = {i.filename.lower(): i for i in f4z.infos(["*.xds"])}
        for name, data in f3x.items():
            i = f4x.get(name.lower())
            if i is None:
                tex["FM3 textures FM4's car lacks"] += 1
                continue
            d4 = f4z.read(i)
            new, ch = patch_xds(data, name)
            tex["textures compared"] += 1
            if new[0x1C:0x34] == d4[0x1C:0x34]:
                tex["fetch constant equal to FM4's after the patch"] += 1
            else:
                a3 = xds.Fetch(struct.unpack_from(">6I", new, 0x1C))
                a4 = xds.Fetch(struct.unpack_from(">6I", d4, 0x1C))
                tex[f"fetch differs: {name} FM3 fmt {a3.format} FM4 fmt {a4.format} d0 {new[0x1C:0x20].hex()}/{d4[0x1C:0x20].hex()} "
                    f"size {a3.width}x{a3.height}/{a4.width}x{a4.height}"] += 1
            if new[:0x1C] == d4[:0x1C]:
                tex["header before the fetch constant equal"] += 1
            if len(new) == len(d4):
                tex["same file size"] += 1
            if ch:
                tex[f"format {ch[0]} -> {ch[1]}"] += 1
        f4z.close()
        for k, v in sorted(rep.items()):
            out(f"    conversion: {k}: {v:,}")
    out("== all cars")
    print_stats(total, "  ", out)
    out("== textures")
    for k, v in sorted(tex.items()):
        out(f"  {k}: {v}")
    if args.out:
        Path(args.out).write_text("\n".join(lines) + "\n", encoding="utf-8")
    return 0


# FM3 wheels with the rim-size morph that FM4 re-exported (FM3 disc 1)
MORPH_WHEELS = ["NIS_23_GTR_08", "DOD_23_ViperCC_03", "FER_62_F430GT_06", "FER_F40Competizione_89"]


def cmd_wheelmorph(args):
    """Convert FM3 morphing wheels FM4 also ships and compare the morph with FM4's: part flag and pool
    sizes, head floats 8 / 10, and the target radius of every vertex whose base position both files
    share (to 1 mm)."""
    from fzip import FZip
    worst = 0.0
    for src in args.wheels or MORPH_WHEELS:
        sp = Path(src)
        name = sp.stem if sp.suffix.lower() == ".zip" else sp.name
        if not sp.exists():
            sp = fm3_source(src, "wheels")
            name = src
        fz = DATA / "extracted" / "disc1" / "media" / "wheels" / f"{name}.zip"
        if sp is None or not fz.is_file():
            print(f"== {name}: missing FM3 ({sp}) or FM4 ({fz}) wheel, skipped")
            continue
        rep = Counter()
        conv = carbin.Carbin.parse(next(iter(convert_car(read_models(sp), rep).values())))
        z = FZip(fz)
        f4 = carbin.Carbin.parse(next(z.read(i) for i in z.infos(["*.carbin"]) if i.filename.lower().endswith(".carbin")))
        z.close()
        a, b = struct.unpack_from(">12f", conv.head, 0x18), struct.unpack_from(">12f", f4.head, 0x18)
        pools = [(p.flag, p.aux_lod.count == p.pool_lod.count, p.aux_lod0.count == p.pool_lod0.count, p.aux_lod0.stride)
                 for p in conv.model.parts]
        fm4t = {}
        for p in f4.model.parts:
            for i in range(p.aux_lod0.count):
                h = struct.unpack_from(">8e", p.aux_lod0.data, i * 16)
                fm4t.setdefault(tuple(round(h[k] * h[6], 3) for k in (5, 4, 7)), (h[1] * h[2], math.hypot(h[0] * h[2], h[3] * h[2])))
        err, dx = [], []
        for p in conv.model.parts:
            for i in range(p.aux_lod0.count):
                h = struct.unpack_from(">8e", p.aux_lod0.data, i * 16)
                t = fm4t.get(tuple(round(h[k] * h[6], 3) for k in (5, 4, 7)))
                if t is not None:
                    err.append(abs(math.hypot(h[0] * h[2], h[3] * h[2]) - t[1]))
                    dx.append(abs(h[1] * h[2] - t[0]))
        worst = max([worst] + err)
        print(f"== {name}: parts (flag, LOD1-5 pool, LOD0 pool, stride) {pools}; FM4 flags {[p.flag for p in f4.model.parts]}")
        print(f"   head floats 8 / 10: {a[8]:.4f} / {a[10]:.4f}  (FM4 {b[8]:.4f} / {b[10]:.4f});  floats 0-7, 9, 11 max "
              f"difference {max(abs(a[k] - b[k]) for k in (0, 1, 2, 3, 4, 5, 6, 7, 9, 11)):.4f}")
        if err:
            print(f"   target radius vs FM4: {len(err):,} shared vertices, median {pct(err, .5) * 1000:.2f} mm, p99 "
                  f"{pct(err, .99) * 1000:.2f} mm, max {max(err) * 1000:.2f} mm; axle coordinate max {max(dx) * 1000:.2f} mm")
    return 0


def cmd_xds(args):
    data = Path(args.src).read_bytes()
    new, ch = patch_xds(data, Path(args.src).name)
    Path(args.dst).write_bytes(new)
    print(f"{args.src} -> {args.dst}: " + (f"format {ch[0]} -> {ch[1]}, gamma sign fields set" if ch else "unchanged"))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("convert")
    p.add_argument("src")
    p.add_argument("dst")
    p.add_argument("--cockpit-flag", type=int, choices=(0, 1))
    p.set_defaults(fn=cmd_convert)
    p = sub.add_parser("car")
    p.add_argument("src")
    p.add_argument("dst")
    p.add_argument("--wheel")
    p.add_argument("--media", help="new MediaName for the output file names")
    p.add_argument("--cockpit-flag", type=int, choices=(0, 1))
    p.set_defaults(fn=cmd_car)
    p = sub.add_parser("pair")
    p.add_argument("fm3")
    p.add_argument("fm4")
    p.set_defaults(fn=cmd_pair)
    p = sub.add_parser("validate")
    p.add_argument("media", nargs="*")
    p.add_argument("--out")
    p.set_defaults(fn=cmd_validate)
    p = sub.add_parser("wheelmorph")
    p.add_argument("wheels", nargs="*", help="FM3 wheel MediaNames or zips / folders (default: MORPH_WHEELS)")
    p.set_defaults(fn=cmd_wheelmorph)
    p = sub.add_parser("xds")
    p.add_argument("src")
    p.add_argument("dst")
    p.set_defaults(fn=cmd_xds)
    args = ap.parse_args()
    try:
        return args.fn(args) or 0
    except CarbinError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
