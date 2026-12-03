#!/usr/bin/env python3
"""Daytona USA (Sega Model 2) car reader for model3car.py's FM4 pipeline.

Stdlib only. From the project's own analysis of the player's daytona.zip; MAME's
Model 2 driver (BSD-3-Clause) was read for the hardware formats only, nothing
copied. No ROM data is in this file or in git: only file names, CRC-32s,
addresses and format facts. [V] = verified on the player's daytona.zip.

The ROM set (MAME `daytona`, original Model 2):
  polygons      4 pairs of 2 MB chips, each pair interleaved 16 bits (first chip = low half of every
                32-bit little-endian word), pairs in order = 16 MB of 32-bit words [V]
  textures      2 pairs the same way at bytes 0 and 0x800000 of a 16 MB region (16-bit units): the texture
                headers and texture points the geometry reads [V]
  main data     16528/16529 at 0, 16808/16809 at 0x400000, 16724a/16725a at 0x800000 (32-bit LE words):
                the program's data, among it the object records and the texture sheets [V]

An object (polygon ROM, 32-bit words) [V: every quad of the car body lies in its stored plane]:
  2 start points (6 floats), then 10-word polygons until a word whose bits 0-1 are 0:
  attribute, normal (3 floats, pointing into the model; zero = an invisible polygon that only moves the
  strip), new point N0, then N1 for a quad (bits 0-1 = 1) or 3 unused words.  Two points T0, T1 carry
  from polygon to polygon; the quad's corners in drawing order are T1 T0 N0 N1 (triangle T1 T0 N0), and
  the attribute's bits 8-9 choose the next T0, T1: 1 -> (T0, N0); 3 -> (N1, T1); 0, 2 -> (N0, N1)
  (triangles: 3 -> (N0, T1), else (T0, N0)).
An object record (main data): (object word address | 0x800000, texture-point address, texture-header
  address (16-bit units of the textures region), polygon count, 0) [V: the car's four LOD0 records].
  Texture points: per polygon (invisible ones too) one (v, u) pair of 16-bit 13.3 fixed-point texel
  coordinates per corner, in drawing order.  Headers: 4 units per visible polygon (attribute bits
  12-16 = 1, the step):
    word 0: width 32 << bits 0-2, height 32 << bits 3-5, wrap u / v bits 6 / 7, mirror u / v bits 8 / 9,
            textured bit 14, texel 15 transparent bit 13
    word 1: luma table (bits 0-7; the car's tables are linear ramps [V])
    word 2: x = 32 * bits 0-5, y = 32 * bits 6-10 in the 2048 x 1024 sheet, bit 12 = the second sheet
    word 3: colour = palette entry 0x1000 + bits 6-15
  Texel = 4-bit luma times the colour (R bits 0-4, G 5-9, B 10-14 of the palette entry).
Texture sheet: a 1 MB block of main data, stored 1024 texels wide x 2048 rows; each 16-bit unit is a 2 x 2
  block (bits 12-15 x even y even, 8-11 x odd y even, 4-7 x even y odd, 0-3 x odd y odd); stored rows
  1024-2047 are the sheet's x 1024-2047.
"""
import math
import os
import struct
import sys
import zipfile
import zlib
from pathlib import Path

# The ROM set for a run by hand: daytona.zip in the FM4_MODEL2_ROMS folder (an environment variable), else none (the
# caller names the zip; FM4ever Setup always does)
DEFAULT_ROM = Path(os.environ["FM4_MODEL2_ROMS"]) / "daytona.zip" if os.environ.get("FM4_MODEL2_ROMS") else None

POLY_PAIRS = [(("mpr-16523.16", 0x2F484D42), ("mpr-16518.20", 0xDF683BF7)),
              (("mpr-16524.17", 0x34658BD7), ("mpr-16519.21", 0xFACD1C81)),
              (("mpr-16525.18", 0xFB517521), ("mpr-16520.22", 0xD66BD9BD)),
              (("mpr-16772.19", 0x770ED912), ("mpr-16771.23", 0xA2205124))]
TEX_PAIRS = [(0x000000, ("mpr-16522.25", 0x55D39A57), ("mpr-16521.24", 0xAF1934FB)),
             (0x800000, ("mpr-16770.27", 0xF9FA7BFB), ("mpr-16769.26", 0xE57429E9))]
DATA_PAIRS = [(0x000000, ("mpr-16528.10", 0x9CE591F6), ("mpr-16529.11", 0xF7095EAF)),
              (0x400000, ("mpr-16808.8", 0x44F1F5A0), ("mpr-16809.9", 0x37A2DD12)),
              (0x800000, ("epr-16724a.6", 0x469F10FD), ("epr-16725a.7", 0xBA0DF8DB))]
# The 3D palette: the program copies main data 0x84F4EC.. to palette RAM entry 0x1000 (i960 0x01802000)
# [V: the program's copy loop; the car's colours decode to its red, blue, yellow and white]
PALETTE = 0x84F4EC


sys.path.insert(0, str(Path(__file__).resolve().parent))
from model3car import RomError                  # noqa: E402  (one error type for the importer)


def _pair(a, b):
    out = bytearray(len(a) * 2)
    out[0::4], out[1::4] = a[0::2], a[1::2]
    out[2::4], out[3::4] = b[0::2], b[1::2]
    return out


class DaytonaRom:
    """The player's Daytona USA zip, read only."""

    def __init__(self, path=None):
        path = path or DEFAULT_ROM
        if not path:
            raise RomError("no Daytona USA ROM set: name daytona.zip (or set FM4_MODEL2_ROMS)")
        self.path = Path(path)
        if not self.path.is_file():
            raise RomError(f"no ROM set at {self.path}")
        self.z = zipfile.ZipFile(self.path)
        self.names = {i.filename.lower(): i for i in self.z.infolist()}
        self._poly = self._tex = self._data = None

    def chips(self):
        out = [c for p in POLY_PAIRS for c in p]
        for _, a, b in TEX_PAIRS + DATA_PAIRS:
            out += [a, b]
        return out

    def check(self):
        bad = []
        for name, crc in self.chips():
            info = self.names.get(name.lower())
            if info is None:
                bad.append(f"{name} missing")
            elif info.CRC != crc:
                bad.append(f"{name}: CRC {info.CRC:08X}, expected {crc:08X}")
        return bad

    def member(self, name, crc):
        info = self.names.get(name.lower())
        if info is None:
            raise RomError(f"{self.path.name}: {name} missing (not the Daytona USA set this importer knows)")
        data = self.z.read(info)
        if zlib.crc32(data) & 0xFFFFFFFF != crc:
            raise RomError(f"{self.path.name}: {name} has CRC-32 {zlib.crc32(data) & 0xFFFFFFFF:08X}, expected {crc:08X}")
        return data

    def poly(self):
        if self._poly is None:
            img = bytearray()
            for a, b in POLY_PAIRS:
                img += _pair(self.member(*a), self.member(*b))
            self._poly = bytes(img)
        return self._poly

    def textures(self):
        if self._tex is None:
            img = bytearray(16 << 20)
            for base, a, b in TEX_PAIRS:
                blk = _pair(self.member(*a), self.member(*b))
                img[base:base + len(blk)] = blk
            self._tex = bytes(img)
        return self._tex

    def data(self):
        if self._data is None:
            img = bytearray(0x900000)
            for base, a, b in DATA_PAIRS:
                blk = _pair(self.member(*a), self.member(*b))
                img[base:base + len(blk)] = blk
            self._data = bytes(img)
        return self._data

    def word(self, addr):
        return struct.unpack_from("<I", self.poly(), addr * 4)[0]

    def floats(self, addr, n):
        return struct.unpack_from(f"<{n}f", self.poly(), addr * 4)

    def unit(self, idx):
        return struct.unpack_from("<H", self.textures(), (idx * 2) & 0xFFFFFF)[0]

    def palette(self, index):
        """RGB of 3D palette entry 0x1000 + index."""
        v = struct.unpack_from("<H", self.data(), PALETTE + 2 * index)[0]
        return ((v & 31) * 255 // 31, ((v >> 5) & 31) * 255 // 31, ((v >> 10) & 31) * 255 // 31)


def record(rom, offset):
    """An object record at main-data byte offset: (object word address, texture points, headers, count)."""
    oba, tpa, tha, count, zero = struct.unpack_from("<5I", rom.data(), offset)
    if zero != 0 or not oba & 0x800000 or not 0 < count < 5000:
        raise RomError(f"main data {offset:#x} is not an object record")
    return oba & 0x3FFFFF, tpa, tha, count


class Poly2:
    """One Model 2 polygon: attribute, outward unit normal, corners in drawing order, texture points
    ((u, v) in texels, per corner) and its 4-unit header (None for an invisible polygon)."""
    __slots__ = ("attr", "n", "p", "uv", "h")

    def __init__(self, attr, n, p, uv, h):
        self.attr, self.n, self.p, self.uv, self.h = attr, n, p, uv, h

    @property
    def quad(self):
        return len(self.p) == 4

    @property
    def textured(self):
        return bool(self.h[0] & 0x4000)

    @property
    def cutout(self):
        return bool(self.h[0] & 0x2000)

    def texture(self):
        """(sheet, x, y, w, h, mirror bits: 2 = u, 1 = v)."""
        h0, h2 = self.h[0], self.h[2]
        w, hh = 32 << (h0 & 7), 32 << ((h0 >> 3) & 7)
        mirror = (2 if h0 & 0x100 else 0) | (1 if h0 & 0x200 else 0)
        return ((h2 >> 12) & 1, 32 * (h2 & 0x3F), 32 * ((h2 >> 6) & 0x1F), w, hh, mirror)

    def colour_index(self):
        return (self.h[3] >> 6) & 0x3FF

    @property
    def luma(self):
        return self.h[1] & 0xFF


def object_polys(rom, oba, tpa, tha, count, report=None):
    """The visible polygons of one object."""
    t = list(rom.floats(oba, 6))
    temp = [tuple(t[0:3]), tuple(t[3:6])]
    p = oba + 6
    tp, th = tpa, tha
    out = []
    n = 0
    while True:
        attr = rom.word(p)
        if attr & 3 == 0:
            break
        f = rom.floats(p + 1, 9)
        nrm, n0 = f[0:3], tuple(f[3:6])
        lt = (attr >> 8) & 3
        if attr & 3 == 1:
            n1 = tuple(f[6:9])
            corners = [temp[1], temp[0], n0, n1]
            temp = {1: [temp[0], n0], 3: [n1, temp[1]]}.get(lt, [n0, n1])
        else:
            corners = [temp[1], temp[0], n0]
            temp = {1: [temp[0], n0], 3: [n0, temp[1]]}.get(lt, [temp[0], n0])
        uv = []
        for _ in corners:
            pv, pu = rom.unit(tp), rom.unit(tp + 1)
            uv.append((pu / 8.0, pv / 8.0))
            tp += 2
        ln = math.sqrt(sum(c * c for c in nrm))
        if ln > 1e-6:
            h = tuple(rom.unit(th + k) for k in range(4))
            th += 4 * (((attr >> 12) & 0x1F) or 1)
            out.append(Poly2(attr, tuple(-c / ln for c in nrm), corners, uv, h))
        p += 10
        n += 1
        if n > count:
            raise RomError(f"object {oba:#x}: more polygons than its record's {count}")
    if n != count:
        raise RomError(f"object {oba:#x}: {n} polygons, its record says {count}")
    if report is not None:
        report[f"Model 2 object {oba:#x}: polygons (visible)"] = f"{n} ({len(out)})"
    return out


GLASS_SWATCH = (2016, 992, 32, 32)     # sheet page 0 texels for the glass tint (none of the car's textures)
GLASS_INSET = 0.005                    # metres a glass pane lies inside the window bars


def car_faces(rom, records, sheet, block, report, scale=1.0, offset=(0.0, 0.0, 0.0), src_tag=0, glass=None):
    """model3car Faces (FM4 space: x right, y up, front at -z; Daytona's front is +z, so z is negated)
    of the objects at the given main-data record offsets; the textures they use are copied into
    `sheet` from main-data block `block` (the car sheet).  Untextured polygons: the palette colour.
    glass: {"record", "luma", "tint", "opacity"}: that record's polygons of that luma table (the window
    openings' bar quads) also give a glass pane each, GLASS_INSET inside, in the tint at the opacity."""
    import model3car as m3
    faces = []
    ranks = []
    rects = set()
    gi = 0
    for rec in records:
        oba, tpa, tha, count = record(rom, rec)
        for poly in object_polys(rom, oba, tpa, tha, count, report):
            gi += 1
            rank = (poly.attr >> 27, -gi)
            pts = [(x * scale + offset[0], y * scale + offset[1], -z * scale + offset[2]) for x, y, z in poly.p]
            fn = (poly.n[0], poly.n[1], -poly.n[2])
            col = rom.palette(poly.colour_index())
            tex = uvs = None
            if poly.textured:
                sh, x, y, w, h, mirror = poly.texture()
                if sh != 1:
                    raise RomError(f"object {oba:#x}: a texture on the first sheet (only the car sheet is read)")
                slots = sheet.__dict__.setdefault("m2_slots", {})
                slot = slots.setdefault(poly.luma, len(slots))
                tex = (2 * slot + (1 if poly.cutout else 0), x, y, w, h, 5, mirror)
                uvs = [(u / w, v / h) for u, v in poly.uv]
                rects.add((x, y, w, h, poly.luma))
            tris = [(0, 1, 2)] if len(pts) == 3 else [(0, 1, 2), (0, 2, 3)]
            for tri in tris:
                a, b, c = (pts[i] for i in tri)
                g = m3.cross(m3.vsub(b, a), m3.vsub(c, a))
                if m3.dot(g, g) < 1e-14:
                    report["degenerate triangles left out"] += 1
                    continue
                order = list(tri) if m3.dot(g, fn) > 0 else [tri[0], tri[2], tri[1]]
                f = m3.Face("opaque", [pts[i] for i in order], [fn] * 3, [uvs[i] for i in order] if uvs else None,
                            tex, col, src_tag or oba, fn)
                f.talpha = bool(tex) and poly.cutout
                faces.append(f)
                ranks.append(rank)
                if glass and rec == glass["record"] and poly.textured and poly.luma == glass["luma"]:
                    gx, gy, gw, gh = GLASS_SWATCH
                    g = m3.Face("glass", [m3.vsub(q, m3.vscale(fn, GLASS_INSET)) for q in f.p], [fn] * 3,
                                [(0.5, 0.5)] * 3, (0, gx, gy, gw, gh, 5, 0), tuple(glass["tint"]), src_tag or oba, fn)
                    g.opacity = glass["opacity"]
                    faces.append(g)
                    ranks.append(rank)
                    report["glass triangles (the window openings, FM4's see-through glass)"] += 1
    # Layered decals: the car's multi-colour lettering is several cut-out polygons on one
    # plane (one colour each: the trunk's red RACING and yellow Gallop, the tail's green
    # HORNET and yellow stripes, the bonnet's green HORNET and yellow emblem). The board has
    # no depth buffer: it sorts polygons by depth with a coefficient (attribute bits 27-31:
    # the decals 19-21 over the panels' 11-16) and, among equal ones on one plane, draws the
    # earlier-listed polygon on top. FM4 would depth-fight them, so each layer lies
    # DECAL_LAYER further out per layer beneath it (the importer's decal lift comes on top).
    layered = 0
    geo = []
    for i, f in enumerate(faces):
        if f.talpha:
            n = f.fn
            geo.append((i, n, m3.dot(n, f.centroid()), [min(p[a] for p in f.p) for a in range(3)],
                        [max(p[a] for p in f.p) for a in range(3)]))
    lifts = {}
    for i, n, d, lo, hi in geo:
        below = set()
        for j, gn, gd, glo, ghi in geo:
            if j != i and ranks[j] < ranks[i] and faces[j].tex != faces[i].tex and m3.dot(gn, n) > 0.99 \
                    and abs(gd - d) < 0.002 and all(lo[a] < ghi[a] + 1e-4 and glo[a] < hi[a] + 1e-4 for a in range(3)):
                below.add(faces[j].tex)
        lifts[i] = len(below)
    for i, k in lifts.items():
        if k:
            f = faces[i]
            f.p = [m3.vadd(p, m3.vscale(f.fn, DECAL_LAYER * k)) for p in f.p]
            f.layer_lift = DECAL_LAYER * k
            layered += 1
    report["decal triangles over another decal layer (lifted)"] = layered
    fill_sheet(rom, sheet, block, sorted(rects))
    report["Model 2 texture rectangles (with their luma tables)"] = len(rects)
    if glass:
        gx, gy, gw, gh = GLASS_SWATCH
        for x, y, w, h, _ in rects:
            if x < gx + gw and gx < x + w and y < gy + gh and gy < y + h:
                raise RomError(f"the glass swatch {GLASS_SWATCH} overlaps the car texture at ({x}, {y})")
        for yy in range(gy, gy + gh):
            for xx in range(gx, gx + gw):
                sheet.t[yy * 2048 + xx] = 254           # page 0: opaque white, times the tint
    return faces


DECAL_LAYER = 0.0015        # metres between stacked decal layers


def luma_value(rom, table, texel):
    """A texel's brightness (0-63) through luma table `table` (header word 1): the luma RAM the program
    loads from main data LUMA_TABLES (128 bytes a table, the texel's entry at texel * 8).  Table 0 is a
    ramp (texel 0 dark), table 1 the same ramp inverted (texel 0 bright: the cut-out lettering and the
    glass) [V: the program's upload; the bonnet's yellow emblem and green HORNET as in the arcade]."""
    return rom.data()[LUMA_TABLES + 128 * table + 8 * texel] & 0x3F


LUMA_TABLES = 0x802FC8


def fill_sheet(rom, sheet, block, rects):
    """Texture-sheet rectangles [(x, y, w, h, luma table)] from the 1 MB main-data block into
    model3car's Sheet as 8-bit luminance (format 5) through the polygon's luma table: per table (its
    slot, sheet.m2_slots) a page never transparent (at most 254) and a page with texel 15 transparent
    (255), for headers with bit 13."""
    data = rom.data()
    page = 2048 * 1024
    need = 2 * len(sheet.__dict__.get("m2_slots", {0: 0})) * page
    if len(sheet.t) < need:
        sheet.t.frombytes(bytes(2 * (need - len(sheet.t))))          # more pages (16-bit texels)
    t = sheet.t
    for x0, y0, w, h, table in rects:
        slot = sheet.m2_slots[table]
        lum = [min(254, (luma_value(rom, table, v) * 255 + 31) // 63) for v in range(16)]
        base0, base1 = 2 * slot * page, (2 * slot + 1) * page
        for y in range(y0, y0 + h):
            for x in range(x0, x0 + w):
                x2, y2 = (x - 1024, y + 1024) if x >= 1024 else (x, y)
                unit = struct.unpack_from("<H", data, block + 2 * ((y2 >> 1) * 512 + (x2 >> 1)))[0]
                sh = (0 if x & 1 else 4) + (0 if y & 1 else 8)
                v = (unit >> sh) & 15
                o = (y & 1023) * 2048 + (x & 2047)
                t[base0 + o] = lum[v]
                t[base1 + o] = 255 if v == 15 else lum[v]
        sheet.filled.add((x0, y0, table))
