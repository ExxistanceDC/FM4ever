"""Render-object meshes of FM4 track environments (version-6 `.rmb.bin`), for texture work (numpy).

Layout [V], big-endian: the header (version, world box, matrix, ...), then one or more
parts, each: u32 1, centre / -half / +half (float4 each), u32 1, the length-prefixed object name, u32 2,
vertex count, stride, the vertices (float3 position first), u32 1, u32 sub-mesh count, and per sub-mesh
(after the first, a u32 1): u32 1, u32 2, the length-prefixed material name, u32 0, u32 primitive (4
triangle list, 6 strip with 0xFFFF restarts), u32 material index, u32 1, 16 zero bytes, float4 c1, float4
c0 = the uv box, u32 3, u32 index count, u32 2, the u16 indices. The command buffers (the precompiled
draws) follow the last part and repeat c0 / c1 as vertex constants.

Texture coordinates are u16 pairs decoded with the uv box: uv = u16 / 65535 * c0.zw + c0.xy. A lit
surface carries two: uv0 (the colour textures, tiling in metres) and, after it, the lightmap's (inside
0..1 once decoded). Their offsets in the vertex vary with the vertex format; `lightmap_uv` picks the
pair that decodes into the unit square and covers the most of it.
"""
import struct

import numpy as np


def parse(d):
    """[{'name', 'count', 'stride', 'vstart', 'subs': [{'mat', 'prim', 'mat_index', 'box', 'c1', 'idx'}]}]"""
    parts = []
    o = 0xB0
    while o < len(d) - 16:
        n = struct.unpack_from(">I", d, o)[0]
        ok = False
        if 4 <= n < 80 and o + 4 + n + 12 <= len(d):
            s = d[o + 4:o + 4 + n]
            if all(32 < c < 127 for c in s):
                k, cnt, stride = struct.unpack_from(">3I", d, o + 4 + n)
                ok = k == 2 and 0 < cnt < 100000 and 8 <= stride <= 128
        if not ok:
            if parts and o > parts[-1]["end"] + 0x60:
                break                              # past the last part: the command buffers
            o += 1
            continue
        vstart = o + 4 + n + 12
        q = vstart + cnt * stride
        _one, nsub = struct.unpack_from(">2I", d, q)
        q += 8
        subs = []
        for i in range(nsub):
            if i:
                q += 4
            sub_at = q
            _a, _b, ln = struct.unpack_from(">3I", d, q)
            mat = d[q + 12:q + 12 + ln].decode("latin-1")
            q += 12 + ln
            prim_at = q + 4
            _z, prim, mi, _one2 = struct.unpack_from(">4I", d, q)
            q += 32
            c1 = struct.unpack_from(">4f", d, q)
            box = struct.unpack_from(">4f", d, q + 16)
            c0_at = q + 16
            q += 32
            t, ic, isz = struct.unpack_from(">3I", d, q)
            if t != 3 or isz != 2:
                raise ValueError(f"no index block at {q:#x}")
            idx_at = q
            idx = struct.unpack_from(f">{ic}H", d, q + 12)
            q += 12 + 2 * ic
            subs.append({"mat": mat, "prim": prim, "mat_index": mi, "box": box, "c1": c1, "idx": idx,
                         "at": sub_at, "prim_at": prim_at, "c0_at": c0_at, "idx_at": idx_at, "end": q})
        parts.append({"name": s.decode(), "count": cnt, "stride": stride, "vstart": vstart, "subs": subs, "end": q,
                      "name_at": o})
        o = q
    return parts


def tris(prim, idx):
    out = []
    if prim == 4:
        out = [tuple(idx[i:i + 3]) for i in range(0, len(idx) - 2, 3)]
    else:
        run = []
        for v in list(idx) + [0xFFFF]:
            if v == 0xFFFF:
                for i in range(len(run) - 2):
                    out.append((run[i], run[i + 1], run[i + 2]) if i % 2 == 0 else (run[i + 1], run[i], run[i + 2]))
                run = []
            else:
                run.append(v)
    return [t for t in out if len(set(t)) == 3]


def positions(d, p):
    return np.array([struct.unpack_from(">3f", d, p["vstart"] + i * p["stride"]) for i in range(p["count"])])


def lightmap_uv(d, p):
    """(offset, (n, 2) array) of the part's lightmap coordinates, or None."""
    box = p["subs"][0]["box"]
    best = None
    rows = [d[p["vstart"] + i * p["stride"]: p["vstart"] + (i + 1) * p["stride"]] for i in range(p["count"])]
    for off in range(12, p["stride"] - 3, 2):
        raw = np.array([struct.unpack_from(">2H", r, off) for r in rows], float) / 65535.0
        uv = raw * [box[2], box[3]] + [box[0], box[1]]
        if uv.min() < -0.01 or uv.max() > 1.01 or uv[:, 0].std() == 0 or uv[:, 1].std() == 0:
            continue
        span = (uv[:, 0].max() - uv[:, 0].min()) * (uv[:, 1].max() - uv[:, 1].min())
        if best is None or span > best[0]:
            best = (span, off, uv)
    return (best[1], best[2]) if best else None


def triangles(d):
    """All triangles of a render object: (n, 3, 3) world positions."""
    out = []
    for p in parse(d):
        pos = positions(d, p)
        for s in p["subs"]:
            out += [pos[list(t)] for t in tris(s["prim"], s["idx"])]
    return np.array(out) if out else np.zeros((0, 3, 3))


def texel_world(d, w, h):
    """World position of each texel of the object's lightmap (h, w, 3), NaN where no triangle covers it."""
    out = np.full((h, w, 3), np.nan)
    for p in parse(d):
        lm = lightmap_uv(d, p)
        if lm is None:
            continue
        uv = lm[1] * [w, h]
        pos = positions(d, p)
        for s in p["subs"]:
            for a, b, c in tris(s["prim"], s["idx"]):
                P = uv[[a, b, c]]
                x0, x1 = int(max(0, np.floor(P[:, 0].min()))), int(min(w - 1, np.ceil(P[:, 0].max())))
                y0, y1 = int(max(0, np.floor(P[:, 1].min()))), int(min(h - 1, np.ceil(P[:, 1].max())))
                if x1 < x0 or y1 < y0:
                    continue
                gx, gy = np.meshgrid(np.arange(x0, x1 + 1) + 0.5, np.arange(y0, y1 + 1) + 0.5)
                v0, v1, v2 = P
                den = (v1[1] - v2[1]) * (v0[0] - v2[0]) + (v2[0] - v1[0]) * (v0[1] - v2[1])
                if abs(den) < 1e-12:
                    continue
                l0 = ((v1[1] - v2[1]) * (gx - v2[0]) + (v2[0] - v1[0]) * (gy - v2[1])) / den
                l1 = ((v2[1] - v0[1]) * (gx - v2[0]) + (v0[0] - v2[0]) * (gy - v2[1])) / den
                l2 = 1 - l0 - l1
                inside = (l0 >= -1e-6) & (l1 >= -1e-6) & (l2 >= -1e-6)
                W = pos[[a, b, c]]
                sl = (slice(y0, y1 + 1), slice(x0, x1 + 1))
                for k in range(3):
                    val = l0 * W[0, k] + l1 * W[1, k] + l2 * W[2, k]
                    out[sl + (k,)] = np.where(inside, val, out[sl + (k,)])
    return out
