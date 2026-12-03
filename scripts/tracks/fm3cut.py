#!/usr/bin/env python3
"""FM3 scenery that FM4 cut from a track both games share, put back as an add-on pack.

    python fm3cut.py build <env> [--out data\\mods\\fm3cut] [--pieces a,b]
        write the installed-form pack <out>\\<env>\\pack\\<package>\\Media\\... + <package>.header and
        <out>\\<env>\\report.txt
    python fm3cut.py verify <env> [--out ...]        the built patches parse, match FM4's sections, and
                                                     reference only instances / models / textures the pack has
    python fm3cut.py install <env> <content root> [--allow-player-profile]
    python fm3cut.py uninstall <env> <content root> [--allow-player-profile]

How:
  * FM4's own environment stays as it is on the disc; the pack adds a visibility patch
    (`<env>_<NN>.pvspatch`, the format the title update uses for Le Mans) per base ribbon that sees a
    restored piece.  FM4's PVS loader (0x82931408) reads a ribbon's patch only when
    game:\\Media\\tracks\\<env>\\patch_bin\\<env>.stx.bin opens (format 0x821534C0; that volume becomes the
    patch container, track+1896); only Le Mans has one on the disc / title update.  The pack mounts a
    zip there holding a valid `.stx.bin` (a resident-texture container) so the gate opens, plus the new
    render objects and textures; the patch itself is read from the ribbon folder (the .pvs path + "patch",
    0x8215367C) through the game's file system, i.e. from the pack's main zip.
  * Both games share these environments' coordinates [V], and FM3's and FM4's
    ribbons have the same 50 m sections: a restored placement is listed in the sections FM3's own .pvs
    of that ribbon lists it in (for FM4's other bridges FM4's near-LOD lists equal FM3's, section for
    section [V, ribbon 8]).
  * A patch draws added instances of its own new models only, so every model a piece
    uses is new: a copy of FM4's render object of the same name (kind "fm4": the
    footbridges), or FM3's own converted on an FM4 template of the shader FM4 draws
    it with (kind "fm3": the boulders, rmb_convert.convert), one world-space object
    per placement (FM4's terrain shader drew black as a placed instance), with FM3's
    textures as new slots and FM3's lightmaps brightened as FM4 re-baked its own.
numpy (Tools\\py).  Nothing here is copied from other tools.
"""
import argparse
import json
import math
import re
import shutil
import struct
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "data"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import fm3track as ft                                  # noqa: E402
import rmb_convert as rc                               # noqa: E402
import track_mesh as tm                                # noqa: E402
from fm4track import read_mlp, rmb_header              # noqa: E402
from fzip import FZip, write_zip, check_layout, TRACK_ZIP_METHOD         # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
DATA = ft.DATA
FM4_TRACKS = ft.FM4_MEDIA / "tracks"
FM3_TRACKS = ft.FM3_DISC / "Tracks"
OUT_DEFAULT = DATA / "mods" / "fm3cut"
NEW_TEX_BASE = 0x20000          # a new texture's id: FM3's id + this (FM4 CrownJewel's ids end below 0x1000)

# -- registry ---------------------------------------------------------------------------------------
# A piece is FM3 placed instances found by model name (a regex) and, optionally, position (render x,
# height, AI y; within `tol` m).  kind "fm4": FM4's render object of the same name (copied); kind "fm3":
# FM3's render object converted (`convert`).
ENVS = {
    "crownjewel": {
        "env": "CrownJewel", "offer": 4106, "package": "4d5309105400100a",
        "display": "FM4ever: Montserrat, FM3's cut scenery",
        "base_ribbons": list(range(10)),          # Tracks.ReverseIndex of tracks 160-179 [V, gamedb]
        # The gate file's source: FM4's own smallest resident-texture container (HomeSpace03, one 32 x 16
        # texture, 4,780 bytes); built from the player's FM4 disc, nothing ships.  No patch slot references
        # its texture.
        "gate_stx": ("HomeSpace03", "HomeSpace03.stx.bin"),
        "pieces": {
            # The Iberian start straight's footbridge (the player's FM3 shot, layout 179
            # Iberian Full R): FM3 places BLDG_CrwnPTC_pedBridge LOD00 / 01 / 02 at 6
            # spots, FM4 at 4; this one, 6 m off the straight, is missing in FM4 [V].
            # FM4's model is identical (same box, 2,436 triangles in LOD00) with FM4's own
            # banners. records_from: the FM4 placement whose instance records (flags, LOD
            # distances, the lightmap tile at bytes 8-10) every level of detail copies, so
            # all three draw with one lightmap: FM4's bridge at x 542 (tile 0x63d = slot
            # 1597 on LOD00 / 01 / 02, as its x 450 / x 812 bridges). Taken per model from
            # any placement, LOD00 got 0x63d but LOD01 / LOD02 got x 728's 0x63c (slot
            # 1596, another bake), so the ads' light jumped where LOD00 takes over [V].
            "bridge_iberian": {"kind": "fm4", "model": r"BLDG_CrwnPTC_pedBridge_LOD0[0-2]_001",
                               "at": (608.7, -0.6, -144.2), "tol": 1.0, "records_from": (542.0, -2.0, -273.1)},
            # The other footbridge FM4 dropped, over the road at x 310, AI y -362 [V].
            "bridge_310": {"kind": "fm4", "model": r"BLDG_CrwnPTC_pedBridge_LOD0[0-2]_001",
                           "at": (309.6, -1.5, -361.5), "tol": 1.0, "records_from": (542.0, -2.0, -273.1)},
            # FM3's boulders: 38 placements of 7 TERR_BigRock models FM4 has no object of, beside Camino Viejo's
            # first straights and round the Iberian loop [V, 9.4].  FM3 draws them with
            # terr_2_blnd_spec_3, which FM4 replaced by terr_2_blnd_spec_vclr_3 on every terrain object both
            # games have (rmb_convert.RULES).  Lightmaps x 1.13: FM4's re-bake of the TERR objects is that much
            # brighter than FM3's (468 same-object pairs).
            "boulders": {"kind": "fm3", "model": r"TERR_BigRock_.*",
                         "convert": {"subst": {"terr_2_blnd_spec_3": "terr_2_blnd_spec_vclr_3"},
                                     "lightmap_gain": 1.13}},
            # FM3's mountain backdrop: the 8 "Matte" rock faces (painted cliffs, 140-800 m wide, up to 500 m high,
            # 200-650 m from the road, north, east and west of the circuit) FM4 replaced by its own lower hills
            # [V]. World-space objects in FM3 (one unplaced record each). FM3 draws them with diff_opac_clamp_2,
            # which FM4 lacks; FM4 draws its own backdrop hills (TERR_Crwn_PTC03_Hills_*) with diff_opac_2, the
            # same diffuse-plus-lightmap shading (rmb_convert.RULES). Their lightmap is an atlas-only tile of
            # FM3's resident atlas (kind 9, no file of its own): a uniform one stands in (the faces are matte
            # paintings, their light painted in). Left out: TERR_Valley_001 and TERR_Crwn_PTC03_017, FM3's valley
            # floors far south, where FM4 has valley floors of its own (they would overlap them), and with them
            # TERR_Crwn_Matte_007, the low far strip FM3 stood on those floors: FM4's sections there draw no
            # ground under it (FM4 shows its sky dome's painted valley), so it floated as a band across the dome
            # with the dome showing under it, seen from Camino Viejo's descent past the dam (ribbon 2 section 33,
            # ribbons 1 / 9 likewise) [V, section-aware offline render].
            "massif": {"kind": "fm3", "world": True, "model": r"TERR_Crwn_Matte_(00[1-6]|Rock_001)",
                       "convert": {"subst": {"diff_opac_clamp_2": "diff_opac_2"}, "lightmap_uniform": 230}},
        },
        # FM4 backdrop objects the restored pieces cover from every point of every layout (an offline check from
        # every 100 m of each base ribbon, 1.5 m up, drawing only the object and FM3's massif: at most 24 pixels of
        # 320 x 180 seen, from 18 of 219 points, for HillPiece_001; none for the others) - dropped from every section
        # (rm_inst), so the far faces are not drawn twice.  FM4's Hills_001 / _003 / _005 stay: they stand in front
        # of the massif and remain visible.
        "hide": [r"TERR_Crwn_PTC03_Hills_00[24]", r"TERR_Crwn_PTC03_HillPiece_001"],
    },
}

# Section weight of a restored instance (FM4's weights are about a pixel count, max 57600 = 240^2): fitted
# on FM4's own bridges (CrownJewel ribbon 8, 542 / 728 / 812; radius 34 m): weight x distance^2 is 8-30e6 for
# LOD00, 5-12e6 for LOD01, 2-15e6 for LOD02 (distance from the section's nearest AI point), scaled here by
# (radius / 34)^2 for other sizes.  Objects within 50 m of the line (plus their radius) get at least 4,000, as
# derive_pvs gives (low weights next to the car were left undrawn).
LOD_K = {0x08: 10e6, 0x10: 8e6, 0x20: 4e6}
BRIDGE_RADIUS = 34.0


def log(rep, line):
    rep.append(line)
    print(line)


def rmb_index(game, env, cache):
    """{render file number: {name, min, max}} of an environment's bin.zip (cached; a minute of LZX)."""
    p = cache / f"{game}_{env}_rmb.json"
    if p.is_file():
        return {int(k): v for k, v in json.loads(p.read_text()).items()}
    z = FZip(ft.ci(FM4_TRACKS if game == "fm4" else FM3_TRACKS, env, "bin.zip"))
    out = {}
    for info in z.infos(["*.rmb.bin"]):
        m = re.search(r"\.(\d+)\.rmb\.bin$", info.filename, re.I)
        if m:
            _v, mn, mx, name = rmb_header(z.read(info, check=False))
            out[int(m.group(1))] = {"name": name, "min": mn, "max": mx}
    cache.mkdir(parents=True, exist_ok=True)
    p.write_text(json.dumps(out))
    return out


class Zip:
    """A bin.zip, read by lower-case name."""

    def __init__(self, path):
        self.z = FZip(path)
        self.idx = {i.filename.lower(): i for i in self.z.infos()}

    def has(self, name):
        return name.lower() in self.idx

    def read(self, name):
        return self.z.read(self.idx[name.lower()], check=False)


def fm3_pvs(env, r):
    return ft.read_pvs24(ft.ci(FM3_TRACKS, env, f"Ribbon_{r:02d}", f"{env.lower()}_{r:02d}.pvs").read_bytes())


def fm4_pvs(env, r):
    return ft.Pvs(ft.ci(FM4_TRACKS, env, f"Ribbon_{r:02d}", f"{env.lower()}_{r:02d}.pvs").read_bytes())


def section_points(env, r):
    """Per section of ribbon r: its AI points (AI x, AI y), 25 waypoints a section (sub_822A74E8)."""
    g = read_mlp(ft.ci(ft.FM4_MEDIA, "AI", "Tracks", f"{env}_{r:02d}.geo").read_bytes())
    xs, ys = g["fWaypointX"], g["fWaypointY"]
    n = (len(xs) + 24) // 25
    return [[(xs[k], ys[k]) for k in range(25 * j, min(len(xs), 25 * j + 25))] for j in range(n)]


def weight(lod, d, radius):
    k = next((LOD_K[b] for b in (0x08, 0x10, 0x20) if lod & b), LOD_K[0x08])
    w = k * (radius / BRIDGE_RADIUS) ** 2 / max(d, 20.0) ** 2
    if d < 50.0 + radius:
        w = max(w, 4000)
    return int(min(57600, max(16, w)))


def find_pieces(cfg, h3, keys):
    """{piece: [(fm3 model, position, fm3 record)]}: the FM3 placements, environment-wide (every base ribbon)."""
    env = cfg["env"]
    found = {}
    for key in keys:
        pc = cfg["pieces"][key]
        rx = re.compile(pc["model"], re.I)
        hits = {}
        for r in cfg["base_ribbons"]:
            for rec in fm3_pvs(env, r)["inst"]:
                m3 = struct.unpack_from(">H", rec, 0)[0]
                pos = struct.unpack_from(">3f", rec, 26)
                if (pos == (0.0, 0.0, 0.0)) != bool(pc.get("world")) or not rx.fullmatch(h3.get(m3, {}).get("name", "")):
                    continue
                if pc.get("at") is None or math.dist(pos, pc["at"]) <= pc.get("tol", 1.0):
                    hits.setdefault((m3, tuple(round(v, 1) for v in pos)), (m3, pos, rec))
        if not hits:
            raise SystemExit(f"piece {key}: no FM3 placement of {pc['model']}")
        found[key] = sorted(hits.values(), key=lambda h: (h[0], h[1]))
    return found


def fm4_records(cfg, wanted):
    """{(FM4 model, at): an FM4 instance record of it} (any base ribbon) for each (model, at) wanted: the record of the
    placement within 1 m of `at`, or with `at` None the first placed one found.  A piece's levels of detail name one
    placement so they share its lightmap tile."""
    out = {}
    for r in cfg["base_ribbons"]:
        for rec in fm4_pvs(cfg["env"], r).instances:
            m = struct.unpack_from(">H", rec, 0)[0]
            pos = struct.unpack_from(">3f", rec, 38)
            if pos == (0.0, 0.0, 0.0):
                continue
            for m4, at in wanted:
                if m4 == m and (m4, at) not in out and (at is None or math.dist(pos, at) <= 1.0):
                    out[(m4, at)] = rec
    missing = [k for k in wanted if k not in out]
    if missing:
        raise SystemExit(f"no FM4 instance record of {missing}")
    return out


def make_record(tmpl, rec3):
    """FM4's record of the model with FM3's halves (bytes 20-26 -> 32-38), position and rotation (26-56 -> 38-68).
    Bytes 8-10 stay FM4's: the instance's own lightmap slot (a kind-12 atlas tile; FM4's bridges 542 / 812 share
    slot 0x63d, 728 has 0x63c) [V, crownjewel_08.pvs]."""
    out = bytearray(tmpl)
    out[32:38] = rec3[20:26]
    out[38:68] = rec3[26:56]
    return bytes(out)


def other_of(env, ribbons, m):
    """The model record's second list (the indices of its shaders in the .pvs's shader names) as the ribbons that
    draw the model give it (empty on the others)."""
    for r in ribbons:
        o = fm4_pvs(env, r).models[m][1]
        if o:
            return list(o)
    return []


def drawn_model(env, ribbons, m):
    """The model record (texture slots, 'other', box matrix, half extents) of FM4 model m as a ribbon that draws it
    gives it.  A ribbon that never lists the model carries a placeholder record (identity matrix, extents -1, no
    'other'; CrownJewel ribbons 0-2 for the footbridges).  A copy given that record draws only near: the restored
    Iberian footbridge was listed but not drawn from 280-400 m down the start straight, so it popped in, while
    FM4's own bridge of the same mesh and record drew there."""
    for r in ribbons:
        rec = fm4_pvs(env, r).models[m]
        if min(rec[3][:3]) >= 0 and rec[1]:
            return rec
    raise SystemExit(f"model {m}: no ribbon gives it a box")


def model_record(tex, other, mat, ext):
    return (struct.pack(f">I{len(tex)}I", len(tex), *tex) + struct.pack(f">I{len(other)}I", len(other), *other)
            + struct.pack(">16f", *mat) + struct.pack(">4f", *ext))


# -- FM3 objects on an FM4 template ---------------------------------------------------------------------
# Per FM4 shader a converted object is drawn with: which of the template's samplers take FM3's textures ((FM4
# sampler, FM3 sampler); sampler 7 is the lightmap in both, FM4's other samplers keep the template's own maps), and
# how the pixel constants are made (`convert`).
#   terr_2_blnd_spec_vclr_3: FM4 samplers 0 / 1 / 5 read FM3's 0 / 1 / 2 [V, TERR_Crwn_PTA01_003 FM3 132 / FM4 139]
#   diff_opac_2: FM4 sampler 0 reads FM3's 0; 2 / 3 are FM4's own; c0 is FM3's, c1 FM4's [V, CrownJewel pairs
#   OBJ_Crwn_Crowd_Ladera_001, RCEDAY_Chair_PlasticB_001, RCEDAY_Crwn_PTC01_CarWall_001]
SHADERS4 = {
    "terr_2_blnd_spec_vclr_3": {"samplers": ((0, 0), (1, 1), (5, 2)), "constants": "terr"},
    "diff_opac_2": {"samplers": ((0, 0),), "constants": "c0"},
}
def pick_template(z4, shader4, want_ps, cache, rep):
    """An FM4 object to carry a converted FM3 object of one part / one sub-mesh drawn with `shader4`: the same
    structure, one material whose diffuse samplers (0, 1, 5) are distinct; its pixel constants nearest `want_ps`
    (uv scales), then the smallest.  Returns (file number, bytes)."""
    p = cache / f"templates_{shader4}.json"
    if p.is_file():
        cands = json.loads(p.read_text())
    else:
        cands = []
        for name, info in z4.idx.items():
            if not name.endswith(".rmb.bin") or info.file_size > 200000:
                continue
            d = z4.z.read(info, check=False)
            if shader4.encode() not in d:
                continue
            try:
                if rc.structure(d) != ((shader4,), ((0,),)):
                    continue
                mats, _names, _e = rc.materials(d)
            except Exception:
                continue
            s = mats[0]["samplers"]
            used = [s[f4] for f4, _f3 in SHADERS4[shader4]["samplers"]]
            if len(mats) != 1 or len(s) != 8 or len(set(used)) != len(used) or min(used) < 0 or s[7] < 0:
                continue
            cands.append({"file": int(re.search(r"\.(\d+)\.rmb", name).group(1)), "size": len(d), "samplers": s,
                          "ps": np.frombuffer(mats[0]["ps"], ">f4").tolist()})
        cache.mkdir(parents=True, exist_ok=True)
        p.write_text(json.dumps(cands))
    if not cands:
        raise SystemExit(f"no FM4 template draws {shader4} with one part and one material")
    if SHADERS4[shader4]["constants"] == "terr":
        best = min(cands, key=lambda c: (abs(c["ps"][0] - want_ps[0]) + abs(c["ps"][4] - want_ps[1]), c["size"]))
    else:
        best = min(cands, key=lambda c: c["size"])
    return best["file"], z4.read(f"{z4_stem(z4)}.{best['file']:05d}.rmb.bin")


def z4_stem(z):
    return next(n for n in z.idx if n.endswith(".rmb.bin")).split(".")[0]


def replace_all(b, old, new):
    n = b.count(old)
    return b.replace(old, new), n


def bix_gain(bix, bix_b, gain):
    """A DXT1 BIX pair with every block's two end-point colours scaled by `gain` (clamped), so every texel is
    (the palette is interpolated from them); the 3-colour / 4-colour mode of each block is kept (swapping the end
    points and their indices where scaling would flip their order)."""
    fmt = struct.unpack_from(">I", bix, 16)[0] & 0x3F
    if fmt != 18:
        raise SystemExit(f"lightmap format {fmt}: only DXT1 (18) is brightened")
    endian = (struct.unpack_from(">I", bix, 16)[0] >> 6) & 3

    def scale(raw):
        a = np.frombuffer(raw, np.uint8).copy()
        if endian == 1:
            a = a.reshape(-1, 2)[:, ::-1].reshape(-1)
        blk = a.reshape(-1, 8)
        c = blk[:, 0:4].copy().view("<u2").reshape(-1, 2).astype(np.int32)
        idx = blk[:, 4:8].copy().view("<u4").reshape(-1).astype(np.uint64)

        def chan(v):
            r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
            r = np.minimum(31, np.rint(r * gain)).astype(np.int32)
            g = np.minimum(63, np.rint(g * gain)).astype(np.int32)
            b = np.minimum(31, np.rint(b * gain)).astype(np.int32)
            return (r << 11) | (g << 5) | b
        c0, c1 = chan(c[:, 0]), chan(c[:, 1])
        four = c[:, 0] > c[:, 1]
        ix = ((idx[:, None] >> (2 * np.arange(16, dtype=np.uint64))) & np.uint64(3)).astype(np.int64)   # (n, 16)
        # clamping can tie or reorder the end points, which would change the block's mode: swap them back, with
        # the indices (4-colour: 0<->1, 2<->3; 3-colour: 0<->1, the middle and the transparent entry stay)
        flip = four & (c0 < c1)
        c0[flip], c1[flip] = c1[flip].copy(), c0[flip].copy()
        ix[flip] ^= 1
        eq = four & (c0 == c1)                       # both ends one colour: every entry is it (index 0)
        ix[eq] = 0
        three = ~four & (c0 > c1)
        c0[three], c1[three] = c1[three].copy(), c0[three].copy()
        sub = ix[three]
        sub[sub < 2] ^= 1
        ix[three] = sub
        idx = (ix.astype(np.uint64) << (2 * np.arange(16, dtype=np.uint64))).sum(1).astype(np.uint64)
        blk[:, 0:4] = np.stack([c0, c1], 1).astype("<u2").view(np.uint8).reshape(-1, 4)
        blk[:, 4:8] = idx.astype("<u4").view(np.uint8).reshape(-1, 4)
        a = blk.reshape(-1)
        if endian == 1:
            a = a.reshape(-1, 2)[:, ::-1].reshape(-1)
        return a.tobytes()
    return bix[:28] + scale(bix[28:]), scale(bix_b)


def placement_matrix(rec3):
    """(3x3 M, t) taking a placed model's vertices into the render frame: FM3 / FM4 instance records hold a 3x3
    matrix (9 halves after the position) in the frame whose z is +AI y, the render objects' z is -AI y: world =
    flip_z(R v) + (x, y, -z) [V; the placed bridges land on FM4's]."""
    rot = np.frombuffer(rec3[38:56], ">f2").astype(np.float64).reshape(3, 3)
    x, y, z = struct.unpack_from(">3f", rec3, 26)
    return np.diag([1.0, 1.0, -1.0]) @ rot, np.array([x, y, -z])


def bake(d, rec3):
    """(bytes, world min, world max): render object `d` (FM3, version 4) with every part's vertices moved by the
    placement `rec3`: positions M v + t, normals (DEC3N at byte 12) by the inverse transpose, renormalised; the
    header's and the parts' boxes rebuilt.  Refuses a mirroring placement (det M < 0: the winding would flip)."""
    M, t = placement_matrix(rec3)
    if np.linalg.det(M) <= 0:
        raise SystemExit(f"placement {struct.unpack_from('>3f', rec3, 26)} mirrors its model (det {np.linalg.det(M):.3f})")
    N = np.linalg.inv(M).T
    out = bytearray(d)
    lo_all, hi_all = np.full(3, np.inf), np.full(3, -np.inf)
    for p in tm.parse(d):
        st, n = p["stride"], p["count"]
        pos = np.array([struct.unpack_from(">3f", d, p["vstart"] + i * st) for i in range(n)])
        nrm = np.array([rc.dec3n(struct.unpack_from(">I", d, p["vstart"] + i * st + 12)[0]) for i in range(n)])
        pw = pos @ M.T + t
        nw = nrm @ N.T
        nw /= np.maximum(np.linalg.norm(nw, axis=1, keepdims=True), 1e-9)
        for i in range(n):
            o = p["vstart"] + i * st
            struct.pack_into(">3f", out, o, *pw[i])
            struct.pack_into(">I", out, o + 12, rc.enc3n(nw[i]))
        lo, hi = pw.min(0), pw.max(0)
        c, h = (lo + hi) / 2, (hi - lo) / 2
        b = p["name_at"] - 52                          # u32 1, centre, -half, +half (float4 each), u32 1, the name
        cw = struct.unpack_from(">f", d, b + 12)[0]
        struct.pack_into(">12f", out, b, c[0], c[1], c[2], cw, -h[0], -h[1], -h[2], 0.0, h[0], h[1], h[2], 0.0)
        lo_all, hi_all = np.minimum(lo_all, lo), np.maximum(hi_all, hi)
    struct.pack_into(">3f", out, 4, *lo_all)
    struct.pack_into(">3f", out, 20, *hi_all)
    return bytes(out), lo_all, hi_all


def fm4_world_record(cfg, m4):
    """FM4's world-space instance record (no position) of model m4."""
    for r in cfg["base_ribbons"]:
        p = fm4_pvs(cfg["env"], r)
        for rec in p.instances:
            if struct.unpack_from(">H", rec, 0)[0] == m4 and struct.unpack_from(">3f", rec, 38) == (0.0, 0.0, 0.0):
                return rec
    raise SystemExit(f"no world-space instance record of FM4 model {m4}")


class Fm3Models:
    """FM3 render objects converted for the pack, their texture slots and files."""

    def __init__(self, cfg, keys, h3, cache, rep):
        self.cfg, self.rep, self.env = cfg, rep, cfg["env"]
        self.z3 = Zip(ft.ci(FM3_TRACKS, self.env, "bin.zip"))
        self.z4 = Zip(ft.ci(FM4_TRACKS, self.env, "bin.zip"))
        self.p3 = fm3_pvs(self.env, cfg["base_ribbons"][0])
        self.p4 = fm4_pvs(self.env, cfg["base_ribbons"][0])
        n = struct.unpack_from(">I", self.p4.middle, 0)[0]
        self.t4 = [struct.unpack_from(">IIffffI", self.p4.middle, 4 + 28 * t) for t in range(n)]
        self.n_tex = n
        self.h3, self.cache = h3, cache
        self.slots = {}         # FM3 texture id -> (new slot number, 28-byte record, FM4 slot it stands in like)
        self.files = {}         # patch_bin file name -> bytes
        self.lm_like = None     # an FM4 lightmap slot of the template (the placements' lightmaps' stand-in)
        # FM3's slot numbers in instance records and model lists index one table, the same in every ribbon
        t0 = self.p3["tex"]
        for r in cfg["base_ribbons"][1:]:
            if fm3_pvs(self.env, r)["tex"] != t0:
                raise SystemExit(f"FM3 ribbon {r}: its texture slot table differs from ribbon {cfg['base_ribbons'][0]}'s")

    def slot(self, tid3, kind, like, gain=None):
        """The new slot of FM3 texture `tid3` (created on first use): FM4 slot `like`'s record (its resident
        index and atlas tile, the stand-in until the streamed file is in) with the new id and FM3's kind; its
        files (BIX0 -> BIX1, a lightmap brightened; a CAFF single texture as it is) in the patch_bin zip."""
        if tid3 in self.slots:
            return self.slots[tid3][0]
        tid = NEW_TEX_BASE + tid3
        if any(t[0] == tid for t in self.t4):
            raise SystemExit(f"new texture id {tid:#x} is already one of FM4's")
        rec = list(self.t4[like])
        rec[0], rec[6] = tid, kind
        if kind & 4:
            bix, bix_b = self.z3.read(f"_0x{tid3:08x}.bix"), self.z3.read(f"_0x{tid3:08x}_B.bix")
            from track_models import bix0_to_bix1
            bix, bix_b = bix0_to_bix1(bix, bix_b)
            if gain:
                bix, bix_b = bix_gain(bix, bix_b, gain)
            self.files[f"_0x{tid:08x}.bix"], self.files[f"_0x{tid:08x}_B.bix"] = bix, bix_b
        else:
            self.files[f"_0x{tid:08x}.bin"] = self.z3.read(f"_0x{tid3:08x}.bin")
        n = self.n_tex + len(self.slots)
        self.slots[tid3] = (n, struct.pack(">IIffffI", *rec), like)
        return n

    def like_of(self, kind, prefer):
        for t in prefer:
            if self.t4[t][6] == kind:
                return t
        return next(t for t, r in enumerate(self.t4) if r[6] == kind)

    def convert(self, m3, ccfg, rec3):
        """(rmb bytes, tex list, other, mat, ext, radius, template) of the FM3 placement `rec3` (of model m3) as a
        world-space object on an FM4 template.

        Placed, these draw black in FM4: an FM4 terrain-shader object (terr_2_blnd_spec_vclr_3) drawn as a placed
        instance came out black whatever its textures, lightmap (the instance's or the model's own) or record flags,
        while FM3's terrain converted the same way and drawn as a world-space object, as FM4 draws all of its
        terrain, came out right [V, in game].  So each placement is baked: its
        vertices moved into the world (the placement's matrix and position), one object per placement, drawn with
        the template's own lightmap sampler and the placement's FM3 lightmap."""
        rep = self.rep
        d3 = self.z3.read(f"{z4_stem(self.z3)}.{m3:05d}.rmb.bin")
        mats3, names3, _e = rc.materials(d3)
        if len(mats3) != 1:
            raise SystemExit(f"FM3 model {m3}: {len(mats3)} materials (one expected)")
        s3 = mats3[0]["samplers"]
        ps3 = np.frombuffer(mats3[0]["ps"], ">f4")
        shader4 = ccfg["subst"].get(names3[0], names3[0])
        want = (ps3[4], ps3[8]) if len(ps3) > 8 else None
        tnum, tb = pick_template(self.z4, shader4, want, self.cache, rep)
        mt, _n4, _e4 = rc.materials(tb)
        st = list(mt[0]["samplers"])
        pos = struct.unpack_from(">3f", rec3, 26)
        if pos != (0.0, 0.0, 0.0):
            d3, lo, hi = bake(d3, rec3)
        else:                                   # a world-space object: its vertices are in the world already
            lo, hi = np.array(struct.unpack_from(">3f", d3, 4)), np.array(struct.unpack_from(">3f", d3, 20))
        data, info = rc.convert(d3, tb, self.env, subst=ccfg["subst"])
        pt = np.frombuffer(mt[0]["ps"], ">f4")
        if SHADERS4[shader4]["constants"] == "terr":
            # pixel constants (in the material and every pass's draw block): FM4's c0 = (FM3 c1.xy: the first uv
            # scale, FM3 c1.z: the specular level, FM3 c1.w: the specular power x 40 / 45), c1 = (FM3 c2.xy: the
            # second uv scale, c1.zw as FM4's) [V: TERR_Crwn_PTA01_003, FM3 file 132 / FM4 139, all four materials;
            # FM4 retuned the power 45 -> 40].  The level is FM3's divided by 6: FM4's GlobalSpecularLevel (c249.w)
            # is 6.0 where FM3's is 1.0 (lead 2); FM4's own terrain has 1.0 with its own (darker)
            # specular maps, and with FM3's maps 1.0 blew the sunlit faces out to white [V, in game: 0.2 / 6 draws
            # FM3's rock]
            c0 = struct.pack(">4f", ps3[4], ps3[5], ps3[6] / 6.0, ps3[7] * 40.0 / 45.0)
            c1 = struct.pack(">4f", ps3[8], ps3[9], pt[6], pt[7])
        else:
            # diff_opac_2: c0 is FM3's (colour scale; no specular in these), c1 FM4's own [V, the pairs above]
            c0 = struct.pack(">4f", *ps3[0:4])
            c1 = struct.pack(">4f", *pt[4:8])
        head_end = tm.parse(data)[-1]["end"]
        tail = data[head_end:]
        tail, n0 = replace_all(tail, mt[0]["ps"][0:16], c0)
        tail, n1 = replace_all(tail, mt[0]["ps"][16:32], c1)
        data = data[:head_end] + tail
        # texture slots: the template's list, with FM3's textures where the template's colour samplers read
        # (SHADERS4) and FM3's lightmap where its sampler 7 reads; FM4's own textures stay at the template's other
        # positions (FM4-only detail maps)
        tl4 = list(self.p4.models[tnum][0])
        tl3 = self.p3["models"][m3][0]
        tex3 = [self.p3["tex"][t] for t in tl3]
        for fm4_s, fm3_s in SHADERS4[shader4]["samplers"]:
            if s3[fm3_s] < 0:
                continue
            t3 = tex3[s3[fm3_s]]
            tl4[st[fm4_s]] = self.slot(t3[0], t3[6], self.like_of(t3[6], [tl4[st[fm4_s]]]))
        if st[7] < 0:
            raise SystemExit(f"template {tnum} has no lightmap sampler")
        self.lm_like = self.like_of(12, [tl4[st[7]]] + [t for t in self.p4.models[tnum][0]])
        if ccfg.get("lightmap_uniform") is not None:
            tl4[st[7]] = self.uniform_lightmap(int(ccfg["lightmap_uniform"]))
        else:
            tl4[st[7]] = self.lightmap_slot(rec3, ccfg)
        # the model record: an axis-aligned box round the (baked) vertices (centre, half extents), as FM4's
        # world-space records are boxes in the render frame
        c, e = (lo + hi) / 2, (hi - lo) / 2
        mat = [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, float(c[0]), float(c[1]), float(c[2]), 1.0]
        ext = [float(e[0]), float(e[1]), float(e[2]), 0.0]
        log(rep, f"model FM3 {m3} {self.h3[m3]['name']} at {tuple(round(v, 1) for v in pos)}: on FM4 template "
                 f"{tnum} ({shader4}), {info}; samplers FM3 {s3} -> FM4 {st}; pixel constants "
                 f"{np.round(ps3[:12], 2).tolist()} -> c0 {np.round(np.frombuffer(c0, '>f4'), 2).tolist()} x{n0}, "
                 f"c1 {np.round(np.frombuffer(c1, '>f4'), 2).tolist()} x{n1}; lightmap slot {tl4[st[7]]}; {len(data):,} bytes")
        return data, tl4, other_of(self.env, self.cfg["base_ribbons"], tnum), mat, ext, \
            float(np.linalg.norm(e)), tnum

    def uniform_lightmap(self, value):
        """A new streamed lightmap slot (kind 12) whose texture is one grey `value` everywhere: 128 x 128 DXT1 in
        the layout of FM3's own lightmaps (BIX1), for objects whose FM3 lightmap is an atlas-only tile."""
        key = ("uniform", value)
        if key in self.slots:
            return self.slots[key][0]
        tid = NEW_TEX_BASE + 0xF000 + value
        from track_models import bix0_to_bix1
        sys.path.insert(0, str(ROOT / "scripts" / "homespace"))
        import homespace_floor as hf
        lm3 = next(t for t in self.p3["tex"] if t[6] == 12 and self.z3.has(f"_0x{t[0]:08x}.bix"))
        bix, bix_b = bix0_to_bix1(self.z3.read(f"_0x{lm3[0]:08x}.bix"), self.z3.read(f"_0x{lm3[0]:08x}_B.bix"))
        t = hf.read_bix_bytes(bix, bix_b)
        img = np.zeros((t["height"], t["width"], 4))
        img[..., :3] = value
        img[..., 3] = 255
        bix, bix_b = hf.bix_from_image(t, img)
        self.files[f"_0x{tid:08x}.bix"], self.files[f"_0x{tid:08x}_B.bix"] = bix, bix_b
        like = self.lm_like if self.lm_like is not None else self.like_of(12, [])
        rec = list(self.t4[like])
        rec[0], rec[6] = tid, 12
        n = self.n_tex + len(self.slots)
        self.slots[key] = (n, struct.pack(">IIffffI", *rec), like)
        return n

    def lightmap_slot(self, rec3, ccfg):
        """The new slot of an FM3 instance's own lightmap (its record's bytes 8-10, an FM3 slot).  FM3 ships no
        file for a few (CrownJewel: 5 of the boulders'); FM4 leaves an object whose lightmap
        file is missing undrawn, so those take the lightmap their model's own slot list names
        (another placement of the same model: the same chart layout, that placement's shading)."""
        s = struct.unpack_from(">H", rec3, 8)[0]
        t = self.p3["tex"][s]
        if t[6] & 4 and not self.z3.has(f"_0x{t[0]:08x}.bix"):
            m3 = struct.unpack_from(">H", rec3, 0)[0]
            own = next(self.p3["tex"][x] for x in self.p3["models"][m3][0] if self.p3["tex"][x][6] == 12)
            log(self.rep, f"  FM3 lightmap {t[0]:#x} of model {m3} at {tuple(round(v, 1) for v in struct.unpack_from('>3f', rec3, 26))} "
                          f"has no file: the model's own {own[0]:#x} stands in")
            t = own
        like = self.like_of(t[6], [self.lm_like] if self.lm_like is not None else [])
        return self.slot(t[0], t[6], like, ccfg.get("lightmap_gain") if t[6] == 12 else None)


def build_patches(cfg, keys, cache, rep):
    """({ribbon: .pvspatch bytes}, {patch_bin file: bytes}) for the pieces `keys`."""
    env = cfg["env"]
    h3, h4 = rmb_index("fm3", env, cache), rmb_index("fm4", env, cache)
    by_name4 = {}
    for m, v in h4.items():
        by_name4.setdefault(v["name"].lower(), []).append(m)
    found = find_pieces(cfg, h3, keys)
    n_models = {len(fm4_pvs(env, r).models) for r in cfg["base_ribbons"]}
    if len(n_models) != 1:
        raise SystemExit(f"the ribbons' model tables differ in size: {sorted(n_models)}")
    base_n = n_models.pop()
    p_any = fm4_pvs(env, cfg["base_ribbons"][0])
    stem = p_any.stem.decode()
    z4 = Zip(ft.ci(FM4_TRACKS, env, "bin.zip"))
    fm3m = Fm3Models(cfg, keys, h3, cache, rep)
    # new models: {(kind, source model): (number, tex list, other, mat, ext, radius)}
    models, files = {}, {}
    placements = {}                    # (m3, rounded pos) -> (piece, new model, record builder)

    def new_model(key, tex, other, mat, ext, radius, data):
        n = base_n + len(models)
        models[key] = (n, list(tex), list(other), list(mat), list(ext), radius)
        files[f"{stem}.{n:05d}.rmb.bin"] = data
        return n

    for key, hits in found.items():
        pc = cfg["pieces"][key]
        for m3, pos, rec3 in hits:
            if pc["kind"] == "fm4":
                cands = by_name4.get(h3[m3]["name"].lower(), [])
                if len(cands) != 1:
                    raise SystemExit(f"{h3[m3]['name']}: {len(cands)} FM4 render objects of that name")
                m4 = cands[0]
                if ("fm4", m4) not in models:
                    tex, other, mat, ext = drawn_model(env, cfg["base_ribbons"], m4)
                    n = new_model(("fm4", m4), tex, other, mat, ext, BRIDGE_RADIUS, z4.read(f"{stem}.{m4:05d}.rmb.bin"))
                    log(rep, f"model {n} = a copy of FM4 file {m4} ({h4[m4]['name']})")
                n = models[("fm4", m4)][0]
                placements[(m3, tuple(round(v, 1) for v in pos))] = (key, n, "fm4", m4)
            else:
                pk = (m3, tuple(round(v, 1) for v in pos))
                data, tex, other, mat, ext, radius, tnum = fm3m.convert(m3, pc["convert"], rec3)
                n = new_model(("fm3",) + pk, tex, other, mat, ext, radius, data)
                placements[pk] = (key, n, "fm3", tnum)
        log(rep, f"piece {key}: {len(hits)} FM3 placements")
    recs4 = fm4_records(cfg, {(pl[3], cfg["pieces"][pl[0]].get("records_from")) for pl in placements.values()
                              if pl[2] == "fm4"})
    worlds4 = {t: fm4_world_record(cfg, t) for t in {pl[3] for pl in placements.values() if pl[2] == "fm3"}}
    hidden = {m for m, v in h4.items() if any(re.fullmatch(rx, v["name"], re.I) for rx in cfg.get("hide", ()))}
    if hidden:
        log(rep, f"hidden FM4 objects: {sorted((m, h4[m]['name']) for m in hidden)}")
        # a hidden model must not be a model some other instance draws
        for r in cfg["base_ribbons"]:
            p4 = fm4_pvs(env, r)
            for i in range(len(p4.instances)):
                if p4.inst_model(i) in hidden and struct.unpack_from(">3f", p4.instances[i], 38) != (0.0, 0.0, 0.0):
                    raise SystemExit(f"hidden model {p4.inst_model(i)} is also placed (ribbon {r}, instance {i})")
    new_slots = sorted(fm3m.slots.values())
    files.update(fm3m.files)
    if new_slots:
        log(rep, f"new texture slots: {len(new_slots)} ({new_slots[0][0]}-{new_slots[-1][0]}), files "
                 f"{sum(len(v) for k, v in fm3m.files.items()):,} bytes")
    patches = {}
    for r in cfg["base_ribbons"]:
        p3, p4 = fm3_pvs(env, r), fm4_pvs(env, r)
        if len(p3["sections"]) != len(p4.sections):
            log(rep, f"ribbon {r:02d}: FM3 {len(p3['sections'])} sections, FM4 {len(p4.sections)}: SKIPPED")
            continue
        pts = section_points(env, r)
        n_tex = struct.unpack_from(">I", p4.middle, 0)[0]
        if n_tex != fm3m.n_tex:
            raise SystemExit(f"ribbon {r:02d}: {n_tex} texture slots, ribbon {cfg['base_ribbons'][0]} {fm3m.n_tex}")
        kind = [struct.unpack_from(">I", p4.middle, 4 + 28 * t + 24)[0] for t in range(n_tex)]
        kind += [struct.unpack_from(">I", rec, 24)[0] for _n, rec, _l in new_slots]
        stream_kinds = {kind[t] for s in p4.sections for t in s[2]}
        flag = {}
        for s in p4.sections:
            for t, f in zip(s[2], s[3]):
                flag[t] = max(flag.get(t, 0), f)
        for n, _rec, like in new_slots:          # a new slot streams with the flag its stand-in streams with
            flag[n] = flag.get(like, 0)
        # FM4 slots with no streamed file in the environment (CrownJewel: 38, among them 1597 = 0x4e4, the footbridges'
        # tile 0x63d): no section of FM4's own lists one, they draw their resident atlas tile; a patch does not ask for
        # them either (the load would only fail) [V, every base ribbon]
        no_file = set()
        for t in range(n_tex):
            tid = struct.unpack_from(">I", p4.middle, 4 + 28 * t)[0]
            if kind[t] in stream_kinds and not z4.has(f"_0x{tid:08x}.bix" if kind[t] & 4 else f"_0x{tid:08x}.bin"):
                no_file.add(t)
        if r == cfg["base_ribbons"][0] and new_slots:
            log(rep, f"streamed slot kinds {sorted(stream_kinds)}; new slots' kinds "
                     f"{sorted({kind[n] for n, _r, _l in new_slots})}")
        added, zones = [], [dict() for _ in p4.sections]       # zone: {instance: weight}
        for i3, rec3 in enumerate(p3["inst"]):
            m3 = struct.unpack_from(">H", rec3, 0)[0]
            pos = struct.unpack_from(">3f", rec3, 26)
            pl = placements.get((m3, tuple(round(v, 1) for v in pos)))
            if pl is None:
                continue
            secs = [j for j, s in enumerate(p3["sections"]) if i3 in s[0]]
            key, n, how, extra = pl
            if how == "fm3" and pos != (0.0, 0.0, 0.0):
                # a coarser level of detail at the same spot as a finer one (FM3 TERR_BigRock_LOD01_006 beside
                # LOD00_006): FM3 picked one by distance from the instance's flags; as world-space objects both
                # would draw, so the coarse one keeps only the sections the fine one is not listed in
                fine = [i for i, r2 in enumerate(p3["inst"]) if i != i3 and r2[26:38] == rec3[26:38]
                        and (r2[4] & 0x08) and not (rec3[4] & 0x08)]
                if fine:
                    secs = [j for j in secs if not any(i in p3["sections"][j][0] for i in fine)]
            if not secs:
                continue
            if how == "fm4":
                rec = bytearray(make_record(recs4[(extra, cfg["pieces"][key].get("records_from"))], rec3))
            else:
                # FM4's own world-space terrain record of the template (no position, its flags; the lightmap is
                # the model's own, sampler 7)
                rec = bytearray(worlds4[extra])
            struct.pack_into(">H", rec, 0, n)
            new = len(p4.instances) + len(added)
            added.append(bytes(rec))
            lod, radius = rec[4], next(v[5] for v in models.values() if v[0] == n)
            for j in secs:
                d = min(math.hypot(x - pos[0], y - pos[2]) for x, y in pts[j]) if j < len(pts) and pts[j] else 999.0
                zones[j][new] = weight(lod, d, radius)
            log(rep, f"ribbon {r:02d}: + instance {new} ({key}) = model {n}, at {tuple(round(v, 1) for v in pos)}, "
                     f"flags {lod:#x}, lightmap slot {struct.unpack_from('>H', rec, 8)[0]}, FM3 sections {secs}, "
                     f"weights {[zones[j][new] for j in secs]}")
        # FM4 objects the restored pieces cover everywhere (the registry's "hide"): their instances and models dropped
        # from every section of this ribbon
        rm_inst = [i for i in range(len(p4.instances)) if p4.inst_model(i) in hidden]
        if rm_inst:
            where = sorted({j for j, s in enumerate(p4.sections) for i in rm_inst if i in s[0]})
            log(rep, f"ribbon {r:02d}: hidden FM4 instances {rm_inst} (models "
                     f"{sorted({p4.inst_model(i) for i in rm_inst})}), listed by sections {where}")
        if not added and not rm_inst:
            continue
        p = ft.PvsPatch.__new__(ft.PvsPatch)
        p.version = 1
        p.rm_tex, p.tex_map = [], []
        p.rm_inst = rm_inst
        p.rm_models = sorted({p4.inst_model(i) for i in rm_inst})
        p.add_models = sorted(v[0] for v in models.values())
        p.add_inst = list(range(len(p4.instances), len(p4.instances) + len(added)))
        p.instances = added
        mtex = {v[0]: v[1] for v in models.values()}
        p.records, p.zones = [], []
        skipped = set()
        for j, s in enumerate(p4.sections):
            z = zones[j]
            insts = list(z)
            ms = list(dict.fromkeys(struct.unpack_from(">H", added[i - len(p4.instances)], 0)[0] for i in insts))
            own = set(s[2])
            slots = {}
            want = [t for m in ms for t in mtex[m]]
            want += [struct.unpack_from(">H", added[i - len(p4.instances)], 8)[0] for i in insts]   # the lightmap
            for t in want:
                if t < len(kind) and kind[t] in stream_kinds and t not in own:
                    if t in no_file:
                        skipped.add(t)
                        continue
                    slots.setdefault(t, flag.get(t, 0))
            p.records.append(([], sorted(z.items()), sorted(ms)))
            p.zones.append((insts, ms, list(slots), list(slots.values())))
        if skipped:
            log(rep, f"ribbon {r:02d}: slots with no streamed file, not listed (their resident tile draws): "
                     f"{sorted(skipped)}")
        patches[r] = (p, p4)
    # every ribbon's patch carries the same model and texture tables (all new slots, all new models)
    out = {}
    for r, (p, p4) in patches.items():
        p.add_tex = [n for n, _rec, _l in new_slots]
        p.textures = [rec for _n, rec, _l in new_slots]
        p.models = []
        for v in sorted(models.values()):
            n, tex, other, mat, ext, _rad = v
            p.models.append((tex, None, None, model_record(tex, other, mat, ext)))
        data = p.to_bytes()
        if ft.PvsPatch(data).to_bytes() != data:
            raise SystemExit(f"ribbon {r:02d}: the patch does not read back")
        out[r] = data
        most = max(len(set(s[1]) | set(z[1])) for s, z in zip(p4.sections, p.zones))
        log(rep, f"ribbon {r:02d}: {env.lower()}_{r:02d}.pvspatch {len(data):,} bytes, {len(p.instances)} instances, "
                 f"{sum(1 for z in p.zones if z[0])} of {len(p.zones)} sections see one; most models in a section {most}")
        if most > 1000:
            raise SystemExit(f"ribbon {r:02d}: a section lists {most} models (FM4 draws none past about 1,000)")
    files.update(fm3m.files)
    return out, files


def pack_dir(args, cfg):
    return Path(args.out) / args.env / "pack" / cfg["package"]


def build(args):
    import xds
    xds.use_native()       # the C of the track importers, when the library is there; the same bytes
    cfg = ENVS[args.env]
    env = cfg["env"]
    keys = args.pieces.split(",") if args.pieces else list(cfg["pieces"])
    out_root = Path(args.out) / args.env
    cache = out_root / "cache"
    pkg = pack_dir(args, cfg)
    if pkg.exists():
        shutil.rmtree(pkg)
    rep = [f"fm3cut build {args.env}: pieces {keys}"]
    patches, files = build_patches(cfg, keys, cache, rep)
    main = {f"media/Tracks/{env}/Ribbon_{r:02d}/{env.lower()}_{r:02d}.pvspatch": d for r, d in patches.items()}
    src_env, src_name = cfg["gate_stx"]
    gate = {f"{env}.stx.bin": Zip(ft.ci(FM4_TRACKS, src_env, "bin.zip")).read(src_name)}
    gate.update(files)
    dz = pkg / "Media" / "DLCZips"
    dz.mkdir(parents=True, exist_ok=True)
    (pkg / "Media" / f"{cfg['offer']}.puboffer").write_bytes(b" \r\n")
    mz = dz / f"{cfg['offer']}_pri_65.zip"
    write_zip(mz, sorted(main.items(), key=lambda e: e[0].lower()), method=TRACK_ZIP_METHOD)
    check_layout(mz)
    log(rep, f"package: {mz.name}: {len(main)} patches, {mz.stat().st_size:,} bytes")
    pz = dz / f"{env}Cut_pri_65.zip"
    write_zip(pz, sorted(gate.items()), method=TRACK_ZIP_METHOD)
    check_layout(pz)
    log(rep, f"package: {pz.name}: {env}.stx.bin (the patch gate, a copy of FM4's {src_env}\\{src_name}, "
             f"{len(gate[f'{env}.stx.bin']):,} bytes) and {len(files)} render object / texture files, "
             f"{pz.stat().st_size:,} bytes, mounted at Media\\Tracks\\{env}\\patch_bin\\")
    mount = f"game:\\Media\\Tracks\\{env}\\patch_bin\\"
    (dz / "zipmount.xml").write_bytes(('<?xml version="1.0" ?>\r\n<zipmount>\r\n'
                                       f'   <zip Name="{pz.name}" Mount="{mount}" AltRootPath="{mount}" ShouldCache="0" />\r\n'
                                       '</zipmount>\r\n').encode("ascii"))
    (out_root / "pack" / f"{cfg['package']}.header").write_bytes(ft.content_header(cfg["package"], cfg["display"], 1))
    (out_root / "report.txt").write_text("\n".join(rep) + "\n", encoding="utf-8")
    print(f"pack: {pkg}")
    return 0


def verify(args):
    cfg = ENVS[args.env]
    env = cfg["env"]
    pkg = pack_dir(args, cfg)
    problems = []
    z = FZip(pkg / "Media" / "DLCZips" / f"{cfg['offer']}_pri_65.zip")
    gz = FZip(pkg / "Media" / "DLCZips" / f"{env}Cut_pri_65.zip")
    infos = {i.filename.lower(): i for i in gz.infos()}
    gate = infos.get(f"{env}.stx.bin".lower())
    if gate is None or not gz.read(gate).startswith(b"CAFF"):
        problems.append(f"no {env}.stx.bin gate in the patch_bin zip")
    stem = fm4_pvs(env, 0).stem.decode()
    for i in z.infos():
        r = int(re.search(r"_(\d\d)\.pvspatch$", i.filename).group(1))
        p, p4 = ft.PvsPatch(z.read(i)), fm4_pvs(env, r)
        n_tex = struct.unpack_from(">I", p4.middle, 0)[0]
        ok_inst = p.add_inst == list(range(len(p4.instances), len(p4.instances) + len(p.instances)))
        ok_tex = p.add_tex == list(range(n_tex, n_tex + len(p.textures)))
        models = set(range(len(p4.models))) | set(p.add_models)
        bad_models = [struct.unpack_from(">H", q, 0)[0] for q in p.instances if struct.unpack_from(">H", q, 0)[0] not in models]
        n_all = n_tex + len(p.textures)
        bad_slots = [t for m in p.models for t in m[0] if t >= n_all]
        bad_slots += [struct.unpack_from(">H", q, 8)[0] for q in p.instances if struct.unpack_from(">H", q, 8)[0] >= n_all]
        listed = {i for zz in p.zones for i in zz[0]}
        print(f"  ribbon {r:02d}: {len(p.records)} records / {len(p.zones)} zones for {len(p4.sections)} sections, "
              f"{len(p.instances)} instances (numbers {'OK' if ok_inst else 'WRONG'}), {len(p.add_models)} models, "
              f"{len(p.textures)} new slots ({'OK' if ok_tex else 'WRONG'}), listed {len(listed)}")
        if len(p.records) != len(p4.sections) or len(p.zones) != len(p4.sections):
            problems.append(f"ribbon {r}: section count")
        if not ok_inst or not ok_tex or bad_models or bad_slots or not listed <= set(p.add_inst):
            problems.append(f"ribbon {r}: instance / model / slot references")
        for n in p.add_models:
            if f"{stem}.{n:05d}.rmb.bin".lower() not in infos:
                problems.append(f"{i.filename}: render object {n} not in the patch_bin zip")
        for rec in p.textures:
            tid, kind = struct.unpack_from(">I", rec, 0)[0], struct.unpack_from(">I", rec, 24)[0]
            need = [f"_0x{tid:08x}.bix", f"_0x{tid:08x}_b.bix"] if kind & 4 else [f"_0x{tid:08x}.bin"]
            for f in need:
                if f not in infos:
                    problems.append(f"{i.filename}: texture file {f} not in the patch_bin zip")
    for p in sorted(set(problems)):
        print("  PROBLEM " + p)
    print("OK" if not problems else f"{len(set(problems))} problem(s)")
    return 1 if problems else 0


def guard(root, allow):
    if Path(root).resolve() == (DATA / "user").resolve() and not allow:
        raise SystemExit("refusing data\\user (the player's save): use a test profile, or pass "
                         "--allow-player-profile when the player asked for it (back up first)")


def install(args):
    cfg = ENVS[args.env]
    guard(args.root, args.allow_player_profile)
    pkg = pack_dir(args, cfg)
    dst, hdr = ft.content_paths(args.root, pkg.name)
    from pack_install import replace_package
    replace_package(pkg, dst)  # the installed one stays until the new copy is complete
    hdr.parent.mkdir(parents=True, exist_ok=True)
    hdr.write_bytes((pkg.parent / f"{pkg.name}.header").read_bytes())
    print(f"installed {pkg.name} -> {dst}\n  header -> {hdr}")
    return 0


def uninstall(args):
    cfg = ENVS[args.env]
    guard(args.root, args.allow_player_profile)
    dst, hdr = ft.content_paths(args.root, cfg["package"])
    if dst.exists():
        shutil.rmtree(dst)
    if hdr.exists():
        hdr.unlink()
    print(f"removed {dst} and {hdr}")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("build", "verify", "install", "uninstall"):
        p = sub.add_parser(name)
        p.add_argument("env", choices=list(ENVS))
        if name in ("install", "uninstall"):
            p.add_argument("root")
            p.add_argument("--allow-player-profile", action="store_true")
        p.add_argument("--out", default=str(OUT_DEFAULT))
        if name == "build":
            p.add_argument("--pieces", help="comma-separated piece names (default: all of the registry's)")
    args = ap.parse_args()
    return {"build": build, "verify": verify, "install": install, "uninstall": uninstall}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
