#!/usr/bin/env python3
"""FM3 track render objects (`.rmb.bin` version 4)
-> FM4 (version 6), on an FM4 template. numpy.

The two versions share the layout (track_mesh.py): the header is byte-identical apart from the version
word, and so are the part and sub-mesh records. FM4 changed the vertex formats (fields appended or
inserted per shader, `RULES`) and rebuilt the command buffers that follow the last part (the tail: shader
bindings and one precompiled draw per pass). A converted object is therefore:

  FM3's header (version 6) + FM3's parts with FM4's vertex format, FM3's indices (as triangle lists when
  the template draws lists) + the tail of an FM4 object with the same structure (the same shaders in the
  same order, the same parts and sub-mesh material indices: the template), patched where it depends on
  the geometry: every vertex fetch constant's size, every DRAW_INDX's count and primitive, and every copy
  of each part's uv box (vertex constant c0).

Two FM4 objects of one shader and structure differ in their tails only in those places (checked on Le Mans'
roads: 50 differing words of 2,330, all of them these), which is why a template's tail serves.

Vertex fields (offsets after the float3 position), learned from FM3 / FM4 pairs of the same object (same
name, same vertex count): copied as they are, a constant, the
vertex colour (FM4 re-baked it: mapped through a per-shader curve fitted on the pairs), a lightmap pair
re-encoded under a new uv box, the roads' uv0 (one world-planar projection for the whole environment,
`PLANAR`), and the tangent frame FM4 added (-dP/dv and dP/du of the diffuse coordinates, orthogonal to
the normal, DEC3N).
"""
import re
import struct
import sys

import numpy as np

import track_mesh as tm

# per shader of a part: FM3 stride, FM4 stride, fields. Field kinds:
#   ("copy", fm4 off, fm3 off)      4 bytes as they are
#   ("const", fm4 off, word)        a constant word
#   ("colour", fm4 off, fm3 off)    ARGB vertex colour through the shader's fitted curve
#   ("lm", fm4 off, fm3 off)        a u16 pair in 0..1 re-encoded under the new uv box
#   ("planar", fm4 off)             the environment's world-planar uv0 (roads)
#   ("negB", fm4 off, uv fm4 off)   -dP/dv of the pair at uv fm4 off (normalised, orthogonal to the normal)
#   ("T", fm4 off, uv fm4 off)      dP/du
RULES = {
    "road_blnd_2": (20, 32, [("copy", 12, 12), ("lm", 16, 16), ("planar", 20), ("negB", 24, 20), ("T", 28, 20)]),
    "shldr_blnd_spec_2": (24, 32, [("copy", 12, 12), ("copy", 16, 16), ("copy", 20, 20), ("negB", 24, 16), ("T", 28, 16)]),
    "diff_spec_vert_nolm_1": (24, 32, [("copy", 12, 12), ("copy", 16, 16), ("colour", 20, 20), ("negB", 24, 16),
                                       ("T", 28, 16)]),
    "chain_diff_spec_opac_2_2sd_nolm": (24, 24, [("copy", 12, 12), ("copy", 16, 16), ("colour", 20, 20)]),
    "barr_shad_diff_spec_nolm_1": (24, 32, [("copy", 12, 12), ("copy", 16, 16), ("colour", 20, 20), ("negB", 24, 16),
                                            ("T", 28, 16)]),
    "barr_shad_diff_spec_aniso4_nolm_1": (24, 32, [("copy", 12, 12), ("copy", 16, 16), ("colour", 20, 20),
                                                   ("negB", 24, 16), ("T", 28, 16)]),
    "diff_1": (24, 32, [("copy", 12, 12), ("copy", 16, 16), ("copy", 20, 20), ("negB", 24, 16), ("T", 28, 16)]),
    "diff_spec_1": (24, 36, [("copy", 12, 12), ("const", 16, 0xFFFFFFFF), ("copy", 20, 16), ("copy", 24, 20),
                             ("negB", 28, 20), ("T", 32, 20)]),
    # same layout as diff_spec_1 on FM4's own barriers (fields @16 mostly FFFFFFFF, uv @20/@24, frame @28/@32)
    "barr_shad_diff_spec_1": (24, 36, [("copy", 12, 12), ("const", 16, 0xFFFFFFFF), ("copy", 20, 16), ("copy", 24, 20),
                                       ("negB", 28, 20), ("T", 32, 20)]),
    "rdline_blnd_spec_opac_3": (24, 36,[("copy", 12, 12), ("const", 16, 0xFFFFFFFF), ("copy", 20, 16),
                                         ("copy", 24, 20), ("negB", 28, 20), ("T", 32, 20)]),
    "clr_0": (16, 12, []),
    # the shoulders' materials [V, every field equal to FM3's on the pairs, the tangent frame from the
    # pair FM4's own reproduces]; ("uv", fm4 off, fm3 off) is a pair re-encoded under the part's box
    "shldr_blnd_spec_vclr_dualmix_4": (28, 36, [("copy", 12, 12), ("copy", 16, 16), ("uv", 20, 20), ("uv", 24, 24),
                                                ("negB", 28, 20), ("T", 32, 20)]),
    # FM4 drew FM3's rdedg_* road edges with two newer shaders (SUBST); the fields keep FM3's values
    "rdedg_blnd_diff_spec_high_4>rdedg_blnd_diff_spec_mix_4": (24, 32, [("copy", 12, 12), ("uv", 16, 16), ("uv", 20, 20),
                                                                        ("negB", 24, 16), ("T", 28, 16)]),
    "rdedg_blnd_diff_spec_low_4>rdedg_blnd_diff_spec_mix_4": (24, 32, [("copy", 12, 12), ("uv", 16, 16), ("uv", 20, 20),
                                                                       ("negB", 24, 16), ("T", 28, 16)]),
    "rdedg_blnd_diff_spec_decal_high_6>rdedg_blnd_diff_spec_decal_mix_5": (
        28, 36, [("copy", 12, 12), ("uv", 16, 16), ("uv", 20, 20), ("uv", 24, 24), ("negB", 28, 16), ("T", 32, 16)]),
    "rdedg_blnd_diff_spec_decal_low_6>rdedg_blnd_diff_spec_decal_mix_5": (
        28, 36, [("copy", 12, 12), ("uv", 16, 20), ("uv", 20, 16), ("uv", 24, 24), ("negB", 28, 16), ("T", 32, 16)]),
    # FM4 drew FM3's terr_2_blnd_spec_3 terrain with terr_2_blnd_spec_vclr_3 (CrownJewel, every same-name pair, e.g.
    # TERR_Crwn_PTA01_003: FM3 file 132, FM4 139): the normal and the three uv pairs keep FM3's values (the same
    # distinct values field for field, the same uv box), the vertex colour FM4 gave those vertices is FFFFFFFF, and
    # the tangent frame is that of the first pair (-dP/dv: mean dot 0.999 on FM4's own) [V]
    "terr_2_blnd_spec_3>terr_2_blnd_spec_vclr_3": (28, 40, [("copy", 12, 12), ("copy", 16, 16), ("const", 20, 0xFFFFFFFF),
                                                            ("copy", 24, 20), ("copy", 28, 24), ("negB", 32, 16),
                                                            ("T", 36, 16)]),
    # diff_opac_2 (FM3 24 -> FM4 36): the normal, FFFFFFFF, the diffuse and lightmap pairs as FM3's, the tangent frame
    # of the diffuse pair [V: CrownJewel pairs OBJ_Crwn_Crowd_Ladera_001, RCEDAY_Chair_PlasticB_001,
    # RCEDAY_Crwn_PTC01_CarWall_001: every FM3 field found unchanged at its FM4 offset]; FM3's diff_opac_clamp_2
    # (the Montserrat massif's) has the same vertex layout and shading and is drawn with it
    "diff_opac_2": (24, 36, [("copy", 12, 12), ("const", 16, 0xFFFFFFFF), ("copy", 20, 16), ("copy", 24, 20),
                             ("negB", 28, 20), ("T", 32, 20)]),
    "diff_opac_clamp_2>diff_opac_2": (24, 36, [("copy", 12, 12), ("const", 16, 0xFFFFFFFF), ("copy", 20, 16),
                                               ("copy", 24, 20), ("negB", 28, 20), ("T", 32, 20)]),
}

# FM3 shaders Le Mans' FM4 objects never use -> the shader FM4 draws the same objects with (same-name pairs:
# decal_high_6 8 / decal_low_6 4 -> decal_mix_5, high_4 9 / low_4 1 -> mix_4)
SUBST = {
    "rdedg_blnd_diff_spec_decal_high_6": "rdedg_blnd_diff_spec_decal_mix_5",
    "rdedg_blnd_diff_spec_decal_low_6": "rdedg_blnd_diff_spec_decal_mix_5",
    "rdedg_blnd_diff_spec_high_4": "rdedg_blnd_diff_spec_mix_4",
    "rdedg_blnd_diff_spec_low_4": "rdedg_blnd_diff_spec_mix_4",
}


def target(shader):
    """(FM4 shader, RULES key) for an FM3 material shader."""
    t = SUBST.get(shader, shader)
    return t, (shader if t == shader else f"{shader}>{t}")

# Le Mans' road uv0 [V]: u = (0.9986 x + 0.0589 z) / 14.83 - 18.054,
# v = (-0.0589 x + 0.9986 z) / 14.83 - 39.81 on every road piece (fit error < 1e-4).
PLANAR = {"LeMans": ((0.9986, 0.0589, -18.054), (-0.0589, 0.9986, -39.81), 14.83)}


def dec3n(w):
    out = []
    for s in (0, 10, 20):
        v = (w >> s) & 0x3FF
        out.append((v - 1024 if v >= 512 else v) / 511.0)
    return np.array(out)


def enc3n(v):
    def c(x):
        return int(round(max(-1.0, min(1.0, x)) * 511)) & 0x3FF
    return c(v[0]) | (c(v[1]) << 10) | (c(v[2]) << 20)


def shaders(d):
    import re
    return [m.decode() for m in re.findall(rb"shaders\\track\\([a-z0-9_]+)", d)]


def materials(d):
    """The tail's material section [V]: u32 flags, 1, 1, 1, 1, material count, per
    material (u32 3 groups, shader index, u32 0, then three groups of u32 1, count, items: vertex shader
    float4 constants, pixel shader float4 constants, and the samplers' texture slots, u32 indices into the
    model's PVS texture list, -2 / -1 none), then u32 1, shader count, per shader (u32 length, the name,
    NUL padded to the length). Both versions. Returns (materials, shader names, end offset in the file); a
    material is {'shader' (name), 'vs', 'ps' (bytes), 'samplers', 'at', 'samp_at', 'end'} (file offsets)."""
    try:
        P = tm.parse(d)
    except Exception:
        P = []
    if P:
        return _materials_at(d, P[-1]["end"])
    # parts track_mesh does not walk (13 of FM3 Le Mans' 6,114 objects): the first place the section's own
    # signature parses through to the end of its shader list
    for k in range(0xB0, len(d) - 28):
        if struct.unpack_from(">4I", d, k + 4) == (1, 1, 1, 1) and struct.unpack_from(">I", d, k + 24)[0] == 3:
            try:
                return _materials_at(d, k)
            except (ValueError, struct.error, IndexError):
                continue
    raise ValueError("no material section")


def _materials_at(d, o):
    head = struct.unpack_from(">6I", d, o)
    if head[1:5] != (1, 1, 1, 1) or not 0 <= head[5] < 64:      # 0: an empty object (FM3 Amalfi 2087)
        raise ValueError(f"no material section at {o:#x}: {head}")
    o += 24
    mats = []
    for _ in range(head[5]):
        at = o
        g, sh, _flag = struct.unpack_from(">3I", d, o)
        if g != 3:
            raise ValueError(f"material record at {o:#x}: {g} groups")
        o += 12
        groups = []
        for gi in range(3):
            one, n = struct.unpack_from(">2I", d, o)
            size = 4 if gi == 2 else 16
            if one != 1 or n > 64:
                raise ValueError(f"material group at {o:#x}: {one} {n}")
            groups.append((o + 8, d[o + 8:o + 8 + n * size]))
            o += 8 + n * size
        samp = list(struct.unpack_from(f">{len(groups[2][1]) // 4}i", groups[2][1]))
        mats.append({"shader": sh, "vs": groups[0][1], "ps": groups[1][1], "samplers": samp, "at": at,
                     "samp_at": groups[2][0], "end": o})
    one, ns = struct.unpack_from(">2I", d, o)
    if one != 1 or not 0 <= ns < 64:
        raise ValueError(f"shader list at {o:#x}")
    o += 8
    names = []
    for _ in range(ns):
        ln = struct.unpack_from(">I", d, o)[0]
        names.append(d[o + 4:o + 4 + ln].split(b"\0")[0].decode("latin-1").split("\\")[-1].removesuffix(".fx"))
        o += 4 + ln
    for m in mats:
        m["shader"] = names[m["shader"]]
    return mats, names, o


def structure(d):
    return tuple(shaders(d)), tuple(tuple(s["mat_index"] for s in p["subs"]) for p in tm.parse(d))


def to_list(prim, idx):
    if prim == 4:
        return list(idx)
    return [i for t in tm.tris(prim, idx) for i in t]


def tangents(pos, nrm, uv, tri_list):
    """(T, B): each vertex's dP/du and dP/dv, orthogonal to its normal, unit length. In C (track_native) once a track
    builder turned it on (xds.use_native); the same values."""
    nat = getattr(sys.modules.get("xds"), "_NATIVE", None)
    if nat is not None:
        r = nat.tangents(pos, nrm, uv, tri_list)
        if r is not None:
            if nat.CHECK:
                nat.check("tangents", r, tangents_py(pos, nrm, uv, tri_list))
            return r
    return tangents_py(pos, nrm, uv, tri_list)


def tangents_py(pos, nrm, uv, tri_list):
    """tangents in numpy (the reference of the C)."""
    T = np.zeros_like(pos)
    B = np.zeros_like(pos)
    for a, b, c in tri_list:
        e1, e2 = pos[b] - pos[a], pos[c] - pos[a]
        d1, d2 = uv[b] - uv[a], uv[c] - uv[a]
        det = d1[0] * d2[1] - d2[0] * d1[1]
        if abs(det) < 1e-12:
            continue
        t = (e1 * d2[1] - e2 * d1[1]) / det
        bb = (e2 * d1[0] - e1 * d2[0]) / det
        for k in (a, b, c):
            T[k] += t
            B[k] += bb

    def ortho(v, fallback):
        v = v - nrm * (v * nrm).sum(1, keepdims=True)
        n = np.linalg.norm(v, axis=1, keepdims=True)
        return np.where(n > 1e-9, v / np.maximum(n, 1e-9), fallback)
    fb = np.cross(nrm, np.array([0.0, 0.0, 1.0]))
    fb = fb / np.maximum(np.linalg.norm(fb, axis=1, keepdims=True), 1e-9)
    return ortho(T, fb), ortho(B, np.cross(nrm, fb))


class ConvertError(Exception):
    pass


def convert(fm3, tmpl, env="LeMans", colour=None, subst=None):
    """(FM4 bytes, info) of FM3 object bytes `fm3` on template bytes `tmpl`. `colour`: {shader: (3, 256)
    LUT for R, G, B} (identity when missing). `subst`: {FM3 shader: FM4 shader} the template draws it with
    (its vertex rule is RULES["fm3>fm4"]); unset, the shaders must be the same."""
    s3, s4 = structure(fm3), structure(tmpl)
    sh = list(s3[0])
    if subst:
        s3 = (tuple(subst.get(s, s) for s in s3[0]), s3[1])
    if s3 != s4:
        raise ConvertError(f"structure differs: {s3} / {s4}")
    P3, PT = tm.parse(fm3), tm.parse(tmpl)
    out = bytearray(struct.pack(">I", 6) + fm3[4:P3[0]["name_at"]])
    patches = []          # (old fetch dwords, new), (old count, old prim, new count, new prim), (old c0, new c0)
    for p3, pt in zip(P3, PT):
        shader = sh[p3["subs"][0]["mat_index"]] if p3["subs"][0]["mat_index"] < len(sh) else sh[0]
        if subst and shader in subst:
            shader = f"{shader}>{subst[shader]}"
        if shader not in RULES:
            raise ConvertError(f"no vertex rule for shader {shader}")
        st3, st4, fields = RULES[shader]
        if p3["stride"] != st3 or pt["stride"] != st4:
            raise ConvertError(f"{shader}: strides {p3['stride']} / {pt['stride']}, rule {st3} / {st4}")
        n = p3["count"]
        rows = [fm3[p3["vstart"] + i * st3: p3["vstart"] + (i + 1) * st3] for i in range(n)]
        pos = np.array([struct.unpack_from(">3f", r, 0) for r in rows])
        nrm = np.array([dec3n(struct.unpack_from(">I", r, 12)[0]) for r in rows]) if st3 >= 16 else np.zeros((n, 3))
        box3 = p3["subs"][0]["box"]
        if any(s["box"] != box3 for s in p3["subs"]):
            raise ConvertError("sub-meshes with different uv boxes")
        tri_list = [t for s in p3["subs"] for t in tm.tris(s["prim"], s["idx"])]
        new = np.zeros((n, st4), np.uint8)
        new[:, 0:12] = np.frombuffer(b"".join(r[0:12] for r in rows), np.uint8).reshape(n, 12)
        box = box3
        uvs = {}
        kinds = {f[0] for f in fields}
        if kinds & {"lm", "planar"}:
            # a new box holding the lightmap pair and the planar uv0
            lm = np.array([struct.unpack_from(">2H", r, [f for f in fields if f[0] == "lm"][0][2]) for r in rows], float)
            lm = lm / 65535 * [box3[2], box3[3]] + [box3[0], box3[1]]
            (au, bu, cu), (av, bv, cv), m = PLANAR[env]
            uv0 = np.c_[(au * pos[:, 0] + bu * pos[:, 2]) / m + cu, (av * pos[:, 0] + bv * pos[:, 2]) / m + cv]
            lo = np.minimum(lm.min(0), uv0.min(0))
            hi = np.maximum(lm.max(0), uv0.max(0))
            box = (float(lo[0]), float(lo[1]), float(hi[0] - lo[0]), float(hi[1] - lo[1]))
            uvs = {"lm": lm, "planar": uv0}

        def enc_pair(uv):
            q = np.rint((uv - [box[0], box[1]]) / [box[2], box[3]] * 65535)
            return np.clip(q, 0, 65535).astype(">u2")
        for f in fields:
            k, off = f[0], f[1]
            if k == "copy":
                new[:, off:off + 4] = np.frombuffer(b"".join(r[f[2]:f[2] + 4] for r in rows), np.uint8).reshape(n, 4)
            elif k == "const":
                new[:, off:off + 4] = np.frombuffer(struct.pack(">I", f[2]), np.uint8)
            elif k == "colour":
                c = np.frombuffer(b"".join(r[f[2]:f[2] + 4] for r in rows), np.uint8).reshape(n, 4).copy()
                lut = (colour or {}).get(shader)
                if lut is not None:
                    for ch in range(3):
                        c[:, 1 + ch] = lut[ch][c[:, 1 + ch]]
                new[:, off:off + 4] = c
            elif k in ("lm", "planar"):
                new[:, off:off + 4] = enc_pair(uvs[k]).view(np.uint8).reshape(n, 4)
        # the tangent frame from the (new) diffuse pair
        tfields = [f for f in fields if f[0] in ("negB", "T")]
        if tfields:
            uo = tfields[0][2]
            raw = new[:, uo:uo + 4].copy().view(">u2").reshape(n, 2).astype(float) / 65535
            uv = raw * [box[2], box[3]] + [box[0], box[1]]
            T, B = tangents(pos, nrm, uv, tri_list)
            for f in tfields:
                vec = -B if f[0] == "negB" else T
                words = np.array([enc3n(v) for v in vec], ">u4")
                new[:, f[1]:f[1] + 4] = words.view(np.uint8).reshape(n, 4)
        # the part: FM3's records, FM4's vertices
        out += fm3[p3["name_at"]:p3["vstart"] - 12] + struct.pack(">3I", 2, n, st4) + new.tobytes()
        q = p3["vstart"] + n * st3
        out += fm3[q:p3["subs"][0]["at"]]
        for s3_, sT in zip(p3["subs"], pt["subs"]):
            prim = sT["prim"]
            idx = to_list(s3_["prim"], s3_["idx"]) if prim == 4 else list(s3_["idx"])
            if prim not in (4, 6):
                raise ConvertError(f"template primitive {prim}")
            if prim == 6 and s3_["prim"] != 6:
                prim = 4
            rec = bytearray(fm3[s3_["at"]:s3_["c0_at"] + 16])
            struct.pack_into(">I", rec, s3_["prim_at"] - s3_["at"], prim)
            struct.pack_into(">4f", rec, s3_["c0_at"] - s3_["at"], *box)
            out += rec + struct.pack(">3I", 3, len(idx), 2) + struct.pack(f">{len(idx)}H", *idx)
            # the bytes between this sub-mesh's indices and the next record (u32 1)
            nxt = p3["subs"][p3["subs"].index(s3_) + 1]["at"] if s3_ is not p3["subs"][-1] else s3_["end"]
            out += fm3[s3_["end"]:nxt]
            patches.append(("draw", len(sT["idx"]), sT["prim"], len(idx), prim))
        patches.append(("fetch", pt["count"] * pt["stride"] // 4, n * st4 // 4))
        patches.append(("c0", struct.pack(">4f", *pt["subs"][0]["box"]), struct.pack(">4f", *box)))
        # bytes between this part's end and the next part
        nxt = P3[P3.index(p3) + 1]["name_at"] if p3 is not P3[-1] else None
        if nxt is not None:
            out += fm3[p3["end"]:nxt]
    tail = bytearray(tmpl[PT[-1]["end"]:])
    info = patch_tail(tail, patches)
    return bytes(out) + bytes(tail), info


def _piece_rows(fm3, p3, sub, key, env, colour):
    """FM3 sub-mesh `sub` of part `p3` in FM4's vertex format of RULES[key], before the box: (positions, normals,
    {fm4 off: decoded uv (n, 2)}, raw (n, stride) with every non-uv field set, the sub-mesh's triangles as
    vertex indices into the part)."""
    st3, st4, fields = RULES[key]
    if p3["stride"] != st3:
        raise ConvertError(f"{key}: FM3 stride {p3['stride']}, rule {st3}")
    n = p3["count"]
    rows = [fm3[p3["vstart"] + i * st3: p3["vstart"] + (i + 1) * st3] for i in range(n)]
    pos = np.array([struct.unpack_from(">3f", r, 0) for r in rows])
    nrm = np.array([dec3n(struct.unpack_from(">I", r, 12)[0]) for r in rows]) if st3 >= 16 else np.zeros((n, 3))
    box3 = sub["box"]
    raw = np.zeros((n, st4), np.uint8)
    raw[:, 0:12] = np.frombuffer(b"".join(r[0:12] for r in rows), np.uint8).reshape(n, 12)
    uvs = {}
    shader = key.split(">")[-1]
    tsrc = {f[2] for f in fields if f[0] in ("negB", "T")}
    for f in fields:
        k, off = f[0], f[1]
        if k == "copy" and off in tsrc:
            k = "uv"                                # the pair the tangent frame follows is a uv pair
        if k == "copy":
            raw[:, off:off + 4] = np.frombuffer(b"".join(r[f[2]:f[2] + 4] for r in rows), np.uint8).reshape(n, 4)
        elif k == "const":
            raw[:, off:off + 4] = np.frombuffer(struct.pack(">I", f[2]), np.uint8)
        elif k == "colour":
            c = np.frombuffer(b"".join(r[f[2]:f[2] + 4] for r in rows), np.uint8).reshape(n, 4).copy()
            lut = (colour or {}).get(shader)
            if lut is not None:
                for ch in range(3):
                    c[:, 1 + ch] = lut[ch][c[:, 1 + ch]]
            raw[:, off:off + 4] = c
        elif k in ("uv", "lm"):
            q = np.array([struct.unpack_from(">2H", r, f[2]) for r in rows], float) / 65535
            uvs[off] = q * [box3[2], box3[3]] + [box3[0], box3[1]]
        elif k == "planar":
            (au, bu, cu), (av, bv, cv), m = PLANAR[env]
            uvs[off] = np.c_[(au * pos[:, 0] + bu * pos[:, 2]) / m + cu, (av * pos[:, 0] + bv * pos[:, 2]) / m + cv]
    tri = tm.tris(sub["prim"], sub["idx"])
    return pos, nrm, uvs, raw, tri


def convert_merged(fm3, tmpl, assign, env="LeMans", colour=None):
    """(FM4 bytes, info): FM3 object bytes `fm3` drawn by template `tmpl`, whose parts have one sub-mesh each:
    `assign[k]` lists the FM3 (part, sub-mesh) pieces template part k draws, merged into one vertex buffer
    and one index list under one uv box (every uv pair re-encoded); a template part without pieces draws one
    degenerate triangle. The template's materials, textures and tail stay; the tail gets the geometry
    patches of `convert`. Every piece's RULES key must target the template part's shader."""
    P3, PT = tm.parse(fm3), tm.parse(tmpl)
    M3, _, _ = materials(fm3)
    MT, _, _ = materials(tmpl)
    if len(assign) != len(PT) or any(len(p["subs"]) != 1 for p in PT):
        raise ConvertError("template parts must have one sub-mesh each, one assignment per part")
    out = bytearray(struct.pack(">I", 6) + fm3[4:0x74] + struct.pack(">I", len(PT)))
    if P3[0]["name_at"] - 56 != 0x78 or PT[0]["name_at"] - 56 != 0x78:
        raise ConvertError("unexpected header length")
    name = P3[0]["name"].encode("latin-1")
    # pass 1: each template part's vertices (uv pairs decoded) and triangles
    gathered = []
    for pt, pieces in zip(PT, assign):
        tsh = MT[pt["subs"][0]["mat_index"]]["shader"]
        st4 = pt["stride"]
        pos_l, nrm_l, raw_l, uv_l, tri_l = [], [], [], [], []
        keys = set()
        base = 0
        for pi, si in pieces:
            p3 = P3[pi]
            s3 = p3["subs"][si]
            fsh = M3[s3["mat_index"]]["shader"]
            t, key = target(fsh)
            if t != tsh or key not in RULES:
                raise ConvertError(f"piece shader {fsh} -> {t} on template part {tsh}")
            if RULES[key][1] != st4:
                raise ConvertError(f"{key}: FM4 stride {RULES[key][1]}, template {st4}")
            keys.add(key)
            pos, nrm, uvs, raw, tri = _piece_rows(fm3, p3, s3, key, env, colour)
            used = sorted({v for t3 in tri for v in t3})          # the vertices this sub-mesh uses
            remap = {v: i for i, v in enumerate(used)}
            pos_l.append(pos[used]); nrm_l.append(nrm[used]); raw_l.append(raw[used])
            uv_l.append({o: u[used] for o, u in uvs.items()})
            tri_l += [tuple(base + remap[v] for v in t3) for t3 in tri]
            base += len(used)
        if not pieces:
            # a degenerate triangle at the middle of the FM3 object's box (header: min, max): draws nothing
            c = (np.array(struct.unpack_from(">3f", fm3, 4)) + np.array(struct.unpack_from(">3f", fm3, 20))) / 2
            pos_l, nrm_l = [np.array([c] * 3)], [np.array([[0.0, 1.0, 0.0]] * 3)]
            raw = np.zeros((3, st4), np.uint8)
            raw[:, 0:12] = np.frombuffer(struct.pack(">3f", *c) * 3, np.uint8).reshape(3, 12)
            if st4 >= 16:
                raw[:, 12:16] = np.frombuffer(struct.pack(">I", enc3n((0.0, 1.0, 0.0))), np.uint8)
            raw_l, uv_l, tri_l = [raw], [{}], [(0, 1, 2)]
        gathered.append((pt, pieces, keys, np.concatenate(pos_l), np.concatenate(nrm_l), np.concatenate(raw_l),
                         uv_l, tri_l))
    # one uv box for the whole object (FM4's multi-part objects share theirs); FM3's own box when a field
    # is copied as it is (its values only mean something under that box)
    boxes = {P3[pi]["subs"][si]["box"] for _, pieces, *_ in gathered for pi, si in pieces}
    plain = [f for g in gathered for key in g[2] for f in RULES[key][2]
             if f[0] == "copy" and f[1] != 12 and f[1] not in {h[2] for h in RULES[key][2] if h[0] in ("negB", "T")}]
    allv = [d[o] for g in gathered for d in g[6] for o in d]
    if plain:
        if len(boxes) != 1:
            raise ConvertError(f"pieces under different uv boxes with copied fields {plain}")
        box = tuple(float(x) for x in next(iter(boxes)))
    elif allv:
        lo = np.min([a.min(0) for a in allv], 0)
        hi = np.max([a.max(0) for a in allv], 0)
        box = (float(lo[0]), float(lo[1]), float(max(hi[0] - lo[0], 1e-6)), float(max(hi[1] - lo[1], 1e-6)))
    else:
        box = (0.0, 0.0, 1.0, 1.0)
    # pass 2: the parts
    patches = []
    for k, (pt, pieces, keys, pos, nrm, raw, uv_l, tri_l) in enumerate(gathered):
        st4 = pt["stride"]
        n = len(pos)
        if n >= 0xFFFF:
            raise ConvertError("too many vertices for one part")
        for o in sorted({o for d in uv_l for o in d}):
            uv = np.concatenate([d[o] for d in uv_l])
            q = np.clip(np.rint((uv - [box[0], box[1]]) / [box[2], box[3]] * 65535), 0, 65535).astype(">u2")
            raw[:, o:o + 4] = q.view(np.uint8).reshape(n, 4)
        tfields = [f for key in keys for f in RULES[key][2] if f[0] in ("negB", "T")]
        if pieces and tfields:
            uo = tfields[0][2]
            uv = np.concatenate([d[uo] for d in uv_l])
            T, B = tangents(pos, nrm, uv, tri_l)
            for f in {(f[0], f[1]) for f in tfields}:
                vec = -B if f[0] == "negB" else T
                raw[:, f[1]:f[1] + 4] = np.array([enc3n(v) for v in vec], ">u4").view(np.uint8).reshape(n, 4)
        # indices in the template's primitive (a strip: one restart-separated strip per triangle)
        prim = pt["subs"][0]["prim"]
        if prim == 4:
            idx = [v for t3 in tri_l for v in t3]
        elif prim == 6:
            idx = []
            for t3 in tri_l:
                idx += list(t3) + [0xFFFF]
            idx = idx[:-1]
        else:
            raise ConvertError(f"template primitive {prim}")
        lo3, hi3 = pos.min(0), pos.max(0)
        c, h = (lo3 + hi3) / 2, (hi3 - lo3) / 2
        # the part record: the template's bytes before it, its box from the new vertices, the object's name
        if k:
            out += tmpl[PT[k - 1]["end"]:pt["name_at"] - 56]
        out += struct.pack(">I4f4f4fI", 1, *c, 0.0, *(-h), 0.0, *h, 0.0, 1)
        out += struct.pack(">I", len(name)) + name + struct.pack(">3I", 2, n, st4) + raw.tobytes()
        s = pt["subs"][0]
        out += tmpl[pt["vstart"] + pt["count"] * st4:s["at"]]
        rec = bytearray(tmpl[s["at"]:s["c0_at"] + 16])
        struct.pack_into(">4f", rec, s["c0_at"] - s["at"], *box)
        out += rec + struct.pack(">3I", 3, len(idx), 2) + struct.pack(f">{len(idx)}H", *idx)
        patches.append(("draw", len(s["idx"]), prim, len(idx), prim))
        patches.append(("fetch", pt["count"] * st4 // 4, n * st4 // 4))
        patches.append(("c0", struct.pack(">4f", *s["box"]), struct.pack(">4f", *box)))
    tail = bytearray(tmpl[PT[-1]["end"]:])
    info = patch_tail(tail, patches)
    return bytes(out) + bytes(tail), info


def post_layout(d):
    """The part of the tail after the shader names [V]: a header (u32 1, 0, 1, programs
    size, draw-buffers size, table size twice, binding bytes), the pass slots (3 per pass: FM3 5 passes, FM4 7),
    each a binding group (u32 2, n, n (parameter, type << 24 | offset) pairs) and a record (u32 K, K pairs, program
    size, draw size, 0x10 per shader; all zero for an empty slot), the programs (serialized shader objects, one
    per real slot), the draw blocks (one per real slot, its PM4 stream padded to 32 bytes but the last) and
    the table (per real slot, two words per shader). Returns (post start, header, slots, programs start)."""
    _m, _n, e = materials(d)
    t = d[e:]
    h = struct.unpack_from(">8I", t, 0)
    prog, draw, tab = h[3], h[4], h[5]
    dend = len(t) - prog - draw - tab
    o, slots = 32, []
    while o < dend:
        two, n = struct.unpack_from(">2I", t, o)
        if two != 2 or n > 4096:            # a sanity bound (FM3 Amalfi has a group of 273)
            raise ConvertError(f"pass slot at {o:#x}: {two} {n}")
        q = o + 8 + 8 * n
        k = struct.unpack_from(">I", t, q)[0]
        ps, ds, x = struct.unpack_from(">3I", t, q + 4 + 8 * k)
        slots.append({"at": e + o, "end": e + q + 16 + 8 * k, "n": n, "prog": ps, "draw": ds})
        o = q + 16 + 8 * k
    if o != dend:
        raise ConvertError("pass slots overrun the programs")
    return e, h, slots, e + dend


def translate_v4(d, pass5=True):
    """FM3's own render object (version 4) as FM4 reads it (version 6) [V, 19.2]: FM3 writes 5
    passes (15 slots), FM4 7 (21). FM4's pass 5 (full resolution, single sample) is built from pass 2 where the
    object has one, as FM4 builds its own, else from pass 3 (`pass5=False`: left empty); pass 6 stays empty. The tiles' scissor
    packets take FM4's form. Everything else (FM3's vertex formats, materials, shader programs, draw blocks)
    stays FM3's."""
    if struct.unpack_from(">I", d, 0)[0] != 4:
        raise ConvertError("not a version 4 object")
    e, h, slots, pstart = post_layout(d)
    if len(slots) != 15:
        raise ConvertError(f"{len(slots)} pass slots (FM3 writes 15)")
    # pass 5 [V]: where FM4's own object has a pass 2 its pass 5 is pass 2 with pass 5's target
    # (_pass5_from_pass2, checked on all 1,181 such objects); every FM4 object has a pass 5, and the one-sample
    # scene of the upscalers draws it, so an object without a pass 2 gets pass 3 with pass 5's target
    # (_pass5_from_pass3)
    e, h, entries = split_post(d)
    # FM3's XDK wrote the tiles' scissor as SET_CONSTANT (opcode 0x2D, type 4 registers, offset 0x80); FM4's writes
    # the same four dwords as SET_CONSTANT2 (opcode 0x55, register 0x2080) - the only 0x2D form in FM3's blocks
    for x in entries:
        if x:
            x["draw"] = _set_constant2(x["draw"])
    entries += [None] * 6
    # pass 0 without its colour write mask, as FM4 writes it
    for k in range(3):
        if entries[k]:
            entries[k] = dict(entries[k], draw=_pass0_without_colour_mask(entries[k]["draw"]))
    if pass5:
        _pass5_from_pass2(entries) or _pass5_from_pass3(entries)
    return struct.pack(">I", 6) + assemble_post(d[4:e], h, entries)


_EMPTY_SLOT = struct.pack(">6I", 2, 0, 0, 0, 0, 0)

RB_COLOR_MASK = 0x2104


def _pass0_without_colour_mask(b):
    """A pass-0 draw block without its RB_COLOR_MASK write. FM4 also draws pass 0 into the
    cars' overhead reflection mask (256 x 256, its colour write mask 0x2: green only, set by the game), and FM4's
    own pass-0 blocks never write the mask (473 Le Mans objects: 0x2103 alone). FM3's write 0x2103-0x2104 in one
    packet, the mask 7 (red, green, blue): New York's lamp posts and skybridges wrote their colours into the
    channels the car shaders read, a dark band down the cars' roofs and bonnets. The packet loses its last
    register and a type-2 NOP takes the value's place (same length)."""
    b = bytearray(b)
    i, n = 0, len(b) // 4
    W = lambda k: struct.unpack_from(">I", b, 4 * k)[0]
    while i < n:
        w = W(i)
        t = w >> 30
        if t == 0:
            cnt = ((w >> 16) & 0x3FFF) + 1
            reg = w & 0x7FFF
            if reg <= RB_COLOR_MASK < reg + cnt:
                if reg + cnt - 1 != RB_COLOR_MASK or cnt < 2:
                    raise ConvertError(f"pass 0: colour mask inside a {cnt}-register write at {reg:#06x}")
                struct.pack_into(">I", b, 4 * i, ((cnt - 2) << 16) | (w & 0xFFFF))
                struct.pack_into(">I", b, 4 * (i + cnt), 0x80000000)
            i += 1 + cnt
        elif t == 3:
            i += 2 + ((w >> 16) & 0x3FFF)
        else:
            i += 1
    return bytes(b)


def _set_constant2(b):
    """translate_v4: FM3's scissor SET_CONSTANT packets as FM4 writes them (same length, dword-aligned matches)."""
    old, new = bytes.fromhex("c0032d0100040080"), bytes.fromhex("c003550100002080")
    out, i = bytearray(b), b.find(old)
    while i >= 0:
        if i % 4 == 0:
            out[i:i + 8] = new
        i = b.find(old, i + 1)
    return bytes(out)


def split_post(d):
    """(post start, header words, [per pass slot: None (empty) or {desc, n, prog, draw, tab}]) of a render object."""
    e, h, slots, pstart = post_layout(d)
    prog, draw = h[3], h[4]
    po, do, to = pstart, pstart + prog, pstart + prog + draw
    out = []
    for s in slots:
        if not s["prog"]:
            out.append(None)
            continue
        x = struct.unpack_from(">I", d, s["end"] - 4)[0]
        out.append({"desc": d[s["at"]:s["end"]], "n": s["n"], "prog": d[po:po + s["prog"]],
                    "draw": d[do:do + s["draw"]], "tab": d[to:to + x]})
        po += s["prog"]
        do += (s["draw"] + 31) & ~31
        to += x
    if po != pstart + prog or to != len(d):
        raise ConvertError("programs / table do not add up")
    return e, h, out


def assemble_post(prefix, h, entries):
    """`prefix` (the object up to its post section) + the post section of these pass slots (split_post's form)."""
    real = [x for x in entries if x]
    progs = b"".join(x["prog"] for x in real)
    draws = b""
    for k, x in enumerate(real):
        draws += x["draw"] + (b"\0" * ((-len(x["draw"])) % 32) if k < len(real) - 1 else b"")
    tabs = b"".join(x["tab"] for x in real)
    hh = list(h)
    hh[3], hh[4], hh[5], hh[6] = len(progs), len(draws), len(tabs), len(tabs)
    hh[7] = sum(8 * x["n"] for x in real)
    descs = b"".join(x["desc"] if x else _EMPTY_SLOT for x in entries)
    return prefix + struct.pack(">8I", *hh) + descs + progs + draws + tabs


# pass 5's render target where FM4 copies pass 2 (the 256 x 256 pass): scissor, surface and colour info, colour mask,
# viewport, depth info [V: the pass-2 block with these values is FM4's pass-5 block on all 1,181 such objects]
_PASS5_REGS = {0x2082: 0x02D00500, 0x2000: 0x14000500, 0x2001: 0x00030000, 0x2104: 0x0000000F, 0x210F: 0x44200000,
               0x2110: 0x44200000, 0x2111: 0xC3B40000, 0x2112: 0x43B40000, 0x2301: 0}


def _pass5_block_from_pass2(b):
    b = bytearray(b)
    i, n = 0, len(b) // 4
    W = lambda k: struct.unpack_from(">I", b, 4 * k)[0]
    while i < n:
        w = W(i)
        t = w >> 30
        if t == 0:
            cnt = ((w >> 16) & 0x3FFF) + 1
            reg = w & 0x7FFF
            for k in range(cnt):
                if i + 1 + k < n and reg + k in _PASS5_REGS:
                    struct.pack_into(">I", b, 4 * (i + 1 + k), _PASS5_REGS[reg + k])
            i += 1 + cnt
        elif t == 3:
            i += 2 + ((w >> 16) & 0x3FFF)
        else:
            i += 1
    return bytes(b)


def _pass5_from_pass2(entries):
    """Slots 15-17 as copies of slots 6-8 (pass 2) with pass 5's target, as FM4 makes its own when pass 2 exists.
    Returns False when the object has no pass 2."""
    if not any(entries[6 + k] for k in range(3)):
        return False
    for k in range(3):
        src = entries[6 + k]
        entries[15 + k] = dict(src, draw=_pass5_block_from_pass2(src["draw"])) if src else None
    return True


# pass 5's tile scissor as FM4 writes it where pass 3 had a tile-predicated pair [V: FM4's pass-5 blocks]
_PASS5_SCISSOR = (0x00022080, 0, 0, 0x02D00500)
_NOP = 0x80000000


def _pass5_block_from_pass3(b):
    """A pass-3 draw block (the 2x MSAA scene, two tiles) as pass 5's (one 1x target), as FM4's own pass-5 blocks
    differ from their pass 3 [V: 4,971 FM4 Le Mans slots]: each tile section (SET_BIN_MASK_HI 0x61 ... the
    predicated per-tile scissors SET_CONSTANT2 0x2080 ... SET_BIN_MASK_HI 0x61) becomes one unpredicated scissor
    write, and the target registers take pass 5's values (_PASS5_REGS). The block keeps its length (type-2 NOPs
    after the scissor write), so the draws' dword counts (0x057f) and the shader table still fit. The draws keep
    their predicate bit, as in FM4's pass 5."""
    w = [struct.unpack_from(">I", b, 4 * k)[0] for k in range(len(b) // 4)]
    out, i, n = [], 0, len(w)
    while i < n:
        t = w[i] >> 30
        if t == 3 and (w[i] >> 8) & 0x7F == 0x61:
            # the section: up to and including the SET_BIN_MASK_HI that follows SET_BIN_MASK_LO ffffffff
            j, closed = i, False
            while j < n:
                tj = w[j] >> 30
                if tj == 3:
                    op, cnt = (w[j] >> 8) & 0x7F, ((w[j] >> 16) & 0x3FFF) + 1
                    if op == 0x61 and j > i and j >= 2 and w[j - 1] == 0xFFFFFFFF:
                        j += 1 + cnt
                        closed = True
                        break
                    if op not in (0x60, 0x61, 0x55):
                        break
                    j += 1 + cnt
                else:
                    break
            if not closed or j - i < len(_PASS5_SCISSOR):
                raise ConvertError(f"pass 3: unexpected tile section at dword {i}")
            out += list(_PASS5_SCISSOR) + [_NOP] * (j - i - len(_PASS5_SCISSOR))
            i = j
        elif t == 3:
            cnt = ((w[i] >> 16) & 0x3FFF) + 1
            out += w[i:i + 1 + cnt]
            i += 1 + cnt
        elif t == 0:
            cnt = ((w[i] >> 16) & 0x3FFF) + 1
            out += w[i:i + 1 + cnt]
            i += 1 + cnt
        else:
            out.append(w[i])
            i += 1
    return _pass5_block_from_pass2(struct.pack(f">{len(out)}I", *out) + b[4 * n:])


def _pass5_from_pass3(entries):
    """Slots 15-17 from slots 9-11 (pass 3, the MSAA scene) with pass 5's target, for an object without a pass 2:
    the scene with one sample (the upscalers' tiling scenario) draws pass 5, and an empty pass 5
    left FM3's trees, bushes and fences (272 of New York's 991 objects) out of it. FM4's own
    such objects have a pass 5 with its own program; FM3's effects have none, so pass 3's program draws it."""
    if not any(entries[9 + k] for k in range(3)):
        return False
    for k in range(3):
        src = entries[9 + k]
        entries[15 + k] = dict(src, draw=_pass5_block_from_pass3(src["draw"])) if src else None
    return True


def patch_tail(tail, patches):
    """Apply the geometry patches to a template tail (in place). Every pattern must be unambiguous: one
    old value per patch kind, or patches with equal old values that also get equal new values."""
    src = bytes(tail)
    writes = {}                       # offset -> bytes, all found in the unpatched tail

    def find_all(pat):
        out, p = [], src.find(pat)
        while p >= 0:
            out.append(p)
            p = src.find(pat, p + 1)
        return out
    info = {}
    for kind in ("fetch", "draw", "c0"):
        olds = {}
        for p in (p for p in patches if p[0] == kind):
            key = p[1:3] if kind == "draw" else p[1]
            new = p[3:5] if kind == "draw" else p[2]
            if key in olds and olds[key] != new:
                raise ConvertError(f"template ambiguous: two {kind} patches share {key}")
            olds[key] = new
        hits = 0
        for key, new in olds.items():
            if kind == "fetch":
                for p in find_all(b"\xff\xff\xff\xff"):
                    if p + 8 <= len(src):
                        d1 = struct.unpack_from(">I", src, p + 4)[0]
                        if (d1 >> 2) & 0xFFFFFF == key and d1 & 3 == 2:
                            writes[p + 4] = struct.pack(">I", (d1 & ~(0xFFFFFF << 2)) | (new << 2))
                            hits += 1
            elif kind == "draw":
                (oc, op), (nc, np_) = key, new
                pat = struct.pack(">4I", 0, (oc << 16) | op, 0xFFFFFFFF, 0x40000000 | oc)
                rep = struct.pack(">4I", 0, (nc << 16) | np_, 0xFFFFFFFF, 0x40000000 | nc)
                ps = find_all(pat)
                if not ps:
                    raise ConvertError(f"no DRAW_INDX of {oc} indices in the template")
                for p in ps:
                    writes[p] = rep
                hits += len(ps)
            else:
                for p in find_all(key):
                    writes[p] = new
                    hits += 1
        info[kind] = hits
    spans = sorted((p, p + len(b)) for p, b in writes.items())
    if any(a[1] > b[0] for a, b in zip(spans, spans[1:])):
        raise ConvertError("overlapping tail patches")
    for p, b in writes.items():
        tail[p:p + len(b)] = b
    return info
