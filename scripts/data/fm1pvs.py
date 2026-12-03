#!/usr/bin/env python3
"""Forza Motorsport 1 (original Xbox) visibility and residency files: `.pvs` ("3SVP"), `.pvs.stx`, `.XBP.SVB`,
`.XBP.CBX`, `.pvs.ppw`, and the call that turns them into "which FM1 meshes are visible from this stretch of the
track" for a converter.  Stdlib only; read-only on the player's own disc.

    python fm1pvs.py info    <QuickPreview1.pvs>            header, the 12 x 3 lists, cell count
    python fm1pvs.py stx     <QuickPreview1.pvs.stx>        resident low-resolution copies (D3D headers)
    python fm1pvs.py ppw     <QuickPreview1.pvs.ppw>        header + the bounding-sphere run
    python fm1pvs.py cbx     <QuickPreview1.XBP.CBX>        the boxes
    python fm1pvs.py svb     <QuickPreview1.XBP.SVB>        the small vertex-buffer pack's header
    python fm1pvs.py cell    <track> N [--source ISO|DIR]   one cell's mesh / texture / vertex-buffer sets
    python fm1pvs.py section <track> J [--len 50 --ahead 50 --ring 0] [--source ...]
                                                            FM1 meshes visible from a 50 m FM4 section
    python fm1pvs.py stats   <track> [--source ...]         visible meshes per cell, residency in MB per cell
    python fm1pvs.py check   <track> [--source ...]         the file against the track pack (consistency)
    python fm1pvs.py selftest [--source ...]                the call against the F10 spots (out\\logs)
    python fm1pvs.py objects <track> <out.json>             which FM1 meshes make up each object fm1env.py builds

`<track>` is a folder name under \\media\\Tracks of the disc (`Tokyo`).  `--source` is the disc image or a folder
holding `media\\...` (default: FM4_FM1, env.ps1's local settings).

The call a converter wants (section = a stretch of the AI line, in metres from waypoint 0):

    tv = load_track(source, "Tokyo")                    # TrackVis
    ids = tv.visible_meshes_section(j, section_len=50.0, ahead_m=50.0)          # set of FM1 mesh table indices
    objs = objects_visible(ids, obj_meshes)             # obj_meshes[k] = the FM1 mesh indices merged into object k

Formats (all little-endian; evidence):
  `.pvs`   `3SVP`, u32 version 20050127, u32 stamp, 16-byte export GUID (shared with the .xb2, .stx, .ppw, .SVB,
           .CBX), u32 G (12 for Tokyo), then G groups of three lists, then u16 cells, u16 16, u16 10.  A list is
           `u32 n` + n entries; lists 0 and 2 have 4-byte entries `u16 id, u16 mask`, list 1 has 8-byte entries
           `u16 id, u16 mask, u16 0, u16 0`.  Group g, bit b of a mask = cell 16 g + b (the last group may use
           fewer bits).  A cell is 10 AI waypoints (about 20 m).  List 0 ids are mesh table indices
           (`model_quickpreview`): the meshes DRAWN from that cell; list 1 ids are `tex_*` entries and list 2 ids
           `vbuff_*` entries of the .xb2: the full-resolution textures and the large vertex buffers that must be
           RESIDENT in that cell.  What no list names (small textures, small vertex buffers) is always resident.
           List 1's third word is a mip-usage mask in some tracks (Lagunaseca, FigJam: 60 = mips 2-5 only; 0 = all
           mips); Tokyo's are all 0.
  `.stx`   u32 4, GUID, u32 bytes of resident data, u32 textures, u32 32 (the small copies' longest side), u32 entries, then
           `u32 entries[]` (texture number or 0xFFFFFFFF per .xb2 entry), `textures x 5 u32` D3DBaseTexture headers
           (common, data offset | 0x80000000, lock, format, size), then the resident data: every texture's small
           copy (longest side at most 32 pixels, full mip chain), 2,010,624 bytes for Tokyo.
  `.SVB`   zlib chunks -> u32 1, GUID, u32 3008, u32 123, u32 1150, vertices (24-byte stride in the first buffers).
  `.CBX`   zlib chunks -> u32 1, GUID, u32 count, count x 6 floats (min xyz, max xyz).
  `.ppw`   u32 4, GUID, then 21-byte records `f32 radius, f32 x, y, z, u8 flags, u32 0`: bounding spheres of the
           meshes (centre = box centre, radius = half the box diagonal) for the first 1,012 records; the rest is not
           decoded.  The game's cache of its model pre-processing (its string "PPW generation complete").
"""
import argparse
import collections
import glob
import json
import math
import os
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import fm1track as f1                                   # noqa: E402

ROOT = HERE.parents[1]
# The FM1 disc for a run by hand: the FM4_FM1 environment variable (env.ps1's local settings), else none (--source needed)
FM1_ISO = Path(os.environ["FM4_FM1"]) if os.environ.get("FM4_FM1") else None

PVS_MAGIC = b"3SVP"
KINDS = ("mesh", "texture", "vbuff")          # the three lists of a group
ENTRY_BYTES = (4, 8, 4)


# -- the .pvs ---------------------------------------------------------------------------------------------
class Pvs:
    """A parsed `.pvs`.  `groups[g][k]` is {id: mask} of list k (KINDS) in group g; `cells`, `bits`,
    `wp_per_cell` come from the 6-byte tail."""

    def __init__(self, data):
        if data[:4] != PVS_MAGIC:
            raise ValueError("not a FM1 .pvs (3SVP)")
        self.version, self.stamp = struct.unpack_from("<2I", data, 4)
        self.guid = bytes(data[12:28])
        ng = struct.unpack_from("<I", data, 28)[0]
        pos = 32
        self.groups = []
        self.extra_nonzero = 0
        self.mip_use = {}                 # (group, texture entry) -> the list-1 entry's third word, when not 0
        for g in range(ng):
            lists = []
            for es in ENTRY_BYTES:
                n = struct.unpack_from("<I", data, pos)[0]
                pos += 4
                d = {}
                for i in range(n):
                    if es == 4:
                        k, m = struct.unpack_from("<2H", data, pos + 4 * i)
                    else:
                        k, m, x, y = struct.unpack_from("<4H", data, pos + 8 * i)
                        self.extra_nonzero += (x != 0) + (y != 0)
                        if x:
                            self.mip_use[(g, k)] = x
                    d[k] = m
                pos += n * es
                lists.append(d)
            self.groups.append(lists)
        if len(data) - pos != 6:
            raise ValueError(f".pvs: {len(data) - pos} bytes after the lists (expected the 6-byte tail)")
        self.cells, self.bits, self.wp_per_cell = struct.unpack_from("<3H", data, pos)
        if (self.cells + self.bits - 1) // self.bits != ng:
            raise ValueError(".pvs: group count does not match the cell count")
        self._sets = {}

    def cell_sets(self, kind):
        """[frozenset of ids] per cell for a list kind ('mesh' / 'texture' / 'vbuff')."""
        k = KINDS.index(kind)
        if kind not in self._sets:
            sets = [set() for _ in range(self.cells)]
            for g, lists in enumerate(self.groups):
                for ident, mask in lists[k].items():
                    for b in range(self.bits):
                        if mask >> b & 1 and g * self.bits + b < self.cells:
                            sets[g * self.bits + b].add(ident)
            self._sets[kind] = [frozenset(s) for s in sets]
        return self._sets[kind]

    def cell(self, kind, c):
        return self.cell_sets(kind)[c % self.cells]


# -- the companions ---------------------------------------------------------------------------------------
class Stx:
    """`.pvs.stx`: for every texture a D3D header of its small resident copy, and those copies' data."""

    FORMATS = {0x0C: "DXT1", 0x0E: "DXT3", 0x0F: "DXT5"}

    def __init__(self, data):
        self.version = struct.unpack_from("<I", data, 0)[0]
        self.guid = bytes(data[4:20])
        self.data_bytes, self.ntex, self.small, self.nent = struct.unpack_from("<4I", data, 20)
        self.entry_tex = struct.unpack_from(f"<{self.nent}I", data, 36)          # per .xb2 entry: texture number
        h0 = 36 + 4 * self.nent
        self.headers = [struct.unpack_from("<5I", data, h0 + 20 * k) for k in range(self.ntex)]
        self.data_off = h0 + 20 * self.ntex
        if self.data_off + self.data_bytes != len(data):
            raise ValueError(".stx: sizes do not add up")

    def lowres(self, entry):
        """{'format', 'w', 'h', 'mips', 'offset'} of .xb2 entry `entry`'s resident copy, or None."""
        t = self.entry_tex[entry] if entry < self.nent else 0xFFFFFFFF
        if t == 0xFFFFFFFF:
            return None
        common, off, lock, fmt, size = self.headers[t]
        return {"format": self.FORMATS.get(fmt >> 8 & 0xFF, "0x%02X" % (fmt >> 8 & 0xFF)), "w": 1 << (fmt >> 20 & 15),
                "h": 1 << (fmt >> 24 & 15), "mips": fmt >> 16 & 15, "offset": off & 0x7FFFFFFF}


def read_cbx(data):
    """[(min xyz, max xyz)] of a `.CBX` (zlib-chunked file)."""
    img = f1.inflate_chunks(data)
    n = struct.unpack_from("<I", img, 20)[0]
    if 24 + 24 * n != len(img):
        raise ValueError(".CBX: sizes do not add up")
    return [(struct.unpack_from("<3f", img, 24 + 24 * i), struct.unpack_from("<3f", img, 36 + 24 * i)) for i in range(n)]


def read_svb(data):
    """(three header counts, inflated size) of a `.SVB`."""
    img = f1.inflate_chunks(data)
    return struct.unpack_from("<3I", img, 20), len(img)


def read_ppw_spheres(data):
    """[(radius, (x, y, z), flags)] of the leading run of 21-byte sphere records of a `.ppw`; the run ends where a
    record is no longer a plausible sphere (radius < 0 or a coordinate beyond 1e5)."""
    out, p = [], 20
    while p + 21 <= len(data):
        r, x, y, z = struct.unpack_from("<4f", data, p)
        if not (0.0 <= r < 1e5 and all(abs(v) < 1e5 for v in (x, y, z))):
            break
        out.append((r, (x, y, z), data[p + 16]))
        p += 21
    return out


# -- a track ------------------------------------------------------------------------------------------------
class Source:
    """The disc image (read in place with scripts\\data\\xiso.py) or a folder holding media\\..."""

    def __init__(self, src=None):
        if not (src or FM1_ISO):
            raise SystemExit("no FM1 disc: pass --source <the disc image or its extracted folder> (or set FM4_FM1)")
        self.src = Path(src) if src else FM1_ISO

    def read(self, rel):
        rel = rel.replace("\\", "/")
        if self.src.is_dir():
            p = self.src
            for part in rel.split("/"):
                nxt = next((c for c in p.iterdir() if c.name.lower() == part.lower()), None) if p.is_dir() else None
                p = nxt if nxt is not None else p / part
            return p.read_bytes()
        import xiso
        with xiso.open_file(str(self.src), rel) as f:
            return f.read()


def frame_to_ai(x, z, frame="ai"):
    """(x, AI y) of a point given in 'ai' (x, AI y), 'mesh' (FM1 mesh frame, z = AI y) or 'render' (FM4 render
    frame of the converted objects, z = -AI y) coordinates.  (The F10 `.spot.json` files give AI-frame x, z.)"""
    if frame == "render":
        return x, -z
    return x, z


class TrackVis:
    """One track's visibility: the `.pvs` and the AI line that gives a position its cell.

    cell = nearest AI waypoint // wp_per_cell (the game: the waypoint index of the car, or of the point it will
    reach in PredictTime = 3 s, divided by the file's 10)."""

    def __init__(self, pvs, ai_pts, arc=None, stx=None):
        self.pvs = pvs
        self.ai = [(p[0], p[1]) for p in ai_pts]            # (x, AI y)
        self.arc = arc                                      # the .xb2 (fm1track.Archive) when given
        self.stx = stx
        self.acc = [0.0]
        n = len(self.ai)
        for i in range(n):
            a, b = self.ai[i], self.ai[(i + 1) % n]
            self.acc.append(self.acc[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
        self.lap = self.acc[-1]
        self._grid = None
        if -(-n // pvs.wp_per_cell) != pvs.cells:
            raise ValueError(f"AI line has {n} waypoints, .pvs expects {pvs.cells} cells of {pvs.wp_per_cell}")

    # positions -> cells
    def cell_of_waypoint(self, i):
        return (i // self.pvs.wp_per_cell) % self.pvs.cells

    def nearest_waypoint(self, x, y):
        if self._grid is None:
            g = collections.defaultdict(list)
            for i, (px, py) in enumerate(self.ai):
                g[(int(px // 60), int(py // 60))].append(i)
            self._grid = g
        cx, cy = int(x // 60), int(y // 60)
        best = (1e30, -1)
        for r in range(1, 40):
            for gx in range(cx - r, cx + r + 1):
                for gy in range(cy - r, cy + r + 1):
                    if max(abs(gx - cx), abs(gy - cy)) != r - 1 and r > 1:
                        continue
                    for i in self._grid.get((gx, gy), ()):
                        d = (self.ai[i][0] - x) ** 2 + (self.ai[i][1] - y) ** 2
                        if d < best[0]:
                            best = (d, i)
            if best[1] >= 0 and math.sqrt(best[0]) <= (r - 1) * 60:
                break
        return best[1]

    def cell_at(self, x, z, frame="ai"):
        px, py = frame_to_ai(x, z, frame)
        return self.cell_of_waypoint(self.nearest_waypoint(px, py))

    def section_cells(self, j, section_len=50.0, ahead_m=0.0):
        """The cells whose waypoints lie within [j x len, (j + 1) x len + ahead] metres along the AI line (the
        line is a closed loop, so sections wrap)."""
        lo = (j * section_len) % self.lap                  # sections wrap round the closed loop
        hi = lo + section_len + ahead_m
        out = set()
        for i in range(len(self.ai)):
            for lap in (0.0, self.lap):
                if lo <= self.acc[i] + lap <= hi:
                    out.add(self.cell_of_waypoint(i))
        if not out:                                         # a section shorter than one waypoint gap
            k = min(range(len(self.ai)), key=lambda i: abs(self.acc[i] - lo))
            out.add(self.cell_of_waypoint(k))
        return sorted(out)

    def with_ring(self, cells, ring=0):
        n = self.pvs.cells
        return sorted({(c + s) % n for c in cells for s in range(-ring, ring + 1)})

    # what is visible / resident
    def union(self, kind, cells):
        sets = self.pvs.cell_sets(kind)
        out = set()
        for c in cells:
            out |= sets[c % self.pvs.cells]
        return out

    def visible_meshes(self, cells, ring=0):
        return self.union("mesh", self.with_ring(cells, ring))

    def visible_meshes_at(self, x, z, frame="ai", ring=0):
        return self.visible_meshes([self.cell_at(x, z, frame)], ring)

    def visible_meshes_section(self, j, section_len=50.0, ahead_m=50.0, ring=0):
        """Set of FM1 mesh table indices drawn from any cell of FM4 section `j` (and of the `ahead_m` metres after
        it, FM4's look-ahead), widened by `ring` cells each side."""
        return self.visible_meshes(self.section_cells(j, section_len, ahead_m), ring)

    def resident_section(self, j, section_len=50.0, ahead_m=50.0, ring=1):
        return self.resident(self.section_cells(j, section_len, ahead_m), ring)

    def resident(self, cells, ring=1):
        """FM1's own streamed set for a car in `cells`: {'texture': ids, 'vbuff': ids, 'bytes': n or None}; ring = 1
        is the game's window (LeadTrailCount 1: the zone and one each side)."""
        cs = self.with_ring(cells, ring)
        t, v = self.union("texture", cs), self.union("vbuff", cs)
        size = None
        if self.arc is not None:
            size = sum(self.arc.entries[i]["us"] for i in t | v)
        return {"texture": t, "vbuff": v, "bytes": size}


def load_track(source=None, track="Tokyo", ai_name=None, with_pack=False):
    """TrackVis of `\\media\\Tracks\\<track>` from the disc: the `.pvs`, the AI line (`tokyogeometry.bin` from
    Mega.ca2) and, with_pack, the `.xb2` (mesh table, entry sizes) and `.stx`."""
    src = source if isinstance(source, Source) else Source(source)
    base = f"media/Tracks/{track}/"
    pvs = Pvs(src.read(base + "QuickPreview1.pvs"))
    mega = f1.Archive("Mega.ca2", src.read("media/cabs/Mega.ca2"))
    ai = f1.ai_line(mega.data(f"ai\\drivatarv2\\{(ai_name or track).lower()}geometry.bin"))
    arc = stx = None
    if with_pack:
        arc = f1.Archive("QuickPreview1.xb2", src.read(base + "QuickPreview1.xb2"))
        stx = Stx(src.read(base + "QuickPreview1.pvs.stx"))
    return TrackVis(pvs, ai, arc, stx)


# -- meshes <-> a converter's objects ----------------------------------------------------------------------
def objects_visible(mesh_ids, obj_meshes):
    """Sorted indices of the objects (obj_meshes[k] = iterable of the FM1 mesh indices merged into object k) that
    have at least one visible mesh."""
    vis = set(mesh_ids)
    return [k for k, ms in enumerate(obj_meshes) if not vis.isdisjoint(ms)]


def section_object_lists(tv, obj_meshes, n_sections, section_len=50.0, ahead_m=50.0, ring=0):
    """[[object index]] per section: the objects FM1's own visibility lists for each 50 m section."""
    inv = collections.defaultdict(list)
    for k, ms in enumerate(obj_meshes):
        for m in ms:
            inv[m].append(k)
    out = []
    for j in range(n_sections):
        s = set()
        for m in tv.visible_meshes_section(j, section_len, ahead_m, ring):
            s.update(inv.get(m, ()))
        out.append(sorted(s))
    return out


def fm1env_objects(fe, arc, meshes, ai_xy):
    """Which FM1 meshes make up each object scripts\\tracks\\fm1env.py builds: [{'model', 'min', 'max', 'meshes',
    'key'}] in build order (model = fe.DONOR_MODELS + k, min / max in FM4's render frame), for `fe` the imported
    fm1env module.  It runs fe's own scene_groups, build_atlases, build_diffuse_atlases and merge_pieces (about
    three minutes; fm1env.py itself is not touched): every Piece is tagged with the mesh being converted while
    those functions run, then the module's functions are put back.  Checked against the pack built from fm1env at
    the time: 1,714 of 1,714 objects' boxes equal the .pvs models' boxes.  numpy is fm1env's own."""
    cur = [None]
    saved = {n: getattr(fe, n) for n in ("skip_reason", "card_pieces", "ground_pieces", "Piece") if hasattr(fe, n)}

    def skip_reason(a, m):
        cur[0] = m.index
        return saved["skip_reason"](a, m)

    def card_pieces(m, *a, **k):
        cur[0] = m.index
        return saved["card_pieces"](m, *a, **k)

    def ground_pieces(*a, **k):
        cur[0] = None
        return saved["ground_pieces"](*a, **k)

    class Piece(saved["Piece"]):
        def __init__(self, *a, **k):
            super().__init__(*a, **k)
            self.mesh = cur[0]
    try:
        fe.skip_reason, fe.card_pieces, fe.Piece = skip_reason, card_pieces, Piece
        if "ground_pieces" in saved:
            fe.ground_pieces = ground_pieces
        rep = []
        groups, _ = fe.scene_groups(arc, meshes, ai_xy, rep)
        groups, _ = fe.build_atlases(arc, groups, rep)
        if hasattr(fe, "build_diffuse_atlases"):
            groups, _ = fe.build_diffuse_atlases(arc, groups, rep)
        out, model = [], fe.DONOR_MODELS
        for key, pieces in groups.items():
            ordered = [p for p in pieces if p.strip is not None] + [p for p in pieces if p.strip is None]
            k = 0
            for part in fe.merge_pieces(pieces):
                pos, names = part[0], part[-1]
                ps = ordered[k:k + len(names)]
                k += len(names)
                out.append({"model": model, "min": [float(v) for v in pos.min(0)], "max": [float(v) for v in pos.max(0)],
                            "meshes": sorted({p.mesh for p in ps if p.mesh is not None}), "key": [str(key[0]), str(key[1]), str(key[2])]})
                model += 1
        return out
    finally:
        for n, v in saved.items():
            setattr(fe, n, v)


def mesh_texture_entries(mesh):
    """The `tex_*` entries a mesh record names (diffuse, lightmap, other slots), as fm1track reads the record."""
    offs = {24: (22,), 28: (22, 24, 26), 32: (22, 28), 44: (40, 42)}.get(mesh.length, ())
    ents = mesh.arc.entries
    out = set()
    for o in offs:
        s = struct.unpack_from("<H", mesh.rec, o)[0]
        if s < len(ents) and ents[s]["name"].startswith("tex_"):
            out.add(s)
    return out


# -- commands -----------------------------------------------------------------------------------------------
def _is_geometry(name):
    """List 2 holds `vbuff_*` entries and the per-tree vertex-colour arrays (`aspen_tree_03color`...)."""
    return name.startswith("vbuff") or name.endswith("color")


def _stats(a):
    a = sorted(a)
    return f"min {a[0]} median {a[len(a) // 2]} mean {sum(a) / len(a):.0f} max {a[-1]}"


def cmd_info(a):
    pvs = Pvs(Path(a.file).read_bytes())
    print(f"{a.file}: version {pvs.version}, stamp {pvs.stamp}, GUID {pvs.guid.hex()}")
    print(f"  {len(pvs.groups)} groups x {len(KINDS)} lists; {pvs.cells} cells of {pvs.wp_per_cell} AI waypoints, "
          f"{pvs.bits} bits a mask word; list-1 extra words non-zero: {pvs.extra_nonzero}")
    for k, kind in enumerate(KINDS):
        n = sum(len(g[k]) for g in pvs.groups)
        print(f"  list {k} ({kind}): {n} entries, {len({i for g in pvs.groups for i in g[k]})} distinct ids; "
              f"per cell {_stats([len(s) for s in pvs.cell_sets(kind)])}")


def cmd_stx(a):
    stx = Stx(Path(a.file).read_bytes())
    fm = collections.Counter(Stx.FORMATS.get(h[3] >> 8 & 0xFF, "other") for h in stx.headers)
    print(f"{a.file}: version {stx.version}, {stx.ntex} textures, {stx.nent} entries, resident data {stx.data_bytes:,} bytes")
    print("  formats", dict(fm), " sizes", sorted(collections.Counter((1 << (h[3] >> 20 & 15), 1 << (h[3] >> 24 & 15)) for h in stx.headers).items(), key=lambda kv: -kv[1])[:8])


def cmd_ppw(a):
    d = Path(a.file).read_bytes()
    sp = read_ppw_spheres(d)
    print(f"{a.file}: {len(d):,} bytes; {len(sp)} leading sphere records; first {sp[:2]}")


def cmd_cbx(a):
    b = read_cbx(Path(a.file).read_bytes())
    print(f"{a.file}: {len(b)} boxes; first {b[0]}")


def cmd_svb(a):
    h, n = read_svb(Path(a.file).read_bytes())
    print(f"{a.file}: header counts {h}, {n:,} bytes inflated")


def _tv(a, pack=False):
    return load_track(a.source, a.track, with_pack=pack)


def cmd_cell(a):
    tv = _tv(a, True)
    c = int(a.n)
    for kind in KINDS:
        s = sorted(tv.pvs.cell(kind, c))
        print(f"cell {c} {kind}: {len(s)} ids", s[:40], "..." if len(s) > 40 else "")
    r = tv.resident([c], 1)
    print(f"resident (ring 1): {len(r['texture'])} textures, {len(r['vbuff'])} vertex buffers, {r['bytes'] / 2 ** 20:.1f} MB")


def cmd_section(a):
    tv = _tv(a)
    s = tv.visible_meshes_section(int(a.j), a.len, a.ahead, a.ring)
    print(f"section {a.j} ({a.len:g} m + {a.ahead:g} m ahead, ring {a.ring}): cells {tv.section_cells(int(a.j), a.len, a.ahead)}; "
          f"{len(s)} meshes")


def cmd_stats(a):
    tv = _tv(a, True)
    mb = 2 ** 20
    print(f"{a.track}: {tv.pvs.cells} cells, AI line {tv.lap:,.0f} m, {len(tv.pvs.cell_sets('mesh'))} cells")
    print("visible meshes per cell:", _stats([len(s) for s in tv.pvs.cell_sets("mesh")]))
    ents = tv.arc.entries
    alltex = {i for i, e in enumerate(ents) if e["name"].startswith("tex_")}
    allvb = {i for i, e in enumerate(ents) if _is_geometry(e["name"])}
    lt, lv = tv.union("texture", range(tv.pvs.cells)), tv.union("vbuff", range(tv.pvs.cells))
    size = lambda s: sum(ents[i]["us"] for i in s) / mb
    print(f"textures: {len(alltex)} ({size(alltex):.1f} MB), streamed by lists {len(lt)} ({size(lt):.1f} MB), always resident "
          f"{len(alltex - lt)} ({size(alltex - lt):.1f} MB) + low-resolution copies {tv.stx.data_bytes / mb:.1f} MB")
    print(f"vertex buffers: {len(allvb)} ({size(allvb):.1f} MB), streamed {len(lv)} ({size(lv):.1f} MB), always resident "
          f"{len(allvb - lv)} ({size(allvb - lv):.1f} MB)")
    rows = []
    for c in range(tv.pvs.cells):
        r = tv.resident([c], 1)
        rows.append((len(r["texture"]), len(r["vbuff"]), r["bytes"] / mb))
    print("streamed set per cell (ring 1: the cell and one each side): textures", _stats([r[0] for r in rows]),
          "| vertex buffers", _stats([r[1] for r in rows]), "| MB min %.1f median %.1f mean %.1f max %.1f" % (
              min(r[2] for r in rows), sorted(r[2] for r in rows)[len(rows) // 2], sum(r[2] for r in rows) / len(rows),
              max(r[2] for r in rows)))


def cmd_check(a):
    tv = _tv(a, True)
    pvs, ents = tv.pvs, tv.arc.entries
    meshes = f1.read_model(tv.arc)
    bad = 0

    def fail(msg):
        nonlocal bad
        bad += 1
        print("FAIL", msg)
    if not (pvs.guid == tv.arc.data("exportguid") == tv.stx.guid):
        fail("export GUID of the .pvs, .stx and .xb2 differ")
    ids = [set(i for g in pvs.groups for i in g[k]) for k in range(3)]
    if max(ids[0]) >= len(meshes):
        fail("list 0 names a mesh beyond the table")
    if not all(ents[i]["name"].startswith("tex_") for i in ids[1]):
        fail("list 1 names a non-texture")
    if not all(_is_geometry(ents[i]["name"]) for i in ids[2]):
        fail("list 2 names something that is not a vertex buffer or a per-tree colour array")
    if tv.stx.nent != len(ents) - 1 or tv.stx.ntex != sum(e["name"].startswith("tex_") for e in ents):
        fail(".stx counts differ from the .xb2")
    # every drawn mesh's large vertex buffer is resident in the cell
    miss = tot = 0
    listed_v = ids[2]
    for c in range(pvs.cells):
        res = pvs.cell("vbuff", c)
        for vb in {meshes[m].vb for m in pvs.cell("mesh", c)}:
            if vb in listed_v:
                tot += 1
                miss += vb not in res
    if miss:
        fail(f"{miss} of {tot} (cell, vertex buffer) pairs drawn but not resident")
    print(f"{a.track}: {pvs.cells} cells; drawn-vertex-buffer coverage {tot - miss}/{tot}; "
          f"{'OK' if not bad else str(bad) + ' failures'}")
    return 1 if bad else 0


def cmd_objects(a):
    """objects.json: the FM1 meshes inside each object fm1env builds (see fm1env_objects)."""
    sys.path.insert(0, str(HERE.parent / "tracks"))
    import fm1env
    src = Source(a.source)
    arc = f1.Archive("QuickPreview1.xb2", src.read(f"media/Tracks/{a.track}/QuickPreview1.xb2"))
    meshes = f1.read_model(arc)
    mega = f1.Archive("Mega.ca2", src.read("media/cabs/Mega.ca2"))
    geo = f1.read_mlp(mega.data(f"ai\\drivatarv2\\{a.track.lower()}geometry.bin"))
    import numpy as np
    ai_xy = np.c_[geo["fWaypointX"], geo["fWaypointY"]]
    objs = fm1env_objects(fm1env, arc, meshes, ai_xy)
    Path(a.out).write_text(json.dumps(objs))
    print(f"{len(objs)} objects, {sum(len(o['meshes']) for o in objs)} mesh uses -> {a.out}")


def cmd_selftest(a):
    """The call against the F10 spots the player took on Tokyo (out\\logs\\frame-*.spot.json, read only; the spot's
    x, z are AI-frame x and AI y).  Per spot: it lies on the AI line (within 12 m); the road meshes with a vertex
    within 10 m of the car include one drawn from the car's cells (the game's window: the cell and one each side); the cell
    draws between 60 and 1,100 meshes.  And the objects the player saw pop in: the start-straight sign
    (`startsign`, frames 25651 / 34838 / 35277) and the back-straight building (`s2_r15_building`, frames 42768 /
    43342) are visible from those spots."""
    tv = _tv(a, True)
    meshes = f1.read_model(tv.arc)
    road = []
    for m in meshes:
        if m.name.startswith("road_"):
            try:
                road.append((m.index, m.positions()))
            except ValueError:
                pass
    named = {"startsign": {m.index for m in meshes if m.name == "startsign"},
             "s2_r15_building": {m.index for m in meshes if m.name == "s2_r15_building"}}
    expect = {25651: "startsign", 34838: "startsign", 35277: "startsign", 42768: "s2_r15_building", 43342: "s2_r15_building"}
    spots = []
    for f in sorted(glob.glob(str(ROOT / "out" / "logs" / "frame-*.spot.json")) +
                    glob.glob(str(ROOT / "out" / "logs" / "seq-*" / "frame-*.spot.json"))):
        js = json.loads(Path(f).read_text())
        if js.get("track_id") == 656:
            spots.append(js)
    if not spots:
        print("no Tokyo F10 spots found under out\\logs")
        return 1
    fails = 0
    for js in spots:
        x, z = js["car"]["centre"][0], js["car"]["centre"][2]
        gy = js["car"]["ground"][1]
        wp = tv.nearest_waypoint(x, z)
        off = math.hypot(tv.ai[wp][0] - x, tv.ai[wp][1] - z)
        cell = tv.cell_of_waypoint(wp)
        own = tv.visible_meshes([cell])
        win = tv.visible_meshes([cell], 1)
        under = [i for i, ps in road if min(math.sqrt((p[0] - x) ** 2 + (p[1] - gy) ** 2 + (p[2] - z) ** 2) for p in ps) < 10.0]
        seen = sum(1 for i in under if i in win)
        ok = off < 12 and 60 <= len(own) <= 1100 and (seen >= 1 or not under)
        why = ""
        want = expect.get(js["frame"])
        if want:
            hit = bool(named[want] & win)
            ok = ok and hit
            why = f", {want} {'visible' if hit else 'NOT visible'}"
        fails += not ok
        print(f"frame {js['frame']}: waypoint {wp} ({off:.1f} m off the line), cell {cell}, {len(own)} meshes drawn, "
              f"road meshes within 10 m {seen}/{len(under)} in the window{why}  {'ok' if ok else 'FAIL'}")
    print(f"{len(spots)} spots, {fails} failures")
    return 1 if fails else 0

def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sp = ap.add_subparsers(dest="cmd", required=True)
    for name, fn in (("info", cmd_info), ("stx", cmd_stx), ("ppw", cmd_ppw), ("cbx", cmd_cbx), ("svb", cmd_svb)):
        p = sp.add_parser(name)
        p.add_argument("file")
        p.set_defaults(func=fn)
    for name, fn, args in (("cell", cmd_cell, ["track", "n"]), ("section", cmd_section, ["track", "j"]),
                           ("stats", cmd_stats, ["track"]), ("check", cmd_check, ["track"]), ("selftest", cmd_selftest, []),
                           ("objects", cmd_objects, ["track", "out"])):
        p = sp.add_parser(name)
        for x in args:
            p.add_argument(x)
        p.add_argument("--source")
        if name == "section":
            p.add_argument("--len", type=float, default=50.0)
            p.add_argument("--ahead", type=float, default=50.0)
            p.add_argument("--ring", type=int, default=0)
        if name == "selftest":
            p.set_defaults(track="Tokyo")
        p.set_defaults(func=fn)
    a = ap.parse_args()
    return a.func(a) or 0


if __name__ == "__main__":
    sys.exit(main())
