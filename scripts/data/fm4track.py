#!/usr/bin/env python3
"""Forza Motorsport 3 / 4 track environments: AI ribbons, render-object extents, format markers.

    python fm4track.py mlp <file> [...]                 fields of an AI file (MLP format); for a .geo
                                                        also the extent and the length of the line
    python fm4track.py versions <media> <Env> [--bin Z] format markers of every file of environment
                                                        <Env> under a game media root (Tracks\\<Env>\\,
                                                        AI\\Tracks\\, Audio\\Tracks\\<Env>\\)
    python fm4track.py rmb <bin.zip> <out.json>         header of every render object (*.rmb.bin):
                                                        name, version, world bounding box
    python fm4track.py extent <rmb.json> [geo ...]      extent per name prefix; road objects that no
                                                        given AI line passes (unused roads)
    python fm4track.py cover <rmb.json> <geo> [--margin M]
                                                        how much of an AI line runs over road-type
                                                        render objects (ROAD/RDLINE/SHLDR) of an
                                                        environment: coverage and the gaps
    python fm4track.py near <geoA> <geoB> [--dist D]    stretches of line A within D m of line B
    python fm4track.py tracks <gamedb.slt> [--patch P ...] [--strings S ...] [--lang EN] [--env Env]
                                                        Tracks rows (ribbon, base ribbon, kind, length,
                                                        start/finish fractions) with names; P = DB
                                                        patches applied as the game does; S = string
                                                        zips or folders in priority order (later wins)

Formats, from our own reading of FM4's and FM3's files:
  * AI files (.geo .seg .irt .pit, Level<n>\\*.bin, SegmentProfiles\\*\\Default.bin) are "MLP"
    files: a text header `MLPDataStart:` / lines `name:type:count:width:file offset` / `MLPDataEnd:`
    followed by big-endian arrays at the given absolute offsets.  A .geo holds the ribbon's
    waypoints (fWaypointX/Y/Z, Z up), the lateral unit vector (fNormal*, its length = half the track
    width) and wall / curb / optimal-line offsets in that unit ("chi").
  * Render objects (bin\\<env>out.<n>.rmb.bin): big-endian u32 version (6 in FM3 and FM4), the
    world-space bounding box min (x,y,z,w) at 0x04 and max at 0x14, a 4x4 matrix at 0x24, then the
    object; its name is the first length-prefixed string.  Render space is Y up with
    z = -(AI y): render (x, y, z) = AI (x, -z, y).
  * Camera and audio XML use Y up with z = +(AI y).
Stdlib only; nothing here is copied from other tools.
"""
import argparse
import bisect
import collections
import json
import math
import re
import sqlite3
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from fzip import FZip                      # noqa: E402
from strtable import StrTable, key_hash   # noqa: E402

MLP_TYPES = {"int32": ">i", "int": ">i", "uint32": ">I", "int16": ">h", "uint16": ">H", "int8": ">b",
             "uint8": ">B", "float": ">f"}
ROAD_PREFIXES = ("ROAD", "RDLINE", "SHLDR")


# -- AI (MLP) files ------------------------------------------------------------------------------
def mlp_header(data):
    end = data.find(b"MLPDataEnd:\n")
    if not data.startswith(b"MLPDataStart:") or end < 0:
        raise ValueError("not an MLP file")
    fields = []
    for line in data[:end].decode("latin-1").split("\n")[1:]:
        if line.strip():
            name, typ, n, m, off = line.split(":")
            fields.append((name, typ, int(n), int(m), int(off)))
    return fields, end + len(b"MLPDataEnd:\n")


def read_mlp(data):
    fields, _ = mlp_header(data)
    out = {}
    for name, typ, n, m, off in fields:
        if typ == "char":
            out[name] = data[off:off + n * m].split(b"\0")[0].decode("latin-1")
            continue
        fmt = MLP_TYPES[typ]
        size = struct.calcsize(fmt)
        out[name] = list(struct.unpack_from(f">{n * m}{fmt[1]}", data, off)) if n * m else []
    return out


def geo_points(path):
    m = read_mlp(Path(path).read_bytes())
    return list(zip(m["fWaypointX"], m["fWaypointY"], m["fWaypointZ"]))


def polyline_length(pts):
    return sum(math.dist(pts[i - 1], pts[i]) for i in range(1, len(pts)))


def cmd_mlp(args):
    for p in args.files:
        data = Path(p).read_bytes()
        fields, _ = mlp_header(data)
        print(f"== {p} ({len(data):,} bytes)")
        for name, typ, n, m, off in fields:
            print(f"   {name:24s} {typ:7s} {n:6d} x {m:<3d} @ {off}")
        if p.lower().endswith(".geo"):
            pts = geo_points(p)
            xs, ys, zs = zip(*pts)
            print(f"   {len(pts)} waypoints, line {polyline_length(pts):,.1f} m, first-last gap "
                  f"{math.dist(pts[0], pts[-1]):.1f} m")
            print(f"   extent X {min(xs):.1f}..{max(xs):.1f}  Y {min(ys):.1f}..{max(ys):.1f}  "
                  f"height {min(zs):.1f}..{max(zs):.1f}")
    return 0


# -- render objects ------------------------------------------------------------------------------
NAME_RE = re.compile(rb"\x00\x00\x00([\x04-\x7f])([A-Za-z][A-Za-z0-9_\-\.]{3,126})")


def rmb_header(data):
    ver = struct.unpack_from(">I", data, 0)[0]
    mn = struct.unpack_from(">3f", data, 4)
    mx = struct.unpack_from(">3f", data, 20)
    name = "?"
    for m in NAME_RE.finditer(data, 0x64, min(len(data), 0x800)):
        if m.group(1)[0] == len(m.group(2)):
            name = m.group(2).decode()
            break
    return ver, mn, mx, name


def _rmb_tris(prim, idx):
    out = []
    if prim == 4:                                   # triangle list
        out = [(idx[i], idx[i + 1], idx[i + 2]) for i in range(0, len(idx) - 2, 3)]
    else:                                           # strip, 0xFFFF restarts
        run = []
        for v in list(idx) + [0xFFFF]:
            if v == 0xFFFF:
                out += [(run[i], run[i + 1], run[i + 2]) for i in range(len(run) - 2)]
                run = []
            else:
                run.append(v)
    return [(a, b, c) for a, b, c in out if a != b and b != c and a != c]


def rmb_mesh(data):
    """Vertex positions and triangles of a version-6 render object (FM4; read for collision-free
    geometry checks, so positions only).  After the header and the name string: u32, u32 vertex
    count, u32 stride, the vertices (float3 position first, render frame); then per sub-mesh its
    material name string, u32 0, u32 primitive (4 triangle list, 6 strip with 0xFFFF restarts), ...
    and 0x40 bytes after the primitive an index header u32 3, u32 count, u32 2 (bytes per index)
    followed by the u16 indices.  Every vertex is checked against the header's bounds.  Returns
    ([(x, y, z)], [(i, j, k)]); raises ValueError when the layout does not match."""
    mn = struct.unpack_from(">3f", data, 4)
    mx = struct.unpack_from(">3f", data, 20)
    for m in NAME_RE.finditer(data, 0x64, min(len(data), 0x800)):
        if m.group(1)[0] == len(m.group(2)):
            break
    else:
        raise ValueError("no name")
    pos = m.end()
    _k, cnt, stride = struct.unpack_from(">3I", data, pos)
    if not (0 < cnt < 200000 and 12 <= stride <= 128 and pos + 12 + cnt * stride <= len(data)):
        raise ValueError("no vertex block")
    verts = [struct.unpack_from(">3f", data, pos + 12 + i * stride) for i in range(cnt)]
    if not all(mn[j] - 1 <= v[j] <= mx[j] + 1 for v in verts for j in range(3)):
        raise ValueError("vertices outside the bounds")
    q = pos + 12 + cnt * stride
    tris, blocks = [], 0
    while q < len(data) - 12:
        a, n, w = struct.unpack_from(">3I", data, q)
        if a == 3 and w == 2 and 3 <= n < 1000000 and q >= 0x40 and q + 12 + 2 * n <= len(data):
            idx = struct.unpack_from(f">{n}H", data, q + 12)
            if all(v < cnt or v == 0xFFFF for v in idx):
                prim = struct.unpack_from(">I", data, q - 0x40)[0]
                if prim not in (4, 6):
                    prim = 6 if 0xFFFF in idx else 4
                tris += _rmb_tris(prim, idx)
                blocks += 1
                q += 12 + 2 * n
                continue
        q += 1
    if not blocks:
        raise ValueError("no index block")
    return verts, tris


def read_col(data):
    """Collision triangles of a .col (FM3 and FM4): header (u32 grid columns / rows, world bounds,
    cell size, magic ABCD1234 at 0x30, u32 cell count at 0x4C), then 24-byte cell records from 0x54
    (u32 offset, ..., u32 size); a cell starts with u32 vertex count, u32 triangle count, u32 vertex
    offset, u32 triangle offset (from the cell start); vertices are 32 bytes (float3 x, height,
    z = +AI y), triangles 32 bytes (u16 surface kind, u16, 3 x u32 byte offsets into the cell's
    vertices, float3 normal).  Returns [(kind, (p0, p1, p2), normal)] with p = (AI x, AI y, height)."""
    n = struct.unpack_from(">I", data, 0x4C)[0]
    out = []
    for k in range(n):
        off = struct.unpack_from(">I", data, 0x54 + 24 * k)[0]
        _nv, nt, voff, toff = struct.unpack_from(">4I", data, off)
        vb, tb = off + voff, off + toff
        for t in range(nt):
            kind, _u, a, b, c = struct.unpack_from(">HHIII", data, tb + 32 * t)
            nrm = struct.unpack_from(">3f", data, tb + 32 * t + 16)
            pts = []
            for o in (a, b, c):
                x, h, z = struct.unpack_from(">3f", data, vb + o)
                pts.append((x, z, h))
            out.append((kind, tuple(pts), nrm))
    return out


def cmd_rmb(args):
    z = FZip(args.zip)
    objs = []
    for info in z.infos(["*.rmb.bin"]):
        data = z.read(info, check=False)
        ver, mn, mx, name = rmb_header(data)
        objs.append({"file": info.filename, "version": ver, "name": name, "min": mn, "max": mx,
                     "size": info.file_size})
    Path(args.out).write_text(json.dumps({"zip": str(args.zip), "objects": objs}, indent=0))
    vers = collections.Counter(o["version"] for o in objs)
    print(f"{len(objs)} render objects, versions {dict(vers)} -> {args.out}")
    return 0


def load_objs(path):
    return json.loads(Path(path).read_text())["objects"]


def prefix(name):
    return name.split("_")[0].upper()


def bbox_text(objs):
    if not objs:
        return "-"
    return (f"X {min(o['min'][0] for o in objs):.0f}..{max(o['max'][0] for o in objs):.0f}  "
            f"Z {min(o['min'][2] for o in objs):.0f}..{max(o['max'][2] for o in objs):.0f}  "
            f"Y(up) {min(o['min'][1] for o in objs):.0f}..{max(o['max'][1] for o in objs):.0f}")


class PointGrid:
    """2-D points (AI x, AI y) with a cell index for nearest-distance queries."""
    def __init__(self, pts, cell=50.0):
        self.cell = cell
        self.grid = collections.defaultdict(list)
        for p in pts:
            self.grid[(int(p[0] // cell), int(p[1] // cell))].append(p)

    def nearest(self, x, y, reach=2):
        cx, cy = int(x // self.cell), int(y // self.cell)
        best = math.inf
        for dx in range(-reach, reach + 1):
            for dy in range(-reach, reach + 1):
                for p in self.grid.get((cx + dx, cy + dy), ()):
                    best = min(best, math.hypot(x - p[0], y - p[1]))
        return best


def cmd_extent(args):
    objs = load_objs(args.rmb)
    groups = collections.defaultdict(list)
    for o in objs:
        groups[prefix(o["name"])].append(o)
    print(f"{len(objs)} render objects (render space: Y up, z = -AI y)")
    for k in sorted(groups):
        print(f"   {k:10s} {len(groups[k]):5d}  {bbox_text(groups[k])}")
    road = [o for o in objs if prefix(o["name"]) in ROAD_PREFIXES]
    print(f"   road-type (ROAD/RDLINE/SHLDR): {len(road)}  {bbox_text(road)}")
    if args.geo:
        pts = []
        for g in args.geo:
            pts += [(x, y) for x, y, _ in geo_points(g)]
        grid = PointGrid(pts)
        far = []
        for o in road:
            mn, mx = o["min"], o["max"]
            corners = [((mn[0] + mx[0]) / 2, -(mn[2] + mx[2]) / 2), (mn[0], -mn[2]), (mx[0], -mx[2]),
                       (mn[0], -mx[2]), (mx[0], -mn[2])]
            d = min(grid.nearest(x, y) for x, y in corners)
            if d > args.dist:
                far.append((o, d))
        diag = sum(math.hypot(o["max"][0] - o["min"][0], o["max"][2] - o["min"][2]) for o, _ in far)
        print(f"   road-type objects farther than {args.dist:g} m from every given AI line: {len(far)} "
              f"(sum of their footprint diagonals {diag:,.0f} m)  {bbox_text([o for o, _ in far])}")
        for o, d in sorted(far, key=lambda t: t[0]["name"]):
            dd = "> 100" if d == math.inf else f"{d:5.0f}"
            print(f"      {o['name']:44s} {dd} m   x {o['min'][0]:.0f}..{o['max'][0]:.0f}  "
                  f"z {o['min'][2]:.0f}..{o['max'][2]:.0f}")
    return 0


class BoxIndex:
    """Render-space boxes indexed on a 2-D grid over (x, z)."""
    def __init__(self, objs, margin, cell=100.0):
        self.cell = cell
        self.boxes = []
        self.grid = collections.defaultdict(list)
        for o in objs:
            mn = (o["min"][0] - margin, o["min"][1] - margin, o["min"][2] - margin)
            mx = (o["max"][0] + margin, o["max"][1] + margin, o["max"][2] + margin)
            i = len(self.boxes)
            self.boxes.append((mn, mx, o))
            for gx in range(int(mn[0] // cell), int(mx[0] // cell) + 1):
                for gz in range(int(mn[2] // cell), int(mx[2] // cell) + 1):
                    self.grid[(gx, gz)].append(i)

    def hit(self, x, y, z):
        for i in self.grid.get((int(x // self.cell), int(z // self.cell)), ()):
            mn, mx, _ = self.boxes[i]
            if mn[0] <= x <= mx[0] and mn[1] <= y <= mx[1] and mn[2] <= z <= mx[2]:
                return True
        return False


def runs(flags, pts):
    """[(covered?, start fraction, end fraction, metres)] along a closed or open line."""
    # segment i joins waypoints i and i+1; it counts as covered when both ends are
    seg = [(math.dist(pts[i], pts[i + 1]), flags[i] and flags[i + 1]) for i in range(len(pts) - 1)]
    total = sum(s for s, _ in seg) or 1.0
    out = []
    acc = 0.0
    for length, flag in seg:
        if out and out[-1][0] == flag:
            c, a, _, run = out[-1]
            out[-1] = (c, a, (acc + length) / total, run + length)
        else:
            out.append((flag, acc / total, (acc + length) / total, length))
        acc += length
    return out, total


def cmd_cover(args):
    objs = [o for o in load_objs(args.rmb) if prefix(o["name"]) in ROAD_PREFIXES]
    idx = BoxIndex(objs, args.margin)
    pts = geo_points(args.geo)
    flags = [idx.hit(x, z, -y) for x, y, z in pts]
    rr, total = runs(flags, pts)
    on = sum(r[3] for r in rr if r[0])
    print(f"{args.geo}: {len(pts)} waypoints, {total:,.0f} m; over road-type render objects "
          f"(bounding boxes + {args.margin:g} m) of {args.rmb}: {on:,.0f} m = {100 * on / total:.1f} %")
    for c, a, b, length in rr:
        if length >= args.min_run:
            print(f"   {'road' if c else 'NONE'}  {a:.4f} .. {b:.4f}   {length:8,.0f} m")
    return 0


def cmd_near(args):
    a = geo_points(args.a)
    grid = PointGrid([(x, y) for x, y, _ in geo_points(args.b)], cell=max(args.dist, 25.0))
    flags = [grid.nearest(x, y, reach=1) <= args.dist for x, y, _ in a]
    rr, total = runs(flags, a)
    on = sum(r[3] for r in rr if r[0])
    print(f"{args.a}: {total:,.0f} m, within {args.dist:g} m of {args.b}: {on:,.0f} m "
          f"({100 * on / total:.1f} %)")
    for c, s, e, length in rr:
        if length >= args.min_run:
            print(f"   {'near' if c else 'away'}  {s:.4f} .. {e:.4f}   {length:8,.0f} m")
    return 0


# -- format markers ------------------------------------------------------------------------------
def first_ci(folder, pattern):
    return sorted(Path(folder).glob(pattern)) if Path(folder).is_dir() else []


def marker(path, data=None):
    p = Path(path)
    data = data if data is not None else p.read_bytes()[:4096]
    low = p.name.lower()
    if data.startswith(b"MLPDataStart:"):
        fields, _ = mlp_header(data if b"MLPDataEnd:" in data else p.read_bytes())
        return "MLP " + ",".join(f"{n}:{t}" for n, t, *_ in fields)
    if low.endswith(".xml"):
        text = data.decode("latin-1", "replace")
        root = re.search(r"<([A-Za-z_][\w.]*)([^>]*)>", re.sub(r"<\?.*?\?>", "", text))
        ver = re.search(r'Version="([^"]+)"', text)
        cam = re.search(r'<Cam Version="([^"]+)"', text)
        out = f"<{root.group(1)}>" if root else "xml"
        if ver:
            out += f" Version={ver.group(1)}"
        if cam:
            out += f" Cam.Version={cam.group(1)}"
        return out
    if data[:4] in (b"FPVS", b"XPR2", b"FSB4", b"FEV1", b"BIX1"):
        return f"{data[:4].decode()} {struct.unpack_from('>I', data, 4)[0]:#x}"
    if data.startswith(b"CAFF"):
        return data[:20].split(b"\0")[0].decode("latin-1")
    if low.endswith((".col", ".crowd", ".sh", ".rmb.bin")):
        n = 2 if low.endswith((".col", ".sh")) else 1
        return " ".join(str(v) for v in struct.unpack_from(f">{n}I", data, 0))
    return data[:8].hex(" ")


def cmd_versions(args):
    media = Path(args.media)
    env = args.env
    tdir = next((d for d in media.iterdir() if d.name.lower() == "tracks"), media / "Tracks")
    edir = next((d for d in tdir.iterdir() if d.name.lower() == env.lower()), tdir / env)
    rows = []
    for f in sorted(edir.rglob("*")):
        if f.is_file() and f.suffix.lower() != ".zip":
            rows.append((str(f.relative_to(media)), f.stat().st_size, marker(f)))
    ai = next((d for d in media.iterdir() if d.name.lower() == "ai"), None)
    if ai:
        for f in sorted((ai / "Tracks").rglob("*")):
            if f.is_file() and f.name.lower().startswith(env.lower() + "_") or (
                    f.is_file() and f.parent.name.lower().startswith(env.lower() + "_")):
                rows.append((str(f.relative_to(media)), f.stat().st_size, marker(f)))
    audio = next((d for d in media.iterdir() if d.name.lower() == "audio"), None)
    if audio:
        adir = next((d for d in audio.iterdir() if d.name.lower() == "tracks"), None)
        if adir:
            for d in adir.iterdir():
                if d.name.lower() == env.lower():
                    for f in sorted(d.rglob("*")):
                        if f.is_file():
                            rows.append((str(f.relative_to(media)), f.stat().st_size, marker(f)))
    # collapse identical markers per (folder pattern, extension)
    groups = collections.OrderedDict()
    for rel, size, mk in rows:
        key = (re.sub(r"\d\d", "##", str(Path(rel).parent)), re.sub(r"\d\d", "##", Path(rel).name.lower()), mk)
        g = groups.setdefault(key, [0, 0])
        g[0] += 1
        g[1] += size
    for (folder, name, mk), (n, size) in groups.items():
        print(f"{n:4d} {size:>13,}  {folder}\\{name}  :: {mk}")
    zpath = Path(args.bin) if args.bin else next((f for f in edir.iterdir() if f.name.lower() == "bin.zip"), None)
    if zpath and zpath.is_file():
        z = FZip(zpath)
        kinds = collections.defaultdict(list)
        for info in z.infos():
            n = info.filename.lower()
            kind = ("rmb.bin" if n.endswith(".rmb.bin") else "stx.bin" if n.endswith(".stx.bin") else
                    "bix" if n.endswith(".bix") and not n.endswith("_b.bix") else "_B.bix" if n.endswith("_b.bix")
                    else "fxobj" if n.endswith(".fxobj") else "_0x*.bin" if n.startswith("_0x") else Path(n).suffix)
            kinds[kind].append(info)
        print(f"== {zpath}: {sum(len(v) for v in kinds.values())} entries")
        for kind, infos in sorted(kinds.items()):
            sample = infos[:args.sample]
            marks = collections.Counter()
            for info in sample:
                head = z.read(info, check=False)[:4096] if info.file_size < 4 << 20 or kind == "stx.bin" else b""
                marks[marker(Path(info.filename), head) if head else "(large, not read)"] += 1
            total = sum(i.file_size for i in infos)
            print(f"   {kind:9s} {len(infos):5d} {total:>13,}  sample {len(sample)}: "
                  + "; ".join(f"{m} x{c}" for m, c in marks.most_common(4)))
    return 0


# -- database ------------------------------------------------------------------------------------
def open_db(base, patches):
    mem = sqlite3.connect("file:fm4track?mode=memory&cache=private", uri=True)   # uri: ATTACH below
    src = sqlite3.connect(f"file:{Path(base).as_posix()}?mode=ro&immutable=1", uri=True)
    src.backup(mem)
    src.close()
    for p in sorted(patches, key=lambda q: int(Path(q).name.split("_", 1)[0])):
        p = Path(p)
        mode = p.stem.split("_", 1)[1].lower()
        if mode == "execute":
            mem.executescript(p.read_text(encoding="utf-8", errors="replace"))
            continue
        mem.execute("ATTACH DATABASE ? AS filedb", (f"file:{p.as_posix()}?mode=ro&immutable=1",))
        for name, sql in mem.execute("SELECT name, sql FROM filedb.sqlite_master WHERE type='table'").fetchall():
            exists = mem.execute("SELECT 1 FROM main.sqlite_master WHERE type='table' AND name=?", (name,)).fetchone()
            if mode == "overwrite" and exists:
                mem.execute(f"DROP TABLE main.[{name}]")
                exists = None
            if not exists:
                mem.execute(sql)
            verb = "INSERT OR IGNORE" if mode == "insertignore" else "INSERT OR REPLACE"
            mem.execute(f"{verb} INTO main.[{name}] SELECT * FROM filedb.[{name}]")
        mem.commit()
        mem.execute("DETACH DATABASE filedb")
    return mem


def load_strings(sources, lang="EN"):
    """String tables by table hash.  A source is a language zip with bare names (the disc's
    EN.zip), a pack zip with <LANG>/ folders, or a folder; only `lang` is read from the latter."""
    def wanted(rel):
        parts = Path(rel).parts
        return len(parts) == 1 or parts[-2].lower() == lang.lower()
    tables = {}
    for s in sources:
        p = Path(s)
        if p.suffix.lower() == ".zip":
            z = FZip(p)
            for info in z.infos(["*.str"]):
                if wanted(info.filename):
                    tables.setdefault(Path(info.filename).stem.lower(), {}).update(StrTable(z.read(info)).text)
            z.close()
        else:
            for f in p.rglob("*.str"):
                if wanted(f.relative_to(p)):
                    tables.setdefault(f.stem.lower(), {}).update(StrTable(f.read_bytes()).text)
    return {key_hash(t): v for t, v in tables.items()}


def cmd_tracks(args):
    db = open_db(args.db, args.patch or [])
    strings = load_strings(args.strings or [], args.lang)

    def name(v):
        if isinstance(v, str) and v.startswith("_&"):
            n = int(v[2:])
            return strings.get(n >> 16, {}).get(n & 0xFFFF, v)
        return v if v is not None else ""
    cols = [r[1] for r in db.execute("PRAGMA table_info(Tracks)")]
    where = "WHERE MediaName LIKE ?" if args.env else ""
    rows = db.execute(f"SELECT * FROM Tracks {where} ORDER BY MediaName, RibbonIndex, id",
                      (args.env,) if args.env else ()).fetchall()
    kinds = {0: "circuit", 1: "oval", 2: "stage", 3: "drag", 4: "arena"}
    print("id    env           ribbon base rev kind     length  start..finish        env-id active  name")
    for r in rows:
        d = dict(zip(cols, r))
        print(f"{d['id']:<5} {d['MediaName']:13s} {d['RibbonIndex']:>6} {d['ReverseIndex']:>4} "
              f"{d.get('IsReverse', ''):>3} {kinds.get(d['RibbonConfiguration'], d['RibbonConfiguration']):8s} "
              f"{d['Length']:>6}  {d['StartLine']:.6f}..{d['FinishLine']:.6f} {d['EnvironmentId']:>6} "
              f"{d['Active']:>6}  {name(d['ShortDisplayName'])} / {name(d['DisplayName'])}")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    a = sub.add_parser("mlp")
    a.add_argument("files", nargs="+")
    a = sub.add_parser("versions")
    a.add_argument("media")
    a.add_argument("env")
    a.add_argument("--bin", help="the environment's render archive if it is not <env>\\bin.zip")
    a.add_argument("--sample", type=int, default=12, help="entries per kind read from the archive")
    a = sub.add_parser("rmb")
    a.add_argument("zip")
    a.add_argument("out")
    a = sub.add_parser("extent")
    a.add_argument("rmb")
    a.add_argument("geo", nargs="*")
    a.add_argument("--dist", type=float, default=40.0)
    a = sub.add_parser("cover")
    a.add_argument("rmb")
    a.add_argument("geo")
    a.add_argument("--margin", type=float, default=5.0)
    a.add_argument("--min-run", type=float, default=50.0)
    a = sub.add_parser("near")
    a.add_argument("a")
    a.add_argument("b")
    a.add_argument("--dist", type=float, default=15.0)
    a.add_argument("--min-run", type=float, default=50.0)
    a = sub.add_parser("tracks")
    a.add_argument("db")
    a.add_argument("--patch", action="append")
    a.add_argument("--strings", action="append")
    a.add_argument("--lang", default="EN")
    a.add_argument("--env", help="MediaName (SQL LIKE pattern)")
    args = ap.parse_args()
    return {"mlp": cmd_mlp, "versions": cmd_versions, "rmb": cmd_rmb, "extent": cmd_extent,
            "cover": cmd_cover, "near": cmd_near, "tracks": cmd_tracks}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
