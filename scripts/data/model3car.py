#!/usr/bin/env python3
"""Arcade cars from the player's own Sega Model 3 ROMs (Scud Race, Daytona USA 2; Daytona USA's Model 2 car
through model2car.py) into Forza Motorsport 4.

    python model3car.py info [--rom <scuda.zip>]          check the ROM set, list the arcade cars
    python model3car.py allocate [--write]                car id / offer / package / names of each
                                                          registry car (scripts\\data\\arcade_cars.json),
                                                          checked against FM4 and every port
    python model3car.py build <MediaName> [--rom ...] [--out data\\mods\\arcade] [--picture-pass]
        the car's FM4 files, database rows and content package (installed form):
        <out>\\<MediaName>\\stage\\media\\...  and  <out>\\<MediaName>\\pack\\<package>[.header]
        [--voice-rom SET=ZIP ...] [--fm4-store <content store>\\00000002] (FM4ever Setup: the installed packs)
        --picture-pass: a build for FM4's garage render of the car-select picture only (decals in the
        body material: the garage render draws no liveryBadge); built to a scratch --out,
        installed for the render, then replaced by the normal build
    python model3car.py verify <MediaName> [--out ...]    the built package offline (hzcar.py verify)
    python model3car.py picture <MediaName> <Thumbnail_<id>.xdc>
        FM4's garage render (fm4_debug_render_thumbnails) -> <out>\\<MediaName>\\art\\Thumbnail_<id>.png
        (+ the raw render beside it), which the next build uses as the car-select picture
    python model3car.py voices <MediaName> [--install <user data>] [--voice-rom SET=ZIP] [--voice-file GROUP=WAV]
        the package's FM4ever\\ folder only (arcade.txt: the unlock group and car id; call.wav, unlock.wav:
        the voices from the ROMs' sample chips), into the built package (and the installed one);
        `build` writes it too
    python model3car.py install <MediaName> <content root> [--allow-player-profile]
    python model3car.py uninstall <MediaName> <content root> [--allow-player-profile]

Stdlib only.  From the project's own analysis of the player's ROMs;
Supermodel's sources (GPL-3.0) were read for the hardware formats only, nothing copied.  No ROM data
is in this file or in git: only file names, CRC-32s, word addresses and format facts.

The arcade car (Model 3, Step 1.5) [V = verified on the player's scuda.zip]:
  video ROM     16 x 2 MB chips interleaved 16 bits at a 32-byte stride = 32 MB, read as little-endian
                32-bit words [V: polygon chains parse]; a model is a chain of 7-word polygon headers,
                each followed by 4 words per vertex it does not share with the previous polygon
  scene data    the culling-node image the program copies to the Real3D: banked CROM bank 0, 32-bit
                words read little-endian (the Real3D sees the PowerPC's big-endian writes byte-swapped);
                10-word nodes (flags, scale, texture offset, matrix / LOD, translation x y z, child,
                sibling, radius) [V: the McLaren's node tree names its 50 models with translations]
  textures      not in the video ROM: LZSS-compressed (4 KB window, 0xFEE start, 18-byte matches)
                256 x 256 sheet tiles in banked CROM banks 2-5, listed by a group table at bank 0
                0x38000 (16 group starts, then (pointer, Real3D texture header, size) triples); the
                program decompresses a tile to RAM and DMA-uploads it to the texture FIFO [V: the
                decompressor and upload routine in the CROM program; every group decodes]
  car textures  group 6 (bank 5): 20 tiles of texture page 1; page 1's tile (0, 0) comes with each track's
                group (bank 2's group 0 here: the windows' sky glint)

The FM4 car (carbin.py's grammar):
  _lod0.carbin    the body seen from outside: every polygon whose front the cockpit eye cannot see, the
                  cabin glass see-through with the arcade's glint texture at the pane's own opacity, the
                  headlight covers as clear lenses; parts carry FM4's own names (the game skips parts it
                  does not know)
  _cockpit.carbin what the cockpit eye can see: the arcade interior (tub, seat, ducts), the body's
                  panels facing the eye and their insides, the see-through windows, and the donor's
                  steering wheel (the ROM's interior has none; FM4 puts the driver's hands on it)
  .carbin         LOD1-2 = the arcade's full-detail car, LOD3-5 = its low-detail car (the arcade's
                  own second level)
  wheels          the arcade's own wheel (rim tinted by its colour-table colour, brake behind the spokes,
                  tyre: one model, mirrored and sized per axle by FM4) in FM4's always-drawn brake-disc
                  material, so neither FM4's
                  rim-picture swap nor REAL WHEELS' spoke blur touches it; FM4's tyres, brake discs and
                  callipers are loaded but collapsed to nothing
  textures        one atlas of the arcade textures at their own resolution (nodamage / damage,
                  _lod0 full size, LOD1-5 half), uncompressed with mips; faces of textures with
                  transparent texels (logos, numbers) are baked over the surface beneath them and
                  lifted off it
  everything else the donor FM4 car's: physics, engine sound, cockpit camera, steering wheel; database
                  rows cloned from the donor under the new id with its stock parts only (no upgrades,
                  engine swaps or drivetrain conversions); the collision spheres mapped to the arcade
                  body's length.  The template car's files (registry `templates`, normally the donor)
                  come from FM4's disc 1, else from the FM4 package that carries the car, read in place
"""
import argparse
import array
import json
import math
import os
import re
import shutil
import struct
import sys
import zipfile
import zlib
from collections import Counter, OrderedDict, defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import carbin                                    # noqa: E402
import fm3conv                                   # noqa: E402  (tangent frames, SH, UV encoding)
import xds                                       # noqa: E402

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
# FM4_DATA: another folder laid out like data\ (FM4ever Setup's staging on a player's PC)
DATA = Path(os.environ["FM4_DATA"]) if os.environ.get("FM4_DATA") else ROOT / "data"
REGISTRY = HERE / "arcade_cars.json"
# build --fm4-store: a content store's 00000002 folder whose installed FM4 packs hold donors not on disc 1
# (FM4ever Setup, no STFS packages in its staging)
FM4_STORE = None
# The ROM sets for a run by hand: scuda.zip and daytona2.zip (D2_DEFAULT_ROM) in the FM4_MODEL3_ROMS folder (an
# environment variable), else none (--rom needed; FM4ever Setup always names its arcade folder's sets)
MODEL3_ROMS = Path(os.environ["FM4_MODEL3_ROMS"]) if os.environ.get("FM4_MODEL3_ROMS") else None
DEFAULT_ROM = MODEL3_ROMS / "scuda.zip" if MODEL3_ROMS else None
TITLE_ID = 0x4D530910


# ----------------------------------------------------------------------------------------------
# The ROM set (Scud Race, Export Twin/DX; MAME / Supermodel `scud`)

# CRC-32s of the members this importer reads, as the zip lists them [V].  The order of the video-ROM
# chips is their interleave order (chip n gives bytes 2n, 2n+1 of every 32-byte row).
VROM_CHIPS = [("mpr-19672.26", 0x588C29FD), ("mpr-19673.27", 0x156ABAA9), ("mpr-19674.28", 0xC7B0F98C),
              ("mpr-19675.29", 0xFF113396), ("mpr-19676.30", 0xFD852EAD), ("mpr-19677.31", 0xC6AC0347),
              ("mpr-19678.32", 0xB8819CFE), ("mpr-19679.33", 0xE126C3E3), ("mpr-19680.34", 0x00EA5CEF),
              ("mpr-19681.35", 0xC949325F), ("mpr-19682.36", 0xCE5CA065), ("mpr-19683.37", 0xE5856419),
              ("mpr-19684.38", 0x56F6EC97), ("mpr-19685.39", 0x42B49304), ("mpr-19686.40", 0x84EED592),
              ("mpr-19687.41", 0x776CE694)]
# banked CROM: three groups of four chips, each group 16 MB = two 8 MB banks; within a group the chips
# interleave 16 bits at an 8-byte stride, each 16-bit chunk byte-swapped (big-endian PowerPC data)
BANKED_CHIPS = [[("mpr-19661.04", 0x8E3FD241), ("mpr-19660.03", 0xD999C935), ("mpr-19659.02", 0xC47E7002),
                 ("mpr-19658.01", 0xD523235C)],
                [("mpr-19665.08", 0xF97C78F9), ("mpr-19664.07", 0xB9D11294), ("mpr-19663.06", 0xF6AF1CA4),
                 ("mpr-19662.05", 0x3C700EFF)],
                [("mpr-19669.12", 0xCDC43C61), ("mpr-19668.11", 0x0B4DD8D5), ("mpr-19667.10", 0xA8676799),
                 ("mpr-19666.09", 0xB53DC97F)]]
BANK = 8 << 20
NODE_BASE = 0x44488          # bank 0 byte offset of culling address 0 [V: node 0x374B4 at 0x121758]
GROUP_TABLE = 0x38000        # bank 0 byte offset of the texture group table [V]
VROM_WORDS = 8 << 20         # 32 MB; the program addresses it from word 0x800000 (a 64 MB space) [V]


class RomError(Exception):
    pass


class ScudRom:
    """The player's Scud Race zip, read only: the video ROM image and the banked CROM banks."""

    def __init__(self, path):
        self.path = Path(path)
        if not self.path.is_file():
            raise RomError(f"no ROM set at {self.path}")
        self.z = zipfile.ZipFile(self.path)
        self.names = {i.filename.lower(): i for i in self.z.infolist()}
        self._vrom = None
        self._banks = {}

    def member(self, name, crc):
        info = self.names.get(name.lower())
        if info is None:
            raise RomError(f"{self.path.name}: {name} missing (not the Scud Race set this importer knows)")
        data = self.z.read(info)
        if zlib.crc32(data) & 0xFFFFFFFF != crc:
            raise RomError(f"{self.path.name}: {name} has CRC-32 {zlib.crc32(data) & 0xFFFFFFFF:08X}, expected {crc:08X}")
        return data

    def check(self):
        bad = []
        for name, crc in VROM_CHIPS + [c for g in BANKED_CHIPS for c in g]:
            info = self.names.get(name.lower())
            if info is None:
                bad.append(f"{name} missing")
            elif info.CRC != crc:
                bad.append(f"{name}: CRC {info.CRC:08X}, expected {crc:08X}")
        return bad

    def vrom(self):
        """The video ROM as 8M little-endian 32-bit words (array 'I')."""
        if self._vrom is None:
            img = bytearray(32 << 20)
            for n, (name, crc) in enumerate(VROM_CHIPS):
                d = self.member(name, crc)
                img[2 * n::32] = d[0::2]
                img[2 * n + 1::32] = d[1::2]
            w = array.array("I")
            w.frombytes(bytes(img))
            if sys.byteorder != "little":
                w.byteswap()
            self._vrom = w
        return self._vrom

    def bank(self, n):
        """Banked CROM bank n (8 MB) in the PowerPC's (big-endian) byte order."""
        if n not in self._banks:
            group = BANKED_CHIPS[n // 2]
            img = bytearray(16 << 20)
            for k, (name, crc) in enumerate(group):
                d = self.member(name, crc)
                img[2 * k::8] = d[1::2]
                img[2 * k + 1::8] = d[0::2]
            self._banks[2 * (n // 2)] = bytes(img[:BANK])
            self._banks[2 * (n // 2) + 1] = bytes(img[BANK:])
        return self._banks[n]


# ----------------------------------------------------------------------------------------------
# Daytona USA 2 (Model 3 Step 2.1; MAME / Supermodel `daytona2`, Japan Revision A). The polygon,
# vertex (13.11) and culling-node formats are Scud Race's [V: the models parse, the node trees
# walk, the textures fit]; what differs is the layout:
#   video ROM     16 x 4 MB chips, the same 32-byte interleave = 64 MB; model pointers use all 24 bits
#   banked CROM   four groups of four chips (CROM0..3, 32 MB apart), 16-bit chunks at an 8-byte stride,
#                 byte-swapped, as Scud's; the car is in CROM0 (banks 0-3, 8 MB each)
#   nodes         bank 0, culling address a at byte 0x209468 + 4a [V: node 0x80438's child 0x80442 is the
#                 node at 0x40A570, whose child is the LOD0 body 0x19057A5]; the object list (node
#                 addresses) at node 0x7EDFB
#   textures      uncompressed: records of (size 0x5555C, Real3D texture header) + a 256 x 256 16-bit tile
#                 with its mips, big-endian texels in the 8 x 8 decode order; the group table (as Scud's:
#                 16 big-endian group starts, then (pointer, header, size) triples) at bank 3 0x7FE000
#                 [V: every record's header matches the table's]

D2_VROM_CHIPS = [("mpr-20870.26", 0x7C9E573D), ("mpr-20871.27", 0x47A1B789), ("mpr-20872.28", 0x2F55B423),
                 ("mpr-20873.29", 0xC9000E48), ("mpr-20874.30", 0x26A9CCA2), ("mpr-20875.31", 0xBFEFD21E),
                 ("mpr-20876.32", 0xFA701B87), ("mpr-20877.33", 0x2CD072F1), ("mpr-20878.34", 0xE6D5BC01),
                 ("mpr-20879.35", 0xF1D727EC), ("mpr-20880.36", 0x8B370602), ("mpr-20881.37", 0x397322E7),
                 ("mpr-20882.38", 0x9185BE51), ("mpr-20883.39", 0xD1E39E83), ("mpr-20884.40", 0x63C4639A),
                 ("mpr-20885.41", 0x61C292CA)]
D2_CROM0_CHIPS = [("mpr-20848.4", 0x5B6C8B7D), ("mpr-20847.3", 0xEDA966EE), ("mpr-20846.2", 0xF44C5C7A),
                  ("mpr-20845.1", 0x6037712C)]
D2_DEFAULT_ROM = MODEL3_ROMS / "daytona2.zip" if MODEL3_ROMS else None
D2_NODE_BASE = 0x209468
D2_TEXTURE_TABLE = (3, 0x7FE000)
D2_RECORD_SIZE = 0x5555C


class Daytona2Rom(ScudRom):
    """The player's Daytona USA 2 zip, read only: the video ROM image and banked CROM0 (banks 0-3)."""
    node_base = D2_NODE_BASE
    vrom_mask = 0xFFFFFF

    def member(self, name, crc):
        info = self.names.get(name.lower())
        if info is None:
            raise RomError(f"{self.path.name}: {name} missing (not the Daytona USA 2 set this importer knows)")
        return ScudRom.member(self, name, crc)

    def check(self):
        bad = []
        for name, crc in D2_VROM_CHIPS + D2_CROM0_CHIPS:
            info = self.names.get(name.lower())
            if info is None:
                bad.append(f"{name} missing")
            elif info.CRC != crc:
                bad.append(f"{name}: CRC {info.CRC:08X}, expected {crc:08X}")
        return bad

    def vrom(self):
        """The video ROM as 16M little-endian 32-bit words."""
        if self._vrom is None:
            img = bytearray(64 << 20)
            for n, (name, crc) in enumerate(D2_VROM_CHIPS):
                d = self.member(name, crc)
                img[2 * n::32] = d[0::2]
                img[2 * n + 1::32] = d[1::2]
            w = array.array("I")
            w.frombytes(bytes(img))
            if sys.byteorder != "little":
                w.byteswap()
            self._vrom = w
        return self._vrom

    def bank(self, n):
        """Banked CROM bank n (0-3, CROM0) in the PowerPC's byte order."""
        if n not in self._banks:
            if not 0 <= n < 4:
                raise RomError(f"bank {n}: only CROM0 (banks 0-3) is read")
            img = bytearray(32 << 20)
            for k, (name, crc) in enumerate(D2_CROM0_CHIPS):
                d = self.member(name, crc)
                img[2 * k::8] = d[1::2]
                img[2 * k + 1::8] = d[0::2]
            for b in range(4):
                self._banks[b] = bytes(img[b * BANK:(b + 1) * BANK])
        return self._banks[n]


# ----------------------------------------------------------------------------------------------
# Model 3 polygons (Real3D Pro-1000 polygon format)

SHARED_COUNT = [0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4]


def s24(v):
    """The signed 24-bit value in the top bits of a vertex word."""
    v >>= 8
    return v - (1 << 24) if v & 0x800000 else v


def s8(v):
    v &= 0xFF
    return v - 256 if v & 0x80 else v


class Poly:
    """One arcade polygon with its 3 or 4 vertices resolved (shared ones taken from the previous
    polygon, as the Real3D does): vertices are (x, y, z, nx, ny, nz, u16, v16) in model space, the
    normals the per-vertex int8 ones of smooth-shaded polygons."""
    __slots__ = ("h", "v")

    def __init__(self, h, v):
        self.h, self.v = h, v

    @property
    def textured(self):
        return bool(self.h[6] & 0x400)

    @property
    def translucent(self):
        return not (self.h[6] & 0x800000)

    @property
    def alpha_test(self):
        return bool(self.h[6] & 0x80000000)

    @property
    def double_sided(self):
        return bool(self.h[1] & 0x10)

    @property
    def smooth(self):
        return bool(self.h[1] & 0x08)

    @property
    def face_normal(self):
        return tuple(s24(self.h[k]) / 4194304.0 for k in (1, 2, 3))      # 2.22 fixed point

    @property
    def colour(self):
        """RGB of a polygon with its own colour (else None: a colour-table index)."""
        if self.h[1] & 2:
            return (self.h[4] >> 24, (self.h[4] >> 16) & 0xFF, (self.h[4] >> 8) & 0xFF)
        return None

    def texture(self):
        """(page, x, y, width, height, format, uv scale, mirror bits) of a textured polygon."""
        h = self.h
        w = 32 << ((h[3] >> 3) & 7)
        ht = 32 << (h[3] & 7)
        x = 32 * (((h[4] & 0x1F) << 1) | ((h[5] >> 7) & 1))
        y = 32 * (h[5] & 0x1F)
        page = (h[4] >> 6) & 1
        fmt = (h[6] >> 7) & 7
        if fmt in (1, 2, 3, 4) and self.alpha_test:
            fmt += 7                          # contour processing drops the 4-bit alpha (formats 8-11)
        return page, x, y, w, ht, fmt, (1.0 if h[1] & 0x40 else 0.125), h[2] & 3


def parse_model(words, addr, limit=60.0, max_polys=20000):
    """The polygons of the model at video-ROM word `addr`."""
    out = []
    prev = [None] * 4
    p = addr
    first = True
    n = len(words)
    while True:
        if p + 7 > n:
            raise RomError(f"model {addr:#x}: runs past the end of the video ROM")
        h = [words[p + k] for k in range(7)]
        if h[6] == 0:
            raise RomError(f"model {addr:#x}: polygon at {p:#x} has an empty header word 6")
        nv = 4 if h[0] & 0x40 else 3
        ns = SHARED_COUNT[h[0] & 0xF]
        if (first and ns) or ns > nv:
            raise RomError(f"model {addr:#x}: polygon at {p:#x} shares {ns} vertices")
        cur = []
        for i in range(4):
            if h[0] & (1 << i):
                if prev[i] is None:
                    raise RomError(f"model {addr:#x}: polygon at {p:#x} shares a vertex that does not exist")
                cur.append(prev[i])
        q = p + 7
        for k in range(nv - ns):
            x, y, z, t = (words[q + 4 * k + j] for j in range(4))
            fx, fy, fz = s24(x) / 2048.0, s24(y) / 2048.0, s24(z) / 2048.0      # 13.11 fixed point
            if max(abs(fx), abs(fy), abs(fz)) > limit:
                raise RomError(f"model {addr:#x}: vertex out of range at {q + 4 * k:#x}")
            cur.append((fx, fy, fz, s8(x) / 127.0, s8(y) / 127.0, s8(z) / 127.0, t >> 16, t & 0xFFFF))
        cur = cur[:nv]
        out.append(Poly(h, cur))
        while len(cur) < 4:
            cur.append(cur[-1])
        prev = cur
        p = q + 4 * (nv - ns)
        first = False
        if h[1] & 4:                          # last polygon of the model
            return out
        if len(out) > max_polys:
            raise RomError(f"model {addr:#x}: no last-polygon flag")


# ----------------------------------------------------------------------------------------------
# Scene nodes (the program's culling-node image, bank 0)

class Nodes:
    """The culling-node image: node address a at byte base + 4 * a of `bank0`; model pointers masked to
    the video ROM's words (Scud Race's 32 MB image is addressed from word 0x800000; Daytona USA 2's 64 MB
    one uses all 24 bits)."""

    def __init__(self, bank0, base=NODE_BASE, vmask=VROM_WORDS - 1):
        self.b = bank0
        self.base, self.vmask = base, vmask

    @classmethod
    def of(cls, rom):
        return cls(rom.bank(0), getattr(rom, "node_base", NODE_BASE), getattr(rom, "vrom_mask", VROM_WORDS - 1))

    def node(self, addr):
        o = self.base + addr * 4
        if o < 0 or o + 40 > len(self.b):
            raise RomError(f"culling node {addr:#x} is outside the node image")
        return list(struct.unpack_from("<10I", self.b, o))

    @staticmethod
    def f32(v):
        return struct.unpack("<f", struct.pack("<I", v))[0]

    def group_models(self, addr):
        """[(video-ROM word address, translation)] of a lamp group node's model children (one level:
        the group's translation plus each child's)."""
        n = self.node(addr)
        gt = tuple(self.f32(n[k]) for k in (4, 5, 6)) if n[0] & 0x10 else (0.0, 0.0, 0.0)
        out = []
        k = n[7] & 0xFFFFFF
        while k:
            c = self.node(k)
            ct = tuple(self.f32(c[i]) for i in (4, 5, 6)) if c[0] & 0x10 else (0.0, 0.0, 0.0)
            child = c[7] & 0x7FFFFFF
            if not child & 0x1000000:
                raise RomError(f"lamp group {addr:#x}: child {k:#x} is not a model")
            out.append(((child & 0xFFFFFF) & self.vmask, tuple(gt[i] + ct[i] for i in range(3))))
            sib = c[8] & 0x1FFFFFF
            if not sib or sib & 0x1000000 or len(out) > 32:
                break
            k = sib & 0xFFFFFF
        return out

    def models(self, root):
        """[(video-ROM word address, (tx, ty, tz), node address)] of every model under `root`: the
        node's child and its children's sibling chains, translations summed (the McLaren's nodes
        carry translations only, no matrices or texture offsets; anything else is refused)."""
        out = []

        def walk(addr, t, follow):
            seen = 0
            while addr:
                seen += 1
                if seen > 4096:
                    raise RomError("node loop")
                n = self.node(addr)
                if n[0] & 0x08 or (n[3] & 0xFFF) or (n[2] & 0x8000) or (n[1] & 1):
                    raise RomError(f"node {addr:#x}: LOD table, matrix, texture offset or scale (not handled)")
                tr = tuple(self.f32(n[k]) for k in (4, 5, 6)) if n[0] & 0x10 else (0.0, 0.0, 0.0)
                tt = (t[0] + tr[0], t[1] + tr[1], t[2] + tr[2])
                child = n[7] & 0x7FFFFFF
                if child & 0x1000000:
                    out.append(((child & 0xFFFFFF) & self.vmask, tt, addr))
                elif child:
                    walk(child & 0xFFFFFF, tt, True)
                sib = n[8] & 0x1FFFFFF
                if not follow or not sib or sib & 0x1000000:
                    break
                addr = sib & 0xFFFFFF
        walk(root, (0.0, 0.0, 0.0), False)
        return out


# ----------------------------------------------------------------------------------------------
# Textures

def lzss(src, start, length, want):
    """LZSS (4 KB ring starting at 0xFEE, flag byte LSB first, 12-bit position / 4-bit length + 3)
    as the CROM program's decompressor; stops after `want` bytes."""
    out = bytearray()
    ring = bytearray(4096)
    r = 0xFEE
    i, end = start, start + length
    flags = 0
    while i < end and len(out) < want:
        flags >>= 1
        if not flags & 0x100:
            flags = src[i] | 0xFF00
            i += 1
            if i >= end:
                break
        if flags & 1:
            c = src[i]
            i += 1
            out.append(c)
            ring[r] = c
            r = (r + 1) & 0xFFF
        else:
            if i + 1 >= end:
                break
            a, b = src[i], src[i + 1]
            i += 2
            pos = a | ((b & 0xF0) << 4)
            for k in range((b & 0x0F) + 3):
                c = ring[(pos + k) & 0xFFF]
                out.append(c)
                ring[r] = c
                r = (r + 1) & 0xFFF
    return bytes(out)


# Real3D texel order inside an 8x8 tile of an upload (pairs swapped within 32-bit words)
DECODE8X8 = [1, 0, 5, 4, 9, 8, 13, 12, 3, 2, 7, 6, 11, 10, 15, 14, 17, 16, 21, 20, 25, 24, 29, 28,
             19, 18, 23, 22, 27, 26, 31, 30, 33, 32, 37, 36, 41, 40, 45, 44, 35, 34, 39, 38, 43, 42, 47, 46,
             49, 48, 53, 52, 57, 56, 61, 60, 51, 50, 55, 54, 59, 58, 63, 62]
# The same order for a tile stored as big-endian 16-bit texels (Daytona USA 2's raw records).  The table
# above is Supermodel's decode8x8, indexing the 32-bit FIFO words read as little-endian halves, so the two
# texels of each word come low half first; in a big-endian stream they come high half first: index ^ 1.
# The first Daytona USA 2 build used the table unchanged: neighbouring texel columns swapped in pairs,
# which drew every edge as a comb (the player's garage shot)
DECODE8X8_BE = [d ^ 1 for d in DECODE8X8]


def texture_groups(bank0):
    """{group: [(pointer, header)]} of the texture group table."""
    idx = struct.unpack_from(">16I", bank0, GROUP_TABLE)
    out = {}
    for g, start in enumerate(idx):
        if g and start == 0:
            break
        p = GROUP_TABLE + 64 + start * 4
        ents = []
        while True:
            ptr, hdr, size = struct.unpack_from(">3I", bank0, p)
            if ptr == 0xFFFFFFFF:
                break
            ents.append((ptr, hdr, size))
            p += 12
        out[g] = ents
    return out


class Sheet:
    """Texture RAM: two 2048 x 1024 pages of 16-bit texels."""

    def __init__(self):
        self.t = array.array("H", bytes(2 * 2 * 1024 * 2048))
        self.filled = set()

    def upload_group(self, rom, group, bank, only=None):
        ents = texture_groups(rom.bank(0))[group]
        src = rom.bank(bank)
        for ptr, hdr, size in ents:
            x, y = 32 * (hdr & 0x3F), 32 * ((hdr >> 7) & 0x1F)
            page = (hdr >> 20) & 1
            w, h = 32 << ((hdr >> 14) & 7), 32 << ((hdr >> 17) & 7)
            if (hdr >> 24) > 1 or not (hdr >> 23) & 1 or (w, h) != (256, 256):
                raise RomError(f"group {group}: texture header {hdr:08X} is not a 16-bit 256x256 tile")
            if only is not None and (page, x, y) not in only:
                continue
            off = ptr & 0x7FFFFF
            kind, length = struct.unpack_from(">2I", src, off)
            if kind != 2:
                raise RomError(f"group {group}: record at bank {bank} {off:#x} is not LZSS (type {kind})")
            data = lzss(src, off + 16, length, 131072)[:131072]
            if len(data) < 131072:
                raise RomError(f"group {group}: tile ({page}, {x}, {y}) decompresses short")
            tex = array.array("H")
            tex.frombytes(data)                    # texels little-endian as the Real3D reads the FIFO
            if sys.byteorder != "little":
                tex.byteswap()
            k = 0
            t = self.t
            for ty in range(0, 256, 8):
                for tx in range(0, 256, 8):
                    base = page * 2048 * 1024 + (y + ty) * 2048 + x + tx
                    for j in range(64):
                        t[base + (j >> 3) * 2048 + (j & 7)] = tex[k + DECODE8X8[j]]
                    k += 64
            self.filled.add((page, x, y))

    def upload_raw_group(self, rom, group, bank):
        """Daytona USA 2: texture group `group` of the table at D2_TEXTURE_TABLE, its records read from
        banked CROM bank `bank` (the program picks the bank: groups 7-10 share one list of pointers, the
        four player teams' livery banks 3 / 7 / 9 / 12 hold a record at each) [V: every record's own header
        word matches the table's].  Raw 256 x 256 tiles, big-endian texels."""
        tb, toff = D2_TEXTURE_TABLE
        t0 = rom.bank(tb)
        idx = struct.unpack_from(">16I", t0, toff)
        p = toff + 64 + idx[group] * 4
        src = rom.bank(bank)
        t = self.t
        while True:
            ptr, hdr, size = struct.unpack_from(">3I", t0, p)
            if ptr == 0xFFFFFFFF:
                break
            p += 12
            x, y = 32 * (hdr & 0x3F), 32 * ((hdr >> 7) & 0x1F)
            page = (hdr >> 20) & 1
            if (hdr >> 24) > 1 or not (hdr >> 23) & 1 or ((hdr >> 14) & 7, (hdr >> 17) & 7) != (3, 3):
                raise RomError(f"group {group}: texture header {hdr:08X} is not a 16-bit 256x256 tile")
            off = ptr & 0x7FFFFF
            if struct.unpack_from(">2I", src, off - 8) != (D2_RECORD_SIZE, hdr):
                raise RomError(f"group {group}: no record for header {hdr:08X} at bank {bank} {off:#x}")
            tex = array.array("H")
            tex.frombytes(src[off:off + 131072])
            if sys.byteorder == "little":
                tex.byteswap()                    # big-endian texels (Scud's LZSS tiles are little-endian)
            k = 0
            for ty in range(0, 256, 8):
                for tx in range(0, 256, 8):
                    base = page * 2048 * 1024 + (y + ty) * 2048 + x + tx
                    for j in range(64):
                        t[base + (j >> 3) * 2048 + (j & 7)] = tex[k + DECODE8X8_BE[j]]
                    k += 64
            self.filled.add((page, x, y))

    def copy(self, page, sx, sy, dx, dy, w, h):
        """Texels (sx, sy, w x h) copied to (dx, dy) on the same page."""
        t = self.t
        for j in range(h):
            s = page * 2048 * 1024 + (sy + j) * 2048 + sx
            d = page * 2048 * 1024 + (dy + j) * 2048 + dx
            t[d:d + w] = t[s:s + w]

    def texel(self, page, x, y):
        return self.t[page * 2048 * 1024 + (y & 1023) * 2048 + (x & 2047)]


def texel_rgba(v, fmt):
    """One 16-bit texel in a Real3D texture format -> (r, g, b, a) bytes."""
    if fmt == 0:                                   # T1RGB5 (bit 15 = transparent)
        return (((v >> 10) & 31) * 255 // 31, ((v >> 5) & 31) * 255 // 31, (v & 31) * 255 // 31,
                0 if v & 0x8000 else 255)
    if fmt in (1, 2, 3, 4):                        # 4-bit luminance + 4-bit alpha
        lo, hi = {1: (0, 4), 2: (4, 0), 3: (8, 12), 4: (12, 8)}[fmt]
        lum, a = ((v >> lo) & 15) * 17, ((v >> hi) & 15) * 17
        return (lum, lum, lum, a)
    if fmt in (5, 6):                              # 8-bit luminance, 255 = transparent
        lum = (v >> (0 if fmt == 5 else 8)) & 0xFF
        return (lum, lum, lum, 0 if lum == 255 else 255)
    if fmt == 7:                                   # RGBA4
        return (((v >> 12) & 15) * 17, ((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17)
    sh = {8: 0, 9: 4, 10: 8, 11: 12}[fmt]          # 4-bit luminance, 15 = transparent
    lum = ((v >> sh) & 15) * 17
    return (lum, lum, lum, 0 if lum == 255 else 255)


# ----------------------------------------------------------------------------------------------
# The arcade cars (addresses from the project's own scan and node walk)

ARCADE = {
    "scud_mclaren": {
        "game": "Scud Race",
        "title": "McLaren F1 GTR (Gulf, BPR #1)",
        # build --upscale mixed: the orange indicator lens (page 1 (256, 384), 128 x 32, shared by three
        # cars) passes the pattern test on its dither; it is a lamp, not a mesh
        "upscale_override": {"1:256:384": "anime"},
        # The race car's scene nodes (bank 0 node image): 0x374AA = full detail (body 0x95BDDD, 428
        # polygons, and 52 more models with translations: lights, wing, decals, the interior tub and
        # seat); 0x37702 = the second level (body 0x95F563, 265 polygons).  Found from the body's model
        # address in the node image; the flat list of object nodes 0x37478..0x3790A of the program's
        # object table (bank 0 0x101000) holds both [V].
        "lod0": 0x374AA,
        "lod1": 0x37702,
        # Arcade model space is FM4's (x right, y up, front at -z) [V: "Gulf" and the race numbers read
        # the right way round, headlights at -z].  The arcade body's wheel arches (side view, 1 cm grid)
        # centre at z -1.15 and +1.615, 0.30 above its ground; the donor's wheels (CarPartPositions 5-8)
        # at z -1.300 / +1.412, hubs 0.24 / 0.26: the arches' midpoint onto the donor's axles' midpoint,
        # and 5 cm down (2-4 cm clearance over the donor's 0.32 / 0.35 m tyres).
        "offset": (0.0, -0.05, -0.177),
        # Texture uploads: group 6 (bank 5) = the cars' page-1 tiles; page 1's tile (0, 0) comes with
        # each track's group (group 0, bank 2).  Bank per group: each group's first record decompresses
        # and its length + 16 is its second record's pointer [V].
        "groups": [(6, 5, None), (0, 2, [(1, 0, 0)])],
        "arcade_wheelbase": 2.765,
        # The race wheels: four sets of four models (left / right, front / rear; 114 and 28 polygons),
        # one per car, told apart by their rim texture (page 1 at (0 | 128, 256 | 384), RGBA4 with the gaps
        # between the spokes transparent).  The McLaren's is the 5-spoke (0, 384) set: the car-select
        # data puts that set's wheels beside the McLaren body (0x863AAF next to 0x865666).  The rear-left
        # model of each level serves all four corners, as FM4 draws one wheel model, mirrored for the
        # right side and sized per axle from the tyre sizes.
        "wheel_hi": 0x38CAAC,
        "wheel_lo": 0x388D20,
        # The rims are the silver texture tinted by colour-table entry 0x86 (their 50 polygons; nothing
        # else in the car uses the table). The program fills the table at run time and no table of it
        # was found in the CROM data, so the colour is taken from arcade footage of the car (the
        # player's reference, Gulf-orange rims, average lit rim pixel 180, 85, 54 over the silver).
        "colour_table": {0x86: (255, 125, 70)},
        # The announcer's call when the car is picked (for the unlock step; not used yet): SCSP sample
        # ROM, 8-bit signed PCM, mono, 22050 Hz; clips played back to back (start, about-length in s;
        # the exact end is the sample data's own end, found when extracting).
        "voice": [("mpr-19671.24", 0x000300, 1.46)],          # "McLaren F1!"
    },
    # The other three player cars. Each car's race node tree was found from its body: the video
    # ROM's car-sized models (a sequential scan of the polygon chains), each referenced by exactly
    # one culling node (child = body | 0x1000000), whose parent (the node 10 words before it,
    # child = that node) is the root; the second level's body (the next car-sized model with the
    # same textures) gives the second root the same way. Every node under them carries a
    # translation only [V: the walk refuses anything else]. Told apart by drawing them straight
    # from the ROM: the yellow #23 elf / Chicco d'Oro 911 GT2, the blue and yellow #28 IGOL F40,
    # the white and blue #31 Cica Viper GTS-R. Wheel sets: the car-select scene lists each car's
    # models in one block (bank 0 nodes 0x33436, 0x334CC, 0x335BC, 0x336AC: the select-screen
    # wheels, then the body); its wheels' rim texture names the race set: McLaren (0, 384) [as
    # above], F40 (0, 256), 911 (128, 384), Viper (128, 256). The race sets lie at video-ROM words
    # 0x38A12C.. (detailed, 113-135 polygons) and 0x3881EC.. (28 polygons), four models each
    # (front left / right, rear left / right); the rear-left of each level is the one used, as for
    # the McLaren. None of these three rims uses the colour table. Placement (offset, scale): the
    # arcade arches measured from the outer skin's side silhouette (the lower edge more than 0.25
    # above the ground, 1 cm steps; the McLaren measures -1.139 / +1.601, within 1.5 cm of its
    # hand measurement); the arches' midpoint onto the donor's axles' midpoint, the body as low as
    # leaves 2 cm between each arch top and the donor's tyre (the McLaren's front gap is 2.8 cm).
    # Where the arcade wheelbase is much longer than the donor's, the car is scaled uniformly so
    # the wheels sit at most 3.5 cm off their arch centres (the McLaren: 1.4 cm).
    "scud_porsche": {
        "game": "Scud Race",
        "title": "Porsche 911 GT2 (elf / Chicco d'Oro, BPR #23)",
        # build --upscale mixed: the orange indicator lens (1 (256, 384)) and the rear light bar (1 (256,
        # 320), 128 x 32) pass the pattern test on their dither and ribbing; lamps, not meshes.  The nose
        # (1 (384, 128), 128 x 128) has the bumper's mesh grilles painted in, and transparent texels
        # (a decal, outside the pattern test): the upscaler smeared the mesh into diagonal streaks
        "upscale_override": {"1:256:384": "anime", "1:256:320": "anime", "1:384:128": "nearest"},
        # roots 0x40EC2 (body 0x9DED1F, 475 polygons, 76 more models) / 0x410CA (body 0x9E2885, 264)
        "lod0": 0x40EC2,
        "lod1": 0x410CA,
        # arches at z -1.063 / +1.297 (wheelbase 2.360), tops 0.637 / 0.671; donor axles z -1.174 / +1.070
        # (2.244): scale 0.98 (wheelbase 2.313, 3.4 cm a side; length 4.10 m), then down 9.1 cm, back 16.7 cm
        "scale": 0.98,
        "offset": (0.0, -0.0912, -0.1670),
        "groups": [(6, 5, None), (0, 2, [(1, 0, 0)])],
        "arcade_wheelbase": 2.360,
        "wheel_hi": 0x38E8A6,
        "wheel_lo": 0x3894AC,
        # The rear light bar (models 0x1E1885, second level 0x1E4CBE: 11 polygons each)
        # runs to x 0.416 and its end pieces start at x 0.556: a 14 cm gap each side with
        # nothing behind it, through which the rear tyres showed. The arcade shows red
        # light there (the player's arcade still): a quad joins the two edges each side.
        # Right: polygon 10's x 0.416 edge to polygon 3's x 0.556 edge; left: polygon 4's
        # to polygon 8's. In the bar's own red: the bar polygons' texture (page 1 (256,
        # 320), 128 x 32: plain red over its left 60 %, then the white reverse lamp and
        # the dark rim, the part the bar polygons use) at u 0.25-0.35 of the bar's tile,
        # full height (raw coordinates: 1024 a tile across, 256 down; the bar's tile 33 x
        # 126). The end piece's edge, used first, is amber and showed yellow in game.
        "bridges": {m: [(10, [((10, 2), (34048.0, 32511.0)), ((10, 3), (34048.0, 32256.0)),
                              ((3, 2), (34150.0, 32256.0)), ((3, 3), (34150.0, 32511.0))]),
                        (4, [((4, 0), (34048.0, 32256.0)), ((4, 3), (34048.0, 32511.0)),
                             ((8, 1), (34150.0, 32511.0)), ((8, 2), (34150.0, 32256.0))])]
                    for m in (0x1E1885, 0x1E4CBE)},
        # "Porsche 911!": the audition clip at 0xD5200 (2.62 s) begins with another word (0.85 s, then a
        # 256-byte gap at 0xD9B00), then two identical 0.2 s bursts (0xD9C80 and 0xDAE80, the same samples
        # 0x1180 bytes apart) fading out to a gap at 0xDD000; "Porsche
        # 911" follows from 0xDD100.
        "voice": [("mpr-19671.24", 0x0DD100, 1.15)],
    },
    "scud_ferrari": {
        "game": "Scud Race",
        "title": "Ferrari F40 GTE (IGOL, BPR #28)",
        # roots 0x34518 (body 0x8E71E3, 555 polygons) / 0x3470C (body 0x8EA8B1, 312)
        "lod0": 0x34518,
        "lod1": 0x3470C,
        # arches at z -1.159 / +1.421 (2.580), tops 0.617 / 0.684; donor axles z -1.110 / +1.323 (2.432):
        # scale 0.97 (wheelbase 2.503, 3.5 cm a side; length 4.35 m, the real F40's 4.36), down 4.1 cm,
        # back 2.1 cm
        "scale": 0.97,
        "offset": (0.0, -0.0409, -0.0206),
        "groups": [(6, 5, None), (0, 2, [(1, 0, 0)])],
        "arcade_wheelbase": 2.580,
        "wheel_hi": 0x38AEF2,
        "wheel_lo": 0x3885A8,
        # The mirror heads (models 0xE941D / 0xE97B9, second level 0xECD09 /
        # 0xECC5A) sit on the side windows as in the arcade (a stalk to the door,
        # tried first, looked odd). Their inner corners stood 3-4 mm off the glass
        # and its frame bar: each head moves 5 mm inward so it just meets them.
        "nudge": {0xE941D: (-0.005, 0.0, 0.0), 0xECD09: (-0.005, 0.0, 0.0),
                  0xE97B9: (0.005, 0.0, 0.0), 0xECC5A: (0.005, 0.0, 0.0)},
        # build --upscale mixed: the chrome bar (page 1 (640, 832), 32 x 32: a vertical gradient tiled
        # into a 64 x 32 strip) passes the pattern test on its band edges; it is no mesh, so it goes
        # through the upscaler as the other parts
        "upscale_override": {"1:640:832": "anime"},
        # The arcade shows five rear lamps in a race (the frame): the orange round
        # lamps at x +-0.745 (nodes 0x34676 / 0x34680), the red fog rectangle at -0.368 (0x346F8) and two
        # red round lamps at +-0.558.  The red pair is not in the car's node trees: the program draws it
        # at run time from lamp groups in the node image (one block, 0x455xx-0x45Bxx, every car's): the
        # F40's normal state 0x45586 (models 0x29C6C0 / 0x29C7A2, red texture page 1 (384, 384), colour
        # 178; its lit state 0x455A4 is the same at 255 plus flare sprites).  FM4's taillight glow sits
        # on them (lamps 2 / 3 at x +-0.543).
        "runtime_lamps": [(0x34518, 0x45586), (0x3470C, 0x45586)],
        "voice": [("mpr-19670.22", 0x1CE800, 0.82), ("mpr-19670.22", 0x1CC200, 0.35)],   # "Ferrari F" + "40"
    },
    "scud_viper": {
        "game": "Scud Race",
        "title": "Dodge Viper GTS-R (Cica, BPR #31)",
        # build --upscale mixed: the orange indicator lens (1 (256, 384)) and the white / blue stripe
        # strip (1 (0, 512), 64 x 32: two bands, its gradient shading repeats) pass the pattern test;
        # neither is a mesh
        "upscale_override": {"1:256:384": "anime", "1:0:512": "anime"},
        # roots 0x44718 (body 0xA7BCBE, 544 polygons) / 0x44970 (body 0xA7F6DA, 355)
        "lod0": 0x44718,
        "lod1": 0x44970,
        # arches at z -1.222 / +1.223 (2.445), tops 0.664 / 0.684; donor axles z -1.276 / +1.168 (2.443):
        # no scale, down 12.0 cm, back 5.5 cm
        "offset": (0.0, -0.1200, -0.0545),
        "groups": [(6, 5, None), (0, 2, [(1, 0, 0)])],
        "arcade_wheelbase": 2.445,
        "wheel_hi": 0x390936,
        "wheel_lo": 0x389C40,
        # The tail lamps (their
        # arcade frame: a big red oval with an amber part each side) are drawn at run time: lamp group
        # 0x458B0 (models 0x2A01C9 / 0x2A0251 at x +-0.616, y 0.657, z 2.16; texture page 1 (256, 256),
        # colour 135, the normal state; 0x458CE is the lit state at 255), 0x458EC for the second level.
        "runtime_lamps": [(0x44718, 0x458B0), (0x44970, 0x458EC)],
        "voice": [("mpr-19671.24", 0x377D00, 0.87)],          # "Dodge Viper!"
    },
    # Daytona USA (Sega Model 2; model2car.py reads it).  Parts are object records in the main data (word
    # address, texture points, headers, polygon count; model2car.record).  The player car's block of
    # records (main data 0x846A04..0x846E00, objects 0x15ACED..0x161CB0) holds the driver, the in-car
    # steering wheel and dashboard, and four copies of the body: 0x15E28A / 0x15FF9D with one header
    # array (the red car with blue bonnet and roof, grey sills) and 0x15F18C / 0x160DAE with the other
    # (yellow bonnet and roof, black sills); 28 damaged copies (dented, asymmetric) come before them at
    # 0x5DA42.. [V: drawn straight from the ROM].  Each body is followed by a 23-polygon object, the
    # window bars.  The player car has no lower detail level of its own (the 144 / 103 / 91-polygon
    # cars at 0x80004.. are the rivals), so the 325-polygon body serves every FM4 LOD.
    "daytona_hornet": {
        "model2": True,
        "game": "Daytona USA",
        "title": "Hornet (red / blue)",
        "lod0": [0x846D88, 0x846D74],
        "lod1": [0x846D88, 0x846D74],
        # Model 2 space: x right, y up, front at +z (z is negated for FM4).  Arches (the black wheel
        # wells) centred at z +1.422 / -1.390 (wheelbase 2.812), tops y 0.71; donor axles z -1.527 /
        # +1.195 in FM4 model space (2.722): scale 0.97 (wheelbase 2.728), the arches' midpoint onto the
        # axles' midpoint (back 15.1 cm), down 13.2 cm: 2 cm between each arch top and the donor's tyre
        # (hub 0.194, radius 0.343)
        "scale": 0.97,
        "offset": (0.0, -0.132, -0.151),
        # the car's texture sheet (header word 2 bit 12): main data 0x500000 [V: the bodies, wheels and
        # driver all draw from it; its 1 MB block holds the Hornet logos, the wheels and the grille]
        "sheet_block": 0x500000,
        # Glass: the car's objects have none (the window object 0x15E199 holds the roll-cage bars over
        # each opening - luma table 0 - and a body-coloured trim layer - luma table 1 - whose texels
        # inside the openings are all transparent; no body polygon fills an opening [V]).  The arcade's
        # sky look in the windows is drawn at run time (probably a scrolling texture; not
        # traced).  FM4's own see-through glass in each opening, from the bar quads' shape, 5 mm inside
        # them, tinted light blue-grey at half opacity (FM4 reflects the real scene on it).
        "glass": {"record": 0x846D74, "luma": 0, "tint": (175, 195, 215), "opacity": 128},
        "arcade_wheelbase": 2.812,
        # the race wheels: records 0x843A98 (object 0xD9EC9, 255 polygons, the 8-spoke rim) and
        # 0x8439A8 (0xD7B13, 38 polygons); left-hand ones (x -0.40..0, the rim face at -x), axle
        # at the origin, 0.74 m across [V: a scan of every record for wheel-shaped objects; the
        # right-hand twins follow each]. The 255-polygon wheel is round (a 30-sided tyre, its
        # tread untextured colour 49); the 38-polygon one is an octagon with a textured tread
        # (page 1 (640, 128), texels 3-4 of a dark ramp) and its own rim picture (704, 128): the
        # wheel of the arcade frame (an octagonal tyre with a speckled grey tread). So the
        # octagon serves every FM4 LOD. Its corners are sized to the donor's tyre radius: with a
        # flat facing down the tyre stands 2.6 cm clear of the ground (as in the arcade)
        "wheel_hi": 0x8439A8,
        "wheel_lo": 0x8439A8,
        # The wheel's lighting (wheel folder shadersettings.xml, <inner_rim>
        # MinDiffuse): with UseDiffuseInsteadOfSH 1 the brake-disc shader lights the
        # wheel by max(half-Lambert squared, MinDiffuse) in white, with no shadow or
        # sun colour (pixel shader AB9B, its constants c81 / c82). At MinDiffuse 1 (the
        # Scud cars) every facet is fully lit: on the Hornet's shaded side the tyre
        # came out at about 3.5 times the body's brightness ratio, light grey. At 0.25
        # the facets turned from the sun drop to a quarter, so the octagon's facets
        # read as the arcade's flat-shaded ones, and on the shaded side the tread came
        # out at 24 against the body red's 73 (the ROM's colours: 61 against 230);
        # FM4's defaults (0 / 0) drew the wheel near black there, 8 against 73
        "wheel_min_diffuse": 0.25,
        # The donor's track (1.71 / 1.76 m) is far wider than the arcade body's
        # (about 1.33): its tyres stood 16.3 / 19.2 cm outside the body, the arcade's
        # sit flush at the front and about 2.6 cm out at the rear. The drawn wheel
        # moves 16.5 cm inboard inside its own model: front flush, rear 2.7 cm out,
        # as the arcade. Drawn only: the physics keep the Monte Carlo's track.
        "wheel_inset": 0.165,
        # Decals over panels that bend out of their plane (body up to 15 mm above the bonnet's left
        # emblem piece, 8 mm above the left sticker block's lower half, 9.5 mm above the rear quarters'
        # HORNET) are raised onto the body (conform_decals; the board draws them over the panels by
        # their sort coefficient, FM4 by depth)
        "decal_conform": True,
        # The driving position moved 9 cm inboard and 8 cm down (build: CarPartPositions 4 / 9, the
        # hands target, the steering wheel; the cockpit eye moves with it).  The Monte Carlo's eye sits
        # at x -0.452, y 0.977: on the Hornet's sloping left side (the window net's plane, 5.8 cm out
        # from the eye at eye height) and 11 cm under its roof (y 1.09), so the helmet stood out through
        # the net and the roof.  Moved, a helmet of 0.14 m radius centred 3 cm
        # above and 6 cm behind the eye clears the side and the roof by about 1 cm [I: FM4's driver is
        # not drawn offline; to be checked in game]
        "driver_shift": (0.09, -0.08),
        # The painted body and its decals flat, as the arcade draws them: no clear-coat reflection of
        # the environment.
        # FM4's own matte cars do it the same way, per material in the car's shader settings (the
        # Reventon's and Sesto Elemento's FresnelScalar 0; MATTE_SHADER_SETTINGS); the glass keeps its
        # reflections.
        "matte": True,
        # The cockpit file: the arcade's own in-car view model (chosen after
        # earlier attempts' body-seen-from-inside cockpit: dark slabs, no dashboard or floor).  Main data
        # holds it as object records of 170 polygons in its own space, which is the body's (its cowl
        # 4 cm under the body's, the same length to 27 cm): a dashboard with gauges (page 1
        # (1024, 0) / (1152, 0)), side walls to the beltline, its own steeper, narrower bonnet with the
        # emblem, no roof or pillars.  Daytona USA swaps in damaged variants [V: per point, the variants
        # differ only at the front corners and the nose]: 0x846E3C (left front corner 13 cm short; the
        # first render), 0x846E50
        # (right corner), 0x846E64 (both corners and the nose 10 cm short); 0x845C44 has both corners
        # and the nose at full length, and is the red / blue scheme's (0x845C58 the yellow one's).
        # The record table at main data 0x81E388 lists it with the bodies and windows.  The body records
        # in use (0x846D88, 0x846D74) are clean: the four body records are one geometry, mirror-symmetric
        # to 1 cm; the damaged bodies are separate objects (0x5DA42..).
        "cockpit_model": 0x845C44,
        # No steering wheel in the cockpit view (the arcade's in-car view has none
        # in front of the dashboard). The eye sits 10 cm ahead of the wheel's plane
        # (registry camera), so the driver's hands and arms, which FM4 still draws
        # at the wheel, are behind the camera; the outside driver is unchanged.
        "cockpit_hide_wheel": True,
        # The driver's hands 20 cm lower, as the Scorpio's (hands_drop there): the countdown's
        # in-car camera, at the shifted anchor, looks from 65 cm behind the grips and 23 cm above
        # them, the gloves at the frame's lower edge as on the Scorpio [V: offline, stand-in fists,
        # the cockpit file drawn from that camera: gone at pitches up to about 10 degrees down].
        # Applied after driver_shift. The hands steer at lap height, seen so from outside too.
        "hands_drop": 0.20,
        "groups": [],
    },
    # Daytona USA 2 (Model 3 Step 2.1, Daytona2Rom). The player car's node trees are in the
    # object list at node 0x7EDFB (bank 0): LOD0 root 0x80370 (body 0x9057A5, 593 polygons,
    # with the interior tub, seat, cage, dash and rear spoiler: 17 models), LOD1 0x80546 (body
    # 0x908A2F, 277), LOD2 0x806AE (0x90A3B7, 131); 0x80456 / 0x80604 point into polygon RAM
    # (the copies the program dents at run time), so the ROM trees are clean [V: LOD2
    # mirror-symmetric to 1.5 mm, LOD0 / LOD1 but for one 10 cm detail at the left-rear lower
    # corner, in both levels]. One model): each team's liveries are a texture bank (3 Scorpio,
    # 9 Phantom, 12 Chums Gum) uploaded through texture groups 7-10, and every one fits the
    # model's mapping [V: drawn straight from the ROM]. Each bank holds two schemes side by
    # side on page 1 (x 0-511 and 512-1023, y 256-511) and -; the model maps the 512-1023 one
    # and the program picks the scheme at run time (not traced; a culling node's texture
    # offset can do it). The player's arcade shot (red, SCORPIO and its script on the boot
    # lid, 41, a white and blue stripe, a black spoiler) is Scorpio's red scheme (x 0-511),
    # copied here into the mapped slot before group 0 (the common car textures: interior,
    # wheels, glass glint) overwrites x 0-511. Model space is FM4's (x right, y up, front at
    # -z) [V: the spoiler at +z, the bonnet's SCORPIO BATTERIES reads from the front].
    "daytona2_scorpio": {
        "rom": "daytona2",
        "game": "Daytona USA 2",
        "title": "Scorpio Plazma #41 (red)",
        "lod0": 0x80370,
        "lod1": 0x80546,
        "raw_textures": [("group", 7, 3), ("copy", 1, 0, 256, 512, 256, 512, 256), ("group", 0, 1)],
        # the glass (windscreen, rear and quarter windows: 5 translucent polygons at 16 of 32, page 1 (512,
        # 128) the sky glint, and 20 near-black frame polygons) is a model of its own in the object list,
        # node 0x8053C, in the car's space; not in the LOD trees
        "extra_nodes": [(0x80370, 0x8053C), (0x80546, 0x8053C),
                        # The rear window: node 0x80532, model 0x907E7C (4 translucent panes, 12
                        # near-black frame polygons), next to the windscreen's node and laid
                        # flat in its own space; the program stands it up with a matrix of its
                        # own (the node's words carry the translation only). Its outline is the
                        # body's rear window opening (0x9057A5's open edges) turned 29 degrees
                        # about x and moved (0, 1.209, 1.036): six outline corners within 0.5 mm
                        # [V: fitted, residual 0.5 mm]. Left out before (not in the LOD trees).
                        (0x80370, 0x80532, 29.0, (0.0, 1.209, 1.036)), (0x80546, 0x80532, 29.0, (0.0, 1.209, 1.036))],
        # Arches (the outer skin's side silhouette, lower edge more than 0.25 above the ground, 1 cm steps)
        # at z -1.420 / +1.350 (wheelbase 2.770), tops y 0.695; donor axles z -1.527 / +1.195 in FM4 model
        # space (2.722): scale 0.98 (wheelbase 2.715, the arches within 0.4 cm of the donor's axles), the
        # arches' midpoint onto the axles' midpoint (back 13.2 cm), down 12.4 cm: 2 cm between each arch
        # top and the donor's tyre (hub 0.194, radius 0.343)
        "scale": 0.98,
        "offset": (0.0, -0.124, -0.1317),
        "groups": [],
        "arcade_wheelbase": 2.770,
        # the race wheels are not in the car's tree (the program places them): object-list nodes
        # 0x8085C / 0x80866 / 0x80870 / 0x8087A, models 0x911E24 .. 0x9134F8 (124 polygons, 0.66 m across,
        # the rim and LITTLE-WING / COYOTE sidewalls on both faces, the same textures); 0x911E24 serves every
        # corner and LOD
        "wheel_hi": 0x911E24,
        "wheel_lo": 0x911E24,
        # the body's sides stand 0.912 m from the centreline at the arches (scaled), the donor's tyres'
        # outer faces at 1.004 / 1.030 (track 1.704 / 1.754, 305 mm tyres): 0.10 inboard leaves the front
        # tyre 0.8 cm inside the body and the rear 1.8 cm outside, as the arcade's wheels sit (drawn only)
        "wheel_inset": 0.10,
        # the tyre is near-black with yellow lettering: lit at least half (MinDiffuse 0.5) keeps the
        # lettering readable on the shaded side, between the Hornet's 0.25 and the Scud cars' 1.0
        "wheel_min_diffuse": 0.5,
        "decal_conform": True,
        # The sponsor block behind each front wheel (W Nature, UpperCut, Maelstrom, HANI,
        # CARTED, RAZORBACK LOAD) reads mirror-image on both sides in the ROM's own mapping.
        # The livery holds the block twice, page 1 (512, 384) and (640, 384), 128 x 128, the
        # two copies' layouts mirror images of each other with readable lettering; LOD0's 16
        # block polygons map them with u running toward the rear on the right (0x9057A5
        # polygons 449-455, 497) and toward the front on the left (397-403, 498): mirrored from
        # outside on both sides, the only textures on the body that are [V: the mapping's
        # handedness per texture; no header bit differs from the readable panels': mirror bits
        # 0, the same word 1 / 3 flags, odd tiles as the readable 512 x 320 stripe]. Each side
        # draws the other copy, flipped: the lettering reads correctly and every sticker stays
        # where the arcade puts it (UpperCut forward on both sides). The copies' background
        # (the yellow-to-red fade) runs top to bottom, the same in both. LOD1 draws the block
        # as a part of its own (model 0x909C42, 10 polygons), mapped the same way: flipped too.
        "flip_u": {(1, 512, 384, 128, 128): (640, 384), (1, 640, 384, 128, 128): (512, 384)},
        # no environment reflection, the arcade's sun highlight kept, the cockpit matte
        # (matte_highlight_shader_settings).  SpecularAmount the arcade's 38 / 63;
        # FM4's garage render shows no visible difference from 0.3 (studio light; the windscreen's
        # streak is the glass's own reflection)
        "matte": "highlight",
        "specular": 0.6,
        # The cockpit file: the arcade's in-car model (object-list node 0x8079E, model 0x90B8D5, 493
        # polygons: cage, dashboard with gauges, seat, floor, walls; the cabin only, in the car's space),
        # with the body's own panels facing the eye (the bonnet through the windscreen)
        "cockpit_model": 0x8079E,
        "cockpit_body_models": [0x9057A5],
        # The seat (page 1 (352, 320) 32 x 32, 74 faces, x -0.57..-0.14, its back at z 0.16..0.33) in _lod0
        # instead of the cockpit file: the countdown's in-car camera (COUNTDOWN_EYE_OFFSET, at z 0.62,
        # behind the seat's back, at the head of FM4's driver) saw the inside of its right wing as a dark
        # wedge from the roof to below the dashboard; the race eye, ahead of and
        # above the seat, never has it in view.  From outside (showroom, chase) it shows as before.
        "outside_only": {(1, 352, 320, 32, 32)},
        # The arcade seat sits about 30 cm ahead of the donor's driving position; the eye goes above it
        # (registry camera), 10 cm ahead of the donor's steering-wheel plane, so the driver's hands and
        # arms, which FM4 draws at that wheel, are behind the camera, and the donor's wheel is hidden as the
        # Hornet's (the arcade's own steering wheel, 0x80852, is placed by the program at run time)
        "cockpit_hide_wheel": True,
        # The driver's hands 20 cm lower. The countdown's in-car camera
        # (COUNTDOWN_EYE_OFFSET) looks from 65 cm behind the grips, 23 cm above them; the
        # gloves' tops showed 10 degrees below its axis, the frame's edge at 14.9 (FOV 29.8).
        # 20 cm lower they are out of the frame at the cut's pitches up to about 10 degrees
        # down: all of it but the first moments of its fade-in from black (the first key
        # looks 11 degrees down) [V: offline, stand-in fists at the F10's glove place, the
        # cockpit file drawn from that camera]. No FM4 data switch hides the driver for one
        # car. The hands steer an invisible wheel (the donor's is hidden, the body has none)
        # at lap height; the outside driver's hands move the same way (DriverHandsOffset aims
        # both). The race eye, 13 cm ahead of the grips, never sees them.
        "hands_drop": 0.20,
        # Dark backs cut to the inside of panels their own panel passes through (build_models): the
        # front wheel wells' front walls (0x90420E) reach through the bumper's and wings' sides, the roll
        # cage (0x904954) through the roof's front corners and the A-pillars; their backs showed as black
        # hairlines and specks (above TightRope, the line below JK, the
        # roof edge over the windscreen).  The arcade culls those backs.
        "clip_backs": True,
    },
}

# ----------------------------------------------------------------------------------------------
# The voices: each car's call when it is picked in Quick Race (its ARCADE "voice") and each
# game's call that confirms its unlock code ("SCUD RACE!"), found in the sample ROMs.
# FM4ever.exe plays them from the car's installed package (ARCADE_FOLDER): nothing
# of the ROM is in the exe or in git, the files come from the player's own ROM like the car.

# The sample ROMs the voices come from, per ROM set: member -> CRC-32 as the zip lists it [V].
VOICE_ROMS = {
    "scuda.zip": {"mpr-19670.22": 0xBD31CC06, "mpr-19671.24": 0x8E8526AB},
    "daytona.zip": {"mpr-16491.32": 0x89920903, "mpr-16494.5": 0x600E1D6C},
}
# Each unlock group's (registry "unlock") confirmation: the ROM set, its clips played back to back, and the
# rate.  A clip is (member, start, about length in s: Scud's SCSP clips, cut at their silence) or (member,
# start, exact length in bytes: a sample-table entry).
GAME_VOICE = {
    "scud": ("scuda.zip", [("mpr-19671.24", 0x19E700, 1.10)], 22050),       # "SCUD RACE!"
    # Daytona USA: 3 s of "Let's Go Away" (a drum fill, then the sung "DAY-TO-NAAA" over the band), rebuilt
    # from the song's notes (DAYTONA_SONG).  A player's own cut can still
    # replace it in their installed packages with `voices --voice-file`.
    "daytona": ("daytona.zip", [("mpr-16491.32", "song", None)], 44100),
}
VOICE_RATE = 22050          # SCSP 8-bit PCM at 22050 Hz
VOICE_PEAK = 26213          # each clip's peak in the 16-bit WAV (0.8 of full scale, as the audition files)
# The folder FM4ever.exe reads in an installed arcade car package: arcade.txt (the unlock group and car
# id) and the voices, call.wav (the car's call) and unlock.wav (its game's confirmation).
ARCADE_FOLDER = "FM4ever"


def voice_clip(data, start, seconds):
    """A clip of signed 8-bit PCM from `start`: up to the first 1024 quiet samples (|s| <= 3) in 256-byte
    blocks (the clips sit on 256-byte boundaries in the ROM, followed by silence) [V: the lengths of the
    player's audition files], at most twice the about-length."""
    end, quiet, p = start, 0, start
    limit = min(len(data), start + int(seconds * VOICE_RATE * 2) + 256)
    while p + 256 <= limit:
        if any(3 < b < 253 for b in data[p:p + 256]):         # |signed sample| > 3
            quiet, end = 0, p + 256
        else:
            quiet += 1
            if quiet >= 4:
                break
        p += 256
    s = [b - 256 if b > 127 else b for b in data[start:end]]
    peak = max((abs(v) for v in s), default=0) or 1
    return [int(round(v * VOICE_PEAK / peak)) for v in s]


def voice_phrase(data, start, length):
    """A sample-table entry: `length` bytes of signed 8-bit PCM from `start`, as they are."""
    return [b - 256 if b > 127 else b for b in data[start:start + length]]


# Daytona USA's call: 3 s of the song "Let's Go Away" as the arcade plays it - a drum fill,
# then the sung "DAY-TO-NAAA" over the band. The Model 1 sound board's 68000 program
# (epr-16720.7, word-swapped) plays its songs as MIDI-like streams into two MultiPCM chips;
# this is song 4 of its table at 0x2CD8 (command A0 01 04; streams from 0x9D68). Every note
# sounding in the span is listed below as the program writes it to chip A (whose ROM pair is
# mpr-16491.32 + mpr-16492.33; these samples all lie in mpr-16491.32, bank 1, so the table's
# addresses are its file offsets), from the program run in an emulator at song start [0.83
# spectral correlation over 11 s; the vocal's partials within 1-2 %]. The vocal: entries 44-47
# (DAY, TO, NA, AAA) in the centre, harmonies 48-55 left and right, each syllable again 0.12 s
# later (the song's echo). (key on s, key off s (song time), sample-table entry, pitch
#  registers 2 and 3, total level (0.375 dB steps), pan nibble (0 centre; 1-7 the left side 3 dB
#  down a step, 9-15 the right; 7 / 9 one side only), release time in s (full level to -96 dB; 0
#  = cut at key-off)). All these entries attack at once (15) and do not decay (0); the release
#  times follow from their release rate (8, or 15 = none) and the note's octave (key scaling 0).
DAYTONA_SONG = [
    (2.1911002, 5.4257594, 60, 0x00, 0x10, 34, 0, 0.6966434046),
    (2.3146932, 5.4361184, 60, 0x00, 0x10, 55, 0, 0.6966434046),
    (2.4393118, 5.5606238, 60, 0x00, 0x10, 62, 0, 0.6966434046),
    (4.8124288, 5.221326, 10, 0x00, 0x10, 23, 3, 0.0),
    (5.0621836, 5.4698716, 10, 0x00, 0x10, 23, 3, 0.0),
    (5.1865808, 5.5945106, 11, 0x00, 0x10, 11, 0, 0.0),
    (5.2487856, 5.6359622, 11, 0x00, 0x10, 12, 0, 0.0),
    (5.3111708, 5.7187878, 10, 0x00, 0x10, 23, 3, 0.0),
    (5.3119316, 5.7188326, 11, 0x00, 0x10, 13, 0, 0.0),
    (5.4369316, 5.4979866, 59, 0x00, 0x10, 34, 0, 0.6966434046),
    (5.4378344, 5.49909, 59, 0x00, 0x10, 62, 0, 0.6966434046),
    (5.4386272, 5.8434124, 11, 0x00, 0x10, 12, 0, 0.0),
    (5.5614066, 5.748316, 89, 0xF4, 0x01, 37, 0, 0.9291922005),
    (5.562249, 5.738864, 89, 0xF8, 0xF7, 42, 0, 1.3931435259),
    (5.563017, 5.7493466, 89, 0xF4, 0xF1, 44, 0, 1.3931435259),
    (5.5638594, 5.7468074, 89, 0xE8, 0xFA, 36, 0, 1.1150306405999997),
    (5.5647134, 5.8080928, 49, 0x00, 0x10, 34, 9, 0.6966434046),
    (5.5655174, 5.8090886, 44, 0x00, 0x10, 21, 0, 0.6966434046),
    (5.5663318, 5.8101432, 48, 0x00, 0x10, 34, 7, 0.6966434046),
    (5.5671926, 5.9676996, 10, 0x00, 0x10, 23, 3, 0.0),
    (5.5680278, 5.9677444, 11, 0x00, 0x10, 10, 0, 0.0),
    (5.6845402, 5.9313806, 44, 0x00, 0x10, 34, 0, 0.6966434046),
    (5.6854202, 6.0923862, 11, 0x00, 0x10, 10, 0, 0.0),
    (5.8108448, 5.9426696, 89, 0xE8, 0xFA, 46, 0, 1.1150306405999997),
    (5.8116872, 5.9323408, 89, 0xF8, 0xF7, 46, 0, 1.3931435259),
    (5.8125296, 5.9715026, 89, 0xF4, 0x01, 39, 0, 0.9291922005),
    (5.8133988, 6.259445, 89, 0xF4, 0xF1, 70, 0, 1.3931435259),
    (5.8141856, 6.055774, 51, 0x00, 0x10, 34, 9, 0.6966434046),
    (5.8149932, 6.0567642, 45, 0x00, 0x10, 21, 0, 0.6966434046),
    (5.8158892, 6.0578204, 50, 0x00, 0x10, 34, 7, 0.6966434046),
    (5.81675, 6.216392, 10, 0x00, 0x10, 23, 3, 0.0),
    (5.8175108, 6.2579076, 14, 0x00, 0x0E, 10, 4, 0.0),
    (5.8183148, 5.9332758, 26, 0x28, 0x04, 26, 0, 0.9291922005),
    (5.9340058, 6.1789988, 45, 0x00, 0x10, 34, 0, 0.6966434046),
    (5.9348858, 6.0922754, 6, 0x00, 0x10, 15, 0, 0.0),
    (5.9356898, 6.0547586, 26, 0x28, 0x04, 26, 0, 0.9291922005),
    (6.059375, 6.5897888, 1, 0x00, 0x10, 10, 12, 0.0),
    (6.0601662, 6.427231, 32, 0x28, 0x04, 39, 0, 0.9291922005),
    (6.0610706, 6.3724638, 89, 0xF4, 0x01, 38, 0, 0.9291922005),
    (6.0618386, 6.3735076, 89, 0xF8, 0x07, 29, 0, 0.9291922005),
    (6.062681, 6.3457144, 89, 0xE8, 0xFA, 39, 0, 1.1150306405999997),
    (6.0635494, 6.428314, 53, 0x00, 0x10, 34, 9, 0.6966434046),
    (6.0643606, 6.4293754, 46, 0x00, 0x10, 11, 0, 0.6966434046),
    (6.0651894, 6.4304356, 52, 0x00, 0x10, 34, 7, 0.6966434046),
    (6.0660502, 6.216494, 6, 0x00, 0x10, 15, 0, 0.0),
    (6.0668542, 6.4314542, 88, 0x34, 0xFE, 26, 0, 1.1150306405999997),
    (6.1797364, 6.5509468, 46, 0x00, 0x10, 34, 0, 0.6966434046),
    (6.3017866, 9.4598372, 89, 0xF4, 0xE1, 39, 0, 1.8578112677999998),
    (6.4321598, 6.963026, 1, 0x00, 0x10, 10, 4, 0.0),
    (6.432951, 9.5427578, 32, 0x28, 0x04, 39, 0, 0.9291922005),
    (6.4337906, 9.531509, 55, 0x00, 0x10, 34, 9, 0.6966434046),
    (6.4346054, 9.5325696, 47, 0x00, 0x10, 21, 0, 0.6966434046),
    (6.4355158, 9.5335682, 54, 0x00, 0x10, 34, 7, 0.6966434046),
    (6.4363022, 6.589904, 6, 0x00, 0x10, 15, 0, 0.0),
    (6.4371094, 9.5350488, 88, 0x34, 0xFE, 26, 0, 1.1150306405999997),
    (6.4379774, 9.2951322, 89, 0xF4, 0x01, 43, 0, 0.9291922005),
    (6.4388198, 9.375763, 89, 0xE8, 0xFA, 39, 0, 1.1150306405999997),
    (6.4395878, 9.3570972, 89, 0xA0, 0x06, 24, 0, 0.9291922005),
    (6.5516296, 9.6557244, 47, 0x00, 0x10, 34, 0, 0.6966434046),
    (7.3007324, 7.7094568, 11, 0x00, 0x10, 10, 0, 0.0),
    (7.5507812, 7.95828, 11, 0x00, 0x10, 10, 0, 0.0),
    (7.8005596, 8.2070796, 11, 0x00, 0x10, 10, 0, 0.0),
    (7.9249332, 8.3315132, 11, 0x00, 0x10, 10, 0, 0.0),
    (8.0493548, 8.4560108, 11, 0x00, 0x10, 10, 0, 0.0),
    (8.173752, 8.3315624, 6, 0x00, 0x10, 15, 0, 0.0),
]
DAYTONA_SPAN = (5.5655 - 0.39, 3.0)  # start in song time (0.39 s before the lead's DAY), length in s
MPCM_RATE = 8_000_000 / 180  # the MultiPCM's playback rate at pitch 1.0 (8 MHz clock / 180) [V: the recording]


def multipcm_render(rom, notes, span, rate=44100, fade=0.05):
    """16-bit mono samples of a MultiPCM note list (chip A, bank 1) over `span` = (start s, length s):
    each note played from its key-on (so notes begun before the span are heard part-way), pitch
    (1024 + F-number) / 1024 x 2^octave of MPCM_RATE, linear interpolation, the sample's loop (loop point
    to end) repeating, total level and pan mixed to mono as (L + R) / 2, the release after key-off; the
    whole peak-normalised to 0.8 of full scale, the last `fade` s faded out (the span ends mid-note)."""
    t0 = span[0]
    t1 = t0 + span[1]
    n_out = int((t1 - t0) * rate) + 1
    lib = native()
    if lib is not None:
        import ctypes
        out = (ctypes.c_double * n_out)()          # zeros, as the list below
    else:
        out = [0.0] * n_out
    for on, off, smp, r2, r3, tl, pan, rel in notes:
        e = rom[12 * smp:12 * smp + 12]
        start = (e[0] << 16) | (e[1] << 8) | e[2]
        loop = (e[3] << 8) | e[4]
        end = 0xFFFF - ((e[5] << 8) | e[6])
        octave = ((r3 >> 4) - 1) & 0xF
        if octave & 8:
            octave -= 16
        fns = ((r3 & 0xF) << 6) | (r2 >> 2)
        inc = (1024 + fns) / 1024.0 * (2.0 ** octave) * MPCM_RATE / rate
        held = off - on
        ns = int((held + min(rel, 3.0)) * rate) + 1
        i_off = int(held * rate)
        if pan == 0:
            mono = 1.0
        elif pan == 8:
            mono = 0.0
        else:
            q = 16 - pan if pan & 8 else pan
            mono = (1.0 + (0.0 if q == 7 else 10 ** (q * -3.0 / 20))) / 2
        tlg = 10 ** (-(float(tl) * 0.375) / 20.0)
        i0 = int(round((on - t0) * rate))
        loop_len = max(1, end - loop)
        pos = 0.0
        if lib is not None:
            # the loop below in C (fm4arcade_mpcm_note)
            if lib.fm4arcade_mpcm_note(out, n_out, rom, len(rom), start, loop, end, inc, ns, i0, i_off, rel, held,
                                       rate, mono, tlg) < 0:
                raise IndexError("index out of range")
            continue
        for i in range(ns):
            j = i0 + i
            if j >= n_out:
                break
            if j >= 0:
                p = loop + math.fmod(pos - end, loop_len) if pos >= end else pos
                ip = int(p)
                ip2 = loop if ip + 1 >= end else ip + 1
                a = rom[start + ip]
                b = rom[start + ip2]
                a = float(a - 256 if a > 127 else a)
                b = float(b - 256 if b > 127 else b)
                if i < i_off:
                    db = -0.0
                elif rel > 0:
                    db = max(-0.0 - 96.0 / rel * (i / rate - held), -120.0)
                else:
                    db = -120.0
                w = (a + (b - a) * (p - ip)) / 128.0 * (10 ** (db / 20.0) * tlg)
                out[j] += w * mono
            pos += inc
    peak = max(abs(v) for v in out) or 1.0
    nf = int(fade * rate)
    res = []
    for i, v in enumerate(out):
        v = v / peak * 0.8 * 32767
        if i >= n_out - nf:
            v *= (n_out - 1 - i) / nf
        res.append(int(v))
    return res


def voice_wav(rom_path, set_name, clips, rate=VOICE_RATE):
    """16-bit mono WAV bytes of the clips back to back, read from the ROM zip (members CRC-checked).  Clips
    with an about-length in s are each peak-normalised (voice_clip); exact-length entries are joined as one
    phrase, its silent ends trimmed, the mean removed and the whole peak-normalised; a (member, "song",
    None) clip is DAYTONA_SONG rendered from that sample ROM (multipcm_render)."""
    import io
    import wave
    z = zipfile.ZipFile(rom_path)
    names = {i.filename.lower(): i for i in z.infolist()}
    samples, phrase = [], []
    hold = None
    for member, start, length, *opts in clips:
        crc = VOICE_ROMS[set_name][member]
        info = names.get(member.lower())
        if info is None or info.CRC != crc:
            raise RomError(f"{Path(rom_path).name}: {member} missing or not CRC-32 {crc:08X}")
        if start == "song":
            # a span of a song (DAYTONA_SONG over DAYTONA_SPAN), rendered from that sample ROM
            samples += multipcm_render(z.read(info), DAYTONA_SONG, DAYTONA_SPAN, rate)
        elif opts:
            # a held note: the entry, then its loop (loop point to end) repeated to `hold` s, faded out
            note = voice_phrase(z.read(info), start, length)
            o = opts[0]
            while len(note) < int(o["hold"] * rate):
                note += note[o["loop"]:length]
            phrase += note[:max(length, int(o["hold"] * rate))]
            hold = o
        elif isinstance(length, int):
            phrase += voice_phrase(z.read(info), start, length)
        else:
            samples += voice_clip(z.read(info), start, length)
    if phrase:
        loud = [i for i, v in enumerate(phrase) if abs(v) > 3]
        phrase = phrase[loud[0]:loud[-1] + 1] if loud else []
        mean = sum(phrase) / len(phrase) if phrase else 0.0
        peak = max((abs(v - mean) for v in phrase), default=0) or 1
        out = [(v - mean) * VOICE_PEAK / peak for v in phrase]
        if hold:
            nf = min(len(out), int(hold["fade"] * rate))
            for i in range(nf):
                out[len(out) - 1 - i] *= i / nf
        samples += [int(round(v)) for v in out]
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(array.array("h", samples).tobytes() if sys.byteorder == "little"
                      else b"".join(struct.pack("<h", v) for v in samples))
    return buf.getvalue()


def arcade_folder(c, car, roms):
    """The ARCADE_FOLDER files of a car's package: name -> bytes.  `roms`: ROM set name -> zip path (a
    missing zip leaves its voice out; the code still unlocks the car, silently)."""
    # the header is for players who open the package: no tool
    # names or to-do numbers; FM4ever.exe reads only the key lines
    files = {"arcade.txt": (f"# FM4ever arcade car ({c['media']})\n"
                            f"game={c['unlock']}\ncar={c['car_id']}\n").encode("ascii")}
    own = c["rom"]
    if car.get("voice") and own in VOICE_ROMS and Path(roms.get(own, "")).is_file():
        files["call.wav"] = voice_wav(roms[own], own, car["voice"])
    game = GAME_VOICE.get(c["unlock"])
    if game and Path(roms.get(game[0], "")).is_file():
        files["unlock.wav"] = voice_wav(roms[game[0]], game[0], game[1], game[2])
    return files


def write_arcade_folder(pkg, files):
    d = Path(pkg) / ARCADE_FOLDER
    if d.exists():
        shutil.rmtree(d)
    d.mkdir(parents=True)
    for name, data in files.items():
        (d / name).write_bytes(data)


def voice_roms(c, rom_arg=None, extra=None):
    """ROM set name -> zip path for a car's voices: its own set (--rom, else the default) and the sets
    of its game's confirmation (`extra`: name -> path, else the defaults)."""
    import model2car
    defaults = {"scuda.zip": DEFAULT_ROM, "daytona2.zip": D2_DEFAULT_ROM, "daytona.zip": model2car.DEFAULT_ROM}
    # FM4ever Setup's staging (FM4_DATA): only the ROM sets it names (its arcade folder), never these paths
    roms = {} if os.environ.get("FM4_DATA") else {k: str(v) for k, v in defaults.items() if v}
    if rom_arg:
        roms[c["rom"]] = rom_arg
    roms.update(extra or {})
    return roms


# The slow inner loops in C (setup\native\fm4arcade.c, in FM4ever Setup's fm4native library beside
# fzip.py): bake_decal's ray search, near_faces, multipcm_render's notes, rasterise's triangles
# and downscale. Each C function does what the Python loop beside its call does, in the same order
# of floating-point operations: the same bytes either way. Without the library (the dev tree,
# unless FM4_NATIVE_LIB names it; FM4_NATIVE_PURE=1) the Python loops run, as the reference.
NATIVE_VERSION = 1
_native = None


def native():
    """fm4native's arcade functions (ctypes), or None."""
    global _native
    if _native is None:
        _native = False
        import fzip
        lib = fzip.load_native()
        if lib is not None:
            import ctypes as C
            try:
                lib.fm4arcade_version.restype = C.c_int
                lib.fm4arcade_version.argtypes = []
                if lib.fm4arcade_version() == NATIVE_VERSION:
                    d, i64, p = C.c_double, C.c_int64, C.c_void_p
                    lib.fm4arcade_nearest_hit.restype = C.c_int
                    lib.fm4arcade_nearest_hit.argtypes = [p, C.c_int] + [d] * 7 + [p]
                    lib.fm4arcade_near_boxes.restype = C.c_int
                    lib.fm4arcade_near_boxes.argtypes = [p, C.c_int, d, d, d, d, p]
                    lib.fm4arcade_mpcm_note.restype = C.c_int
                    lib.fm4arcade_mpcm_note.argtypes = [p, i64, p, i64, i64, i64, i64, d, i64, i64, i64, d, d, i64,
                                                        d, d]
                    lib.fm4arcade_raster_tri.restype = None
                    lib.fm4arcade_raster_tri.argtypes = [p, p, C.c_int, C.c_int] + [d] * 10 + [C.c_int] * 4 + \
                                                        [d, C.c_int, p, p, C.c_int, p]
                    lib.fm4arcade_downscale.restype = None
                    lib.fm4arcade_downscale.argtypes = [p, C.c_int, p]
                    _native = lib
            except AttributeError:
                pass
    return _native or None


def _cbuf(b):
    """A bytes / bytearray as a ctypes pointer argument (a bytearray shared, not copied)."""
    import ctypes
    return b if isinstance(b, bytes) else (ctypes.c_char * len(b)).from_buffer(b)


def _packed_tris(faces):
    """The faces' corners as a C array of 9 doubles each (fm4arcade_nearest_hit)."""
    import ctypes
    return (ctypes.c_double * (9 * len(faces)))(*[c for f in faces for p in f.p for c in p])


def native_boxes(faces):
    """(library, the faces' bounding boxes as C doubles, an index buffer) for near_faces, or None."""
    lib = native()
    if lib is None:
        return None
    import ctypes
    flat = []
    for h in faces:
        flat += [min(p[k] for p in h.p) for k in range(3)] + [max(p[k] for p in h.p) for k in range(3)]
    return lib, (ctypes.c_double * len(flat))(*flat), (ctypes.c_int * max(1, len(faces)))()


def vadd(a, b):
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def vsub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def vscale(a, s):
    return (a[0] * s, a[1] * s, a[2] * s)


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def norm(a):
    n = math.sqrt(dot(a, a))
    return (a[0] / n, a[1] / n, a[2] / n) if n > 1e-12 else None


class Face:
    """One FM4 triangle: kind "opaque" / "glass" / "under", positions, normals and texture-tile
    coordinates (u, v in units of the texture's size) of its 3 corners, the texture (page, x, y, w, h,
    format, mirror bits) or None, the colour (multiplier of a texture, else the flat colour), the arcade
    model it came from, its face normal.  Corners are in FM4's front-face order (cross(b - a, c - a)
    along the outward normal)."""
    __slots__ = ("kind", "p", "n", "uv", "tex", "col", "src", "fn", "region", "decal", "uv_atlas", "talpha",
                 "opacity", "open_edges", "layer_lift")

    def __init__(self, kind, p, n, uv, tex, col, src, fn):
        self.kind, self.p, self.n, self.uv, self.tex, self.col, self.src, self.fn = kind, p, n, uv, tex, col, src, fn
        self.region = None
        self.decal = False
        self.talpha = False
        self.opacity = 255          # a translucent polygon's own opacity (0-255)
        self.layer_lift = 0.0       # metres a stacked decal layer was raised over the layers beneath it

    def centroid(self):
        return tuple((self.p[0][k] + self.p[1][k] + self.p[2][k]) / 3 for k in range(3))


def rotate_x(v, deg):
    """v turned deg degrees about the x axis (y toward z)."""
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg))
    return (v[0], v[1] * c - v[2] * s, v[1] * s + v[2] * c)


def arcade_faces(rom, car, root, report):
    """The FM4-space triangles of one arcade LOD (its node tree)."""
    words = rom.vrom()
    nodes = Nodes.of(rom)
    off = car["offset"]
    s = car.get("scale", 1.0)
    nudge = car.get("nudge", {})
    bridges = car.get("bridges", {})
    flip_u = car.get("flip_u")
    faces = []
    for maddr, t, naddr in nodes.models(root):
        tt = vadd(vadd(vscale(t, s), off), nudge.get(maddr, (0.0, 0.0, 0.0)))
        if maddr in nudge:
            report["models nudged"] += 1
        model_faces(words, maddr, tt, faces, report, car.get("colour_table"), scale=s, bridges=bridges.get(maddr),
                    flip_u=flip_u)
    # Lamps the program draws at run time, not in the car's node tree: groups in the node image (a group
    # node's translation plus each model child's), "runtime_lamps": [(the root they go with, group node)]
    for lroot, group in car.get("runtime_lamps", []):
        if lroot != root:
            continue
        for maddr, t in nodes.group_models(group):
            model_faces(words, maddr, vadd(vscale(t, s), off), faces, report, car.get("colour_table"), scale=s)
            report["run-time lamp models added"] += 1
    # Parts the program draws with the car but outside its node tree, in the car's own space (Daytona
    # USA 2's glass): "extra_nodes": [(the root they go with, node)], each node's models as models() walks them;
    # or (root, node, x rotation in degrees, translation): a part the program places with a matrix of its
    # own, turned about x and moved (applied to the node's own translation as well)
    for entry in car.get("extra_nodes", []):
        lroot, extra = entry[:2]
        if lroot != root:
            continue
        rot = entry[2] if len(entry) > 2 else None
        for maddr, t, _ in nodes.models(extra):
            if rot is not None:
                t = vadd(rotate_x(t, rot), entry[3])
            model_faces(words, maddr, vadd(vscale(t, s), off), faces, report, car.get("colour_table"), scale=s,
                        rot_x=rot)
            report["models added from outside the node tree"] += 1
    report[f"triangles (root {root:#x})"] = len(faces)
    layer_faces(faces, report)
    return faces


def model2_faces(rom, car, records, sheet, report):
    """The FM4-space triangles of a Model 2 car's parts (model2car.py), its textures into `sheet`."""
    import model2car
    faces = model2car.car_faces(rom, records, sheet, car["sheet_block"], report, car.get("scale", 1.0),
                                car["offset"], glass=car.get("glass"))
    report[f"triangles (records {', '.join(f'{r:#x}' for r in records)})"] = len(faces)
    layer_faces(faces, report)
    return faces


def open_rom(car, path=None):
    """The car's ROM set: Scud Race (Model 3), Daytona USA 2 (Model 3 Step 2) or Daytona USA (Model 2,
    model2car.py)."""
    if car.get("model2"):
        import model2car
        return model2car.DaytonaRom(path or model2car.DEFAULT_ROM)
    if car.get("rom") == "daytona2":
        return Daytona2Rom(path or rom_default(D2_DEFAULT_ROM, "daytona2.zip"))
    return ScudRom(path or rom_default(DEFAULT_ROM, "scuda.zip"))


def rom_default(path, name):
    """A ROM set's default zip; RomError when there is none (no FM4_MODEL3_ROMS)."""
    if not path:
        raise RomError(f"no ROM set given: name {name} with --rom (or set FM4_MODEL3_ROMS)")
    return path


LAYER_LIFT = 0.0015     # metres a polygon drawn over an earlier one in its own plane is raised
OVERLAY_GAP = 0.006     # an opaque polygon up to this far above a panel facing the same way is an overlay


def layer_faces(faces, report):
    """The arcade draws some polygons over earlier ones in the same plane (patches on the tail and the
    sills; the board draws in order).  FM4's depth test would make them flicker, so the later one is
    raised a little along its normal.  Alpha-textured faces are left to the decal pass."""
    planes = []
    for f in faces:
        n = norm(f.fn) or (0.0, 1.0, 0.0)
        planes.append((n, dot(n, f.centroid())))
    raised = 0
    for i, f in enumerate(faces):
        if f.kind != "opaque" or f.talpha:
            continue
        n, d = planes[i]
        c = f.centroid()
        o = vadd(c, vscale(n, 0.002))
        for j in range(i):
            g = faces[j]
            if g.kind != "opaque" or dot(planes[j][0], n) < 0.99 or abs(dot(planes[j][0], c) - planes[j][1]) > 0.0015:
                continue
            hit = ray_triangle(o, vscale(n, -1.0), g)
            if hit and abs(hit[0] - 0.002) < 0.0015:
                # an overlay piece: lit as the panel under it, then raised off it
                normals_from_beneath(f, [h for h in faces[:i] if h.kind == "opaque"], 0.01)
                f.p = [vadd(p, vscale(n, LAYER_LIFT)) for p in f.p]
                raised += 1
                break
    report["polygons over earlier ones in their plane (raised)"] += raised
    # Overlay pieces modelled a little above their panel (up to OVERLAY_GAP, facing the same way):
    # lit as the panel too.  (Alpha-textured decals get the same rule in the decal pass.)
    lit = 0
    for i, f in enumerate(faces):
        if f.kind != "opaque" or f.talpha:
            continue
        n, d = planes[i]
        c = f.centroid()
        o = vadd(c, vscale(n, 0.0005))
        for j, g in enumerate(faces):
            if j == i or g.kind != "opaque" or dot(planes[j][0], n) < 0.95:
                continue
            gap = d - dot(n, g.centroid())
            if not 0.0002 < gap < OVERLAY_GAP + 0.05:      # the plane test is loose (a curved panel)
                continue
            hit = ray_triangle(o, vscale(n, -1.0), g)
            if hit and 0.0007 < hit[0] < OVERLAY_GAP + 0.0005:
                if normals_from_beneath(f, [h for h in faces if h.kind == "opaque" and h is not f
                                            and dot(norm(h.fn) or n, n) > 0.95
                                            and dot(n, h.centroid()) < d - 0.0002], OVERLAY_GAP + 0.002):
                    lit += 1
                break
    report["overlay polygons above a panel, lit as the panel"] += lit


def model_faces(words, maddr, t, faces, report, colour_table=None, scale=1.0, bridges=None, flip_u=None,
                rot_x=None):
    """The FM4-space triangles of one arcade model scaled by `scale` (uniform, about its origin) and
    translated by t, appended to faces.  colour_table: {colour-table index: RGB} for polygons coloured
    from the Real3D's colour table (header word 1 bit 1 clear; index = header word 4 bits 8-19), which
    the program fills at run time.  bridges: polygons added to close a gap in the model, each
    (polygon whose header (texture, flags) it takes, [(polygon, vertex) of each corner's position and
    normal, (polygon, vertex) of its texture coordinates] x 4), indices in the model's own order.
    flip_u: {texture rectangle (page, x, y, width, height): (x, y) of the texture drawn instead}: on
    those polygons the named same-size texture of the same page, its u reflected within the texture
    tile the polygon lies in (drawn left-right mirrored; ARCADE "flip_u").  rot_x: the model turned that
    many degrees about x (its positions, corner normals and face normals) before scaling."""
    polys = parse_model(words, maddr)
    if rot_x is not None:
        for poly in polys:
            poly.v = [rotate_x(v[:3], rot_x) + rotate_x(v[3:6], rot_x) + tuple(v[6:]) for v in poly.v]
            fn = rotate_x(poly.face_normal, rot_x)
            h = list(poly.h)
            for k, c in zip((1, 2, 3), fn):
                h[k] = ((int(round(c * 4194304.0)) & 0xFFFFFF) << 8) | (h[k] & 0xFF)
            poly.h = h
    for tex_poly, corners in bridges or []:
        # a corner's texture coordinates: (polygon, vertex) of the model, or raw values (floats)
        verts = [polys[pp].v[pv][:6] + (type(polys[pp].v[pv])(uv) if isinstance(uv[0], float) else polys[uv[0]].v[uv[1]][6:8])
                 for (pp, pv), uv in corners]
        polys.append(Poly(polys[tex_poly].h, verts))
        report["gap-bridging polygons added"] += 1
    report["arcade models"] += 1
    for poly in polys:
        if poly.translucent and not poly.textured:
            report["drop-shadow polygons left out (FM4 draws its own)"] += 1
            continue
        kind = "glass" if poly.translucent else "opaque"
        pts = [(v[0] * scale + t[0], v[1] * scale + t[1], v[2] * scale + t[2]) for v in poly.v]
        fn = norm(poly.face_normal)
        tex = uvs = None
        col = poly.colour
        if col is None:
            idx = (poly.h[4] >> 8) & 0xFFF
            if colour_table and idx in colour_table:
                col = tuple(colour_table[idx])
                report[f"polygons in colour-table colour {idx:#x}"] += 1
        if poly.textured:
            page, x, y, w, h, fmt, sc, mirror = poly.texture()
            uvs = [(v[6] * sc / w, v[7] * sc / h) for v in poly.v]
            if flip_u and (page, x, y, w, h) in flip_u:
                # the named texture of the same size instead, reflected about the middle of the tile
                # the polygon's centre lies in, so the coordinates stay in that tile (the wrap and the
                # mirror parity unchanged)
                x, y = flip_u[(page, x, y, w, h)]
                tu = math.floor(sum(u for u, _ in uvs) / len(uvs))
                uvs = [(2 * tu + 1 - u, v) for u, v in uvs]
                report["polygons with their texture flipped left-right (flip_u)"] += 1
            tex = (page, x, y, w, h, fmt, mirror)
            if col is None:
                col = (255, 255, 255)
        elif col is None:
            col = (128, 128, 128)                   # a colour-table colour not known here
            report["untextured polygons with an unknown colour-table colour (grey)"] += 1
        # a translucent polygon's opacity: header word 6 bits 18-23 of 32 (Supermodel PolyHeader
        # Transparency); its texels' alpha counts only with texture alpha on (bits 0-2)
        opacity = 255 if not poly.translucent else min(255, ((poly.h[6] >> 18) & 0x3F) * 255 // 32)
        tris = [(0, 1, 2)] if len(pts) == 3 else [(0, 1, 2), (0, 2, 3)]
        for tri in tris:
            a, b, c = (pts[i] for i in tri)
            g = cross(vsub(b, a), vsub(c, a))
            if dot(g, g) < 1e-14:
                report["degenerate triangles left out"] += 1
                continue
            f_n = fn or norm(g)
            order = list(tri)
            if dot(g, f_n) < 0:
                order = [tri[0], tri[2], tri[1]]
            nrm = []
            for i in order:
                v = poly.v[i]
                vn = norm((v[3], v[4], v[5])) if poly.smooth else None
                nrm.append(vn or f_n)
            f = Face(kind, [pts[i] for i in order], nrm, [uvs[i] for i in order] if uvs else None,
                     tex, col, maddr, f_n)
            # texture alpha (header word 6 bits 0-2) or contour processing: transparent texels show what
            # is behind; otherwise the Real3D ignores the texels' alpha
            f.talpha = bool(poly.h[6] & 7) or poly.alpha_test
            f.opacity = opacity
            faces.append(f)
            if poly.double_sided:
                back = [order[0], order[2], order[1]]
                faces.append(Face(kind, [pts[i] for i in back], [vscale(nrm[k], -1) for k in (0, 2, 1)],
                                  [uvs[i] for i in back] if uvs else None, tex, col, maddr, vscale(f_n, -1)))
                faces[-1].talpha = f.talpha
                faces[-1].opacity = opacity
                report["double-sided triangles (back face added)"] += 1
    return faces


# ----------------------------------------------------------------------------------------------
# Texture atlas

PAD = 2                     # texels of edge around each atlas region (bilinear filtering, first mips), the
                            # texture's own continuation; 4 would need a 2048 atlas (twice the pack)


def tex_sample(sheet, tex, col, u, v):
    """RGBA of the arcade texture at texture-tile coordinates (u, v) with the Real3D's wrap (repeat, or
    mirror on odd tiles), times the polygon colour."""
    page, x, y, w, h, fmt, mirror = tex
    tu, tv = math.floor(u), math.floor(v)
    fu, fv = u - tu, v - tv
    if mirror & 2 and tu & 1:
        fu = 1.0 - fu
    if mirror & 1 and tv & 1:
        fv = 1.0 - fv
    ix = min(w - 1, max(0, int(fu * w)))
    iy = min(h - 1, max(0, int(fv * h)))
    r, g, b, a = texel_rgba(sheet.texel(page, x + ix, y + iy), fmt)
    if col != (255, 255, 255):
        r, g, b = r * col[0] // 255, g * col[1] // 255, b * col[2] // 255
    return r, g, b, a


def alpha_table(sheet, tex, cache):
    """Summed-area table of the texture's transparent texels ((w + 1) x (h + 1)), or None when it has
    none."""
    if tex not in cache:
        page, x, y, w, h, fmt, _ = tex
        sat = [0] * ((w + 1) * (h + 1))
        any_t = False
        for j in range(h):
            run = 0
            for i in range(w):
                t = texel_rgba(sheet.texel(page, x + i, y + j), fmt)[3] < 255
                any_t |= t
                run += t
                sat[(j + 1) * (w + 1) + i + 1] = sat[j * (w + 1) + i + 1] + run
        cache[tex] = sat if any_t else None
    return cache[tex]


def texture_has_alpha(sheet, tex, cache):
    return alpha_table(sheet, tex, cache) is not None


def face_tile_base(f):
    """(base u, base v): the whole tile the face's coordinates start in (kept even on a mirrored axis
    so the mirror parity stays)."""
    bu = math.floor(min(t[0] for t in f.uv) + 1e-6)
    bv = math.floor(min(t[1] for t in f.uv) + 1e-6)
    if f.tex[6] & 2:
        bu -= bu & 1
    if f.tex[6] & 1:
        bv -= bv & 1
    return bu, bv


class Region:
    __slots__ = ("key", "w", "h", "x", "y", "fill")

    def __init__(self, key, w, h, fill):
        self.key, self.w, self.h, self.fill = key, w, h, fill
        self.x = self.y = None


def bary_from_uv(f, u, v):
    """Barycentric weights of texture point (u, v) in the face's UV triangle (may be outside)."""
    (u0, v0), (u1, v1), (u2, v2) = f.uv
    d = (v1 - v2) * (u0 - u2) + (u2 - u1) * (v0 - v2)
    if abs(d) < 1e-14:
        return None
    l0 = ((v1 - v2) * (u - u2) + (u2 - u1) * (v - v2)) / d
    l1 = ((v2 - v0) * (u - u2) + (u0 - u2) * (v - v2)) / d
    return l0, l1, 1.0 - l0 - l1


def clamp_uv_to_face(f, u, v):
    """(u, v) itself when inside the face's UV triangle, else the nearest point of the triangle moved
    half a texel inward (measured in texels, f.tex's width and height): the texel whose centre is inside,
    not the one the edge cuts (an edge 0.12-0.25 texel into the next row of the arcade texture)."""
    w3 = bary_from_uv(f, u, v)
    if w3 is None or min(w3) >= 0.0:
        return u, v
    # past an edge another face of the same texture continues (a quad's diagonal, the next polygon of
    # one decal): the texture itself is right there
    open_edges = getattr(f, "open_edges", (0, 1, 2))
    if not any(w3[k] < 0.0 and k in open_edges for k in range(3)):
        return u, v
    w, h = f.tex[3], f.tex[4]
    best, bd = None, None
    pts = [(a * w, b * h) for a, b in f.uv]
    px, py = u * w, v * h
    for i in range(3):
        (ax, ay), (bx, by) = pts[i], pts[(i + 1) % 3]
        ex, ey = bx - ax, by - ay
        ll = ex * ex + ey * ey
        t = 0.0 if ll < 1e-12 else max(0.0, min(1.0, ((px - ax) * ex + (py - ay) * ey) / ll))
        qx, qy = ax + t * ex, ay + t * ey
        dd = (qx - px) ** 2 + (qy - py) ** 2
        if bd is None or dd < bd:
            bd, best = dd, (qx, qy, i)
    qx, qy, i = best
    # inward: toward the triangle's centroid, at most half a texel and never past it
    cx, cy = sum(p[0] for p in pts) / 3, sum(p[1] for p in pts) / 3
    dx, dy = cx - qx, cy - qy
    dl = math.hypot(dx, dy)
    if dl > 1e-9:
        s = min(0.5, 0.5 * dl) / dl
        qx, qy = qx + dx * s, qy + dy * s
    return qx / w, qy / h


def ray_triangle(o, d, f):
    """(t, barycentric) of the ray o + t d hitting face f (Moller-Trumbore), else None."""
    p0, p1, p2 = f.p
    e1, e2 = vsub(p1, p0), vsub(p2, p0)
    pv = cross(d, e2)
    det = dot(e1, pv)
    if abs(det) < 1e-12:
        return None
    inv = 1.0 / det
    tv = vsub(o, p0)
    a = dot(tv, pv) * inv
    if a < -1e-4 or a > 1 + 1e-4:
        return None
    qv = cross(tv, e1)
    b = dot(d, qv) * inv
    if b < -1e-4 or a + b > 1 + 1e-4:
        return None
    return dot(e2, qv) * inv, (1.0 - a - b, a, b)


def face_colour_at(sheet, f, w3):
    if f.tex is None:
        return f.col + (255,)
    u = sum(w3[k] * f.uv[k][0] for k in range(3))
    v = sum(w3[k] * f.uv[k][1] for k in range(3))
    return tex_sample(sheet, f.tex, f.col, u, v)


DECAL_LIFT = 0.003          # decals moved this far out along their normal (no depth fighting in FM4)
DECAL_REACH = 0.06          # how far behind / in front of a decal the surface it lies on may be


def skyline_pack(order, size):
    """Bottom-left skyline packing of the regions (in the given order) into a size x size square; sets
    each region's x / y and returns True, or False when they do not fit."""
    sky = [(0, 0, size)]                     # (x, y, width) segments of the skyline
    for r in order:
        rw, rh = r.w + 2 * PAD, r.h + 2 * PAD
        best = None
        for i, (sx, _, _) in enumerate(sky):
            if sx + rw > size:
                break
            top, need, j = 0, rw, i
            while need > 0:
                top = max(top, sky[j][1])
                need -= sky[j][2]
                j += 1
            if top + rh <= size and (best is None or (top, sx) < (best[0], best[1])):
                best = (top, sx, i)
        if best is None:
            return False
        top, sx, i = best
        r.x, r.y = sx, top
        new, end = [], sx + rw
        for (ax, ay, aw) in sky:
            bx = ax + aw
            if bx <= sx or ax >= end:
                new.append((ax, ay, aw))
                continue
            if ax < sx:
                new.append((ax, ay, sx - ax))
            if bx > end:
                new.append((end, ay, bx - end))
        new.append((sx, top + rh, rw))
        new.sort()
        merged = []
        for seg in new:
            if merged and merged[-1][1] == seg[1] and merged[-1][0] + merged[-1][2] == seg[0]:
                merged[-1] = (merged[-1][0], seg[1], merged[-1][2] + seg[2])
            else:
                merged.append(seg)
        sky = merged
    return True


def build_atlas(sheet, lods, report, max_size=2048, reach=None, swatches=(), decal_alpha=False, regions_out=None,
                stacked=(), skyline=False):
    """Regions for every face of every LOD (shared between the LODs), packed into one square atlas.
    Returns (size, RGBA bytearray, {swatch: atlas uv}); each face's `region` and atlas UVs are set
    (face.atlas_uv).  Every texel is opaque (alpha 255) except the swatches' (RGBA colours reserved
    for faces made later, the cockpit's see-through glass), the glass panes' and, with decal_alpha,
    the decals' own alpha.
    stacked: indices into lods whose decals are drawn opaque (in the body material): each decal layer
    is baked over the layers beneath it (Face.layer_lift) as well as the panel, lower layers first, and
    keeps alpha 255, so an upper layer's clear texels show the layer beneath instead of hiding it.
    skyline: when the shelves do not fit a size, try skyline_pack at that size before doubling it."""
    regions = OrderedDict()
    alpha_cache = {}
    opaque_by_lod = []
    for rgba in swatches:
        regions[("swatch",) + tuple(rgba)] = Region(("swatch",) + tuple(rgba), 4, 4, None)
    for faces in lods:
        opaque_by_lod.append([f for f in faces if f.kind == "opaque"])
    for li, faces in enumerate(lods):
        for f in faces:
            if f.tex is None:
                key = ("col",) + tuple(f.col)
            else:
                # Every face of an alpha texture is a decal (baked, lifted with its neighbours), also
                # one whose own texels are all opaque: left on the body's plane, such slivers of the
                # BPR plate lost to the body under it and showed as blue lines.
                if f.kind == "opaque" and f.talpha and texture_has_alpha(sheet, f.tex, alpha_cache):
                    f.decal = True
                    key = ("decal", li, id(f))
                elif f.kind == "glass":
                    key = ("tex", f.tex, f.col, f.opacity)      # its texels carry the pane's opacity
                else:
                    key = ("tex", f.tex, f.col)
            reg = regions.get(key)
            if key[0] == "col":                     # (swatches are made above)
                if reg is None:
                    regions[key] = Region(key, 4, 4, None)
            elif key[0] == "tex":
                bu, bv = face_tile_base(f)
                ku = max(1, math.ceil(max(t[0] for t in f.uv) - bu - 1e-4))
                kv = max(1, math.ceil(max(t[1] for t in f.uv) - bv - 1e-4))
                w, h = f.tex[3], f.tex[4]
                if reg is None:
                    reg = regions[key] = Region(key, 0, 0, [1, 1])
                reg.fill = [max(reg.fill[0], ku), max(reg.fill[1], kv)]
                reg.w, reg.h = w * reg.fill[0], h * reg.fill[1]
            else:
                us, vs = [t[0] for t in f.uv], [t[1] for t in f.uv]
                w, h = f.tex[3], f.tex[4]
                x0, y0 = math.floor(min(us) * w), math.floor(min(vs) * h)
                x1, y1 = math.ceil(max(us) * w), math.ceil(max(vs) * h)
                regions[key] = Region(key, max(1, x1 - x0), max(1, y1 - y0), (x0, y0))
            f.region = key
    # each decal face's open edges (no other decal face of its texture shares that UV edge): past those
    # its baked texels carry the face's own edge (clamp_uv_to_face)
    for faces in lods:
        uv_edges = Counter()
        keys = {}
        for f in faces:
            if f.decal:
                ks = []
                for k in range(3):
                    a, b = f.uv[(k + 1) % 3], f.uv[(k + 2) % 3]
                    key = (f.tex[:5], frozenset(((round(a[0], 5), round(a[1], 5)), (round(b[0], 5), round(b[1], 5)))))
                    uv_edges[key] += 1
                    ks.append(key)
                keys[id(f)] = ks
        for f in faces:
            if f.decal:
                f.open_edges = tuple(k for k, key in enumerate(keys[id(f)]) if uv_edges[key] < 2)
    # pack (shelves, tallest first; when they do not fit, a skyline at the same size before doubling it:
    # one tall strip - the Hornet's in-car dashboard top, a 32-texel texture repeated 17 times - made a
    # shelf half the atlas high)
    order = sorted(regions.values(), key=lambda r: (-(r.h + 2 * PAD), -(r.w + 2 * PAD)))
    size = 512
    while True:
        x = y = shelf = 0
        ok = True
        for r in order:
            rw, rh = r.w + 2 * PAD, r.h + 2 * PAD
            if x + rw > size:
                x, y, shelf = 0, y + shelf, 0
            if rw > size or y + rh > size:
                ok = False
                break
            r.x, r.y = x, y
            x += rw
            shelf = max(shelf, rh)
        if not ok and skyline:
            ok = skyline_pack(order, size)
        if ok:
            break
        size *= 2
        if size > max_size:
            raise RomError(f"the arcade textures do not fit a {max_size} atlas")
    report["atlas"] = (f"{size}x{size}: {sum(1 for r in regions.values() if r.key[0] == 'tex')} textures, "
                       f"{sum(1 for r in regions.values() if r.key[0] == 'decal')} baked decals, "
                       f"{sum(1 for r in regions.values() if r.key[0] == 'col')} colours, "
                       f"{100 * sum((r.w + 2 * PAD) * (r.h + 2 * PAD) for r in regions.values()) // (size * size)}"
                       f" % used")
    img = bytearray(size * size * 4)
    faces_of_region = defaultdict(list)
    for faces in lods:
        for f in faces:
            faces_of_region[f.region].append(f)
    baked = Counter()

    def stacked_colour(g, w3):
        """The already baked colour of decal face g at barycentric w3 (its atlas region in img)."""
        rg = regions[g.region]
        gw, gh = g.tex[3], g.tex[4]
        gx0, gy0 = rg.fill
        u = sum(w3[k] * g.uv[k][0] for k in range(3))
        v = sum(w3[k] * g.uv[k][1] for k in range(3))
        i = min(rg.w + 2 * PAD - 1, max(0, int(PAD + u * gw - gx0)))
        j = min(rg.h + 2 * PAD - 1, max(0, int(PAD + v * gh - gy0)))
        o = ((rg.y + j) * size + rg.x + i) * 4
        return tuple(img[o:o + 3]) + (255,)
    # stacked decals bake after everything else, lower layers first
    order_bake = [r for r in regions.values() if not (r.key[0] == "decal" and r.key[1] in stacked)]
    order_bake += sorted((r for r in regions.values() if r.key[0] == "decal" and r.key[1] in stacked),
                         key=lambda r: faces_of_region[r.key][0].layer_lift)
    for r in order_bake:
        if r.key[0] in ("col", "swatch"):
            rgba = tuple(r.key[1:5]) if r.key[0] == "swatch" else tuple(r.key[1:4]) + (255,)
            for j in range(r.h + 2 * PAD):
                for i in range(r.w + 2 * PAD):
                    o = ((r.y + j) * size + r.x + i) * 4
                    img[o:o + 4] = bytes(rgba)
        elif r.key[0] == "tex":
            tex, col = r.key[1], r.key[2]
            alpha = r.key[3] if len(r.key) > 3 else 255
            w, h = tex[3], tex[4]
            for j in range(r.h + 2 * PAD):
                v = (j - PAD + 0.5) / h
                for i in range(r.w + 2 * PAD):
                    rgba = tex_sample(sheet, tex, col, (i - PAD + 0.5) / w, v)
                    o = ((r.y + j) * size + r.x + i) * 4
                    img[o:o + 3] = bytes(rgba[:3])
                    img[o + 3] = alpha
        else:
            f = faces_of_region[r.key][0]
            li = r.key[1]
            if li in stacked:
                bake_decal(sheet, f, r, img, size, opaque_by_lod[li], baked, reach or DECAL_REACH, False,
                           under_decal=stacked_colour)
            else:
                bake_decal(sheet, f, r, img, size, opaque_by_lod[li], baked, reach or DECAL_REACH, decal_alpha)
            decal_normals(f, opaque_by_lod[li], baked, reach or DECAL_REACH)
    for k, v in baked.items():
        report[f"decal texels {k}"] = v
    # atlas UVs per face corner
    for faces in lods:
        for f in faces:
            r = regions[f.region]
            if r.key[0] == "col":
                f.uv_atlas = [((r.x + PAD + 2) / size, (r.y + PAD + 2) / size)] * 3
            elif r.key[0] == "tex":
                bu, bv = face_tile_base(f)
                w, h = f.tex[3], f.tex[4]
                f.uv_atlas = [((r.x + PAD + (t[0] - bu) * w) / size, (r.y + PAD + (t[1] - bv) * h) / size)
                              for t in f.uv]
            else:
                w, h = f.tex[3], f.tex[4]
                x0, y0 = r.fill
                f.uv_atlas = [((r.x + PAD + t[0] * w - x0) / size, (r.y + PAD + t[1] * h - y0) / size)
                              for t in f.uv]
    # Decals lift off the surface beneath by DECAL_LIFT, each corner along the mean normal of the decal
    # faces that share it: lifted along each face's own normal, neighbouring decal polygons parted at
    # their shared edges and the body showed through the cracks (lines across the BPR plate).
    # (A double-sided decal's back face counts turned round, and lifts the other way.)
    lift = {}
    for faces in lods:
        for f in faces:
            if f.decal:
                for p in f.p:
                    acc = lift.setdefault(_pos_key(p), [0.0, 0.0, 0.0])
                    s = -1.0 if dot(acc, f.fn) < 0 else 1.0
                    for k in range(3):
                        acc[k] += s * f.fn[k]
    for faces in lods:
        for f in faces:
            if f.decal:
                new = []
                for p in f.p:
                    n = norm(tuple(lift[_pos_key(p)])) or f.fn
                    if dot(n, f.fn) < 0:
                        n = vscale(n, -1.0)
                    new.append(vadd(p, vscale(n, DECAL_LIFT)))
                f.p = new
    swatch_uv = {}
    for rgba in swatches:
        r = regions[("swatch",) + tuple(rgba)]
        swatch_uv[tuple(rgba)] = ((r.x + PAD + 2) / size, (r.y + PAD + 2) / size)
    if regions_out is not None:
        # each region with its padding: (x, y, width, height, kind, key, the arcade texture or None)
        regions_out.extend((r.x, r.y, r.w + 2 * PAD, r.h + 2 * PAD, r.key[0], r.key,
                            r.key[1] if r.key[0] == "tex" else
                            (faces_of_region[r.key][0].tex if r.key[0] == "decal" and faces_of_region[r.key] else None))
                           for r in regions.values())
    return size, img, swatch_uv


CONFORM_REACH = 0.025       # metres above a decal's own plane a body surface is looked for (conform_decals)
CONFORM_SINK_OK = 0.001     # body up to this far above a decal's plane is left to DECAL_LIFT (2 mm still clear)
CONFORM_TOL = 0.001         # metres a split decal piece may stray from the body's shape between its corners
                            # (DECAL_LIFT - CONFORM_SINK_OK - CONFORM_TOL = 1 mm still clear)
CONFORM_MIN_EDGE = 0.015    # and its shortest piece


def conform_decals(faces, report):
    """Decals that sink under the body beside them, raised onto it.  A Model 2 car's decal is a flat
    polygon the board draws over the panels whatever their depth (its sort coefficient); the
    panels beneath can bend out of the decal's plane (the Hornet's bonnet side, the sills behind
    the front wheels, the rear quarters: body up to 15 mm above the decal), and FM4's depth test
    then hid those parts of it (the bonnet's "1992", the left sponsor stickers, the right rear
    HORNET). Each decal triangle with body more than CONFORM_SINK_OK above its plane (along the
    decal lift's direction, within CONFORM_REACH) is split (longest-edge halving, until the
    pieces follow the body to CONFORM_TOL) and each corner raised by that excess: the decal then
    keeps its lift (and a stacked layer its place) over the panel it lies on. Run after
    build_atlas (atlas UVs, corner normals and the lift are set; the pieces share the face's
    atlas region). Returns the new face list; faces with nothing above them are kept as they are."""
    body = [g for g in faces if g.kind == "opaque" and not g.decal]
    acc = {}
    for f in faces:
        if f.decal:
            for p in f.p:
                a = acc.setdefault(_pos_key(p), [0.0, 0.0, 0.0])
                s = -1.0 if dot(a, f.fn) < 0 else 1.0
                for k in range(3):
                    a[k] += s * f.fn[k]
    out = []
    split = pieces = 0
    for f in faces:
        if not f.decal:
            out.append(f)
            continue
        dirs = []
        for p in f.p:
            n = norm(tuple(acc[_pos_key(p)])) or f.fn
            dirs.append(vscale(n, -1.0) if dot(n, f.fn) < 0 else n)
        reach = CONFORM_REACH + DECAL_LIFT + f.layer_lift
        lo = [min(p[k] for p in f.p) - reach - 0.01 for k in range(3)]
        hi = [max(p[k] for p in f.p) + reach + 0.01 for k in range(3)]
        cand = [g for g in body if dot(g.fn, f.fn) > 0.5 and all(
            min(p[k] for p in g.p) <= hi[k] and max(p[k] for p in g.p) >= lo[k] for k in range(3))]
        cache = {}

        def at(w):
            """(point, direction, push) at barycentric w of the face."""
            key = (round(w[0], 9), round(w[1], 9))
            if key in cache:
                return cache[key]
            pt = tuple(sum(w[k] * f.p[k][c] for k in range(3)) for c in range(3))
            d = norm(tuple(sum(w[k] * dirs[k][c] for k in range(3)) for c in range(3))) or f.fn
            o = vadd(pt, vscale(d, CONFORM_REACH))
            best = None
            for g in cand:
                hit = ray_triangle(o, vscale(d, -1.0), g)
                if hit and 0.0 <= hit[0] <= reach + 0.0005 and (best is None or hit[0] < best):
                    best = hit[0]
            # the body's height over the decal's own (unlifted) surface there, past what the lift covers
            push = 0.0 if best is None else max(0.0, reach - best - CONFORM_SINK_OK)
            cache[key] = (pt, d, push)
            return cache[key]
        n = 6
        grid = [(i / n, j / n, 1.0 - i / n - j / n) for i in range(n + 1) for j in range(n + 1 - i)]
        if max(at(w)[2] for w in grid) <= 0.0:
            out.append(f)
            continue
        split += 1
        tris = []

        def length(a, b):
            pa, pb = at(a)[0], at(b)[0]
            return math.sqrt(dot(vsub(pa, pb), vsub(pa, pb)))

        def mid(a, b):
            return tuple((a[k] + b[k]) / 2 for k in range(3))

        def refine(t, depth):
            a, b, c = t
            edges = [(length(a, b), 0), (length(b, c), 1), (length(c, a), 2)]
            ln, e = max(edges)
            if e == 1:
                a, b, c = b, c, a
            elif e == 2:
                a, b, c = c, a, b
            m = mid(a, b)
            pm = at(m)[2]
            err = abs(pm - (at(a)[2] + at(b)[2]) / 2)
            cw = tuple((a[k] + b[k] + c[k]) / 3 for k in range(3))
            err = max(err, abs(at(cw)[2] - (at(a)[2] + at(b)[2] + at(c)[2]) / 3))
            for x, y in ((b, c), (c, a)):
                err = max(err, abs(at(mid(x, y))[2] - (at(x)[2] + at(y)[2]) / 2))
            if err <= CONFORM_TOL or ln < CONFORM_MIN_EDGE or depth >= 16:
                tris.append(t)
                return
            refine((a, m, c), depth + 1)
            refine((m, b, c), depth + 1)
        refine(((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0)), 0)
        for t in tris:
            pts, nrm, uva, uvt = [], [], [], []
            for w in t:
                pt, d, push = at(w)
                pts.append(vadd(pt, vscale(d, push)))
                nrm.append(norm(tuple(sum(w[k] * f.n[k][c] for k in range(3)) for c in range(3))) or f.fn)
                uva.append(tuple(sum(w[k] * f.uv_atlas[k][c] for k in range(3)) for c in range(2)))
                uvt.append(tuple(sum(w[k] * f.uv[k][c] for k in range(3)) for c in range(2)) if f.uv else None)
            g = Face(f.kind, pts, nrm, uvt if f.uv else None, f.tex, f.col, f.src, f.fn)
            g.uv_atlas, g.decal, g.talpha, g.opacity, g.region = uva, True, f.talpha, f.opacity, f.region
            g.layer_lift = f.layer_lift
            out.append(g)
            pieces += 1
    report["decal triangles raised onto the body beneath (split into pieces)"] = f"{split} ({pieces})"
    return out


def decal_normals(f, base_faces, baked, reach=DECAL_REACH):
    """A decal face's corner normals taken from the surface beneath it (normals_from_beneath)."""
    found = normals_from_beneath(f, [g for g in base_faces if not g.decal], reach)
    baked["decal corners with the normal of the surface beneath"] += found


def normals_from_beneath(f, base_faces, reach):
    """The general rule for every overlay piece (a decal, a sticker, a number plate, a
    stripe: any polygon lying on another surface): its corner normals become the normals
    of the surface beneath at the point under each corner (that face's corner normals,
    interpolated). A flat piece on a curved panel lit by its own normal showed in FM4 as
    a lighter patch (the side Gulf roundel). A corner past the panel's edge takes the
    mean of the corners that found one. Returns the number of corners changed."""
    lo = [min(p[k] for p in f.p) - reach for k in range(3)]
    hi = [max(p[k] for p in f.p) + reach for k in range(3)]
    cand = [g for g in base_faces if g is not f and all(
        min(p[k] for p in g.p) <= hi[k] and max(p[k] for p in g.p) >= lo[k] for k in range(3))]
    d = vscale(f.fn, -1.0)
    got = [None, None, None]
    for c, p in enumerate(f.p):
        o = vadd(p, vscale(f.fn, reach))
        best = None
        for g in cand:
            hit = ray_triangle(o, d, g)
            if hit and 0.0 <= hit[0] <= 2 * reach and (best is None or abs(hit[0] - reach) < abs(best[0] - reach)):
                best = (hit[0], g, hit[1])
        if best is None:
            continue
        g, w = best[1], best[2]
        n = norm(tuple(sum(w[k] * g.n[k][i] for k in range(3)) for i in range(3)))
        if n and dot(n, f.fn) > 0.5:
            got[c] = n
    some = [n for n in got if n]
    if not some:
        return 0
    mean = norm(tuple(sum(n[i] for n in some) for i in range(3))) or some[0]
    f.n = [n or mean for n in got]
    return 3


THIN_PART = 0.012       # metres: two same-facing surfaces this close are one thin part's sides


def near_faces(c, faces, dist, boxes=None):
    """The faces whose bounding box comes within dist of point c.  boxes: native_boxes(faces) (in C)."""
    if boxes is not None:
        lib, arr, idx = boxes
        return [faces[idx[i]] for i in range(lib.fm4arcade_near_boxes(arr, len(faces), c[0], c[1], c[2], dist, idx))]
    return [h for h in faces if all(min(p[k] for p in h.p) - dist <= c[k] <= max(p[k] for p in h.p) + dist
                                    for k in range(3))]


def _pos_key(p):
    return (round(p[0], 5), round(p[1], 5), round(p[2], 5))


CROSS_EPS = 0.0002      # metres inside a triangle's edges (and a segment's ends) a crossing must lie


def _segment_crosses(a, b, t):
    """True when segment ab passes through triangle t's interior (CROSS_EPS inside its edges and ab's ends)."""
    d = vsub(b, a)
    ln = math.sqrt(dot(d, d))
    if ln < 1e-9:
        return False
    hit = ray_triangle(a, vscale(d, 1.0 / ln), t)
    if not hit or not CROSS_EPS < hit[0] < ln - CROSS_EPS:
        return False
    p = vadd(a, vscale(d, hit[0] / ln))
    for k in range(3):
        u, e = t.p[k], vsub(t.p[(k + 1) % 3], t.p[k])
        s = max(0.0, min(1.0, dot(vsub(p, u), e) / max(dot(e, e), 1e-18)))
        q = vadd(u, vscale(e, s))
        if dot(vsub(p, q), vsub(p, q)) < CROSS_EPS * CROSS_EPS:
            return False
    return True


def faces_cross(g, h):
    """True when triangles g and h pass through each other (not merely touching along an edge or corner)."""
    return any(_segment_crosses(g.p[k], g.p[(k + 1) % 3], h) or _segment_crosses(h.p[k], h.p[(k + 1) % 3], g)
               for k in range(3))


BACK_CLIP = 0.001       # metres a clipped dark back stays behind the plane of the panel it passed through
MIN_PIECE = 1e-6        # square metres: smaller clipped pieces are dropped


def clip_behind(g, planes_of, margin):
    """Untextured face g cut to the part lying `margin` or more behind the plane of each face in
    planes_of (on the side its normal points away from), as triangles sharing g's colour, normal and
    source; corner normals interpolated.  [] when nothing is left."""
    poly = [(p, n) for p, n in zip(g.p, g.n)]
    for h in planes_of:
        hn = norm(h.fn)
        if hn is None:
            continue
        d0 = dot(hn, h.p[0]) - margin

        def side(p):
            return dot(hn, p) - d0          # <= 0: kept
        out = []
        for i, (p, n) in enumerate(poly):
            q, m = poly[(i + 1) % len(poly)]
            sp, sq = side(p), side(q)
            if sp <= 0:
                out.append((p, n))
            if (sp < 0 < sq) or (sq < 0 < sp):
                t = sp / (sp - sq)
                out.append((vadd(p, vscale(vsub(q, p), t)),
                            norm(vadd(vscale(n, 1 - t), vscale(m, t))) or n))
        poly = out
        if len(poly) < 3:
            return []
    pieces = []
    for k in range(1, len(poly) - 1):
        a, b, c = poly[0], poly[k], poly[k + 1]
        cr = cross(vsub(b[0], a[0]), vsub(c[0], a[0]))
        if 0.5 * math.sqrt(dot(cr, cr)) < MIN_PIECE:
            continue
        q = Face(g.kind, [a[0], b[0], c[0]], [a[1], b[1], c[1]], None, None, g.col, g.src, g.fn)
        pieces.append(q)
    return pieces


def decal_needs_bake(sheet, f, cache):
    """True when the texels the face covers include transparent ones (bounding box of its texture
    coordinates; a face spanning several tiles looks at the whole texture)."""
    sat = alpha_table(sheet, f.tex, cache)
    if sat is None:
        return False
    w, h, mirror = f.tex[3], f.tex[4], f.tex[6]
    us, vs = [t[0] for t in f.uv], [t[1] for t in f.uv]
    tu, tv = math.floor(min(us) + 1e-6), math.floor(min(vs) + 1e-6)
    if max(us) - tu > 1 + 1e-6 or max(vs) - tv > 1 + 1e-6:
        return True
    x0, x1 = (min(us) - tu) * w, (max(us) - tu) * w
    y0, y1 = (min(vs) - tv) * h, (max(vs) - tv) * h
    if mirror & 2 and tu & 1:
        x0, x1 = w - x1, w - x0
    if mirror & 1 and tv & 1:
        y0, y1 = h - y1, h - y0
    i0, i1 = max(0, math.floor(x0)), min(w, math.ceil(x1))
    j0, j1 = max(0, math.floor(y0)), min(h, math.ceil(y1))
    if i1 <= i0 or j1 <= j0:
        return False
    W = w + 1
    return sat[j1 * W + i1] - sat[j0 * W + i1] - sat[j1 * W + i0] + sat[j0 * W + i0] > 0


def bake_decal(sheet, f, r, img, size, base_faces, baked, reach=DECAL_REACH, keep_alpha=False, under_decal=None):
    """A decal face's texels composited over the surface beneath it (the nearest opaque, non-decal face
    along the decal's normal within DECAL_REACH); texels with nothing beneath keep their own colour.
    keep_alpha: the texels keep the decal's own alpha (drawn alpha-tested over the body, which then
    shows itself where the decal is clear; the composite colour only feeds the filtered edges).
    under_decal(g, w3) -> RGBA: decal layers beneath this one (smaller layer_lift) count as surfaces
    too, ahead of a panel at the same distance, with the colour under_decal gives (build_atlas stacked)."""
    w, h = f.tex[3], f.tex[4]
    x0, y0 = r.fill
    lo = [min(p[k] for p in f.p) - reach for k in range(3)]
    hi = [max(p[k] for p in f.p) + reach for k in range(3)]
    cand = [g for g in base_faces if (not g.decal or (under_decal and g.layer_lift < f.layer_lift - 1e-6))
            and g is not f and all(min(p[k] for p in g.p) <= hi[k] and max(p[k] for p in g.p) >= lo[k] for k in range(3))]
    if under_decal:
        cand.sort(key=lambda g: (not g.decal, -g.layer_lift))
    d = vscale(f.fn, -1.0)
    lib = native()
    if lib is not None:
        import ctypes
        packed, res = _packed_tris(cand), (ctypes.c_double * 3)()
    for j in range(r.h + 2 * PAD):
        v0 = (y0 + j - PAD + 0.5) / h
        for i in range(r.w + 2 * PAD):
            # texels outside the face (its region's bounding box, the padding) carry the
            # face's own edge, not the texture beyond it: a decal that ends inside its
            # texture showed, filtered, a sliver of whatever came next there (a dark
            # line at the Hornet's fender / door join, the next row of its "41" texture)
            u, v = clamp_uv_to_face(f, (x0 + i - PAD + 0.5) / w, v0)
            top = tex_sample(sheet, f.tex, f.col, u, v)
            rgb = top[:3]
            if top[3] < 255:
                w3 = bary_from_uv(f, u, v)
                under = None
                if w3 is not None:
                    pt = tuple(sum(w3[k] * f.p[k][c] for k in range(3)) for c in range(3))
                    o = vadd(pt, vscale(f.fn, reach))
                    best = None
                    if lib is not None:
                        # the loop below in C (fm4arcade_nearest_hit)
                        k = lib.fm4arcade_nearest_hit(packed, len(cand), o[0], o[1], o[2], d[0], d[1], d[2], reach, res)
                        if k >= 0:
                            best = (res[0], cand[k], (1.0 - res[1] - res[2], res[1], res[2]))
                    for g in (cand if lib is None else ()):
                        hit = ray_triangle(o, d, g)
                        # the surface nearest the decal's plane, on either side: the body polygon the
                        # decal lies on is usually in that very plane (the decals themselves are not
                        # candidates).  The first hit from outside could be a mirror or a wing above.
                        if hit and 0.0 <= hit[0] <= 2 * reach and \
                                (best is None or abs(hit[0] - reach) < abs(best[0] - reach)):
                            best = (hit[0], g, hit[1])
                    if best:
                        under = under_decal(best[1], best[2]) if best[1].decal else face_colour_at(sheet, best[1], best[2])
                a = top[3] / 255.0
                if under is not None:
                    rgb = tuple(int(round(top[c] * a + under[c] * (1 - a))) for c in range(3))
                    baked["over the surface beneath"] += 1
                else:
                    # the texel's own colour, untinted: the polygon colour tints what is drawn (the
                    # orange rim's spokes), not the hidden texels the gaps show (its dark brake disc)
                    if top[3] == 0 and f.col != (255, 255, 255):
                        rgb = tex_sample(sheet, f.tex, (255, 255, 255), u, v)[:3]
                    baked["with nothing beneath (own colour)"] += 1
            o = ((r.y + j) * size + r.x + i) * 4
            img[o:o + 3] = bytes(rgb)
            img[o + 3] = top[3] if keep_alpha else 255


def downscale(img, size):
    """Half-size box filter of a square RGBA image."""
    s2 = size // 2
    out = bytearray(s2 * s2 * 4)
    lib = native()
    if lib is not None:
        lib.fm4arcade_downscale(_cbuf(img), size, _cbuf(out))       # the loop below in C
        return out
    for y in range(s2):
        r0 = (2 * y) * size * 4
        r1 = r0 + size * 4
        for x in range(s2):
            a = r0 + 8 * x
            b = r1 + 8 * x
            o = (y * s2 + x) * 4
            for c in range(4):
                out[o + c] = (img[a + c] + img[a + 4 + c] + img[b + c] + img[b + 4 + c] + 2) >> 2
    return out


# FM4's colour maps of this kind: k_8_8_8_8_AS_16_16_16_16 (50) with gamma X / Y / Z, 8in32, swizzle
# ZYXW, tiled - the fetch constant of FM4's Shared.zip grille1.xds [V]; mips stored one after another
# from the mip address (no packed tail: the smallest level kept is 32 x 32).
XDS_HEADER = struct.pack(">7I", 3, 1, 0, 0, 0, 0xFFFF0000, 0xFFFF0000)


def write_xds_8888(rgba, size):
    """A square RGBA image as an FM4 .xds with mips down to 32 x 32."""
    levels = [rgba]
    s = size
    while s > 32:
        levels.append(downscale(levels[-1], s))
        s //= 2
    data = bytearray()
    offsets = []
    for li, lv in enumerate(levels):
        ls = size >> li
        pitch = max(32, xds.align(ls, 32))
        rows = xds.align(ls, 32)
        lin = bytearray(ls * ls * 4)
        lin[0::4], lin[1::4], lin[2::4], lin[3::4] = lv[2::4], lv[1::4], lv[0::4], lv[3::4]   # B G R A = X Y Z W
        raw = bytearray(xds.align(pitch * rows * 4, 4096))
        xds.tile_into(raw, lin, ls, ls, pitch, 4)
        offsets.append(len(data))
        data += xds.endian_swap(raw, 2)
    mip_addr = offsets[1] if len(levels) > 1 else 0
    d0 = (1 << 31) | ((size // 32) << 22) | 0xFE
    d1 = (2 << 6) | 50
    d2 = (size - 1) | ((size - 1) << 13)
    d3 = 0x00000C14
    d4 = (len(levels) - 1) << 6
    d5 = mip_addr | (1 << 9)
    return XDS_HEADER + struct.pack(">6I", d0, d1, d2, d3, d4, d5) + bytes(data)


# FM4's own body textures (a donor's nodamage_lod0.xds): k_DXT4_5_AS_16_16_16_16 (53),
# gamma X / Y / Z, 8in16, swizzle XYZW, tiled, 2048 x 2048, 5.6 MB [V].  DXT5 here: the stdlib port of
# homespace_floor.py's encoder (principal-axis BC1 colour, 8-value BC3 alpha), mips stored as
# write_xds_8888 stores them (one after another, down to 32 x 32, no packed tail).

def _enc565(c):
    r, g, b = (min(255, max(0, int(round(v)))) for v in c)
    return ((r * 31 + 127) // 255) << 11 | ((g * 63 + 127) // 255) << 5 | ((b * 31 + 127) // 255)


def _dec565(v):
    r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
    return ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))


def _bc1_colour(px):
    """BC1 colour half (4-colour mode) of 16 (r, g, b): 8 bytes, little-endian."""
    n = 16.0
    mr = sum(p[0] for p in px) / n
    mg = sum(p[1] for p in px) / n
    mb = sum(p[2] for p in px) / n
    cen = [(p[0] - mr, p[1] - mg, p[2] - mb) for p in px]
    xx = sum(c[0] * c[0] for c in cen)
    yy = sum(c[1] * c[1] for c in cen)
    zz = sum(c[2] * c[2] for c in cen)
    xy = sum(c[0] * c[1] for c in cen)
    xz = sum(c[0] * c[2] for c in cen)
    yz = sum(c[1] * c[2] for c in cen)
    ax = (0.57735, 0.57735, 0.57735)
    for _ in range(6):                                   # power iteration: the principal axis
        v = (xx * ax[0] + xy * ax[1] + xz * ax[2], xy * ax[0] + yy * ax[1] + yz * ax[2],
             xz * ax[0] + yz * ax[1] + zz * ax[2])
        ln = math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2])
        if ln < 1e-9:
            break
        ax = (v[0] / ln, v[1] / ln, v[2] / ln)
    ts = [c[0] * ax[0] + c[1] * ax[1] + c[2] * ax[2] for c in cen]
    t0, t1 = min(ts), max(ts)
    lo = (mr + ax[0] * t0, mg + ax[1] * t0, mb + ax[2] * t0)
    hi = (mr + ax[0] * t1, mg + ax[1] * t1, mb + ax[2] * t1)
    ins = tuple((hi[k] - lo[k]) / 32.0 for k in range(3))
    c0 = _enc565(tuple(hi[k] - ins[k] for k in range(3)))
    c1 = _enc565(tuple(lo[k] + ins[k] for k in range(3)))
    if c0 < c1:
        c0, c1 = c1, c0
    if c0 == c1:                                         # 4-colour mode needs c0 > c1
        if c0 > 0:
            c1 = c0 - 1
        else:
            c0 = 1
    p0, p1 = _dec565(c0), _dec565(c1)
    pal = (p0, p1, tuple((2 * p0[k] + p1[k]) / 3.0 for k in range(3)), tuple((p0[k] + 2 * p1[k]) / 3.0 for k in range(3)))
    bits = 0
    for i, p in enumerate(px):
        best, bi = 1e30, 0
        for j, q in enumerate(pal):
            d = (p[0] - q[0]) ** 2 + (p[1] - q[1]) ** 2 + (p[2] - q[2]) ** 2
            if d < best:
                best, bi = d, j
        bits |= bi << (2 * i)
    return struct.pack("<HHI", c0, c1, bits)


_BC3_W = (1.0, 0.0, 6 / 7.0, 5 / 7.0, 4 / 7.0, 3 / 7.0, 2 / 7.0, 1 / 7.0)


def _bc3_alpha(a):
    """BC3 alpha half (8-value mode) of 16 alpha values: 8 bytes."""
    a0, a1 = max(a), min(a)
    if a0 == a1:
        if a0 < 255:
            a0 += 1
        else:
            a1 = 254
    pal = [a0 * w + a1 * (1 - w) for w in _BC3_W]
    bits = 0
    for i, v in enumerate(a):
        bi = min(range(8), key=lambda j: abs(v - pal[j]))
        bits |= bi << (3 * i)
    return bytes((a0, a1)) + bits.to_bytes(6, "little")


def dxt5_blocks(rgba, size):
    """Linear BC3 blocks (GPU byte order) of a square RGBA image: the C (newer_native: setup\\native\\fm4newer.c, in
    FM4ever Setup's fm4native library) when it is there, the same bytes; else dxt5_blocks_py."""
    try:
        import newer_native
    except ImportError:
        newer_native = None
    if newer_native is not None:
        out = newer_native.dxt5(rgba, size, size)
        if out is not None:
            if newer_native.CHECK:
                newer_native.check("dxt5", out, dxt5_blocks_py(rgba, size))
            return out
    return dxt5_blocks_py(rgba, size)


def dxt5_blocks_py(rgba, size):
    """dxt5_blocks in Python (the reference); flat blocks take a short cut."""
    nb = size // 4
    out = bytearray(nb * nb * 16)
    cache = {}
    for by in range(nb):
        for bx in range(nb):
            px, al = [], []
            for j in range(4):
                o = ((by * 4 + j) * size + bx * 4) * 4
                row = rgba[o:o + 16]
                for i in range(4):
                    px.append((row[4 * i], row[4 * i + 1], row[4 * i + 2]))
                    al.append(row[4 * i + 3])
            key = None
            if px.count(px[0]) == 16 and al.count(al[0]) == 16:
                key = px[0] + (al[0],)
                blk = cache.get(key)
                if blk is None:
                    blk = cache[key] = _bc3_alpha(al) + _bc1_colour(px)
            else:
                blk = _bc3_alpha(al) + _bc1_colour(px)
            o = (by * nb + bx) * 16
            out[o:o + 16] = blk
    return out


def write_xds_dxt5(rgba, size, report=None):
    """A square RGBA image as an FM4 DXT5 colour map (format 53, gamma, 8in16, XYZW) with box-filtered mips
    down to 32 x 32, each level tiled as the GPU reads it."""
    levels = [rgba]
    s = size
    while s > 32:
        levels.append(downscale(levels[-1], s))
        s //= 2
    data = bytearray()
    offsets = []
    for li, lv in enumerate(levels):
        ls = size >> li
        wb = ls // 4
        pitch = max(32, xds.align(wb, 32))
        rows = xds.align(wb, 32)
        raw = bytearray(xds.align(pitch * rows * 16, 4096))
        xds.tile_into(raw, dxt5_blocks(lv, ls), wb, wb, pitch, 16)
        offsets.append(len(data))
        data += xds.endian_swap(raw, 1)
    mip_addr = offsets[1] if len(levels) > 1 else 0
    d0 = (1 << 31) | ((size // 32) << 22) | 0xFE
    d1 = (1 << 6) | 53
    d2 = (size - 1) | ((size - 1) << 13)
    d3 = 0x00000D10
    d4 = (len(levels) - 1) << 6
    d5 = mip_addr | (1 << 9)
    out = XDS_HEADER + struct.pack(">6I", d0, d1, d2, d3, d4, d5) + bytes(data)
    if report is not None:
        report[f"DXT5 {size}"] = f"{len(out):,} bytes, {len(levels)} levels"
    return out


# The atlas upscaled part by part (build --upscale): each region (a texture, a baked
# decal, a colour, a swatch) cut out with its padding plus UPSCALE_EDGE texels of
# edge replication, so nothing bleeds across parts; colour and alpha (as a grey
# image) through the upscaler; the region put back at 4x; the 4x atlas halved (box)
# to 2x, stored as DXT5. Methods: Real-ESRGAN's official ncnn-vulkan runner (the
# trial, x4plus-anime kept the lettering clean). "mixed": x4plus-anime for every
# part except fine repeating patterns (wire mesh, radiator fins), which the model
# smears into streaks; those keep the arcade texels (nearest, 4x). A pattern: a
# texture (not a decal, no transparent texels) on less than PATTERN_MAX_AREA of the
# car whose high-passed luminance has a standard deviation of at least
# PATTERN_MIN_HP and repeats (normalised autocorrelation PATTERN_MIN_PERIOD at a lag
# of 3-16 texels). The car's "upscale_override" ({"page:x:y": method}) has the last
# word. "nearest": every part 4x by texel repetition (the path the fine patterns
# take in "mixed"), stored the same way; a method of its own for comparison, without
# the Real-ESRGAN runner. The default (no --upscale) is the arcade's own texels,
# uncompressed: the choice for all five arcade cars (after the nearest / mixed
# comparison); the upscale methods stay as options.
UPSCALE_EDGE = 8
UPSCALERS = {"realesrgan-anime": "realesrgan-x4plus-anime", "mixed": "realesrgan-x4plus-anime", "nearest": None}
PATTERN_MAX_AREA = 0.5          # m^2 of the car: the big painted panels are never patterns
PATTERN_MIN_HP = 12.0
PATTERN_MIN_PERIOD = 0.65


def region_is_pattern(img, size, x0, y0, w, h):
    """(pattern?, high-pass std, periodicity) of an atlas region's interior (no padding)."""
    x0, y0, w, h = x0 + PAD, y0 + PAD, w - 2 * PAD, h - 2 * PAD
    if w < 8 or h < 8:
        return False, 0.0, 0.0
    lum = [[(img[o] + img[o + 1] + img[o + 2]) / 3.0 for o in range(((y0 + j) * size + x0) * 4, ((y0 + j) * size + x0 + w) * 4, 4)]
           for j in range(h)]
    # 5 x 5 box blur (edges clamped), separable
    rows = []
    for row in lum:
        rows.append([sum(row[min(w - 1, max(0, i + d))] for d in range(-2, 3)) / 5.0 for i in range(w)])
    hp = [[lum[j][i] - sum(rows[min(h - 1, max(0, j + d))][i] for d in range(-2, 3)) / 5.0 for i in range(w)]
          for j in range(h)]
    flat = [v for row in hp for v in row]
    mean = sum(flat) / len(flat)
    den = sum((v - mean) ** 2 for v in flat)
    hps = math.sqrt(den / len(flat))
    if den <= 0:
        return False, 0.0, 0.0
    best = 0.0
    for lag in range(3, 17):
        if w > 2 * lag:
            best = max(best, sum(row[i] * row[i + lag] for row in hp for i in range(w - lag)) / den)
        if h > 2 * lag:
            best = max(best, sum(hp[j][i] * hp[j + lag][i] for j in range(h - lag) for i in range(w)) / den)
    return hps >= PATTERN_MIN_HP and best >= PATTERN_MIN_PERIOD, hps, best


def upscale_methods(img, size, regions, method, areas, override, report):
    """{region index: "upscaler" | "nearest"} for the regions upscale_atlas works on."""
    out = {}
    for k, (x0, y0, w, h, kind, *rest) in enumerate(regions):
        if kind in ("col", "swatch"):
            continue
        key = rest[0] if rest else None
        m = "nearest" if method == "nearest" else "upscaler"
        if method == "mixed" and kind == "tex":
            tex = key[1]
            alpha = any(img[((y0 + j) * size + x0 + i) * 4 + 3] < 255 for j in range(h) for i in range(w))
            if not alpha and areas.get(key, 0.0) < PATTERN_MAX_AREA:
                pat, hps, per = region_is_pattern(img, size, x0, y0, w, h)
                if pat:
                    m = "nearest"
            name = f"{tex[0]}:{tex[1]}:{tex[2]}"
            if name in override:
                m = "nearest" if override[name] == "nearest" else "upscaler"
                report["upscale: parts set by the car's override"] += 1
            if m == "nearest":
                report["upscale: fine patterns kept as the arcade's texels"] += 1
                report[f"upscale: pattern texture {name} ({tex[3]}x{tex[4]})"] = "nearest"
        elif method == "mixed" and kind == "decal" and len(rest) > 1 and rest[1]:
            # a decal (a texture with transparent texels) only by the car's override: a mesh painted into
            # one (the 911's nose) that the upscaler smears into streaks
            tex = rest[1]
            name = f"{tex[0]}:{tex[1]}:{tex[2]}"
            if override.get(name) == "nearest":
                m = "nearest"
                report[f"upscale: decal texture {name} ({tex[3]}x{tex[4]}), by the car's override"] = "nearest"
        out[k] = m
    return out


def upscale_atlas(img, size, regions, method, tool, work, report, areas=None, override=None):
    """(4x atlas RGBA bytearray, size * 4).  regions: [(x, y, w, h, kind, key)] of build_atlas (with
    padding); areas: {region key: m^2 of the car} (the "mixed" method's pattern test)."""
    import subprocess
    if method not in UPSCALERS:
        raise RomError(f"unknown upscale method {method} (known: {', '.join(UPSCALERS)})")
    exe = models = None
    if UPSCALERS[method]:
        tool = Path(tool)
        exe = tool if tool.is_file() else tool / "realesrgan-ncnn-vulkan.exe"
        models = exe.parent / "models"
        if not exe.is_file():
            raise RomError(f"no Real-ESRGAN runner at {exe}")
    work = Path(work)
    if work.exists():
        shutil.rmtree(work)
    for d in ("rgb", "alpha", "rgb4", "alpha4"):
        (work / d).mkdir(parents=True)
    E = UPSCALE_EDGE
    done = []
    methods = upscale_methods(img, size, regions, method, areas or {}, override or {}, report)
    for k, (x0, y0, w, h, kind, *_) in enumerate(regions):
        if methods.get(k) != "upscaler":
            continue
        W, H = w + 2 * E, h + 2 * E
        rgb = bytearray(W * H * 4)
        alp = bytearray(W * H * 4)
        for j in range(H):
            sy = min(max(y0 + j - E, y0), y0 + h - 1)
            for i in range(W):
                sx = min(max(x0 + i - E, x0), x0 + w - 1)
                o = (sy * size + sx) * 4
                q = (j * W + i) * 4
                rgb[q:q + 3] = img[o:o + 3]
                rgb[q + 3] = 255
                a = img[o + 3]
                alp[q:q + 4] = bytes((a, a, a, 255))
        xds.write_png(work / "rgb" / f"r{k:03d}.png", W, H, bytes(rgb))
        xds.write_png(work / "alpha" / f"r{k:03d}.png", W, H, bytes(alp))
        done.append(k)
    for src, dst in (("rgb", "rgb4"), ("alpha", "alpha4")) if done else ():
        r = subprocess.run([str(exe), "-i", str(work / src), "-o", str(work / dst), "-n", UPSCALERS[method], "-s", "4",
                            "-m", str(models), "-f", "png"], capture_output=True, text=True)
        if r.returncode:
            raise RomError(f"Real-ESRGAN failed ({r.returncode}): {r.stderr[-400:]}")
    S = size * 4
    big = bytearray(S * S * 4)
    # flat regions (colours, swatches) and anything not upscaled (fine patterns): nearest
    for x0, y0, w, h, kind, *_ in regions:
        for j in range(h * 4):
            o = ((y0 + j // 4) * size + x0) * 4
            src = img[o:o + w * 4]
            row = bytearray(w * 16)
            for i in range(w):
                row[i * 16:(i + 1) * 16] = src[i * 4:i * 4 + 4] * 4
            q = ((y0 * 4 + j) * S + x0 * 4) * 4
            big[q:q + w * 16] = row
    for k in done:
        x0, y0, w, h, kind = regions[k][:5]
        cw, ch, crgb, _ = xds.read_png(work / "rgb4" / f"r{k:03d}.png")[:4]
        aw, ah, calp, _ = xds.read_png(work / "alpha4" / f"r{k:03d}.png")[:4]
        if (cw, ch) != ((w + 2 * E) * 4, (h + 2 * E) * 4) or (aw, ah) != (cw, ch):
            raise RomError(f"region {k}: upscaled size {cw}x{ch}, expected {(w + 2 * E) * 4}x{(h + 2 * E) * 4}")
        cb = 4 if len(crgb) == cw * ch * 4 else 3
        ab = 4 if len(calp) == aw * ah * 4 else 3
        for j in range(h * 4):
            sj = j + E * 4
            q = ((y0 * 4 + j) * S + x0 * 4) * 4
            for i in range(w * 4):
                si = i + E * 4
                c = (sj * cw + si) * cb
                a = (sj * aw + si) * ab
                big[q + 4 * i:q + 4 * i + 3] = crgb[c:c + 3]
                big[q + 4 * i + 3] = calp[a]
    # (Keeping the arcade texels
    # for small dark details on
    # the painted panels, tried)
    report["upscaled"] = (f"{method}: {len(done)} regions 4x ({size} -> {S})" if UPSCALERS[method] else
                          f"{method}: every region 4x by texel repetition ({size} -> {S})")
    shutil.rmtree(work)
    return big, S


# ----------------------------------------------------------------------------------------------
# FM4 models (carbin.py's grammar; vertex fields as fm3conv.py writes them)


MAT_BODY = "body"
MAT_GLASS = "window"                # the cockpit's windows: seen through from inside
PART_UNDER = "undercarriagea"       # FM4 part names (the donor's): the game skips parts with other names
PART_WINDSCREEN = "lexanF"          # the cockpit's window part
PART_WINDOWS = "lexanLR"            # the windows seen from outside (the donor's window part in _lod0 and LOD1-5)
PART_LENSES = "lexanLHL"            # the headlight covers (the donor's headlight lens part)
CLEAR_GLASS = (233, 232, 233, 0)    # the window shader's texels: alpha 0 = clear (the donor's)
GLASS_INSET = 0.006                 # metres the cockpit's window lies inside the outside glass
MAT_LENS = "glass"                  # the lamp covers: FM4's clear lens (the donor's headlight lexanLHL)
MAT_DECAL = "liveryBadge"           # decals: FM4's alpha-tested badge on the body (the donor's driver names: in its
                                    # body part, opaque draw list, texels with alpha 0 around the lettering), so
                                    # the body itself shows round a decal, not a baked copy of it
MAT_UNDER = "undercarriage"
NO_DAMAGE = b"\x00\x00\x03\xff"     # the per-vertex damage word of a vertex that does not deform
SH_C00 = 0.83                       # FM4's open body surfaces: c00 about 0.83, |L1| about 0.97 (donor body)
SH_L1 = 0.96
UV1_SCALE = 20.0                    # FM4 bodies' UV1 = (20 x, 20 z + 1): a top-down projection [V: donor fit]
SUB_RAW24 = bytes(7) + b"\x01" + bytes(16)
SUB_RAW32 = struct.pack(">8f", 1, 1, 1, 1, 0, 0, 1, 1)
CABIN_AHEAD = 1.3                   # the cabin from the cockpit eye: 1.3 m forward (the windscreen's foot)
CABIN_BEHIND = 0.9                  # and 0.9 m back (the engine bulkhead and rear window)


def underside(faces, report, points=None):
    """A floor under the car that faces down, in FM4's `undercarriage` material: the material FM4's
    drop shadow is cast by (hzmodelfix.py).  The convex hull of the car seen from above, at
    the lowest point of its body (+5 mm).  points: (the sorted rounded plan points, y) already made from the
    faces (underside_points; fm23car's floor_tris in C), in place of faces."""
    if points is None:
        pts, y = underside_points(faces)
    else:
        pts, y = points

    def turn(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])
    lower, upper = [], []
    for p in pts:
        while len(lower) >= 2 and turn(lower[-2], lower[-1], p) <= 0:
            lower.pop()
        lower.append(p)
    for p in reversed(pts):
        while len(upper) >= 2 and turn(upper[-2], upper[-1], p) <= 0:
            upper.pop()
        upper.append(p)
    hull = lower[:-1] + upper[:-1]
    cx = sum(p[0] for p in hull) / len(hull)
    cz = sum(p[1] for p in hull) / len(hull)
    out = []
    down = (0.0, -1.0, 0.0)
    for i in range(len(hull)):
        a, b = hull[i], hull[(i + 1) % len(hull)]
        tri = [(cx, y, cz), (a[0], y, a[1]), (b[0], y, b[1])]
        g = cross(vsub(tri[1], tri[0]), vsub(tri[2], tri[0]))
        if dot(g, down) < 0:
            tri = [tri[0], tri[2], tri[1]]
        out.append(Face("under", tri, [down] * 3, None, None, (20, 20, 20), 0, down))
    report["underside"] = f"{len(out)} triangles at y {y:.3f} (drop shadow)"
    return out


def underside_points(faces):
    """underside's plan points (sorted, rounded to 0.1 mm, each once) and floor height."""
    pts = [(p[0], p[2]) for f in faces if f.kind == "opaque" for p in f.p]
    y = min(p[1] for f in faces if f.kind == "opaque" for p in f.p) + 0.005
    return sorted(set((round(x, 4), round(z, 4)) for x, z in pts)), y


COCKPIT_INSET = 0.0015      # metres the cockpit file's copy of a panel lies behind the _lod0 copy
COCKPIT_DECAL_INSET = 0.00075   # and of a decal: less than the layer spacing (model2car.DECAL_LAYER)
COCKPIT_DECAL_MAT = None        # the cockpit file's decal copies: left out.  Drawn with _lod0 in the
                                # showroom, liveryBadge copies came out black there and `badge` ones
                                # blotchy (FM4 garage renders of a posed Hornet); without
                                # them the showroom is right, and the cockpit view shows the panels
                                # without their decals (the hood and chase cameras draw _lod0 only)


def inset_copies(faces, inset):
    """Copies of faces moved `inset` behind their front side, each corner along the mean face normal of
    the faces sharing it (neighbours stay joined), keeping their atlas mapping."""
    acc = {}
    for f in faces:
        for p in f.p:
            a = acc.setdefault(_pos_key(p), [0.0, 0.0, 0.0])
            for k in range(3):
                a[k] += f.fn[k]
    out = []
    for f in faces:
        pts = []
        for p in f.p:
            n = norm(tuple(acc[_pos_key(p)])) or f.fn
            if dot(n, f.fn) < 0.2:
                n = f.fn
            pts.append(vsub(p, vscale(n, inset)))
        g = Face(f.kind, pts, f.n, f.uv, f.tex, f.col, f.src, f.fn)
        g.uv_atlas, g.decal, g.talpha, g.opacity, g.region = f.uv_atlas, f.decal, f.talpha, f.opacity, f.region
        out.append(g)
    return out


def tangent_of(f):
    """-dP/dv of the face's atlas mapping (FM4's tangent column), or None."""
    (p0, p1, p2), (t0, t1, t2) = f.p, f.uv_atlas
    e1, e2 = vsub(p1, p0), vsub(p2, p0)
    du1, dv1 = t1[0] - t0[0], t1[1] - t0[1]
    du2, dv2 = t2[0] - t0[0], t2[1] - t0[1]
    r = du1 * dv2 - du2 * dv1
    if abs(r) < 1e-14:
        return None
    bt = ((e2[0] * du1 - e1[0] * du2) / r, (e2[1] * du1 - e1[1] * du2) / r, (e2[2] * du1 - e1[2] * du2) / r)
    return norm(vscale(bt, -1.0))


def _pool(n, stride, data):
    p = carbin.Pool()
    p.version, p.count, p.stride, p.flag, p.value, p.offset, p.data = 2, n, stride if n else 0, None, None, None, data
    return p


def make_sub(mat, lod, tr, idx, big):
    s = carbin.Subsection()
    s.offset = None
    s.head5 = b"\x00\x00\x00\x03\x00"
    s.uvx = struct.pack(">8f", *tr)
    s.raw36 = bytes(32) + struct.pack(">I", 2)
    s.material = mat
    s.lod = lod
    s.prim = 6
    s.raw24 = SUB_RAW24
    s.raw32 = SUB_RAW32
    ib = carbin.IndexBuffer()
    ib.version, ib.extra, ib.offset = 3, None, None
    ib.size = 4 if big else 2
    ib.count = len(idx)
    ib.data = struct.pack(f">{len(idx)}{'I' if big else 'H'}", *idx)
    s.ib = ib
    s.tail4 = bytes(4)
    return s


def make_part(name, subs_in, lod0_pool, damage, report, index32=None, uv1=True):
    """carbin.Part from [(lod, material, faces)]: one vertex per face corner (flat arcade shading keeps
    its facets), each triangle a 3-index strip.  lod0_pool True: every vertex in the LOD0 pool (_lod0 and
    _cockpit files); False: the LOD1-5 pool (the lower-LOD file); "split": LOD0 subsections in the LOD0
    pool and the others in the LOD1-5 pool (a wheel file).  index32: 32-bit indices (default: as the
    LOD0 pool); uv1 False: UV1 zero (wheels)."""
    allp = [p for _, _, faces in subs_in for f in faces for p in f.p]
    lo = [min(p[k] for p in allp) for k in range(3)]
    hi = [max(p[k] for p in allp) for k in range(3)]
    off = [fm3conv.f32((lo[k] + hi[k]) / 2) for k in range(3)]
    half = [fm3conv.f32(max((hi[k] - lo[k]) / 2, 1e-4)) for k in range(3)]
    hm = math.sqrt(sum(h * h for h in half))
    big = bool(lod0_pool) if index32 is None else index32
    restart = 0x00FFFFFF if big else 0xFFFF
    pools = {0: [bytearray(), 0], 1: [bytearray(), 0]}       # LOD0 pool, LOD1-5 pool: data, count
    subs = []
    shared = {}                          # one set of vertices per face list (LOD1 and LOD2 share theirs)
    for lod, mat, faces in subs_in:
        which = (0 if lod == 0 else 1) if lod0_pool == "split" else (0 if lod0_pool else 1)
        if (which, id(faces)) in shared:
            tr, idx = shared[(which, id(faces))]
            subs.append(make_sub(mat, lod, tr, idx, big))
            continue
        verts, nv = pools[which]
        uv0 = [t for f in faces for t in f.uv_atlas]
        uv1s = [(UV1_SCALE * p[0], UV1_SCALE * p[2] + 1.0) if uv1 else (0.0, 0.0) for f in faces for p in f.p]
        tr = []
        for uvl in (uv0, uv1s):
            for axis in (0, 1):
                tr += list(fm3conv.uv_transform([t[axis] for t in uvl]))
        idx = []
        k = 0
        for f in faces:
            tg = tangent_of(f)
            for c in range(3):
                p = f.p[c]
                lx, ly, lz = p[0] - off[0], p[1] - off[1], p[2] - off[2]
                ln = math.sqrt(lx * lx + ly * ly + lz * lz)
                if ln > 0:
                    pos = (fm3conv.s16(lx / ln), fm3conv.s16(ly / ln), fm3conv.s16(lz / ln), fm3conv.s16(min(1.0, ln / hm)))
                else:
                    pos = (0, 0, 0, 0)
                u0, v0 = f.uv_atlas[c]
                u1, v1 = uv1s[k]
                n = norm(f.n[c]) or (0.0, 1.0, 0.0)
                q = fm3conv.frame_quaternion(n, tg)
                verts += struct.pack(">4h4H4h4h", *pos,
                                     fm3conv.enc_uv(u0, tr[0], tr[1]), fm3conv.enc_uv(v0, tr[2], tr[3]),
                                     fm3conv.enc_uv(u1, tr[4], tr[5]), fm3conv.enc_uv(v1, tr[6], tr[7]),
                                     *(fm3conv.s16(x) for x in q),
                                     fm3conv.s16(SH_C00), fm3conv.s16(-SH_L1 * n[1]), fm3conv.s16(SH_L1 * n[2]),
                                     fm3conv.s16(-SH_L1 * n[0]))
                k += 1
            idx += [nv, nv + 1, nv + 2, restart]
            nv += 3
        if nv > (0xFFFFFF if big else 0xFFFF):
            raise RomError(f"part {name}: {nv} vertices do not fit its index size")
        pools[which][1] = nv
        idx = idx[:-1]
        shared[(which, id(faces))] = (tr, idx)
        subs.append(make_sub(mat, lod, tr, idx, big))
    p = carbin.Part()
    p.offset = None
    p.version = 5
    p.xform = struct.pack(">9f", *off, *(-h for h in half), *half)
    # the mean local vertex position, then FM4's constant tail (0, 1, 1)
    mean = [sum(q[k] for q in allp) / len(allp) - off[k] for k in range(3)]
    p.raw28 = struct.pack(">f3f3I", 1.0, *mean, 0, 1, 1)
    p.n16, p.recs16, p.raw4, p.m2, p.recs2 = 0, b"", struct.pack(">I", 1), 0, b""
    transparent = any(m.lower() in carbin.TRANSPARENT_MATERIALS for _, m, _ in subs_in)
    p.raw12 = struct.pack(">3I", 0x01000000 if transparent else 0, 0, 0x01000000)
    p.name = name
    p.one, p.one2 = 1, 1
    p.subs = subs
    (d0, n0), (d1, n1) = pools[0], pools[1]
    p.pool_lod0, p.pool_lod = _pool(n0, 32, bytes(d0)), _pool(n1, 32, bytes(d1))
    p.flag = 1 if damage else 0
    p.aux_lod0 = _pool(n0, 4, NO_DAMAGE * n0) if damage and n0 else _pool(0, 0, b"")
    p.aux_lod = _pool(n1, 4, NO_DAMAGE * n1) if damage and n1 else _pool(0, 0, b"")
    report["FM4 vertices"] += n0 + n1
    return p


def make_model(template, parts, lods):
    """A body file: the template's head and model fields with these parts and their draw lists."""
    c = carbin.Carbin()
    c.kind, c.lights, c.size, c.head = carbin.KIND_BODY, None, None, template.head
    m = carbin.Model()
    t = template.model
    m.offset = None
    m.version, m.a, m.b, m.n1, m.c, m.recs8c, m.block, m.d, m.trailer = \
        t.version, t.a, t.b, t.n1, t.c, t.recs8c, t.block, t.d, t.trailer
    m.parts = parts
    k = len(lods)
    m.lists = [[] for _ in range(2 * k)]
    for pi, p in enumerate(parts):
        for si, s in enumerate(p.subs):
            li = lods.index(s.lod)
            transparent = s.material.lower() in carbin.TRANSPARENT_MATERIALS
            m.lists[li if transparent else k + li].append((pi << 16) | si)
    c.model = m
    return c


MAT_WHEEL = "inner_rim"   # FM4's wheel material that is drawn at every speed (ps
                          # AB9B..., alpha c57.x only): no 3D-rim / rim-picture swap, and
                          # REAL WHEELS' spoke blur (rim set shaders only) never takes it


def collapse(data):
    """A model with every vertex moved onto its part's centre: it loads as the original, draws nothing
    (FM4's tyre on the rim, the brake disc and calliper: the arcade wheel has its own tyre and no
    brake). The tyre templates also carry a second LOD0 pool (part flag 1, 16-byte FLOAT16
    positions: the shape FM4 morphs the tyre to for the car's rim size) that FM4 draws from: zeroed
    too. With only the main pool zeroed, FM4 drew its full tyre at the hub (hidden inside the arcade
    wheel until the Hornet's wheel_inset moved the arcade wheel inboard: a second, outboard set)."""
    c = carbin.Carbin.parse(data)
    for p in c.model.parts:
        for pool in (p.pool_lod0, p.pool_lod):
            d = bytearray(pool.data)
            for i in range(pool.count):
                o = i * pool.stride
                d[o:o + 8] = bytes(8)
            pool.data = bytes(d)
        for pool in (p.aux_lod0, p.aux_lod):
            if pool is not None and pool.count:
                pool.data = bytes(len(pool.data))
    return c.to_bytes()


def build_wheel(rom, car, sheet, media, report, tyre_width=None):
    """{file: bytes} of media\\wheels\\<MediaName>\\: the arcade wheel as FM4's wheel model (LOD0-2 the
    detailed model, LOD3-5 the second level), its textures, and the head FM4 sizes the wheel by.
    car["wheel_inset"] (metres, with tyre_width the donor's tyre width in metres): the drawn wheel moved
    that far inboard inside its own model (the head's extents unchanged, so FM4 sizes it as before)."""
    hi, lo = [], []
    rep = Counter()
    if car.get("model2"):
        import model2car
        hi = model2car.car_faces(rom, [car["wheel_hi"]], sheet, car["sheet_block"], rep)
        lo = model2car.car_faces(rom, [car["wheel_lo"]], sheet, car["sheet_block"], rep)
    else:
        words = rom.vrom()
        model_faces(words, car["wheel_hi"], (0.0, 0.0, 0.0), hi, rep, car.get("colour_table"))
        model_faces(words, car["wheel_lo"], (0.0, 0.0, 0.0), lo, rep, car.get("colour_table"))
    xs = [p[0] for f in hi for p in f.p]
    cx = (min(xs) + max(xs)) / 2          # FM4's wheel origin is the tyre's mid-plane
    for f in hi + lo:
        f.p = [(p[0] - cx, p[1], p[2]) for p in f.p]
        f.kind = "opaque"
    size, img, _ = build_atlas(sheet, [hi, lo], rep, max_size=1024, reach=0.25)
    report["wheel"] = (f"arcade {car['wheel_hi']:#x} / {car['wheel_lo']:#x}: {len(hi)} / {len(lo)} triangles, "
                       f"atlas {rep['atlas']}, decal texels over a surface / with nothing beneath "
                       f"{rep.get('decal texels over the surface beneath', 0)} / "
                       f"{rep.get('decal texels with nothing beneath (own colour)', 0)}")
    tmpl = carbin.Carbin.parse(TEMPLATE_WHEEL())
    part = make_part("wheel", [(0, MAT_WHEEL, hi), (1, MAT_WHEEL, hi), (2, MAT_WHEEL, hi), (3, MAT_WHEEL, lo),
                               (4, MAT_WHEEL, lo), (5, MAT_WHEEL, lo)], "split", False, report, index32=True, uv1=False)
    c = make_model(tmpl, [part], [0, 1, 2, 3, 4, 5])
    c.kind = carbin.KIND_WHEEL
    # the 12 head floats FM4 sizes a wheel by (fm3conv.wheel_head_floats): x extents of the tyre and rim,
    # the rim and tyre radii; the arcade wheel is one piece, so its own extents and outer radius, the rim
    # at the radius where the arcade picture's tyre wall starts (0.68 of the outer)
    pts = [p for f in hi for p in f.p]
    x0, x1 = min(p[0] for p in pts), max(p[0] for p in pts)
    r = max(math.hypot(p[1], p[2]) for p in pts)
    floats = [x0, x0, x1, x1, x0, x0, x1, x1, r, 0.68 * r, r, r]
    c.head = tmpl.head[:0x18] + struct.pack(">12f", *floats)
    inset = car.get("wheel_inset")
    if inset:
        if not tyre_width:
            raise RomError("wheel_inset needs the donor's tyre width")
        # the model is the left wheel (outer face at -x; FM4 mirrors it for the right): +x is inboard.
        # FM4 scales x by tyre width / (x1 - x0), so the model moves inset * (x1 - x0) / tyre width.
        shift = inset * (x1 - x0) / tyre_width
        for f in hi + lo:
            f.p = [(p[0] + shift, p[1], p[2]) for p in f.p]
        part = make_part("wheel", [(0, MAT_WHEEL, hi), (1, MAT_WHEEL, hi), (2, MAT_WHEEL, hi), (3, MAT_WHEEL, lo),
                                   (4, MAT_WHEEL, lo), (5, MAT_WHEEL, lo)], "split", False, Counter(), index32=True,
                         uv1=False)
        c = make_model(tmpl, [part], [0, 1, 2, 3, 4, 5])
        c.kind = carbin.KIND_WHEEL
        c.head = tmpl.head[:0x18] + struct.pack(">12f", *floats)
        report["wheel moved inboard in its model (drawn only; the donor's track stays)"] = f"{inset:.3f} m"
    data = c.to_bytes()
    probs = carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4)
    if probs:
        raise RomError(f"wheel model fails FM4's checks: {probs[:3]}")
    full = write_xds_8888(img, size)
    half = write_xds_8888(downscale(img, size), size // 2)
    out = OrderedDict([(f"{media.lower()}.carbin", data), ("wheel_lod0.xds", full), ("wheel.xds", half)])
    for k in range(4):
        out[f"wheel{k}.xds"] = half           # the rim pictures (unused: the model has no blur_rim)
    out["shadersettings.xml"] = wheel_shader_settings(car).encode("ascii")
    if "wheel_min_diffuse" in car:
        report["wheel lighting (inner_rim MinDiffuse)"] = car["wheel_min_diffuse"]
    return out, (x0, x1, r), img, size, hi


# The brake-disc shader's defaults (Shared.zip ShaderSettings\Normal.xml <inner_rim>) light the arcade
# wheel's silver spokes almost black in FM4's own renders; full diffuse keeps the arcade texture's silver
# (MinDiffuse 0 black, 0.5 dark grey, 1.0 silver).
WHEEL_SHADER_SETTINGS = """<ShaderSettings>
  <inner_rim>
    <MinDiffuse value="1.0"/>
    <UseDiffuseInsteadOfSH value="1.0"/>
  </inner_rim>
</ShaderSettings>
"""


def wheel_shader_settings(car):
    """The wheel folder's shadersettings.xml: WHEEL_SHADER_SETTINGS, with the car's ARCADE
    "wheel_min_diffuse" in place of MinDiffuse 1.0 when it has one."""
    if "wheel_min_diffuse" not in car:
        return WHEEL_SHADER_SETTINGS
    return WHEEL_SHADER_SETTINGS.replace('<MinDiffuse value="1.0"/>',
                                         f'<MinDiffuse value="{float(car["wheel_min_diffuse"])}"/>')


# A matte body (ARCADE "matte"): the car's own media\cars\<MediaName>\shadersettings.xml.  FM4's body
# shader reflects the environment by a Fresnel term (Shared.zip ShaderSettings\Normal.xml <body>
# FresnelScalar 0.9, <liveryBadge> 0.3); its matte factory paints set it to 0 (LAM_Reventon_08 and
# LAM_SestoElemento_11 colorshadersettings1.xml, FER_599GTO_11, MAS_GranTurismoS_10, the Cougar
# Eliminator's body_3).  A normal (non-metallic) paint has no other specular term on <body> (Normal.xml:
# SpecularAmount, SpecularAmount2 / 3 and SpecularCubeScalar 0); they are set to 0 here as well, so a
# metallic repaint (Metallic.xml raises them) stays flat if the car's settings are applied after the
# paint style's.  Car-wide rather than per colour (ColorShaderSettings<n>.xml): any colour stays matte.
MATTE_SHADER_SETTINGS = """<ShaderSettings>
  <body>
    <FresnelScalar value="0.0"/>
    <SpecularAmount value="0.0"/>
    <SpecularCubeScalar value="0.0"/>
    <SpecularAmount2 value="0.0"/>
    <SpecularAmount3 value="0.0"/>
  </body>
  <liveryBadge>
    <FresnelScalar value="0.0"/>
    <SpecularAmount value="0.0"/>
  </liveryBadge>
  <cockpit_body>
    <FresnelScalar value="0.0"/>
    <SpecularAmount value="0.0"/>
    <SpecularCubeScalar value="0.0"/>
    <SpecularAmount2 value="0.0"/>
  </cockpit_body>
</ShaderSettings>
"""
# ARCADE "matte": "highlight" (Daytona USA 2): no environment reflection either, but a sun highlight on the
# outside paint and decals, as the arcade draws one (Model 3 has no environment map; the Scorpio's body
# polygons have specular on, amount 38 of 63, shininess 1: Supermodel PolyHeader SpecularEnabled /
# SpecularValue / Shininess).  FM4's normal paint has no sun highlight of its own (Normal.xml <body>
# SpecularAmount 0 at SpecularPower 75: its shine is the Fresnel reflection), so SpecularAmount is set
# (ARCADE "specular") at FM4's power.  The cockpit stays fully matte.
def matte_highlight_shader_settings(amount):
    text = MATTE_SHADER_SETTINGS
    for tag in ("body", "liveryBadge"):
        old = f'<{tag}>\n    <FresnelScalar value="0.0"/>\n    <SpecularAmount value="0.0"/>'
        if old not in text:
            raise RomError(f"MATTE_SHADER_SETTINGS: no <{tag}> SpecularAmount")
        text = text.replace(old, old.replace('<SpecularAmount value="0.0"/>', f'<SpecularAmount value="{float(amount)}"/>'))
    return text
# (<cockpit_body>: in the cockpit view FM4 draws the cockpit file's `body` with
# Normal.xml's <cockpit_body> settings, FresnelIndex 1.45 and FresnelScalar 0.9 [draw
# 441, ps c93 / c94 = 1.45 / 0.9 against the outside body's 1.55 / 0 with this file]:
# the Hornet's in-car bonnet and dashboard reflected the sky and cabin there while
# the outside was matte. FM4's own cars override cockpit_ materials the same way.)


def TEMPLATE_WHEEL():
    from fzip import FZip
    z = FZip(DATA / "extracted" / "disc1" / "media" / "wheels" / "MCL_F1_93.zip")
    data = z.read(next(i for i in z.infos() if i.filename.lower().endswith(".carbin")))
    z.close()
    return data


def tyre_folders(media):
    """{path in the pack: bytes}: media\\wheels\\Tire<A|B|C><MediaName>\\ - the car's own tyre models,
    which FM4 draws on the rim instead of its generic ones: FM4's generic tyres
    collapsed to nothing, so only the arcade wheel's own tyre shows."""
    from fzip import FZip
    out = OrderedDict()
    for letter, zname in (("A", "tirea.zip"), ("B", "TireB.zip"), ("C", "TireC.zip")):
        z = FZip(DATA / "extracted" / "disc1" / "media" / "wheels" / zname)
        folder = f"media/wheels/Tire{letter}{media}/"
        for i in z.infos():
            n = i.filename.split("/")[-1]
            low = n.lower()
            if low.endswith(".carbin"):
                out[folder + f"tire{letter.lower()}{media.lower()}.carbin"] = collapse(z.read(i))
            elif low.endswith(".xds"):
                out[folder + n] = z.read(i)
        z.close()
    return out


def eye_of(f, donor_id):
    """The donor's cockpit eye in model space: CarPartPositions PartId 9 plus CameraOverrides'
    cockpit offset, z negated."""
    p = f.execute("SELECT PartPosX, PartPosY, PartPosZ FROM CarPartPositions WHERE Ordinal=? AND PartId=9",
                  (donor_id,)).fetchone()
    o = f.execute("SELECT CamCockpitOffsetX, CamCockpitOffsetY, CamCockpitOffsetZ FROM CameraOverrides "
                  "WHERE CarId=?", (donor_id,)).fetchone() or (0.0, 0.0, 0.0)
    return (p[0] + o[0], p[1] + o[1], -(p[2] + o[2]))


# The countdown's in-car camera: FM4's generic media\Camera\321Cams.xml, the one
# IsInCockpit="1" cut (PosAnimType PartSpace, CarPart "handsAnchor"), every key at
# (0.0079, 0.1628, -0.6645) from the part, the same for every car. The part is the
# steering-wheel anchor, CarPartPositions PartId 9 [V: the Scorpio's cockpit file drawn
# offline from PartId 9 plus this offset, z negated as the cockpit eye's, the cage,
# gauges, window net and the seat's wing in the same places]. It ignores the per-car
# CamCockpitOffset, so on a car whose cockpit eye was moved (the arcade cars) it looks
# from elsewhere: the Scorpio's from 78 cm behind its race eye, at the donor's head.
COUNTDOWN_EYE_OFFSET = (0.007902, 0.162776, -0.664501)


def countdown_eye(f, donor_id, shift=None):
    """The countdown camera's eye in model space: PartId 9 (moved by ARCADE "driver_shift") plus
    COUNTDOWN_EYE_OFFSET, z negated."""
    p = f.execute("SELECT PartPosX, PartPosY, PartPosZ FROM CarPartPositions WHERE Ordinal=? AND PartId=9",
                  (donor_id,)).fetchone()
    sx, sy = shift or (0.0, 0.0)
    o = COUNTDOWN_EYE_OFFSET
    return (p[0] + sx + o[0], p[1] + sy + o[1], -(p[2] + o[2]))


def choose_incar(car, incar, lod0, eye, eye2, report):
    """(the in-car faces drawn in _lod0 instead (ARCADE "outside_only"), the faces of the cockpit file) of
    the arcade in-car model `incar`, chosen for the cockpit eye and the countdown eye `eye2`."""
    # The arcade's in-car view model alone (its dashboard, side walls and its own bonnet, the
    # decals baked opaque over the layers beneath), no copies of the outside body: nothing in
    # the cockpit file lies on another surface of it, and the body's dark insides (the earlier
    # slabs) are gone. In the showroom and garage render both files are drawn, and the in-car
    # model is narrower and lower than the body (its bonnet 4-15 cm under the body's): its
    # outward faces (the fenders' sides, the nose; the cockpit eye only ever sees their backs,
    # which FM4 culls) showed in the front wheel arches, and its walls reach 11 cm below the
    # body. So only the faces turned toward the cockpit eye are kept, and no point lies below
    # the body's lowest point. Faces turned toward the eye but hidden from it behind the
    # dashboard and bonnet (the front fenders' insides, down in the body's front wheel arches)
    # are left out too: a face stays when any of its centre and corners (pulled 2 % toward the
    # centre) can be seen from the eye or a point 5 cm to either side, above or ahead of it. The
    # countdown's in-car camera (eye2, COUNTDOWN_EYE_OFFSET) looks from elsewhere: the faces
    # ahead of the race eye it sees are kept as well (the Scorpio's floor and footwell under the
    # dashboard, which the race eye never sees, showed the road). Not behind the race eye: there
    # the Scorpio's countdown eye sits 11 cm behind the main hoop, whose diagonal brace (its
    # rear faces, never kept before) then crossed the windscreen. ARCADE "outside_only": texture
    # rectangles whose kept faces go into _lod0 instead of the cockpit file, chosen for the race
    # eye alone and hiding nothing from eye2 - seen from outside (the showroom, the chase
    # camera), not from the cockpit views (the Scorpio's seat: the countdown eye is behind it).
    moved = car.get("outside_only", ())

    def outside_only(f):
        return bool(moved) and f.tex is not None and f.tex[:5] in moved
    floor_y = min(p[1] for f in lod0 if f.kind == "opaque" for p in f.p) + 0.005
    bases = [eye] + ([eye2] if eye2 else [])
    facing = [f for f in incar if dot(f.fn, vsub(eye, f.centroid())) > 0
              or (eye2 and f.centroid()[2] < eye[2] and not outside_only(f)
                  and dot(f.fn, vsub(eye2, f.centroid())) > 0)]
    # (eye point, the faces that can hide something from it: those turned toward its base eye, as FM4
    # culls the others, whether it is eye2)
    eyes = []
    for e in bases:
        second = e is not eye
        blockers = [g for g in facing if dot(g.fn, vsub(e, g.centroid())) > 0 and not (second and outside_only(g))]
        eyes += [(e2, blockers, second) for e2 in [e] + [vadd(e, d) for d in ((0.05, 0, 0), (-0.05, 0, 0),
                                                                              (0, 0.05, 0), (0, 0, -0.05))]]

    def seen_from_eye(f):
        c = f.centroid()
        pts = [c] + [vadd(p, vscale(vsub(c, p), 0.02)) for p in f.p]
        for e, blockers, second in eyes:
            if second and (c[2] >= eye[2] or outside_only(f)):
                continue
            for q in pts:
                d = vsub(q, e)
                dist = math.sqrt(dot(d, d))
                if dist < 1e-6 or dot(f.fn, vsub(e, q)) <= 0:
                    continue
                u = vscale(d, 1.0 / dist)
                blocked = False
                for g in blockers:
                    if g is f:
                        continue
                    hit = ray_triangle(e, u, g)
                    if hit and 1e-4 < hit[0] < dist - 1e-3:
                        blocked = True
                        break
                if not blocked:
                    return True
        return False
    keep = []
    for f in facing:
        if not seen_from_eye(f):
            continue
        f.p = [(p[0], max(p[1], floor_y), p[2]) for p in f.p]
        if dot(cross(vsub(f.p[1], f.p[0]), vsub(f.p[2], f.p[0])), f.fn) <= 1e-12:
            continue
        keep.append(f)
    lod0_extra = [f for f in keep if outside_only(f)]
    keep = [f for f in keep if not outside_only(f)]
    report["cockpit: the arcade's in-car view model"] = (f"record {car['cockpit_model']:#x}, {len(keep)} of "
                                                        f"{len(incar)} triangles (those facing the eye)")
    if moved:
        report["in-car faces drawn in _lod0 only (outside_only)"] = len(lod0_extra)
    return lod0_extra, keep


def build_models(rom, car, template, media, eye, report, picture_pass=False, upscale=None, eye2=None):
    """{file name: bytes} of the car's FM4 models and body textures; also the arcade geometry facts the
    database and collision need.  template: template_files() of the car the FM4 files are modelled on.
    picture_pass: the decals in the body material, baked over the panel beneath (build --picture-pass).
    upscale: (method, tool path) for the body atlas (build --upscale), else the arcade's own texels.
    eye2: a second eye the arcade in-car model is kept for (the countdown camera's, countdown_eye())."""
    low = media.lower()
    decal_mat = MAT_BODY if picture_pass else MAT_DECAL
    dz = donor_files(template)
    tmpl = {k: carbin.Carbin.parse(dz[k]) for k in ("lod0", "cockpit", "lods")}
    sheet = Sheet()
    if car.get("model2"):
        lod0 = model2_faces(rom, car, car["lod0"], sheet, report)
        # one model for every LOD: the same faces (atlas regions and decal lift once)
        lod1 = lod0 if car["lod1"] == car["lod0"] else model2_faces(rom, car, car["lod1"], sheet, report)
    else:
        for group, bank, only in car["groups"]:
            sheet.upload_group(rom, group, bank, only)
        # Daytona USA 2: raw texture groups and texel copies in order ("raw_textures": ("group", group,
        # bank) / ("copy", page, sx, sy, dx, dy, w, h))
        for step in car.get("raw_textures", []):
            if step[0] == "group":
                sheet.upload_raw_group(rom, step[1], step[2])
            else:
                sheet.copy(*step[1:])
        report["texture tiles"] = len(sheet.filled)
        lod0 = arcade_faces(rom, car, car["lod0"], report)
        lod1 = arcade_faces(rom, car, car["lod1"], report)
    under0 = underside(lod0, report)
    under1 = under0 if lod1 is lod0 else underside(lod1, Counter())
    # ARCADE "cockpit_model": the arcade's own in-car view model is the cockpit file (a Model 2 car: an
    # object record; a Model 3 car: a node tree)
    incar = None
    if car.get("cockpit_model"):
        incar = (model2_faces(rom, car, [car["cockpit_model"]], sheet, report) if car.get("model2")
                 else arcade_faces(rom, car, car["cockpit_model"], report))
    if incar:
        # its plain white lower dashboard face (palette white, untextured, from the gauge panel down to
        # the floor) lies below the arcade view's frame; FM4's wider cockpit view (62 degrees) shows it
        # as a bright slab under the gauges, so it takes the side walls' dark grey (the walls' palette
        # colour 57)
        n = 0
        for f in incar:
            if f.tex is None and tuple(f.col) == (255, 255, 255):
                f.col = (57, 57, 57)
                n += 1
        report["cockpit: lower dashboard faces in the walls' grey"] = n
    # Glass: outside, the arcade's own glass texture (its sky glint) at the pane's opacity in FM4's
    # see-through window shader; from the cockpit, the same shader over a clear swatch (alpha 0, the
    # donor's window texels: 233, 232, 233, 0)
    regions = []
    atlas_lods = [lod0 + under0] + ([lod1 + under1] if lod1 is not lod0 else [])
    if incar:
        atlas_lods.append(incar)
    size, img, swatch = build_atlas(sheet, atlas_lods, report,
                                    swatches=[CLEAR_GLASS],
                                    decal_alpha=not picture_pass, regions_out=regions,
                                    stacked=(len(atlas_lods) - 1,) if incar else (), skyline=bool(incar))
    if car.get("decal_conform"):
        same = lod1 is lod0
        lod0 = conform_decals(lod0, report)
        lod1 = lod0 if same else conform_decals(lod1, Counter())
        if incar:
            incar = conform_decals(incar, Counter())
    # Glass panes: one copy each, turned outward (the outside glass) or toward the eye (the
    # cockpit's see-through window, moved `inset` toward the eye).  The double-sided arcade panes'
    # two sides lie on one plane; drawn together they flickered.
    def panes(faces, to_eye, inset=0.0, uv=None):
        out, seen = [], set()
        for f in faces:
            if f.kind != "glass":
                continue
            key = frozenset((round(p[0], 4), round(p[1], 4), round(p[2], 4)) for p in f.p)
            if key in seen:
                continue
            seen.add(key)
            order = (0, 1, 2) if (dot(f.fn, vsub(eye, f.centroid())) > 0) == to_eye else (0, 2, 1)
            s = 1.0 if order == (0, 1, 2) else -1.0
            fn = vscale(f.fn, s)
            g = Face("glass", [vadd(f.p[i], vscale(fn, inset)) for i in order],
                     [vscale(f.n[i], s) for i in order], None, None, f.col, f.src, fn)
            g.uv_atlas = [uv] * 3 if uv else [f.uv_atlas[i] for i in order]
            out.append(g)
        return out
    # the split between the outside view (_lod0) and what the cockpit eye sees (_cockpit)
    ext, cab, glass = [], [], []
    for f in lod0:
        if f.kind == "glass":
            glass.append(f)
        elif dot(f.fn, vsub(eye, f.centroid())) > 0:
            cab.append(f)
        else:
            ext.append(f)
    # What the cockpit eye sees is in _lod0 as well: FM4's hood and chase cameras draw only _lod0
    # (the 911's front wheels showed through the rear of its front wings in the hood view, the
    # panels the eye sees having been only in the cockpit file), while the cockpit view draws
    # only _cockpit. The cockpit file keeps its own copy, COCKPIT_INSET behind (along each
    # corner's mean normal, so neighbours stay joined): where both files are drawn (the showroom,
    # FM4's garage render) the _lod0 copy is in front, with no depth fighting. The decals among
    # them get a copy there only in COCKPIT_DECAL_MAT (none at present), COCKPIT_DECAL_INSET
    # behind their _lod0 copy. In body material, with the panel baked under their clear texels,
    # the copy of an upper decal layer (DECAL_LAYER above the one beneath, exactly the cockpit
    # inset) covered the layer beneath in the showroom - the Hornet's bonnet emblem and its
    # trunk's Gallop lost their yellow; in liveryBadge they drew black, in badge blotchy.
    seen = list(cab)
    outside = ext + seen
    cab = inset_copies([f for f in seen if not f.decal], COCKPIT_INSET)
    cab_decals = inset_copies([f for f in seen if f.decal], COCKPIT_DECAL_INSET)
    # The arcade body is a single skin: from the cockpit its panels are back faces, so the doors, sills,
    # pillars and roof would be see-through.  Their insides (the panels turned round, dark grey, the
    # underside's swatch) go into the cockpit file for the cabin's length.
    dark = under0[0].uv_atlas
    lo_z, hi_z = eye[2] - CABIN_AHEAD, eye[2] + CABIN_BEHIND
    inner = []
    for f in ext:
        if f.decal or not lo_z <= f.centroid()[2] <= hi_z:
            continue
        g = Face("opaque", [f.p[0], f.p[2], f.p[1]], [vscale(n, -1.0) for n in (f.n[0], f.n[2], f.n[1])],
                 None, None, (20, 20, 20), f.src, vscale(f.fn, -1.0))
        g.uv_atlas = dark
        inner.append(g)
    cab += inner
    report["cabin: body panels seen from inside (dark)"] = len(inner)
    # The single skin is see-through from behind outside the cockpit view as well: in FM4's hood
    # camera the bonnet duct's walls, seen from their backs, showed the road (the hood camera
    # does not draw the cockpit file). Every outside panel gets a dark back in _lod0 too (where
    # the cockpit file's dark insides are drawn as well they are the same surface and colour),
    # except where the arcade polygon is double-sided already. Where the panel passes through
    # another (an inner wall or the roll cage reaching through the skin: the wheel wells' front
    # walls through the front bumper and wings, the cage through the roof's front edge; the
    # Scorpio) its dark back showed outside as a black hairline or speck (the arcade culls the
    # back): the back is cut to the inner side of the panels it passes through. ARCADE
    # "clip_backs" (the Scorpio only: the player is happy with the other cars as they are).
    have = {tuple(_pos_key(p) for p in f.p) for f in outside}
    clip_backs = bool(car.get("clip_backs"))
    cell = 0.1
    grid = defaultdict(list)

    def cells(f):
        lo = [int(math.floor(min(p[k] for p in f.p) / cell)) for k in range(3)]
        hi = [int(math.floor(max(p[k] for p in f.p) / cell)) for k in range(3)]
        return [(x, y, z) for x in range(lo[0], hi[0] + 1) for y in range(lo[1], hi[1] + 1)
                for z in range(lo[2], hi[2] + 1)]
    for i, h in enumerate(outside if clip_backs else ()):
        if not h.decal:
            for k in cells(h):
                grid[k].append(i)

    def passes_through(g):
        """The outside faces g passes through."""
        near = sorted({i for k in cells(g) for i in grid.get(k, ())})
        return [outside[i] for i in near if faces_cross(g, outside[i])]
    crossing = clipped = 0
    backs = []
    boxes = native_boxes(outside)
    for f in outside:
        if f.decal:
            continue
        pts = [f.p[0], f.p[2], f.p[1]]
        if tuple(_pos_key(p) for p in pts) in have or tuple(_pos_key(p) for p in (pts[1], pts[2], pts[0])) in have \
                or tuple(_pos_key(p) for p in (pts[2], pts[0], pts[1])) in have:
            continue
        g = Face("opaque", pts, [vscale(n, -1.0) for n in (f.n[0], f.n[2], f.n[1])], None, None, (20, 20, 20),
                 f.src, vscale(f.fn, -1.0))
        # a thin part (the wing, a splitter): its other surface faces this way within a centimetre and
        # is what shows; a dark back there hid the wing's own lettering
        c = g.centroid()
        if any(dot(h.fn, g.fn) > 0.8 and h is not f and any(
                (lambda r: bool(r) and 0.0 <= r[0] < THIN_PART)(ray_triangle(c, vscale(g.fn, s), h))
                for s in (1.0, -1.0))
               for h in near_faces(c, outside, THIN_PART, boxes)):
            continue
        crossed = passes_through(g) if clip_backs else []
        if crossed:
            # the back kept only on the inner side of each panel it passes through (BACK_CLIP behind
            # that panel's plane): it still closes its panel from behind (the wheel wells seen through
            # the arches), and nothing of it reaches the outside
            pieces = clip_behind(g, crossed, BACK_CLIP)
            if pieces:
                clipped += 1
            else:
                crossing += 1
            for q in pieces:
                q.uv_atlas = dark
                backs.append(q)
            continue
        g.uv_atlas = dark
        backs.append(g)
    report["body panels given dark backs (_lod0)"] = len(backs)
    if clip_backs:
        report["dark backs where their panel passes through another: clipped / left out"] = f"{clipped} / {crossing}"
    report["LOD0 triangles: outside / seen from the cockpit (in both files) / glass"] = \
        f"{len(ext)} / {len(seen)} / {len(glass)}"
    # (Dark wheel-arch liners round FM4's wheels were tried and removed: the arcade bodies'
    # single skin lies closer to the donor's tyres than any box round them, so they poked through behind
    # the arches on all four cars.  The tyres had shown through missing panels and the 911's
    # light-bar gap, both fixed at the source.)

    # The cabin's glass from outside: the arcade's pale sky-tinted panes in FM4's see-through "window"
    # shader, its texels carrying the pane's own opacity (about 40 %), so the driver and the cabin show
    # through as in the arcade.  Glass ahead of the cabin (the headlight covers): a clear lens in FM4's
    # "glass" shader, as the donor's lexanLHL, the arcade's lamps showing through.
    def glass_split(faces):
        out_panes = panes(faces, False)
        lens = [f for f in out_panes if f.centroid()[2] < lo_z]
        for f in lens:
            f.uv_atlas = [swatch[CLEAR_GLASS]] * 3
        return [f for f in out_panes if f.centroid()[2] >= lo_z], lens
    out = OrderedDict()
    # Part names are FM4's own (the donor's): the game draws only the parts it knows by name.  A part
    # called "windows" was never drawn, in any material (game thumbnail renders), while the
    # same triangles as a subsection of "body" were.  The windows go in the donor's lexanLR (its window
    # part in both the _lod0 and the lower-LOD file), the lenses in lexanLHL.
    cabin0, lens0 = glass_split(glass)
    report["LOD0 glass panes: cabin / lamp lenses"] = f"{len(cabin0)} / {len(lens0)}"
    # A car without glass (the Daytona Hornet's open windows) still gets FM4's glass parts, each a 1 mm
    # clear pane (alpha 0) inside the cabin, so its files have the parts every FM4 car and the Scud
    # cars have (a precaution: the crash of the Hornet's first build was the missing skeleton, below).
    placeholder = []
    if not glass:
        c = (eye[0], eye[1] - 0.3, eye[2])
        g = Face("glass", [c, vadd(c, (0.001, 0.0, 0.0)), vadd(c, (0.0, 0.001, 0.0))], [(0.0, 0.0, 1.0)] * 3,
                 None, None, CLEAR_GLASS[:3], 0, (0.0, 0.0, 1.0))
        g.uv_atlas = [swatch[CLEAR_GLASS]] * 3
        placeholder = [g]
        cabin0, lens0 = placeholder, placeholder
        report["glass parts (the car has no glass)"] = "1 mm clear placeholder panes"
    lod0_incar, incar = (choose_incar(car, incar, lod0, eye, eye2, report) if incar else ([], incar))
    lod0_parts = [make_part("body", [(0, MAT_BODY, [f for f in outside if not f.decal] + backs + lod0_incar)]
                            + [(0, decal_mat, fs) for fs in [[f for f in outside if f.decal]] if fs], True, True,
                            report),
                  make_part(PART_UNDER, [(0, MAT_UNDER, under0)], True, True, report)]
    if cabin0:
        lod0_parts.append(make_part(PART_WINDOWS, [(0, MAT_GLASS, cabin0)], True, False, report))
    if lens0:
        lod0_parts.append(make_part(PART_LENSES, [(0, MAT_LENS, lens0)], True, False, report))
    out[f"{low}_lod0.carbin"] = make_model(tmpl["lod0"], lod0_parts, [0])
    wheel_part = next((p for p in tmpl["cockpit"].model.parts if p.name == "steering_wheel"), None)
    if wheel_part is None:
        raise RomError("the donor's cockpit has no steering_wheel part")
    if car.get("driver_shift"):
        # the donor's steering wheel moves with the driving position (build(): CarPartPositions 4 / 9)
        import copy
        xf = list(struct.unpack(">9f", wheel_part.xform))
        xf[0] += car["driver_shift"][0]
        xf[1] += car["driver_shift"][1]
        wheel_part = copy.copy(wheel_part)
        wheel_part.xform = struct.pack(">9f", *xf)
    if car.get("cockpit_hide_wheel"):
        # The steering wheel kept as a part (FM4 finds and turns the cockpit's steering_wheel by name) with
        # every vertex on its centre, as the collapsed tyres and brakes: it draws nothing
        import copy
        wheel_part = copy.copy(wheel_part)
        for attr in ("pool_lod0", "pool_lod"):
            pool = copy.copy(getattr(wheel_part, attr))
            d = bytearray(pool.data)
            for i in range(pool.count):
                d[i * pool.stride:i * pool.stride + 8] = bytes(8)
            pool.data = bytes(d)
            setattr(wheel_part, attr, pool)
        report["cockpit: the steering wheel hidden (its part kept, collapsed)"] = "yes"
    # The cockpit's windows: clear, facing the eye, GLASS_INSET inside the outside
    # panes (on one plane with them the window flickered in the showroom).
    clear = [f for f in panes(glass, True, GLASS_INSET, swatch[CLEAR_GLASS]) if f.centroid()[2] >= lo_z] or placeholder
    cab_mat = decal_mat if picture_pass else COCKPIT_DECAL_MAT
    if incar:
        # the arcade's in-car model as choose_incar() kept it (before _lod0, which takes its "outside_only"
        # faces).  ARCADE "cockpit_body_models" (Daytona USA 2): the in-car model is the cabin only (dashboard, walls,
        # seat, cage; no bonnet), the arcade drawing the body round it.  The named body models' panels
        # facing the eye (the bonnet and wing tops through the windscreen) go into the cockpit file too,
        # COCKPIT_INSET behind their _lod0 copies, without decals (COCKPIT_DECAL_MAT)
        body_srcs = set(car.get("cockpit_body_models", ()))
        if body_srcs:
            panels = inset_copies([f for f in seen if not f.decal and f.src in body_srcs], COCKPIT_INSET)
            incar = incar + panels
            report["cockpit: body panels facing the eye"] = len(panels)
        interior = make_part("interior", [(0, MAT_BODY, incar)], True, False, report)
    else:
        interior = make_part("interior", [(0, MAT_BODY, cab)] + ([(0, cab_mat, cab_decals)] if cab_decals and cab_mat else []),
                             True, False, report)
    cab_parts = [interior, make_part(PART_WINDSCREEN, [(0, MAT_GLASS, clear)], True, False, report), wheel_part]
    out[f"{low}_cockpit.carbin"] = make_model(tmpl["cockpit"], cab_parts, [0])
    # LOD1-2: the arcade's full car; LOD3-5: its second level
    body_subs, under_subs, window_subs, lens_subs = [], [], [], []
    split = {}
    for key, faces in (("hi", lod0), ("lo", lod1)):
        split[key] = ([f for f in faces if f.kind == "opaque" and not f.decal],
                      [f for f in faces if f.kind == "opaque" and f.decal]) + glass_split(faces)
    for lod, key, under in ((1, "hi", under0), (2, "hi", under0), (3, "lo", under1), (4, "lo", under1),
                            (5, "lo", under1)):
        plain, decals, cabin, lens = split[key]
        if not glass:
            cabin, lens = placeholder, placeholder
        body_subs.append((lod, MAT_BODY, plain))
        if decals:
            body_subs.append((lod, decal_mat, decals))
        if cabin:
            window_subs.append((lod, MAT_GLASS, cabin))
        if lens:
            lens_subs.append((lod, MAT_LENS, lens))
        under_subs.append((lod, MAT_UNDER, under))
    lod_parts = [make_part("body", body_subs, False, True, report),
                 make_part(PART_UNDER, under_subs, False, True, report)]
    if window_subs:
        lod_parts.append(make_part(PART_WINDOWS, window_subs, False, False, report))
    if lens_subs:
        lod_parts.append(make_part(PART_LENSES, lens_subs, False, False, report))
    out[f"{low}.carbin"] = make_model(tmpl["lods"], lod_parts, [1, 2, 3, 4, 5])
    known = None
    for name, c in list(out.items()):
        data = c.to_bytes()
        probs = carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4, known_materials=known)
        if probs:
            raise RomError(f"{name}: fails FM4's model checks: {probs[:3]}")
        out[name] = data
    # brakes: the donor's, collapsed (the arcade car has none; FM4 loads the files)
    for corner in ("lf", "lr", "rf", "rr"):
        for kind in ("caliper", "rotor"):
            out[f"{low}_{kind}{corner}_lod0.carbin"] = collapse(dz[f"{kind}{corner}"])
    # body textures: the atlas (LOD0 full size, LOD1-5 half), damage = no damage
    if upscale:
        # upscaled 4x part by part, halved, stored DXT5: LOD0 2x the arcade texels, LOD1-5 1x
        areas = Counter()
        for f in lod0 + under0:
            areas[f.region] += 0.5 * math.sqrt(dot(*(2 * [cross(vsub(f.p[1], f.p[0]), vsub(f.p[2], f.p[0]))])))
        big, bsize = upscale_atlas(img, size, regions, upscale[0], upscale[1], upscale[2], report, areas,
                                   car.get("upscale_override"))
        two = downscale(big, bsize)
        nd0 = write_xds_dxt5(two, bsize // 2, report)
        nd = write_xds_dxt5(downscale(two, bsize // 2), bsize // 4, report)
    else:
        nd0 = write_xds_8888(img, size)
        half = downscale(img, size)
        nd = write_xds_8888(half, size // 2)
    out["nodamage_lod0.xds"], out["nodamage.xds"] = nd0, nd
    out["damage_lod0.xds"], out["damage.xds"] = nd0, nd
    for k in ("lights.xds", "lights_lod0.xds", "damagelights.xds", "damagelights_lod0.xds", "interior_lod0.xds"):
        out[k] = dz[k]
    allp = [p for f in lod0 if f.kind == "opaque" for p in f.p]
    geo = {"min_z": min(p[2] for p in allp), "max_z": max(p[2] for p in allp), "atlas": size,
           "atlas_rgba": img, "faces": lod0 + under0, "sheet": sheet}
    return out, geo, dz


def fm4_pack_zip(media):
    """(FZip of the FM4 package zip holding the car `media`, closer, its record) from the package index
    (fm4packs.py: disc 2's install packs and the downloads, read in place), or None."""
    import fm4packs
    import stfs
    from fzip import FZip
    rec = fm4packs.load().get(media.lower())
    if rec is None:
        return None
    pk = next((p for p in fm4packs.packages() if p.name == rec["package"]), None)
    if pk is None and FM4_STORE:
        # FM4ever Setup: the pack as installed in the content store (build --fm4-store), its main zip
        # read in place
        z = Path(FM4_STORE) / rec["package"] / Path(*rec["zip"].split("/"))
        if z.is_file():
            fz = FZip(z)
            return fz, fz.close, rec
    if pk is None:
        return None
    s = stfs.Stfs(pk)
    i = next(i for i, e in enumerate(s.entries) if not e["dir"] and s.path_of(i) == rec["zip"])
    return FZip(s.open_entry(i)), s.f.close, rec


def template_files(media):
    """(where, [(path relative to the car folder, bytes)]) of an FM4 car's own files: its zip on FM4's
    disc 1 (media\\cars\\<MediaName>.zip), else its folder in the FM4 package that carries it (disc 2's
    install packs, the downloads)."""
    from fzip import FZip
    disc = DATA / "extracted" / "disc1" / "media" / "cars" / f"{media}.zip"
    if disc.is_file():
        z = FZip(disc)
        out = [(i.filename, z.read(i)) for i in z.infos()]
        z.close()
        return str(disc), out
    got = fm4_pack_zip(media)
    if got is None:
        raise RomError(f"{media}: not on FM4's disc 1 and not in the package index (fm4packs.py index)")
    z, close, rec = got
    prefix = f"media/cars/{media.lower()}/"
    out = [(i.filename[len(prefix):], z.read(i)) for i in z.infos() if i.filename.lower().startswith(prefix)]
    close()
    if not out:
        raise RomError(f"{media}: no media\\cars\\{media}\\ in {rec['display']} ({rec['zip']})")
    return f"{rec['display']} ({rec['package']} {rec['zip']})", out


def audio_tuning(media, kind):
    """The car's <MediaName>_<kind>.xml (kind ET: engine tuning, CMT: car-model tuning): FM4 disc 1's
    tuning zip, else the FM4 package that carries the car (the downloads ship their own ET)."""
    from fzip import FZip
    zrel = {"ET": "audio/cars/Engines/EngineTuning.zip", "CMT": "audio/cars/CarModelTuning.zip"}[kind]
    want = f"{media}_{kind}.xml".lower()
    z = FZip(DATA / "extracted" / "disc1" / "media" / zrel)
    info = next((i for i in z.infos() if i.filename.lower() == want), None)
    if info is not None:
        data = z.read(info)
        z.close()
        return data
    z.close()
    got = fm4_pack_zip(media)
    if got is not None:
        pz, close, rec = got
        info = next((i for i in pz.infos() if i.filename.lower().endswith("/" + want)), None)
        data = pz.read(info) if info is not None else None
        close()
        if data is not None:
            return data
    raise RomError(f"{media}: no {media}_{kind}.xml on FM4's disc or in its package")


def donor_files(template):
    """The template car's files by role: template = template_files() of an FM4 car of the donor's
    model family (normally the donor itself)."""
    out = {}
    where, entries = template
    for name, data in entries:
        n = name.split("/")[-1].lower()
        rel = name.lower()
        if n.endswith("_lod0.carbin") and "_caliper" not in n and "_rotor" not in n:
            out["lod0"] = data
        elif n.endswith("_cockpit.carbin"):
            out["cockpit"] = data
        elif n.endswith(".carbin") and not n.endswith("_lod0.carbin"):
            out["lods"] = data
        elif "_caliper" in n or "_rotor" in n:
            m = re.search(r"_(caliper|rotor)(lf|lr|rf|rr)_lod0\.carbin$", n)
            if m:
                out[m.group(1) + m.group(2)] = data
        elif rel.endswith("physics/maxdata.xml"):
            out["maxdata.xml"] = data
        elif "liverymasks/" in rel:
            out["liverymasks/" + n] = data
        elif "/" not in rel.split("/", 1)[-1] and n.endswith((".xds", ".xml", ".gr2")):
            out[n] = data
    need = ["lod0", "cockpit", "lods", "maxdata.xml", "carattribs.xml", "interior_lod0.xds", "lights.xds"]
    missing = [k for k in need if k not in out]
    if missing:
        raise RomError(f"{where}: no {', '.join(missing)}")
    return out


# ----------------------------------------------------------------------------------------------
# Car-select thumbnail (FM4's 768 x 288 layout), drawn here: a front three-quarter
# view in x 0-607 and the side profile rotated 90 degrees counter-clockwise in x 608-767, on a
# transparent background, framed as FM4's own (hzcar.FM4_34_TYPICAL / FM4_SIDE_TYPICAL)

def placed_wheel(wheel_faces, centre, radial, axial, right):
    """The arcade wheel's triangles at one corner: scaled to the axle's tyre (radius and width, as FM4
    sizes it), mirrored for the right side (the model is a left wheel, outer face at -x)."""
    cx, cy, cz = centre
    out = []
    for f in wheel_faces:
        pts = []
        for x, y, z in f.p:
            x = x * axial
            pts.append((cx + (-x if right else x), cy + y * radial, cz + z * radial))
        n = (-f.fn[0], f.fn[1], f.fn[2]) if right else f.fn
        uv = tuple(f.uv_atlas)
        if right:
            pts = [pts[0], pts[2], pts[1]]
            uv = (uv[0], uv[2], uv[1])
        out.append((tuple(pts), uv, n, 1))
    return out


def rasterise(items, atlas, view, W, H, place):
    """Flat-shaded, textured, depth-tested triangles into an RGBA image (premultiplied coverage by 2x2
    supersampling is done by the caller).  items: (3 points, colour or (atlas uvs), normal);
    view: camera direction (from the car toward the eye); place(sx, sy) -> pixel coordinates."""
    d = norm(view)
    up = (0.0, 1.0, 0.0)
    r = norm(cross(vscale(d, -1.0), up))
    u = cross(r, vscale(d, -1.0))
    light = norm((0.5, 0.9, -0.6))
    img = bytearray(W * H * 4)
    lib = native()
    if lib is not None:
        import ctypes
        depth = array.array("d", [-1e30]) * (W * H)
        cimg, cdepth = _cbuf(img), (ctypes.c_double * (W * H)).from_buffer(depth)
        ctex = [(_cbuf(t), s) for t, s in atlas]
        cuv = (ctypes.c_double * 6)()
    else:
        depth = [-1e30] * (W * H)
    for item in items:
        pts, look, nrm = item[:3]
        tex, tsize = atlas[item[3] if len(item) > 3 else 0]
        if dot(nrm, d) <= 0:
            continue
        sc = [place(dot(p, r), dot(p, u)) + (dot(p, d),) for p in pts]
        (ax, ay, az), (bx, by, bz), (cx, cy, cz) = sc
        det = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy)
        if abs(det) < 1e-9:
            continue
        x0, x1 = max(0, int(min(ax, bx, cx))), min(W - 1, int(max(ax, bx, cx)) + 1)
        y0, y1 = max(0, int(min(ay, by, cy))), min(H - 1, int(max(ay, by, cy)) + 1)
        shade = 0.42 + 0.58 * max(0.0, dot(nrm, light))
        if lib is not None and (isinstance(look[0], tuple) or all(type(c) is int and 0 <= c <= 255 for c in look[:3])):
            # the pixel loop below in C (fm4arcade_raster_tri)
            textured = isinstance(look[0], tuple)
            if textured:
                cuv[:] = [look[0][0], look[0][1], look[1][0], look[1][1], look[2][0], look[2][1]]
            ct, cs = ctex[item[3] if len(item) > 3 else 0]
            lib.fm4arcade_raster_tri(cimg, cdepth, W, H, ax, ay, az, bx, by, bz, cx, cy, cz, det, x0, x1, y0, y1,
                                     shade, int(textured), cuv, ct, cs, None if textured else bytes(look[:3]))
            continue
        for py in range(y0, y1 + 1):
            fy = py + 0.5
            for px in range(x0, x1 + 1):
                fx = px + 0.5
                l0 = ((by - cy) * (fx - cx) + (cx - bx) * (fy - cy)) / det
                l1 = ((cy - ay) * (fx - cx) + (ax - cx) * (fy - cy)) / det
                l2 = 1.0 - l0 - l1
                if l0 < 0 or l1 < 0 or l2 < 0:
                    continue
                z = l0 * az + l1 * bz + l2 * cz
                i = py * W + px
                if z <= depth[i]:
                    continue
                depth[i] = z
                if isinstance(look[0], tuple):
                    tu = l0 * look[0][0] + l1 * look[1][0] + l2 * look[2][0]
                    tv = l0 * look[0][1] + l1 * look[1][1] + l2 * look[2][1]
                    o = (min(tsize - 1, max(0, int(tv * tsize))) * tsize + min(tsize - 1, max(0, int(tu * tsize)))) * 4
                    col = tex[o:o + 3]
                else:
                    col = look
                o = i * 4
                img[o] = min(255, int(col[0] * shade))
                img[o + 1] = min(255, int(col[1] * shade))
                img[o + 2] = min(255, int(col[2] * shade))
                img[o + 3] = 255
    return img


def half_rgba(img, W, H):
    """2x2 box filter with alpha-weighted colour."""
    out = bytearray((W // 2) * (H // 2) * 4)
    for y in range(H // 2):
        for x in range(W // 2):
            acc = [0, 0, 0, 0]
            for dy in (0, 1):
                for dx in (0, 1):
                    o = ((2 * y + dy) * W + 2 * x + dx) * 4
                    a = img[o + 3]
                    acc[0] += img[o] * a
                    acc[1] += img[o + 1] * a
                    acc[2] += img[o + 2] * a
                    acc[3] += a
            o = (y * (W // 2) + x) * 4
            if acc[3]:
                out[o:o + 3] = bytes(min(255, v // acc[3]) for v in acc[:3])
            out[o + 3] = acc[3] // 4
    return out


def thumbnail(faces, wheels, atlas, asize, wheel_model):
    """RGBA 768 x 288 car-select picture of the car (LOD0 outside + cockpit faces) on its arcade wheels.
    wheels: (centre, radial scale, width scale, right side) per corner; wheel_model: (faces, RGBA, size)."""
    items = []
    for f in faces:
        look = tuple(f.uv_atlas) if f.kind != "glass" else (30, 40, 52)
        items.append((tuple(f.p), look, f.fn))
    wfaces, wimg, wsize = wheel_model
    for centre, radial, axial, right in wheels:
        items += placed_wheel(wfaces, centre, radial, axial, right)
    allp = [p for it in items for p in it[0]]
    out = bytearray(768 * 288 * 4)

    def view_image(view, W, H, fit):
        d = norm(view)
        r = norm(cross(vscale(d, -1.0), (0.0, 1.0, 0.0)))
        u = cross(r, vscale(d, -1.0))
        xs = [dot(p, r) for p in allp]
        ys = [dot(p, u) for p in allp]
        place = fit(min(xs), max(xs), min(ys), max(ys))
        return rasterise(items, [(atlas, asize), (wimg, wsize)], view, 2 * W, 2 * H, place)
    # front three-quarter: from the front right, a little above (FM4: car x 50-555, bottom y 279)
    def fit34(x0, x1, y0, y1):
        s = 2 * 505.0 / (x1 - x0)
        return lambda sx, sy: (2 * 50 + (sx - x0) * s, 2 * 279 - (sy - y0) * s)
    big = half_rgba(view_image((1.0, 0.42, -1.25), 608, 288, fit34), 1216, 576)
    for y in range(288):
        out[y * 768 * 4:(y * 768 + 608) * 4] = big[y * 608 * 4:(y + 1) * 608 * 4]
    # side profile from the right, front to the right (rotated: roof x 703, wheels x 752, nose y 57, tail y 228)
    def fitside(x0, x1, y0, y1):
        s = 2 * 171.0 / (x1 - x0)
        return lambda sx, sy: (2 * 59 + (sx - x0) * s, 2 * 144 - (sy - y0) * s)
    side = half_rgba(view_image((1.0, 0.0, 0.0), 288, 160, fitside), 576, 320)
    for y in range(160):
        for x in range(288):
            o = (y * 288 + x) * 4
            xr, yr = 608 + y, 287 - x
            q = (yr * 768 + xr) * 4
            out[q:q + 4] = side[o:o + 4]
    return out


def thumbnail_xds(rgba):
    """The picture in FM4's thumbnail texture (the fetch constant every FM4 thumbnail has)."""
    import hzcar
    hdr = XDS_HEADER + struct.pack(">6I", *hzcar.THUMB_FETCH)
    blank = xds.Xds(hdr + bytes(xds.Xds(hdr).level_bytes))
    return blank.encode_rgba(768, 288, bytes(rgba))


# ----------------------------------------------------------------------------------------------
# Other car files

def blank_tga(w=1024, h=1024):
    """A 32-bit RLE TGA (type 10) of one transparent black colour: a livery mask covering nothing."""
    out = bytearray(struct.pack("<BBBHHBHHHHBB", 0, 0, 10, 0, 0, 0, 0, 0, w, h, 32, 8))
    run = bytes([0x80 | 127]) + bytes(4)
    full, rest = divmod(w * h, 128)
    out += run * full
    if rest:
        out += bytes([0x80 | (rest - 1)]) + bytes(4)
    return bytes(out)


def shorten_collision(text, donor_min_z, donor_max_z, front, rear, report):
    """MAXData collision spheres and box mapped from the donor's length onto the arcade body's (physics
    space: +z is the front); wheelbase, track and ride heights are left as the donor has them."""
    a = (front - rear) / (donor_max_z - donor_min_z)
    b = front - a * donor_max_z

    def fz(m):
        return f'{m.group(1)}="{a * float(m.group(2)) + b:.6f}"'
    n = 0
    lines = []
    for ln in text.splitlines(keepends=True):
        if "<Sphere" in ln or "<BoundingBox" in ln:
            ln, k = re.subn(r'\b(PosZ|MinZ|MaxZ)="(-?[\d.]+)"', fz, ln)
            n += k
            ln = re.sub(r'\b(BevelFrontZ|BevelRearZ)="(-?[\d.]+)"', lambda m: f'{m.group(1)}="{a * float(m.group(2)):.6f}"', ln)
        lines.append(ln)
    report["collision"] = f"{n} z values mapped donor {donor_min_z:.3f}..{donor_max_z:.3f} -> {rear:.3f}..{front:.3f} (x {a:.3f})"
    return "".join(lines)


# ----------------------------------------------------------------------------------------------
# Database rows: the donor cloned, stock parts only

# Tables whose row id nothing else in the database names: a cloned row that keeps the donor's id takes a
# free one (Combo_Engines: EngineComboID, the car's stock engine in its engine-swap list; FM4 has 312
# rows, the 911 GT2 '95's is 16)
LEAF_ROWS = {"Combo_Engines"}


def clone_rows(f, others, donor_id, car_id, media, names, year, offer, offer_id64, mapping_id, lamps, report,
               wheel=False, camera=None, make_id=None, livery=False, wheel_id=None, engine_id=None,
               drivetrain_id=None):
    import hzcar_db
    rows, keys = hzcar_db.collect(f, donor_id, hzcar_db.fm4_levels(f))
    dropped = Counter()
    emptied = []
    for t in list(rows):
        if t.startswith("List_Upgrade") and rows[t] and "IsStock" in rows[t][0]:
            keep = [r for r in rows[t] if r["IsStock"] == 1]
            dropped[t] = len(rows[t]) - len(keep)
            if keep:
                rows[t] = keep
            else:
                # a category with no stock part (the CTS-V's superchargers and turbos): none at all
                del rows[t]
                emptied.append(t)
    report["upgrade categories with no stock part (left out)"] = emptied
    # Engine swaps, drivetrain conversions and body kits are upgrades too: only the stock engine,
    # drivetrain and body stay, with the rows keyed by them (the 911 GT2 '95's AWD conversion,
    # drivetrain 17 beside the stock 14).
    for kind, lt, col in (("engine", "List_UpgradeEngine", "EngineID"),
                          ("drivetrain", "List_UpgradeDrivetrain", "DrivetrainID"),
                          ("carbody", "List_UpgradeCarBody", "CarBodyID")):
        stock = {r[col] for r in rows.get(lt, [])}
        if not stock or stock == keys[kind]:
            continue
        for t in list(rows):
            if t == lt or not rows[t]:
                continue
            rc = next((k for k in rows[t][0] if k.lower() == col.lower()), None)
            if rc is None and t == "Data_CarBody" and kind == "carbody":
                rc = "Id"
            if rc is None:
                continue
            keep = [r for r in rows[t] if r[rc] in stock]
            dropped[t] += len(rows[t]) - len(keep)
            if keep:
                rows[t] = keep
            else:
                del rows[t]
        keys[kind] = stock
    report["upgrade rows left out (stock parts only)"] = sum(dropped.values())
    # physics rows only the left-out upgrades used
    used = {"List_AeroPhysics": ("AeroPhysicsID", {r.get("AeroPhysicsID") for t in ("List_UpgradeCarBodyFrontBumper", "List_UpgradeRearWing") for r in rows.get(t, [])}),
            "List_AntiSwayPhysics": ("AntiSwayPhysicsID", {r.get("AntiSwayPhysicsID") for t in ("List_UpgradeAntiSwayFront", "List_UpgradeAntiSwayRear") for r in rows.get(t, [])}),
            "List_SpringDamperPhysics": ("SpringDamperPhysicsID", {r.get(c) for r in rows.get("List_UpgradeSpringDamper", []) for c in ("FrontSpringDamperPhysicsID", "RearSpringDamperPhysicsID")}),
            "List_TorqueCurve": ("TorqueCurveID", {r.get("TorqueCurveFullThrottleID") for r in rows.get("List_UpgradeEngineCamshaft", [])})}
    for t, (col, ids) in used.items():
        if t in rows:
            rows[t] = [r for r in rows[t] if r[col] in ids]
    hzcar_db.renumber_car(rows, keys, donor_id, car_id, report)
    # the donor's two-tone paint exceptions (the Veyron 16.4 '09's): FM4 numbers them in one running sequence, so the
    # copies take ids of their own, car id * 1000 + 900 + n as the Horizon ports' (hzcar_db).  A donor with such rows
    # stopped here with a clash before, so no earlier build changes
    for n, r in enumerate(rows.get("Combo_Colors_Exceptions", [])):
        r["ID"] = car_id * 1000 + 900 + n
    # an engine and a drivetrain of its own (their upgrade rows are keyed by engine / drivetrain: shared
    # ones would offer the donor's other parts)
    def free(t, col, v, span=False):
        def taken(x):
            if f.execute(f"SELECT 1 FROM [{t}] WHERE [{col}]=?", (x,)).fetchone():
                return True
            if span and f.execute("SELECT 1 FROM List_TorqueCurve WHERE TorqueCurveID BETWEEN ? AND ?",
                                  (x * 1000, x * 1000 + 999)).fetchone():
                return True
            if others is not None and others.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name=?", (t,)).fetchone() \
                    and others.execute(f"SELECT 1 FROM [{t}] WHERE [{col}]=?", (x,)).fetchone():
                return True
            return False
        while taken(v):
            v += 1
        return v
    ren = {}
    for kind, t, col in (("engine", "Data_Engine", "EngineID"), ("drivetrain", "Data_Drivetrain", "DrivetrainID")):
        (old,) = keys[kind]
        if kind == "engine" and engine_id is not None:
            # registry "engine_id": the port's engine id pinned.  The search below sees FM4's tables and the Horizon
            # ports' patches only, not the other newer ports': three newer ports all took 1028 from it (the first
            # id over FM4's download cars' 1021-1030), so in game the last pack loaded gave all three its engine
            new = int(engine_id)
            if free(t, col, new, span=True) != new:
                raise ValueError(f"registry engine_id {new}: taken in FM4's tables or another port's patch")
        elif kind == "drivetrain" and drivetrain_id is not None:
            # registry "drivetrain_id": the port's drivetrain id pinned, as engine_id.  The search below sees the FM4
            # packs and ports there when it runs: a store without a download pack whose drivetrain holds an id gives
            # another one than a store with it (a clean install's 1028 against a full one's 1030), so the package
            # differs from its first build and can clash with that pack installed later
            new = int(drivetrain_id)
            if free(t, col, new) != new:
                raise ValueError(f"registry drivetrain_id {new}: taken in FM4's tables or another port's patch")
        else:
            new = free(t, col, car_id, span=(kind == "engine"))
        ren[col] = (old, new)
    for t, rs in rows.items():
        for r in rs:
            for col, (old, new) in ren.items():
                rc = next((k for k in r if k.lower() == col.lower()), None)      # DrivetrainId / DrivetrainID
                if rc and r[rc] == old:
                    pk = "Id" if "Id" in r else None
                    if pk and t not in ("List_UpgradeEngine", "List_UpgradeDrivetrain") and r[pk] // 1000 == old:
                        r[pk] = new * 1000 + r[pk] % 1000
                    r[rc] = new
            if t == "List_TorqueCurve" and r["TorqueCurveID"] // 1000 == ren["EngineID"][0]:
                r["TorqueCurveID"] = ren["EngineID"][1] * 1000 + r["TorqueCurveID"] % 1000
            if t == "List_UpgradeEngineCamshaft" and r.get("TorqueCurveFullThrottleID") and \
                    r["TorqueCurveFullThrottleID"] // 1000 == ren["EngineID"][0]:
                r["TorqueCurveFullThrottleID"] = ren["EngineID"][1] * 1000 + r["TorqueCurveFullThrottleID"] % 1000
    report["engine / drivetrain"] = {c: f"{o} -> {n}" for c, (o, n) in ren.items()}
    dc = rows["Data_Car"][0]
    dc["MediaName"] = media
    dc["DisplayName"] = hzcar_db.string_id(names[0])
    dc["ModelShort"] = hzcar_db.string_id(names[1])
    dc["Year"] = year
    dc["IsUnicorn"] = 0
    dc["IsPurchased"] = 1
    dc["ContentId"] = 0
    if livery:
        # A livery-only car (the arcade cars): its decals are drawn in FM4's liveryBadge material, which
        # FM4 draws only on a car with a (race) livery - the McLaren's and Viper's donors (race cars,
        # HasLivery / HasRaceLivery 1) showed their decals, the F40's and 911's (0 / 0) none, in any
        # view (game garage renders).  Other callers keep the donor's flags (a paintable car
        # with them set showed white in every dealership colour: the FM2023 NSX).
        dc["HasLivery"] = 1
        dc["HasRaceLivery"] = 1
    if make_id is not None and make_id != dc["MakeID"]:
        # the registry's make (the Hornet is listed under Chevrolet on a Cadillac donor)
        report["make"] = f"MakeID {dc['MakeID']} (donor) -> {make_id}"
        dc["MakeID"] = make_id
        if "MakeName" in dc:
            dc["MakeName"] = f.execute("SELECT DisplayName FROM List_CarMake WHERE ID=?", (make_id,)).fetchone()[0]
    if camera:
        cam = rows.get("CameraOverrides")
        if not cam:
            raise RomError("registry camera settings, but the donor has no CameraOverrides row")
        for k, v in camera.items():
            if k not in cam[0]:
                raise RomError(f"CameraOverrides has no column {k}")
            cam[0][k] = v
    if wheel:
        # the car's own wheel (media\wheels\<MediaName>\): the donor's List_Wheels row under a new id
        # (11000 + car id % 1000, as the ports' wheels) and this car's name
        wid = 11000 + car_id % 1000

        def taken(i):
            return f.execute("SELECT 1 FROM List_Wheels WHERE ID=?", (i,)).fetchone() or (
                others is not None and others.execute("SELECT 1 FROM sqlite_master WHERE name='List_Wheels'").fetchone()
                and others.execute("SELECT 1 FROM List_Wheels WHERE ID=?", (i,)).fetchone())
        if wheel_id is not None:
            # a pinned id (fm23car registry "wheel_id"): two ports whose walks below end on the same free id (car ids
            # 1168 and 1177 both reached 11183) would ship the same List_Wheels row
            if taken(wheel_id):
                raise RomError(f"List_Wheels ID {wheel_id} is taken")
            wid = wheel_id
        while taken(wid):
            wid += 1
        cols = hzcar_db.columns(f, "List_Wheels")
        wr = OrderedDict(zip(cols, f.execute("SELECT * FROM List_Wheels WHERE ID=?", (dc["StockWheelID"],)).fetchone()))
        wr["ID"], wr["MediaName"], wr["IconPath"] = wid, media, media
        rows["List_Wheels"] = [wr]
        dc["StockWheelID"] = wid
        report["wheel"] = f"{report.get('wheel', '')}; List_Wheels {wid}".lstrip("; ")
    # lamp positions (CarPartPositions 0-3: headlights, taillights) at the arcade lamps, physics space
    for r in rows.get("CarPartPositions", []):
        if r["PartId"] in lamps:
            r["PartPosX"], r["PartPosY"], r["PartPosZ"] = lamps[r["PartId"]]
    # rows FM4 already has identically (the donor's shared wheel and aero rows): left to FM4
    out = OrderedDict()
    fm4_tables = set(hzcar_db.tables_of(f))
    for t, rs in rows.items():
        if t not in fm4_tables:
            continue
        cols = hzcar_db.columns(f, t)
        pk = hzcar_db.pk_of(f, t)
        kept = []
        for r in rs:
            r = OrderedDict((c, r.get(c)) for c in cols)
            if pk:
                have = hzcar_db.fm4_row_by_pk(f, t, pk[0], r[pk[0]])
                if have is not None:
                    if hzcar_db.same_row(have, r, cols):
                        report.setdefault("rows FM4 already has (left to FM4)", Counter())[t] += 1
                        continue
                    if t in LEAF_ROWS:
                        # the donor's row under the new car: a row id nothing else refers to, so a free one
                        new = 10000 + car_id
                        while hzcar_db.fm4_row_by_pk(f, t, pk[0], new) is not None or (
                                others is not None and others.execute(
                                    "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?", (t,)).fetchone()
                                and others.execute(f"SELECT 1 FROM [{t}] WHERE [{pk[0]}]=?", (new,)).fetchone()):
                            new += 1
                        report.setdefault("leaf rows renumbered", []).append(f"{t} {r[pk[0]]} -> {new}")
                        r[pk[0]] = new
                    else:
                        raise RomError(f"clash: {t} {pk[0]}={r[pk[0]]} is another FM4 row")
                if others is not None and others.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name=?", (t,)).fetchone() \
                        and pk[0] in hzcar_db.columns(others, t) \
                        and others.execute(f"SELECT 1 FROM [{t}] WHERE [{pk[0]}]=?", (r[pk[0]],)).fetchone():
                    raise RomError(f"clash: {t} {pk[0]}={r[pk[0]]} is a port's row")
            kept.append(r)
        if kept:
            out[t] = kept
    co = OrderedDict((c, None) for c in hzcar_db.columns(f, "ContentOffers"))
    co.update({"ID": f"{offer_id64:016X}", "OfferId": offer_id64, "DisplayName": dc["DisplayName"],
               "Description": dc["DisplayName"], "PubOfferingID": offer, "LicenseLevel": 2, "LicenseMask": 0,
               "IsDLC": 1, "ImagePath": "", "ThumbPath": "", "IsInstalled": 0, "IsPurchased": 0, "IsVIP": 0,
               "Hidden": 0, "IsALaCarte": 0, "SeasonPassOffer": 0})
    out["ContentOffers"] = [co]
    out["ContentOffersMapping"] = [OrderedDict(zip(hzcar_db.columns(f, "ContentOffersMapping"),
                                                   (mapping_id, offer_id64, car_id, 1)))]
    report["database rows"] = f"{sum(len(v) for v in out.values())} in {len(out)} tables"
    return out


# ----------------------------------------------------------------------------------------------
# Registry and allocation

def load_registry(path=REGISTRY):
    return json.loads(Path(path).read_text(encoding="utf-8"))


def save_registry(reg, path=REGISTRY):
    Path(path).write_text(json.dumps(reg, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def entry_of(reg, media):
    for c in reg["cars"]:
        if c["media"].lower() == media.lower():
            return c
    raise SystemExit(f"{media} is not in {REGISTRY.name}")


def fm4_db():
    import hzcar_db
    db, _ = hzcar_db.merged_db(DATA / "extracted" / "disc1" / "media" / "db" / "gamedb.slt",
                               hzcar_db.default_fm4_patches())
    return db


def ports_patches():
    """The database patches of every built port (data\\mods\\horizon\\_batch\\patches)."""
    return sorted((DATA / "mods" / "horizon" / "_batch" / "patches").glob("*_merge.slt"))


def cmd_allocate(args):
    """Fill missing ids of registry cars: car id from FM4's unused ids (1500-1637, then the highest free
    below 1500) that no FM4 car, port or donor game uses; offer from 3001 up (the ports count up from
    40, the shared packs use 4000 / 4001); package / offer id 4D530910480 + car id; mapping id = car id *
    10; string names IDS_DisplayName_<id> / IDS_ModelShort_<id> unless their key is taken."""
    import hzcar_db
    import hzstrings
    reg = load_registry()
    ports = json.loads((HERE / "horizon_ports.json").read_text(encoding="utf-8"))
    # the FM2023 ports (fm23car.py's registry) share the id space: car ids, offers, packages, mapping
    # ids and string names (the NSX was first given the Hornet's 1413)
    import newer_registry
    newer = newer_registry.load()["cars"]
    f = fm4_db()
    fm4_ids = {r[0] for r in f.execute("SELECT Id FROM Data_Car")}
    taken = set(fm4_ids)
    taken |= {c.get("car_id") for c in ports["cars"]} | {c.get("horizon_id") for c in ports["cars"]}
    # refuse a clash among the cars already given ids
    others = [("FM4", {"car_id": i}) for i in fm4_ids] + [("horizon_ports.json", c) for c in ports["cars"]] + \
             [("newer_cars.json", c) for c in newer]
    clashes = []
    for c in reg["cars"]:
        for src, o in others:
            for k in ("car_id", "offer", "package", "offer_id", "mapping_id"):
                v = c.get(k)
                if v is not None and o.get(k) is not None and str(v).lower() == str(o[k]).lower():
                    clashes.append(f"{c['media']}: {k} {v} is also {o.get('media', 'an FM4 car')}'s ({src})")
            if set(c.get("string_names", [])) & set(o.get("string_names", [])):
                clashes.append(f"{c['media']}: string names shared with {o.get('media')} ({src})")
    if clashes:
        raise SystemExit("id clashes - change the registry entry (or the other one) first:\n  " + "\n  ".join(clashes))
    taken |= {c.get("car_id") for c in newer}
    for g in hzcar_db.GAMES:
        ns = argparse.Namespace(hz_db=str(hzcar_db.default_hz_db()), hz_patches=None, fm3_root=None, fh2_root=None)
        if hzcar_db.donor_present(ns, g):
            try:
                h, _ = hzcar_db.donor_db(ns, g)
                taken |= {r[0] for r in h.execute("SELECT Id FROM Data_Car")}
            except Exception as e:                                  # noqa: BLE001
                print(f"  {g}: database not read ({e}); its ids not checked")
    fm4_offers = {r[0] for r in f.execute("SELECT PubOfferingID FROM ContentOffers")}
    keys = set()
    for z in hzstrings.fm4_string_zips(DATA / "horizon" / "fm4dlc")[:1]:
        from fzip import FZip
        zz = FZip(z[1])
        for i in zz.infos(["*/Data_Car.str"]):
            keys |= set(hzstrings.strtable.StrTable(zz.read(i)).entries)
    for c in ports["cars"] + newer:
        keys |= {hzstrings.strtable.key_hash(n) for n in c.get("string_names", [])}
    changed = False
    offer = 3001
    for c in reg["cars"]:
        if not c.get("car_id"):
            pool = [i for i in list(range(1500, 1638)) + list(range(1499, 999, -1))
                    if i not in taken and i not in {x.get("car_id") for x in reg["cars"]}]
            c["car_id"] = pool[0]
            changed = True
        taken.add(c["car_id"])
        while offer in fm4_offers or offer in {x.get("offer") for x in reg["cars"] if x is not c} \
                or offer in {x.get("offer") for x in newer + ports["cars"]}:
            offer += 1
        if not c.get("offer"):
            c["offer"] = offer
            changed = True
        offer = max(offer, c["offer"]) + 1
        for k, v in (("offer_id", f"{0x4D53091048000000 | c['car_id']:016X}"),
                     ("package", f"{0x4D53091048000000 | c['car_id']:016x}"), ("mapping_id", c["car_id"] * 10)):
            if not c.get(k):
                c[k] = v
                changed = True
        if not c.get("string_names"):
            names = []
            for prefix in ("IDS_DisplayName_", "IDS_ModelShort_"):
                for suffix in [""] + [f"_A{i}" for i in range(1, 50)]:
                    n = f"{prefix}{c['car_id']}{suffix}"
                    if hzstrings.strtable.key_hash(n) not in keys:
                        keys.add(hzstrings.strtable.key_hash(n))
                        names.append(n)
                        break
            c["string_names"] = names
            changed = True
        print(f"{c['media']}: car {c['car_id']}, offer {c['offer']}, package {c['package']}, mapping {c['mapping_id']}, "
              f"names {c['string_names']}")
    if changed and args.write:
        save_registry(reg)
        print(f"registry updated: {REGISTRY}")
    elif changed:
        print("not written (add --write)")
    return 0


# ----------------------------------------------------------------------------------------------
# Build

def content_header(package, display, license_mask=0):
    import hzcar
    return hzcar.content_header(package, display, license_mask)


def build(args):
    import hzcar_db
    from fzip import FZip, write_zip, check_layout, CAR_PACKAGE_DEFLATE
    global FM4_STORE
    FM4_STORE = getattr(args, "fm4_store", None) or FM4_STORE
    reg = load_registry()
    c = entry_of(reg, args.media)
    for k in ("car_id", "offer", "offer_id", "package", "mapping_id", "string_names"):
        if not c.get(k):
            raise SystemExit(f"{c['media']}: not allocated (model3car.py allocate --write)")
    car = ARCADE[c["arcade"]]
    media, car_id = c["media"], c["car_id"]
    rom = open_rom(car, args.rom)
    bad = rom.check()
    if bad:
        raise SystemExit(f"{rom.path}: " + "; ".join(bad))
    out_root = Path(args.out) / media
    stage, pack_root = out_root / "stage", out_root / "pack"
    pkg = pack_root / c["package"]
    for d in (stage, pkg):
        if d.exists():
            shutil.rmtree(d)
    rep = Counter()
    f = fm4_db()
    donor = c["donor"]
    row = f.execute("SELECT Id FROM Data_Car WHERE MediaName=?", (donor,)).fetchone()
    if row is None:
        # a donor from an FM4 pack that isn't here (FM4ever Setup on a PC without that pack)
        import fm4packs
        rec = fm4packs.load().get(donor.lower())
        raise RomError(f"{media}: its donor {donor} is not in FM4's database"
                       + (f" (it comes with FM4's {rec['display']}, not installed)" if rec else ""))
    donor_id = row[0]
    eye = eye_of(f, donor_id)
    # the registry's camera settings (CameraOverrides columns: the cockpit eye CamCockpitOffset*, the
    # steering wheel CockpitWheelPositionOffset*): the eye the model split uses moves with them
    camera = c.get("camera", {})
    if camera:
        have = f.execute("SELECT CamCockpitOffsetX, CamCockpitOffsetY, CamCockpitOffsetZ FROM CameraOverrides "
                         "WHERE CarId=?", (donor_id,)).fetchone() or (0.0, 0.0, 0.0)
        new = [camera.get(f"CamCockpitOffset{a}", have[i]) for i, a in enumerate("XYZ")]
        eye = (eye[0] + new[0] - have[0], eye[1] + new[1] - have[1], eye[2] - (new[2] - have[2]))
        rep["camera"] = ", ".join(f"{k} {v}" for k, v in camera.items())
    # ARCADE "driver_shift" (x, y metres, model space): the whole driving position moved - the
    # steering-wheel anchor (CarPartPositions 9: the hands, the cockpit eye), the row beside it (4), the
    # carattribs hands target (DriverHandsOffset x / y follow PartId 9's x / y on FM4's own cars) and
    # the donor's steering-wheel mesh (build_models) - so the driver keeps the donor's pose
    shift = car.get("driver_shift")
    if shift:
        eye = (eye[0] + shift[0], eye[1] + shift[1], eye[2])
        rep["driving position moved (model space x, y)"] = f"{shift[0]:+.3f}, {shift[1]:+.3f} m"
    template = template_files(c["templates"])
    rep["template files"] = f"{c['templates']}: {template[0]}"
    upscale = None
    if getattr(args, "upscale", None):
        if not args.realesrgan and UPSCALERS[args.upscale]:
            raise SystemExit(f"--upscale {args.upscale} needs --realesrgan <the Real-ESRGAN ncnn-vulkan folder>")
        upscale = (args.upscale, args.realesrgan, out_root / "upscale-work")
    eye2 = countdown_eye(f, donor_id, shift)
    rep["countdown camera eye (model space)"] = ", ".join(f"{v:.3f}" for v in eye2)
    files, geo, dz = build_models(rom, car, template, media, eye, rep, picture_pass=getattr(args, "picture_pass", False),
                                  upscale=upscale, eye2=eye2)
    if getattr(args, "picture_pass", False):
        rep["picture pass"] = "decals in the body material: a build for FM4's garage render only, not for play"
    cars_dir = stage / "media" / "cars" / media
    cars_dir.mkdir(parents=True, exist_ok=True)
    for name, data in files.items():
        (cars_dir / name).write_bytes(data)
    # car XML files and livery masks (masks covering nothing: the arcade paint stays as it is)
    attribs = dz["carattribs.xml"]
    if shift:
        def moved(m):
            return (f'{m.group(1)}{float(m.group(2)) + shift[0]:.6f}{m.group(3)}'
                    f'{float(m.group(4)) + shift[1]:.6f}{m.group(5)}')
        text, k = re.subn(r'(<DriverHandsOffset value\.x=")(-?[\d.]+)(" value\.y=")(-?[\d.]+)(")', moved,
                          attribs.decode("latin-1"))
        if k != 1:
            raise RomError("driver_shift: the donor's carattribs.xml has no DriverHandsOffset")
        attribs = text.encode("latin-1")
    # ARCADE "hands_drop" (metres): the driver's hands aimed that much lower (DriverHandsOffset y; the
    # anchor PartId 9, the cockpit eye and the countdown camera stay where they are)
    drop = car.get("hands_drop")
    if drop:
        text, k = re.subn(r'(<DriverHandsOffset value\.x="-?[\d.]+" value\.y=")(-?[\d.]+)(")',
                          lambda m: f'{m.group(1)}{float(m.group(2)) - drop:.6f}{m.group(3)}', attribs.decode("latin-1"))
        if k != 1:
            raise RomError("hands_drop: the donor's carattribs.xml has no DriverHandsOffset")
        attribs = text.encode("latin-1")
        rep["driver's hands lowered (DriverHandsOffset y)"] = f"{drop:.2f} m"
    (cars_dir / "carattribs.xml").write_bytes(attribs)
    if car.get("matte") == "highlight":
        (cars_dir / "shadersettings.xml").write_bytes(matte_highlight_shader_settings(car["specular"]).encode("ascii"))
        rep["body"] = ("no environment reflection (body / liveryBadge / cockpit_body), a sun highlight on the "
                       f"outside (SpecularAmount {car['specular']}), the cockpit matte")
    elif car.get("matte"):
        (cars_dir / "shadersettings.xml").write_bytes(MATTE_SHADER_SETTINGS.encode("ascii"))
        rep["body"] = "matte (shadersettings.xml: no environment reflection on body / liveryBadge / cockpit_body)"
    # A donor with animated parts (the Monte Carlo's rear wing) has a Granny skeleton and animations; the
    # game loads them for the car (its first build without them crashed in the skinning code loading
    # the garage render, a null read at guest 0xC): they come along unchanged
    for k in sorted(dz):
        if k.endswith(".gr2") or k == "caranimationevents.xml":
            (cars_dir / k).write_bytes(dz[k])
            rep["donor animation files"] += 1
    md = dz["maxdata.xml"].decode("latin-1")
    bb = re.search(r'<BoundingBox[^>]*MinZ="(-?[\d.]+)"[^>]*MaxZ="(-?[\d.]+)"', md)
    (cars_dir / "physics").mkdir(exist_ok=True)
    (cars_dir / "physics" / "maxdata.xml").write_bytes(
        shorten_collision(md, float(bb.group(1)), float(bb.group(2)), -geo["min_z"], -geo["max_z"], rep).encode("latin-1"))
    (cars_dir / "liverymasks").mkdir(exist_ok=True)
    for k, data in dz.items():
        if k.startswith("liverymasks/"):
            name = k.split("/", 1)[1]
            (cars_dir / "liverymasks" / name).write_bytes(blank_tga() if name.endswith(".tga") else data)
    # audio: the donor's engine and car-model tuning under this car's name (banks on FM4's disc)
    # (a download's car brings its own ET in its package; its sound banks are the package's, so the
    # car sounds when that package is installed, as the donor itself does)
    for kind, folder in (("ET", ("audio", "cars", "Engines", "EngineTuning")),
                         ("CMT", ("audio", "cars", "CarModelTuning"))):
        dst = stage.joinpath("media", *folder, f"{media}_{kind}.xml")
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(audio_tuning(donor, kind))
    # the arcade wheel (media\wheels\<MediaName>\) and the car's own tyre models, collapsed: the
    # arcade wheel carries its own tyre
    tw = f.execute("SELECT FrontTireWidthMM FROM Data_Car WHERE Id=?", (donor_id,)).fetchone()[0] / 1000.0
    wfiles, wgeo, wimg, wsize, wfaces = build_wheel(rom, car, geo["sheet"], media, rep, tyre_width=tw)
    wdir = stage / "media" / "wheels" / media
    wdir.mkdir(parents=True, exist_ok=True)
    for name, data in wfiles.items():
        (wdir / name).write_bytes(data)
    for rel, data in tyre_folders(media).items():
        dst = stage / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data)
    # thumbnail: FM4's own garage render when there is one (art\Thumbnail_<Id>.png),
    # else drawn here from the converted car on its wheels at the donor's wheel positions
    # (CarPartPositions 5-8, physics space: z negated), sized to the donor's tyres
    th = stage / "media" / "UI" / "Textures" / "Thumbnails" / f"Thumbnail_{car_id}.xds"
    th.parent.mkdir(parents=True, exist_ok=True)
    art = Path(args.out) / media / "art" / f"Thumbnail_{car_id}.png"
    if art.is_file():
        w, h, pic = xds.read_png(art)[:3]
        if (w, h) != (768, 288):
            raise SystemExit(f"{art}: {w}x{h}, a thumbnail is 768x288")
        rep["thumbnail"] = f"FM4's own render ({art.name})"
    else:
        dcar = f.execute("SELECT FrontTireWidthMM, FrontTireAspect, FrontWheelDiameterIN, RearTireWidthMM, "
                         "RearTireAspect, RearWheelDiameterIN FROM Data_Car WHERE Id=?", (donor_id,)).fetchone()
        wheels = []
        for pid, x, y, z in f.execute("SELECT PartId, PartPosX, PartPosY, PartPosZ FROM CarPartPositions WHERE "
                                      "Ordinal=? AND PartId BETWEEN 5 AND 8", (donor_id,)):
            w_mm, asp, rim = dcar[0:3] if z > 0 else dcar[3:6]
            radius = rim * 0.0254 / 2 + w_mm / 1000 * asp / 100
            wheels.append(((x, y, -z), radius / wgeo[2], (w_mm / 1000) / (wgeo[1] - wgeo[0]), x > 0))
        pic = thumbnail(geo["faces"], wheels, geo["atlas_rgba"], geo["atlas"], wheel_model=(wfaces, wimg, wsize))
        xds.write_png(out_root / f"Thumbnail_{car_id}.png", 768, 288, bytes(pic))
        rep["thumbnail"] = "drawn by the importer (no art\\Thumbnail_<Id>.png yet)"
    th.write_bytes(thumbnail_xds(pic))
    # database
    others = hzcar_db.ports_db(ports_patches()) if ports_patches() else None
    off = car["offset"]
    lamps = {}
    for pid, (mx, my, mz) in c.get("lamps_model", {}).items():
        lamps[int(pid)] = (mx, my, -mz)
    if shift:
        for pid in (4, 9):
            x, y, z = f.execute("SELECT PartPosX, PartPosY, PartPosZ FROM CarPartPositions WHERE Ordinal=? AND "
                                "PartId=?", (donor_id, pid)).fetchone()
            lamps[pid] = (round(x + shift[0], 6), round(y + shift[1], 6), z)
    rows = clone_rows(f, others, donor_id, car_id, media, c["string_names"], c["year"], c["offer"],
                      int(c["offer_id"], 16), c["mapping_id"], lamps, rep, wheel=True, camera=camera,
                      make_id=c.get("make_id"), livery=True)
    # Hidden and locked: a unicorn
    # is kept out of the dealership, gifts, auctions, AI fields and career lists by FM4 itself; FM4ever.exe
    # adds the car to Quick Race's car lists once the profile has entered its game's code.
    rows["Data_Car"][0]["IsUnicorn"] = 1
    rep["IsUnicorn"] = "1 (hidden; Quick Race only, after the unlock code)"
    patch = stage / "media" / "db" / "patch" / f"{c['offer'] * 1000}_merge.slt"
    hzcar_db.write_patch(f, rows, patch)
    probs, notes = hzcar_db.check_car(fm4_db(), patch, car_id, donor_id)
    for n in notes:
        print("  " + n)
    # stock parts only: a category the donor has with no stock part is left out on purpose
    emptied = rep.get("upgrade categories with no stock part (left out)") or []
    probs = [p for p in probs if not any(p.startswith(f"{t}: the sibling has") for t in emptied)]
    # the dealer query leaves a unicorn out on purpose (above)
    probs = [p for p in probs if not p.startswith("not listed by the dealer query")]
    if probs:
        raise SystemExit("database check: " + "; ".join(probs[:5]))
    # package (installed form), as hzcar.py writes them: names from the shared strings pack
    dzp = pkg / "Media" / "DLCZips"
    dzp.mkdir(parents=True, exist_ok=True)
    (pkg / "Media" / f"{c['offer']}.puboffer").write_bytes(b" \r\n")
    ents = [(p.relative_to(stage).as_posix(), p.read_bytes())
            for p in sorted((p for p in stage.rglob("*") if p.is_file()), key=lambda p: p.relative_to(stage).as_posix().lower())]
    main_zip = dzp / f"{c['offer']}_pri_65.zip"
    write_zip(main_zip, ents, deflate=CAR_PACKAGE_DEFLATE)      # Deflate: FM4 reads car packages so
    check_layout(main_zip)
    (dzp / f"{c['offer']}_pri_65").mkdir(exist_ok=True)
    (pack_root / f"{c['package']}.header").write_bytes(content_header(c["package"], c["name"], 0))
    # the unlock group and the voices for FM4ever.exe
    afiles = arcade_folder(c, car, voice_roms(c, args.rom, parse_voice_roms(args.voice_rom)))
    write_arcade_folder(pkg, afiles)
    rep["FM4ever folder"] = ", ".join(sorted(afiles))
    lines = [f"== {media} ({c['name']}): arcade {car['game']} {car['title']} on {donor}"]
    lines += [f"  {k}: {v}" for k, v in rep.items()]
    lines.append(f"  package {pkg} ({main_zip.stat().st_size:,} bytes, {len(ents)} files)")
    (out_root / "report.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print("\n".join(lines))
    # the atlas as a PNG beside the pack (for the player's look; never committed)
    xds.write_png(out_root / "atlas.png", geo["atlas"], geo["atlas"], bytes(geo["atlas_rgba"]))
    return 0


def pack_dir(args, c):
    return Path(args.out) / c["media"] / "pack" / c["package"]


def verify(args):
    import hzcar
    reg = load_registry()
    c = entry_of(reg, args.media)
    ns = argparse.Namespace(pack=str(pack_dir(args, c)), sibling=c["templates"],
                            fm4_root=str(DATA / "extracted" / "disc1"), materials=str(DATA / "horizon" / "fm4_material_names.txt"),
                            tmp=str(Path(args.out) / "_tmp"), fm4_db=str(DATA / "extracted" / "disc1" / "media" / "db" / "gamedb.slt"),
                            fm4_patches=None, registry=None)
    return hzcar.verify(ns)


def install(args, remove=False):
    import hzcar
    reg = load_registry()
    c = entry_of(reg, args.media)
    hzcar.guard_profile(args.root, args.allow_player_profile)
    if remove:
        return hzcar.uninstall(argparse.Namespace(root=args.root, package=c["package"],
                                                  allow_player_profile=args.allow_player_profile))
    return hzcar.install(argparse.Namespace(root=args.root, pack=str(pack_dir(args, c)), license=None,
                                            allow_player_profile=args.allow_player_profile))


def parse_voice_roms(items):
    """--voice-rom NAME=PATH (NAME a VOICE_ROMS set, e.g. daytona.zip) -> {NAME: PATH}."""
    out = {}
    for item in items or []:
        name, sep, path = item.partition("=")
        if not sep or name.lower() not in {k.lower() for k in VOICE_ROMS} | {"scuda.zip", "daytona.zip", "daytona2.zip"}:
            raise SystemExit(f"--voice-rom {item!r}: want <set>=<zip>, the set one of {', '.join(sorted(VOICE_ROMS))}")
        out[name.lower()] = path
    return out


def voices(args):
    """The ARCADE_FOLDER (unlock group, voices) of a built car, without rebuilding it: into the built
    package and, with --install, into the package installed under that user data folder."""
    import hzcar
    c = entry_of(load_registry(), args.media)
    car = ARCADE[c["arcade"]]
    files = arcade_folder(c, car, voice_roms(c, args.rom, parse_voice_roms(args.voice_rom)))
    # --voice-file GROUP=WAV: a voice of the player's own for that unlock group's confirmation (e.g. their own
    # cut of a recording), local to their install: never part of the converter's output for anyone else
    for item in args.voice_file or []:
        group, sep, wav = item.partition("=")
        if not sep or group not in GAME_VOICE:
            raise SystemExit(f"--voice-file {item!r}: want <group>=<wav>, the group one of {', '.join(GAME_VOICE)}")
        if group != c["unlock"]:
            continue
        data = Path(wav).read_bytes()
        if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
            raise SystemExit(f"{wav}: not a WAV file")
        files["unlock.wav"] = data
    built = pack_dir(args, c)
    if not built.is_dir():
        raise SystemExit(f"{built}: not built (model3car.py build {c['media']})")
    write_arcade_folder(built, files)
    print(f"{built / ARCADE_FOLDER}: {', '.join(sorted(files))}")
    if args.install:
        hzcar.guard_profile(args.install, args.allow_player_profile)
        dst, _ = hzcar.content_paths(args.install, c["package"])
        if not dst.is_dir():
            raise SystemExit(f"{dst}: the car is not installed there")
        write_arcade_folder(dst, files)
        print(f"{dst / ARCADE_FOLDER}: {', '.join(sorted(files))}")
    return 0


def picture(args):
    """FM4's own garage render of the car -> art\\Thumbnail_<id>.png (the car-select picture of the next
    build), the raw render kept beside it as Thumbnail_<id>_fm4render.xdc."""
    import hzcar
    c = entry_of(load_registry(), args.media)
    art = Path(args.out) / c["media"] / "art"
    art.mkdir(parents=True, exist_ok=True)
    raw = art / f"Thumbnail_{c['car_id']}_fm4render.xdc"
    png = art / f"Thumbnail_{c['car_id']}.png"
    shutil.copyfile(args.xdc, raw)
    _, w, h = xds.export_png(str(raw), str(png))
    if (w, h) != (768, 288):
        png.unlink()
        raise SystemExit(f"{args.xdc}: {w}x{h}, not a car-select picture")
    w, h, rgba, has_alpha = xds.read_png(png)
    print(f"{png}")
    for line in hzcar.thumbnail_layout(w, h, rgba, has_alpha):
        print("  " + line)
    return 0


def info(args):
    rom = ScudRom(args.rom or rom_default(DEFAULT_ROM, "scuda.zip"))
    bad = rom.check()
    print(f"{rom.path}: {'all members present, CRC-32s as expected' if not bad else '; '.join(bad)}")
    for k, car in ARCADE.items():
        if car.get("model2"):
            print(f"  {k}: {car['game']} {car['title']}, records {', '.join(f'{r:#x}' for r in car['lod0'])}")
            continue
        print(f"  {k}: {car['game']} {car['title']}, LOD0 node {car['lod0']:#x}, LOD1 node {car['lod1']:#x}")
    for c in load_registry()["cars"]:
        print(f"  registry: {c['media']} = {c['arcade']} on {c['donor']}, car {c.get('car_id')}, offer {c.get('offer')}")
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("info")
    p.add_argument("--rom")
    p = sub.add_parser("allocate")
    p.add_argument("--write", action="store_true")
    for name in ("build", "verify"):
        p = sub.add_parser(name)
        p.add_argument("media")
        p.add_argument("--rom", help="the car's ROM zip (default: scuda.zip / daytona2.zip in FM4_MODEL3_ROMS, "
                                     "daytona.zip in FM4_MODEL2_ROMS)")
        p.add_argument("--out", default=str(DATA / "mods" / "arcade"))
        if name == "build":
            p.add_argument("--upscale", choices=sorted(UPSCALERS),
                           help="the body atlas upscaled 4x part by part (off by default: the arcade's own texels), "
                                "stored 2x as DXT5")
            p.add_argument("--realesrgan", help="the folder (or exe) of Real-ESRGAN's ncnn-vulkan runner, with its models")
            p.add_argument("--picture-pass", action="store_true",
                           help="decals in the body material, for rendering the car-select picture only: FM4's "
                                "garage render (fm4_debug_render_thumbnails, a purchase) draws no liveryBadge")
            p.add_argument("--voice-rom", action="append", metavar="SET=ZIP",
                           help="where a ROM set for the voices is, e.g. scuda.zip=D:\\roms\\scud.zip (default: the "
                                "FM4_MODEL3_ROMS / FM4_MODEL2_ROMS folders); the game's confirmation may come from "
                                "another game's set")
            p.add_argument("--fm4-store", help="a content store's 00000002 folder: donors in FM4 packs read from "
                                               "the packs installed there when their packages are not in data\\")
    p = sub.add_parser("voices")
    p.add_argument("media")
    p.add_argument("--rom", help="the car's ROM zip (default: its set in FM4_MODEL3_ROMS / FM4_MODEL2_ROMS)")
    p.add_argument("--voice-rom", action="append", metavar="SET=ZIP")
    p.add_argument("--voice-file", action="append", metavar="GROUP=WAV",
                   help="the unlock group's confirmation from a WAV of the player's own (e.g. daytona=<wav>), "
                        "local to this install")
    p.add_argument("--out", default=str(DATA / "mods" / "arcade"))
    p.add_argument("--install", metavar="USER_DATA", help="also into the package installed under this user data "
                                                          "folder (e.g. data\\user-test)")
    p.add_argument("--allow-player-profile", action="store_true")
    p = sub.add_parser("picture")
    p.add_argument("media")
    p.add_argument("xdc")
    p.add_argument("--out", default=str(DATA / "mods" / "arcade"))
    for name in ("install", "uninstall"):
        p = sub.add_parser(name)
        p.add_argument("media")
        p.add_argument("root")
        p.add_argument("--out", default=str(DATA / "mods" / "arcade"))
        p.add_argument("--allow-player-profile", action="store_true")
    args = ap.parse_args()
    try:
        if args.cmd == "info":
            return info(args)
        if args.cmd == "allocate":
            return cmd_allocate(args)
        if args.cmd == "build":
            return build(args)
        if args.cmd == "verify":
            return verify(args)
        if args.cmd == "picture":
            return picture(args)
        if args.cmd == "voices":
            return voices(args)
        return install(args, remove=args.cmd == "uninstall")
    except (RomError, carbin.CarbinError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
