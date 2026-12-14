#!/usr/bin/env python3
"""Read, check and convert Xbox 360 Forza car models (.carbin) of Forza Motorsport 4 and Forza Horizon.

    python carbin.py info <file.carbin> [--parts]          revision, header, parts, LOD statistics
    python carbin.py roundtrip <file|dir> [...]            parse -> write must reproduce every byte
    python carbin.py hz2fm4 <in> <out> [--keep-materials]  convert a Horizon file to FM4's revision
    python carbin.py verify <file> [--like <fm4 file>]     walk with the strict FM4 grammar, check index
                                                           ranges and materials, compare statistics
    python carbin.py pair <horizon file> <fm4 file>        same car in both games: convert the Horizon
                                                           file and compare part by part with FM4's
    python carbin.py materials <file|dir> [...]            material names and where they are used
    python carbin.py move <src> <dst> <out_src> <out_dst> --parts a,b [--before p]
                                                           move parts between two single-LOD files
    python carbin.py fm4names <out.txt> <zip dir|zip|carbin dir> [...]
                                                           material names FM4's own models use

Stdlib only. Written from our own analysis of the files (sections 3.1 and 10.3-10.4, which
also cite the public descriptions that were read for facts; no code was copied). All values
are big-endian. Layout, as walked end to end on every model file of the test corpus:

  file            brake (caliper/rotor) : 4-byte head (u32 1), model
                  wheel                 : 0x48-byte head (u32 3, floats), model
                  body, FM4             : 0x154-byte head (u32 2, four 0x40 slots, stale tool
                                          pointers, u32 at 0x150 = 1 in exterior files and 0 in
                                          cockpits), model
                  body, Horizon         : 0x154-byte head (u32 5, pointers mostly zeroed, 0x150 is 0
                                          or a stale value), u32 L + L x 32-byte lamp records, model
  model           u32 version (FM4 0x10, Horizon 0x11), u32 0x10, u32 1, u32 n1, u32 (2 in the
                  lower-LOD body file, else 3), n1 x 0x8C bytes, 0x340 bytes, u32 k (LOD count:
                  5 lower-LOD body, 6 wheel, else 1), 2k u32-counted draw lists, u32 1,
                  u32 part count, parts, 24-byte trailer (1, 0, 1, 0, 1, 0)
  draw lists      lists 0..k-1: the transparent subsections of each LOD (glass, window,
                  detail_glass_*, blur_rim), lists k..2k-1: the opaque ones; entry = part index
                  << 16 | subsection index in the part.  Together they hold every subsection of
                  that LOD exactly once (all 260 corpus files).
  part            u32 version 5, 9 floats (offset, min, max), 28 bytes, u32 n + n x 16 bytes,
                  4 bytes, u32 m + m x 2 bytes, 12 bytes, u8-length name, LOD1-5 vertex pool,
                  u32 1, u32 subsection count + subsections, LOD0 vertex pool, u32 1, u8 flag,
                  two pools of 4 (wheels: 16) bytes per vertex (LOD1-5 and LOD0 vertices; filled
                  when flag = 1)
  vertex pool     u32 version (FM4 2, Horizon 3), u32 count, u32 stride; Horizon adds u32 flag
                  (count != 0) and, when the flag is set, a u32 value; then count x stride bytes
  subsection u32 3, u8 RemoveFromShadow (0/1: left out of the
                  followed car's sun shadow map), 8 floats (UV0 transform first),
                  36 bytes, u32-length material name, i32 LOD, u32 primitive type
                  (6 strip, 4 list), 24 bytes, 8 floats, index buffer, 4 bytes
  index buffer    u32 version (FM4 3, Horizon 4), Horizon adds a u32 (always 0), i32 count,
                  i32 index size (2 or 4), count x size bytes (strip restart 0xFFFF, or the
                  24-bit 0x00FFFFFF of the Xenos for 32-bit indices)
  vertex          FM4 32 bytes: position 4 x SHORT4N, UV0 2 x USHORT2N, UV1 2 x USHORT2N,
                  tangent-frame quaternion 4 x SHORT4N, 4 x SHORT4N of unknown meaning.
                  Horizon 28 bytes: the same first 24 bytes, the last field as 4 x BYTE4N.

Conversion Horizon -> FM4 (hz2fm4): body type 5 -> 2, head dword 0x150 set as FM4 sets it (1 for
the exterior files, 0 for the cockpit), lamp records dropped; model version 0x11 -> 0x10; pools
v3 -> v2 (flag and value dropped); index buffers v4 -> v3 (the zero dword dropped); 28-byte
vertices widened to 32 (last field s8 -> s16, v * 32767 / 127, rounded); Horizon-only lamp
materials renamed to the FM4 material of the same role (HZ_MATERIAL_MAP), draw lists re-sorted if
a rename changes a subsection's transparent / opaque class.  Moving Horizon's headlights back to
_lod0 is `move` (hzcar.py does it for a whole car).
"""
import argparse
import re
import struct
import sys
from collections import Counter, defaultdict
from pathlib import Path

# ----------------------------------------------------------------------------------------------
# Constants

KIND_BRAKE, KIND_BODY, KIND_WHEEL = "brake", "body", "wheel"
FM4, HZ = "fm4", "hz"
MODEL_VERSION = {FM4: 0x10, HZ: 0x11}
POOL_VERSION = {FM4: 2, HZ: 3}
IB_VERSION = {FM4: 3, HZ: 4}
BODY_TYPE = {FM4: 2, HZ: 5}
BRAKE_HEAD = 4
BODY_HEAD = 0x154
BODY_FLAG = 0x150              # FM4: 1 in <name>.carbin / _lod0 / _s_lod0, 0 in _cockpit (see docs)
WHEEL_HEAD = 0x48
TRAILER = 24
TRAILER_BYTES = struct.pack(">6I", 1, 0, 1, 0, 1, 0)
VERTEX_STRIDE = {FM4: 32, HZ: 28}
AUX_STRIDES = (4, 16)          # 4 bytes per vertex on body parts, 16 on wheels

# Horizon-only material names -> the FM4 material of the same role. The
# aim is to match FM4's look: Horizon's day/night lamp materials
# have no FM4 shader. Evidence: 77 cars on both discs, Horizon subsections
# paired with FM4 subsections of the same part, LOD and byte-identical index
# data; the count is how often FM4 used that material on the geometry
# Horizon gave the Horizon-only one. [I] = no pair seen, chosen by role.
HZ_MATERIAL_MAP = {
    "taillight2S": "tail_light",              # tail_light 138 + tail_light_lod0 43 of 188
    "oldhead": "head_light",                  # 119 of 125
    "xenonhead": "head_light",                # 56 of 57
    "hidhead": "head_light",                  # 12 of 17
    "fullbeam": "textured_reflector",         # 38 of 46
    "fogwhite": "textured_reflector",         # 33 of 42
    "fogred": "textured_reflector",           # 31 of 47
    "indicator_left": "reflector",            # 62 of 103 (textured_reflector 34)
    "indicator_right": "reflector",           # 61 of 111 (textured_reflector 37)
    "slorange": "reflector",                  # 27 of 29
    "numplate": "textured_reflector",         # 17 of 31 (reflector 13)
    "numberplate": "textured_reflector",      # [I] same role as numplate
    "taillightst": "textured_reflector",      # 8 of 12
    "drlwhite": "textured_reflector",         # 2 of 2
    "drlinrwhite": "textured_reflector",      # [I] as drlwhite
    "drlinlorange": "reflector",              # 1 of 1
    "drlinrorange": "reflector",              # 1 of 1
    "slinlorange": "reflector",               # [I] 2 pairs went to reverse_light (one car)
    "slinrorange": "reflector",               # [I]
    "sidelightorange": "reflector",           # [I] as slorange
    "drlred": "tail_light",                   # [I] red lamp
    "lindtailside": "tail_light",             # 10 + tail_light_lod0 2 of 12
    "rindtailside": "tail_light",             # 9 + 2 of 11
    "linred": "tail_light",                   # 3 of 4
    "rinred": "tail_light",                   # 3 of 4
    "brinl": "tail_light",                    # [I] brake lamp
    "brinr": "tail_light",                    # [I]
    "brkreverse": "tail_light",               # [I] combined brake / reverse lamp
    "lights_gls_taillight2S": "detail_glass_red",      # 53 of 57
    "lights_gls_tail_light": "detail_glass_red",       # 4 of 5
    "lights_gls_taillightst": "detail_glass_red",      # 2 of 2
    "lights_gls_indicator_left": "detail_glass_amber",  # 16 of 21
    "lights_gls_indicator_right": "detail_glass_amber",  # 18 of 20
    "lights_gls_reverse_light": "detail_glass_clear",  # 29 of 35
    "lights_gls_oldhead": "detail_glass_clear",        # 17 of 17
    "lights_gls_noemit": "reflector",                  # 9 of 15
    "z_gauge_emissive_alpha": "gauge_emissive",        # [I] no pair. Horizon draws it cut out by the sheet's
                                                       # alpha (labels, icons, small dial faces); FM4's
                                                       # gauge_emissive is opaque, so a quad whose clear texels
                                                       # are bright shows as a solid shape. Kept for the built
                                                       # ports; a car that needs the cut takes `badge` by its
                                                       # registry material_map (the 1986 Civic Si; per car,
                                                       # as some ports' icons vanish when cut)
    "gauge_emissive_alpha": "gauge_emissive",          # [I]
    "Reserved": None,                         # [I] extra subsection on Horizon's race hoods (GT500 '13);
                                              # FM4's GT500 '10 race hoods have none: dropped.  FH2-360
                                              # uses it for visible trim: its ports map it per car
                                              # (registry material_map)
    # the rest of the Horizon-only lamp names of the whole Horizon disc (11.8), no pairs, by role [I]
    "drlorange": "reflector",
    "drlwhiteswitch": "textured_reflector",
    "drlinlwhite": "textured_reflector",
    "lights_gls_hidhead": "detail_glass_clear",
    "lindtailsideunique": "tail_light",
    "rindtailsideunique": "tail_light",
    "redsec3inr": "tail_light",
    "ured_reflector": "textured_reflector",   # a misspelt textured_reflector (VW_BEETLE_68)
    "Light_Reserved": None,
    "UnwrapChecker": "body",                  # an artist's UV-checker material on MAS_MC12Corsa_08's LOD3
                                              # front bumper, whose other LODs are mostly body (13.4)
    # Forza Horizon 2 (Xbox 360) names on its new cars, no pairs, by role [I]
    "drlinlred": "tail_light",                # as drlred (Corvette '14 taillightL LOD3, 4 indices)
    "lindseq2": "reflector",                  # sequential indicators (Veneno body LOD2-3), as indicator_left
    "lindseq3": "reflector",
    "doubleSided": None,                      # one degenerate 4-index subsection (Veneno interior LOD0)
    "deprecated": None,                       # FH2's name for retired materials (no shader in any of the
                                              # three games; on its copies of FM4 cars mostly FM4's
                                              # race_kit_red on race bumpers): the P1's and Astra's 4-52-index
                                              # slivers are dropped; the Alpine maps its race bumper's per car
                                              # (registry material_map)
}

# Materials that FM4 and Horizon put in the transparent draw list (the first list of each LOD);
# observed on every model of both discs (3,925 FM4, 2,180 Horizon), never in the opaque list.
# The second row: glass names no FM4 disc car uses, but which shaders_v16.fxobj's material
# table lists beside window / glass; Horizon puts window_2 / glass_2 in the transparent list (RS 4 Avant,
# M135i, G65, FJ Cruiser, TZ3, Escalade), and without them here relist() moved that glass to the opaque
# list, where it does not show.
TRANSPARENT_MATERIALS = {"window", "glass", "detail_glass_red", "detail_glass_clear", "detail_glass_amber",
                         "blur_rim", "chrome_blur_rim", "lights_glass", "red_glass",
                         "window_2", "glass_2", "frontwindow", "frontwindow_2", "inside_window", "cockpit_glass"}


class CarbinError(Exception):
    pass


# ----------------------------------------------------------------------------------------------
# Byte reader / writer

class Reader:
    __slots__ = ("d", "p")

    def __init__(self, data, pos=0):
        self.d = data
        self.p = pos

    def need(self, n, what):
        if n < 0 or self.p + n > len(self.d):
            raise CarbinError(f"{what}: {n} bytes needed at {self.p:#x}, file is {len(self.d):#x}")

    def raw(self, n, what="data"):
        self.need(n, what)
        b = self.d[self.p:self.p + n]
        self.p += n
        return b

    def u8(self, what="u8"):
        self.need(1, what)
        v = self.d[self.p]
        self.p += 1
        return v

    def u32(self, what="u32"):
        self.need(4, what)
        v = struct.unpack_from(">I", self.d, self.p)[0]
        self.p += 4
        return v

    def i32(self, what="i32"):
        self.need(4, what)
        v = struct.unpack_from(">i", self.d, self.p)[0]
        self.p += 4
        return v

    def peek_u32(self, at=None):
        return struct.unpack_from(">I", self.d, self.p if at is None else at)[0]


def w32(out, v):
    out += struct.pack(">I", v & 0xFFFFFFFF)


# ----------------------------------------------------------------------------------------------
# Structures (unknown fields are kept as raw bytes so that writing reproduces the input exactly)

class Pool:
    """Vertex pool, or one of the two 4-byte-per-vertex pools at the end of a part."""
    __slots__ = ("version", "count", "stride", "flag", "value", "data", "offset")

    @classmethod
    def read(cls, r, what):
        p = cls()
        p.offset = r.p
        p.version = r.u32(what + " version")
        if p.version not in (2, 3):
            raise CarbinError(f"{what}: unknown pool version {p.version} at {p.offset:#x}")
        p.count = r.u32(what + " count")
        p.stride = r.u32(what + " stride")
        p.flag = p.value = None
        if p.version >= 3:
            p.flag = r.u32(what + " flag")
            if p.flag not in (0, 1):
                raise CarbinError(f"{what}: pool flag {p.flag} at {r.p - 4:#x}")
            if p.flag:
                p.value = r.u32(what + " value")
        if p.count * p.stride > 64 * 1024 * 1024:
            raise CarbinError(f"{what}: implausible pool {p.count} x {p.stride} at {p.offset:#x}")
        p.data = r.raw(p.count * p.stride, what + " data")
        return p

    def write(self, out):
        w32(out, self.version)
        w32(out, self.count)
        w32(out, self.stride)
        if self.version >= 3:
            w32(out, self.flag)
            if self.flag:
                w32(out, self.value)
        out += self.data


class IndexBuffer:
    __slots__ = ("version", "extra", "count", "size", "data", "offset")

    @classmethod
    def read(cls, r, what):
        b = cls()
        b.offset = r.p
        b.version = r.u32(what + " version")
        if b.version not in (3, 4):
            raise CarbinError(f"{what}: unknown index-buffer version {b.version} at {b.offset:#x}")
        b.extra = r.u32(what + " extra") if b.version >= 4 else None
        b.count = r.i32(what + " count")
        b.size = r.i32(what + " size")
        if b.size not in (2, 4) or b.count < 0:
            raise CarbinError(f"{what}: index count {b.count} size {b.size} at {b.offset:#x}")
        b.data = r.raw(b.count * b.size, what + " data")
        return b

    def write(self, out):
        w32(out, self.version)
        if self.version >= 4:
            w32(out, self.extra)
        w32(out, self.count)
        w32(out, self.size)
        out += self.data

    def indices(self):
        fmt = ">%d%s" % (self.count, "H" if self.size == 2 else "I")
        return struct.unpack(fmt, self.data)

    def max_index(self):
        """Largest index that is not a strip restart (None for an empty buffer)."""
        restart = (0xFFFF,) if self.size == 2 else (0xFFFFFF, 0xFFFFFFFF)
        idx = [v for v in self.indices() if v not in restart]
        return max(idx) if idx else None


class Subsection:
    """One material at one LOD of a part."""
    __slots__ = ("head5", "uvx", "raw36", "material", "lod", "prim", "raw24", "raw32", "ib", "tail4",
                 "offset")

    @classmethod
    def read(cls, r, what):
        s = cls()
        s.offset = r.p
        s.head5 = r.raw(5, what)
        s.uvx = r.raw(32, what)
        s.raw36 = r.raw(36, what)
        n = r.u32(what + " material length")
        if n > 256:
            raise CarbinError(f"{what}: material name length {n} at {r.p - 4:#x}")
        s.material = r.raw(n, what + " material").decode("ascii")
        s.lod = r.i32(what + " lod")
        s.prim = r.u32(what + " primitive")
        s.raw24 = r.raw(24, what)
        s.raw32 = r.raw(32, what)
        s.ib = IndexBuffer.read(r, what + " index buffer")
        s.tail4 = r.raw(4, what)
        return s

    def write(self, out):
        out += self.head5
        out += self.uvx
        out += self.raw36
        m = self.material.encode("ascii")
        w32(out, len(m))
        out += m
        w32(out, self.lod)
        w32(out, self.prim)
        out += self.raw24
        out += self.raw32
        self.ib.write(out)
        out += self.tail4


class Part:
    __slots__ = ("version", "xform", "raw28", "n16", "recs16", "raw4", "m2", "recs2", "raw12", "name",
                 "pool_lod", "one", "subs", "pool_lod0", "one2", "flag", "aux_lod", "aux_lod0",
                 "offset")

    @classmethod
    def read(cls, r, index):
        p = cls()
        p.offset = r.p
        what = f"part {index} at {p.offset:#x}"
        p.version = r.u32(what)
        if p.version != 5:
            raise CarbinError(f"{what}: part version {p.version}, expected 5")
        p.xform = r.raw(36, what)
        p.raw28 = r.raw(28, what)
        p.n16 = r.u32(what)
        if p.n16 > 100000:
            raise CarbinError(f"{what}: 16-byte record count {p.n16}")
        p.recs16 = r.raw(16 * p.n16, what)
        p.raw4 = r.raw(4, what)
        p.m2 = r.u32(what)
        if p.m2 > 1000000:
            raise CarbinError(f"{what}: 2-byte record count {p.m2}")
        p.recs2 = r.raw(2 * p.m2, what)
        p.raw12 = r.raw(12, what)
        n = r.u8(what + " name length")
        p.name = r.raw(n, what + " name").decode("ascii")
        what = f"part {p.name!r} at {p.offset:#x}"
        p.pool_lod = Pool.read(r, what + " LOD1-5 pool")
        p.one = r.u32(what)
        ns = r.u32(what + " subsection count")
        if ns > 10000:
            raise CarbinError(f"{what}: subsection count {ns}")
        p.subs = [Subsection.read(r, f"{what} subsection {i}") for i in range(ns)]
        p.pool_lod0 = Pool.read(r, what + " LOD0 pool")
        p.one2 = r.u32(what)
        p.flag = r.u8(what)
        p.aux_lod = Pool.read(r, what + " LOD1-5 4-byte pool")
        p.aux_lod0 = Pool.read(r, what + " LOD0 4-byte pool")
        return p

    def write(self, out):
        w32(out, self.version)
        out += self.xform
        out += self.raw28
        w32(out, self.n16)
        out += self.recs16
        out += self.raw4
        w32(out, self.m2)
        out += self.recs2
        out += self.raw12
        nm = self.name.encode("ascii")
        out.append(len(nm))
        out += nm
        self.pool_lod.write(out)
        w32(out, self.one)
        w32(out, len(self.subs))
        for s in self.subs:
            s.write(out)
        self.pool_lod0.write(out)
        w32(out, self.one2)
        out.append(self.flag)
        self.aux_lod.write(out)
        self.aux_lod0.write(out)

    def floats(self):
        return struct.unpack(">9f", self.xform)


class Model:
    __slots__ = ("version", "a", "b", "n1", "c", "recs8c", "block", "lists", "d", "parts", "trailer",
                 "offset")

    @classmethod
    def read(cls, r):
        m = cls()
        m.offset = r.p
        m.version = r.u32("model version")
        if m.version not in (0x10, 0x11):
            raise CarbinError(f"model version {m.version:#x} at {m.offset:#x} (expected 0x10 or 0x11)")
        m.a = r.u32("model")
        m.b = r.u32("model")
        m.n1 = r.u32("model record count")
        if m.n1 > 1000:
            raise CarbinError(f"model: {m.n1} 0x8C records")
        m.c = r.u32("model")
        m.recs8c = r.raw(0x8C * m.n1, "model records")
        m.block = r.raw(0x340, "model block")
        k = r.u32("LOD list count")
        if k > 64:
            raise CarbinError(f"model: LOD list count {k}")
        m.lists = []
        for i in range(2 * k):
            n = r.u32("LOD list length")
            if n > 100000:
                raise CarbinError(f"model: LOD list length {n} at {r.p - 4:#x}")
            m.lists.append(list(struct.unpack(f">{n}I", r.raw(4 * n, "LOD list"))))
        m.d = r.u32("model")
        nparts = r.u32("part count")
        if nparts > 10000:
            raise CarbinError(f"model: part count {nparts}")
        m.parts = [Part.read(r, i) for i in range(nparts)]
        m.trailer = r.raw(TRAILER, "trailer")
        return m

    def write(self, out):
        w32(out, self.version)
        w32(out, self.a)
        w32(out, self.b)
        w32(out, self.n1)
        w32(out, self.c)
        out += self.recs8c
        out += self.block
        w32(out, len(self.lists) // 2)
        for lst in self.lists:
            w32(out, len(lst))
            out += struct.pack(f">{len(lst)}I", *lst)
        w32(out, self.d)
        w32(out, len(self.parts))
        for p in self.parts:
            p.write(out)
        out += self.trailer


class Carbin:
    __slots__ = ("kind", "head", "lights", "model", "size")

    @property
    def revision(self):
        return FM4 if self.model.version == 0x10 else HZ

    @property
    def body_type(self):
        return struct.unpack_from(">I", self.head, 0)[0]

    @property
    def body_flag(self):
        """The head dword at 0x150 of a body file (FM4: 1 exterior, 0 cockpit)."""
        return struct.unpack_from(">I", self.head, BODY_FLAG)[0] if self.kind == KIND_BODY else None

    def set_body_flag(self, v):
        self.head = self.head[:BODY_FLAG] + struct.pack(">I", v) + self.head[BODY_FLAG + 4:]

    @classmethod
    def parse(cls, data):
        c = cls()
        c.size = len(data)
        if len(data) < 8:
            raise CarbinError("file too short")
        r = Reader(data)
        first = r.peek_u32(0)
        c.lights = None
        if first == 1:
            c.kind = KIND_BRAKE
            c.head = r.raw(BRAKE_HEAD, "brake head")
        elif first == 3:
            c.kind = KIND_WHEEL
            c.head = r.raw(WHEEL_HEAD, "wheel head")
        elif first in (2, 5):
            c.kind = KIND_BODY
            c.head = r.raw(BODY_HEAD, "body head")
            if first == 5:
                n = r.u32("lamp record count")
                if n > 1000:
                    raise CarbinError(f"lamp record count {n}")
                c.lights = [r.raw(32, "lamp record") for _ in range(n)]
        else:
            raise CarbinError(f"unknown file type {first} (stripped_* build by-products have no geometry)")
        c.model = Model.read(r)
        if r.p != len(data):
            raise CarbinError(f"{len(data) - r.p} bytes left after the trailer at {r.p:#x}")
        # consistency between the file type and the model revision
        rev = c.revision
        if c.kind == KIND_BODY and BODY_TYPE[rev] != first:
            raise CarbinError(f"body type {first} with model version {c.model.version:#x}")
        return c

    def to_bytes(self):
        out = bytearray()
        out += self.head
        if self.lights is not None:
            w32(out, len(self.lights))
            for rec in self.lights:
                out += rec
        self.model.write(out)
        return bytes(out)


def load(path):
    return Carbin.parse(Path(path).read_bytes())


# ----------------------------------------------------------------------------------------------
# Vertex helpers

def widen_vertices(data, count):
    """28-byte Horizon vertices -> 32-byte FM4 vertices (last field 4 x s8 -> 4 x s16)."""
    out = bytearray(count * 32)
    src = memoryview(data)
    tbl = [max(-32767, min(32767, int(round(v * 32767 / 127)))) for v in range(-128, 128)]
    import car_native
    L = car_native.lib()
    if L is not None and count:
        # the same loop in C (fm4cars)
        import array
        import ctypes
        t = array.array("q", tbl)
        if L.fm4cars_widen_vertices(car_native.ro(data), count, ctypes.c_void_p(t.buffer_info()[0]),
                                    car_native.rw(out)) == 0:
            return bytes(out)
    for i in range(count):
        s = i * 28
        d = i * 32
        out[d:d + 24] = src[s:s + 24]
        b = struct.unpack_from(">4b", data, s + 24)
        struct.pack_into(">4h", out, d + 24, tbl[b[0] + 128], tbl[b[1] + 128], tbl[b[2] + 128],
                         tbl[b[3] + 128])
    return bytes(out)


# ----------------------------------------------------------------------------------------------
# Statistics and checks

def stats(c):
    """Structure statistics of a parsed file (used to compare a converted file with an FM4 one)."""
    m = c.model
    st = {
        "kind": c.kind, "revision": c.revision, "size": c.size,
        "flag": c.body_flag, "lights": len(c.lights) if c.lights is not None else None,
        "n1": m.n1, "k": len(m.lists) // 2, "list_lengths": [len(x) for x in m.lists],
        "parts": len(m.parts), "subsections": 0, "by_lod": Counter(), "tris_by_lod": Counter(),
        "pool_lod_vertices": 0, "pool_lod0_vertices": 0, "aux_filled": 0, "strides": Counter(),
        "index_sizes": Counter(), "prims": Counter(), "materials": Counter(),
        "pool_versions": Counter(), "ib_versions": Counter(),
    }
    for p in m.parts:
        st["pool_lod_vertices"] += p.pool_lod.count
        st["pool_lod0_vertices"] += p.pool_lod0.count
        st["aux_filled"] += p.flag
        for pool in (p.pool_lod, p.pool_lod0):
            if pool.count:
                st["strides"][pool.stride] += 1
        for pool in (p.pool_lod, p.pool_lod0, p.aux_lod, p.aux_lod0):
            st["pool_versions"][pool.version] += 1
        for s in p.subs:
            st["subsections"] += 1
            st["by_lod"][s.lod] += 1
            st["index_sizes"][s.ib.size] += 1
            st["prims"][s.prim] += 1
            st["materials"][s.material] += 1
            st["ib_versions"][s.ib.version] += 1
            if s.prim == 4:
                st["tris_by_lod"][s.lod] += s.ib.count // 3
            else:
                st["tris_by_lod"][s.lod] += max(0, s.ib.count - 2)   # upper bound for strips
    return st


def subsections_by_lod(model):
    """{lod: [(part index << 16 | subsection index, material), ...]} in file order."""
    out = {}
    for pi, p in enumerate(model.parts):
        for si, s in enumerate(p.subs):
            out.setdefault(s.lod, []).append(((pi << 16) | si, s.material))
    return out


def check_draw_lists(c):
    m = c.model
    k = len(m.lists) // 2
    by = subsections_by_lod(m)
    lods = sorted(by)
    if len(lods) != k:
        return [f"draw lists for {k} LODs, subsections on LODs {lods}"]
    problems = []
    for i, lod in enumerate(lods):
        t, o = m.lists[i], m.lists[k + i]
        want = {e for e, _ in by[lod]}
        if len(t) + len(o) != len(want) or set(t) | set(o) != want:
            problems.append(f"LOD{lod}: draw lists do not hold each subsection exactly once")
            continue
        mat = dict(by[lod])
        wrong_t = [mat[e] for e in t if mat[e].lower() not in TRANSPARENT_MATERIALS]
        wrong_o = [mat[e] for e in o if mat[e].lower() in TRANSPARENT_MATERIALS]
        if wrong_t or wrong_o:
            problems.append(f"LOD{lod}: draw-list class differs from FM4's habit: transparent list has "
                            f"{sorted(set(wrong_t))}, opaque list has {sorted(set(wrong_o))}")
    return problems


def relist(model):
    """Re-sort draw-list entries whose material class (transparent / opaque) changed after a rename.
    Entries keep their relative order; moved ones go to the end of the other list.  Returns the
    number of entries moved."""
    k = len(model.lists) // 2
    by = subsections_by_lod(model)
    lods = sorted(by)
    moved = 0
    for i, lod in enumerate(lods[:k]):
        mat = dict(by[lod])
        t, o = model.lists[i], model.lists[k + i]
        to_o = [e for e in t if mat.get(e, "").lower() not in TRANSPARENT_MATERIALS]
        to_t = [e for e in o if mat.get(e, "").lower() in TRANSPARENT_MATERIALS]
        if to_o or to_t:
            model.lists[i] = [e for e in t if e not in to_o] + to_t
            model.lists[k + i] = [e for e in o if e not in to_t] + to_o
            moved += len(to_o) + len(to_t)
    return moved


def drop_subsections(model, pred):
    """Remove the subsections for which pred(sub) is true and fix the draw lists.  The vertices stay
    in the part's pools (unreferenced).  Returns the number removed."""
    removed = 0
    for pi, p in enumerate(model.parts):
        gone = [si for si, s in enumerate(p.subs) if pred(s)]
        if not gone:
            continue
        remap = {}
        j = 0
        for si in range(len(p.subs)):
            if si not in gone:
                remap[si] = j
                j += 1
        for li, lst in enumerate(model.lists):
            model.lists[li] = [(e & 0xFFFF0000) | remap[e & 0xFFFF] if (e >> 16) == pi else e
                               for e in lst if (e >> 16) != pi or (e & 0xFFFF) in remap]
        p.subs = [s for si, s in enumerate(p.subs) if si not in gone]
        removed += len(gone)
    return removed


def move_parts(src, dst, names, before=None):
    """Move the named parts from model file `src` to `dst` (both single-LOD files of one revision,
    e.g. _cockpit -> _lod0), fixing both files' draw lists.  In `dst` the parts are inserted before
    the part named `before` (FM4's place for them) or appended.  Returns the moved part names."""
    sm, dm = src.model, dst.model
    if len(sm.lists) != 2 or len(dm.lists) != 2:
        raise CarbinError("move_parts works on single-LOD files (_lod0 / _cockpit)")
    take = [i for i, p in enumerate(sm.parts) if p.name in names]
    if not take:
        return []
    # classify the moving subsections by the source lists
    transparent = set(sm.lists[0])
    moving = []                                     # (part, [is_transparent per subsection])
    for i in take:
        p = sm.parts[i]
        moving.append((p, [((i << 16) | si) in transparent for si in range(len(p.subs))]))
    # source: drop the parts, renumber the remaining entries
    keep = [i for i in range(len(sm.parts)) if i not in take]
    remap = {old: new for new, old in enumerate(keep)}
    for li in range(2):
        sm.lists[li] = [(remap[e >> 16] << 16) | (e & 0xFFFF) for e in sm.lists[li] if (e >> 16) in remap]
    sm.parts = [sm.parts[i] for i in keep]
    # destination: insert, renumber the entries at or after the insertion point
    names_now = [p.name for p in dm.parts]
    at = names_now.index(before) if before in names_now else len(dm.parts)
    n = len(moving)
    for li in range(2):
        dm.lists[li] = [(((e >> 16) + n) << 16) | (e & 0xFFFF) if (e >> 16) >= at else e
                        for e in dm.lists[li]]
    for j, (p, flags) in enumerate(moving):
        pi = at + j
        for si, is_t in enumerate(flags):
            dm.lists[0 if is_t else 1].append((pi << 16) | si)
    dm.parts[at:at] = [p for p, _ in moving]
    return [p.name for p, _ in moving]


def check(c, strict_rev=None, known_materials=None):
    """Structural checks; returns a list of problems (empty = clean)."""
    problems = []
    m = c.model
    rev = c.revision
    if strict_rev and rev != strict_rev:
        problems.append(f"model version {m.version:#x} is not {strict_rev}")
    if c.kind == KIND_BODY:
        want = BODY_TYPE[rev]
        if c.body_type != want:
            problems.append(f"body type {c.body_type}, expected {want}")
        if rev == FM4 and c.lights is not None:
            problems.append("FM4 body file with Horizon lamp records")
        if rev == FM4 and c.body_flag not in (0, 1):
            problems.append(f"FM4 body head dword 0x150 = {c.body_flag:#x} (FM4 files have 0 or 1)")
    if (m.a, m.b, m.d) != (0x10, 1, 1):
        problems.append(f"model header fields {m.a:#x} {m.b} {m.d} (always 0x10 1 1 so far)")
    if m.trailer != TRAILER_BYTES:
        problems.append("unexpected trailer " + m.trailer.hex())
    problems += check_draw_lists(c)
    for p in m.parts:
        if p.one != 1 or p.one2 != 1 or p.flag not in (0, 1):
            problems.append(f"{p.name}: part fields {p.one} {p.one2} {p.flag}")
        for pool, what in ((p.pool_lod, "LOD1-5"), (p.pool_lod0, "LOD0"),
                           (p.aux_lod, "LOD1-5 per-vertex"), (p.aux_lod0, "LOD0 per-vertex")):
            if pool.version != POOL_VERSION[rev]:
                problems.append(f"{p.name}: {what} pool version {pool.version}")
        for pool, what in ((p.pool_lod, "LOD1-5"), (p.pool_lod0, "LOD0")):
            if pool.count and pool.stride != VERTEX_STRIDE[rev]:
                problems.append(f"{p.name}: {what} pool stride {pool.stride}")
            if not pool.count and pool.stride:
                problems.append(f"{p.name}: empty {what} pool with stride {pool.stride}")
        for pool, aux, what in ((p.pool_lod, p.aux_lod, "LOD1-5"), (p.pool_lod0, p.aux_lod0, "LOD0")):
            if aux.count and (aux.count != pool.count or aux.stride not in AUX_STRIDES):
                problems.append(f"{p.name}: {what} per-vertex pool {aux.count} x {aux.stride} "
                                f"for {pool.count} vertices")
        for s in p.subs:
            if s.ib.version != IB_VERSION[rev]:
                problems.append(f"{p.name}/{s.material}: index buffer version {s.ib.version}")
            # 5th byte: 0 or 1 in both games (FM4's disc: 2,300 subsections with 1), meaning unknown
            if s.head5[:4] != b"\x00\x00\x00\x03" or s.head5[4] > 1 or s.tail4 != b"\x00\x00\x00\x00":
                problems.append(f"{p.name}/{s.material}: subsection framing {s.head5.hex()} / "
                                f"{s.tail4.hex()} (FM4: 00000003 + 00/01, then 00000000)")
            pool = p.pool_lod0 if s.lod == 0 else p.pool_lod
            top = s.ib.max_index()
            if top is not None and top >= pool.count:
                problems.append(f"{p.name}/{s.material} LOD{s.lod}: index {top} >= {pool.count} vertices")
            if known_materials is not None and s.material.lower() not in known_materials:
                problems.append(f"{p.name}: material {s.material!r} unknown to FM4")
    return problems


# ----------------------------------------------------------------------------------------------
# FM4 material names (for the material check)

def fm4_material_names(game_root):
    """Material names FM4 knows: the car shader files in media\\Shaders\\Cars and the names inside
    shaders_v16.fxobj (the material table of the car shader library)."""
    names = set()
    shd = Path(game_root) / "media" / "Shaders" / "Cars"
    if not shd.is_dir():
        return None
    for f in shd.glob("*.fxobj"):
        names.add(f.stem.lower())
        for prefix in ("cockpit_", "engine_", "brake_", "rim_", "lights_"):
            if f.stem.lower().startswith(prefix):       # cockpit_bump_leather -> bump_leather
                names.add(f.stem.lower()[len(prefix):])
    lib = shd / "shaders_v16.fxobj"
    if lib.is_file():
        data = lib.read_bytes()
        # runs of printable ASCII (0x21-0x7E) of 3-48 letters, digits and underscores, ended by another byte
        # (a run at the very end of the file has no end byte and doesn't count); a regex rather than a byte
        # loop: the same names in a fraction of the time (every converter process reads them)
        for m in re.finditer(rb"[\x21-\x7e]+", data):
            s = m.group()
            if m.end() < len(data) and 3 <= len(s) <= 48 and re.fullmatch(rb"[A-Za-z0-9_]+", s):
                names.add(s.decode("ascii").lower())
    return names


# ----------------------------------------------------------------------------------------------
# Conversion

def convert_pool(pool, vertices):
    if pool.version == 2:
        return pool
    q = Pool()
    q.version = 2
    q.count = pool.count
    q.flag = q.value = None
    q.offset = None
    if vertices and pool.count and pool.stride == 28:
        q.stride = 32
        q.data = widen_vertices(pool.data, pool.count)
    else:
        q.stride = pool.stride
        q.data = pool.data
    return q


def hz_to_fm4(c, material_map=None, report=None, cockpit=False):
    """Convert a parsed Horizon file to FM4's revision in place; returns the same object.
    `cockpit`: the file is a <name>_cockpit.carbin (FM4 writes 0 at head 0x150 there, 1 elsewhere)."""
    if material_map is None:
        material_map = HZ_MATERIAL_MAP
    lower_map = {k.lower(): v for k, v in material_map.items()}
    if report is None:
        report = Counter()
    if c.revision != HZ:
        raise CarbinError("not a Horizon file (model version %#x)" % c.model.version)
    if c.kind == KIND_BODY:
        c.head = struct.pack(">I", BODY_TYPE[FM4]) + c.head[4:]
        want = 0 if cockpit else 1
        report[f"head 0x150: {c.body_flag:#x} -> {want}"] += 1
        c.set_body_flag(want)
        report["lamp records dropped"] += len(c.lights or [])
        c.lights = None
    c.model.version = MODEL_VERSION[FM4]
    for p in c.model.parts:
        for attr in ("pool_lod", "pool_lod0"):
            pool = getattr(p, attr)
            if pool.count and pool.stride == 28:
                report["vertices widened 28 -> 32"] += pool.count
            setattr(p, attr, convert_pool(pool, True))
        p.aux_lod = convert_pool(p.aux_lod, False)
        p.aux_lod0 = convert_pool(p.aux_lod0, False)
        for s in p.subs:
            if s.ib.version == 4:
                if s.ib.extra != 0:
                    raise CarbinError(f"{p.name}/{s.material}: index-buffer extra dword {s.ib.extra}")
                s.ib.version = 3
                s.ib.extra = None
            new = lower_map.get(s.material.lower())
            if new:
                report[f"material {s.material} -> {new}"] += 1
                s.material = new
    drop = {k for k, v in lower_map.items() if v is None}
    if drop:
        n = drop_subsections(c.model, lambda s: s.material.lower() in drop)
        if n:
            report["subsections dropped (material without FM4 equivalent)"] += n
    n = relist(c.model)
    if n:
        report["draw-list entries moved between transparent and opaque"] += n
    return c


# ----------------------------------------------------------------------------------------------
# Commands

def iter_files(paths):
    for p in paths:
        p = Path(p)
        if p.is_dir():
            for f in sorted(p.rglob("*")):
                if f.suffix.lower() == ".carbin" and not f.name.lower().startswith("stripped_"):
                    yield f
        else:
            yield p


def fmt_counter(c):
    return ", ".join(f"{k}: {v}" for k, v in sorted(c.items(), key=lambda kv: str(kv[0])))


def print_stats(st, label=""):
    flag = "" if st["flag"] is None else f", head 0x150 = {st['flag']:#x}"
    print(f"  {label}kind {st['kind']}, revision {st['revision']}, {st['size']:,} bytes{flag}, "
          f"lamp records {st['lights']}")
    print(f"  {label}n1 {st['n1']}, k {st['k']} (list lengths {st['list_lengths']})")
    print(f"  {label}parts {st['parts']}, subsections {st['subsections']} (by LOD {fmt_counter(st['by_lod'])})")
    print(f"  {label}vertices LOD1-5 {st['pool_lod_vertices']:,}, LOD0 {st['pool_lod0_vertices']:,}; "
          f"strides {fmt_counter(st['strides'])}; parts with 4-byte pools {st['aux_filled']}")
    print(f"  {label}index sizes {fmt_counter(st['index_sizes'])}; primitives {fmt_counter(st['prims'])}; "
          f"pool versions {fmt_counter(st['pool_versions'])}; index-buffer versions {fmt_counter(st['ib_versions'])}")


def cmd_info(args):
    for f in iter_files(args.files):
        c = load(f)
        print(f"== {f}")
        print_stats(stats(c))
        if args.parts:
            for p in c.model.parts:
                mats = Counter((s.lod, s.material) for s in p.subs)
                ms = ", ".join(f"L{lod}:{mat}" + (f" x{n}" if n > 1 else "") for (lod, mat), n in sorted(mats.items()))
                print(f"    {p.name:24} v{p.pool_lod.count:6} v0 {p.pool_lod0.count:6} flag {p.flag}  {ms}")
        probs = check(c)
        for pr in probs[:20]:
            print("  PROBLEM", pr)
    return 0


def cmd_roundtrip(args):
    ok = bad = 0
    for f in iter_files(args.files):
        data = f.read_bytes()
        try:
            c = Carbin.parse(data)
            out = c.to_bytes()
        except CarbinError as e:
            bad += 1
            print(f"FAIL parse {f}: {e}")
            continue
        if out != data:
            bad += 1
            diff = next((i for i in range(min(len(out), len(data))) if out[i] != data[i]), min(len(out), len(data)))
            print(f"FAIL bytes {f}: first difference at {diff:#x} ({len(out)} vs {len(data)} bytes)")
            continue
        probs = check(c)
        ok += 1
        if args.verbose or probs:
            print(f"ok   {c.revision} {c.kind:5} {len(c.model.parts):3} parts  {f}"
                  + ("".join("\n     note: " + p for p in probs[:5])))
    print(f"{ok} of {ok + bad} files parse and write back byte-identical")
    return 1 if bad else 0


def is_cockpit_name(path):
    return "_cockpit" in Path(path).name.lower()


def parse_map(text):
    """'a=b,c=d' -> {'a': 'b', 'c': 'd'} (material overrides on the command line)."""
    out = {}
    for item in (text or "").split(","):
        if item.strip():
            a, _, b = item.partition("=")
            out[a.strip()] = b.strip()
    return out


def material_map_with(overrides=None, keep=False):
    if keep:
        return {}
    m = dict(HZ_MATERIAL_MAP)
    m.update(overrides or {})
    return m


def convert_bytes(data, cockpit, material_map=None, report=None):
    """Horizon file bytes -> parsed FM4-revision Carbin (checked: the input must round-trip)."""
    c = Carbin.parse(data)
    if c.to_bytes() != data:
        raise CarbinError("Horizon file does not round-trip; refusing to convert")
    return hz_to_fm4(c, material_map, report, cockpit=cockpit)


def write_checked(c, dst, known_materials=None):
    """Serialise, re-walk with the FM4 grammar, write; returns the problems found."""
    out = c.to_bytes()
    c2 = Carbin.parse(out)
    probs = check(c2, strict_rev=FM4, known_materials=known_materials)
    Path(dst).parent.mkdir(parents=True, exist_ok=True)
    Path(dst).write_bytes(out)
    return probs


def convert_file(src, dst, material_map=None, quiet=False, known_materials=None):
    data = Path(src).read_bytes()
    report = Counter()
    c = convert_bytes(data, is_cockpit_name(src), material_map, report)
    probs = write_checked(c, dst, known_materials)
    if not quiet:
        print(f"{src} -> {dst}: {len(data):,} -> {Path(dst).stat().st_size:,} bytes")
        for k, v in sorted(report.items()):
            print(f"    {k}: {v:,}")
        for pr in probs:
            print("    PROBLEM", pr)
    return c, report, probs


def cmd_hz2fm4(args):
    mm = material_map_with(parse_map(args.map), args.keep_materials)
    _, _, probs = convert_file(args.src, args.dst, mm)
    return 1 if probs else 0


def cmd_move(args):
    """Move parts between two single-LOD files (e.g. Horizon's headlights back to FM4's _lod0)."""
    src, dst = load(args.src), load(args.dst)
    moved = move_parts(src, dst, set(args.parts.split(",")), args.before)
    print(f"moved {moved} from {args.src} to {args.dst}")
    rc = 0
    for c, out in ((src, args.out_src), (dst, args.out_dst)):
        data = c.to_bytes()
        probs = check(Carbin.parse(data))           # re-walk, draw lists included
        Path(out).write_bytes(data)
        for pr in probs:
            rc = 1
            print("  PROBLEM", out, pr)
    return rc


def compare_stats(a, b, la, lb):
    rows = [("parts", a["parts"], b["parts"]), ("subsections", a["subsections"], b["subsections"]),
            ("LOD1-5 vertices", a["pool_lod_vertices"], b["pool_lod_vertices"]),
            ("LOD0 vertices", a["pool_lod0_vertices"], b["pool_lod0_vertices"]),
            ("parts with 4-byte pools", a["aux_filled"], b["aux_filled"]),
            ("k (LOD lists)", a["k"], b["k"]), ("n1 (0x8C records)", a["n1"], b["n1"]),
            ("index sizes", fmt_counter(a["index_sizes"]), fmt_counter(b["index_sizes"])),
            ("strides", fmt_counter(a["strides"]), fmt_counter(b["strides"])),
            ("subsections by LOD", fmt_counter(a["by_lod"]), fmt_counter(b["by_lod"])),
            ("pool versions", fmt_counter(a["pool_versions"]), fmt_counter(b["pool_versions"])),
            ("index-buffer versions", fmt_counter(a["ib_versions"]), fmt_counter(b["ib_versions"]))]
    w = max(len(r[0]) for r in rows)
    print(f"  {'':{w}}  {la:>28}  {lb:>28}")
    for name, x, y in rows:
        print(f"  {name:{w}}  {str(x):>28}  {str(y):>28}")


def known_materials_from(game=None, lists=()):
    known = set()
    if game:
        known |= fm4_material_names(game) or set()
    for f in lists or ():
        known |= {ln.strip().lower() for ln in Path(f).read_text().splitlines() if ln.strip()}
    return known or None


def cmd_verify(args):
    known = known_materials_from(args.game, args.materials)
    rc = 0
    for f in iter_files(args.files):
        c = load(f)
        probs = check(c, strict_rev=FM4, known_materials=known)
        st = stats(c)
        print(f"== {f}")
        print_stats(st)
        if args.like:
            lk = load(args.like)
            if lk.revision != FM4:
                raise CarbinError(f"--like {args.like} is not an FM4 file")
            if lk.kind != c.kind:
                print(f"  NOTE comparing a {c.kind} file with a {lk.kind} file")
            compare_stats(st, stats(lk), "this file", Path(args.like).name[:28])
        if probs:
            rc = 1
            for pr in probs:
                print("  PROBLEM", pr)
        else:
            print("  OK: walks with the FM4 grammar; versions, strides, index ranges"
                  + (", materials" if known else "") + " consistent")
    return rc


def cmd_pair(args):
    """Convert a Horizon file and compare it with the same car's FM4 file, part by part."""
    hz = load(args.hz)
    fm = load(args.fm4)
    hz_to_fm4(hz, {} if args.keep_materials else None, cockpit=is_cockpit_name(args.hz))
    fparts = {p.name: p for p in fm.model.parts}
    same_parts = same_xform = 0
    v_total = v_bytes24 = v_last_exact = v_last_close = 0
    mat_pairs = Counter()
    for p in hz.model.parts:
        q = fparts.get(p.name)
        if q is None:
            continue
        same_parts += 1
        if p.xform == q.xform:
            same_xform += 1
        for a, b in ((p.pool_lod, q.pool_lod), (p.pool_lod0, q.pool_lod0)):
            if a.count and a.count == b.count and a.stride == b.stride == 32:
                for i in range(a.count):
                    o = i * 32
                    v_total += 1
                    if a.data[o:o + 24] == b.data[o:o + 24]:
                        v_bytes24 += 1
                    if a.data[o + 24:o + 32] == b.data[o + 24:o + 32]:
                        v_last_exact += 1
                    else:
                        x = struct.unpack_from(">4h", a.data, o + 24)
                        y = struct.unpack_from(">4h", b.data, o + 24)
                        if max(abs(u - v) for u, v in zip(x, y)) <= 160:
                            v_last_close += 1
        # material correspondence: subsections with identical index data
        fsubs = {}
        for s in q.subs:
            fsubs.setdefault((s.lod, s.ib.data), []).append(s.material)
        for s in p.subs:
            got = fsubs.get((s.lod, s.ib.data))
            if got:
                mat_pairs[(s.material, got[0])] += 1
    print(f"parts: Horizon {len(hz.model.parts)}, FM4 {len(fm.model.parts)}, same name {same_parts}, "
          f"identical offset/min/max {same_xform}")
    if v_total:
        print(f"vertices in pools of equal size: {v_total:,}; first 24 bytes identical {v_bytes24:,} "
              f"({100 * v_bytes24 / v_total:.1f} %); last field identical {v_last_exact:,} "
              f"({100 * v_last_exact / v_total:.1f} %), within 160/32767 {v_last_close:,} more")
    diff = [(a, b, n) for (a, b), n in mat_pairs.items() if a != b]
    same = sum(n for (a, b), n in mat_pairs.items() if a == b)
    print(f"subsections with identical indices: {sum(mat_pairs.values())}; same material {same}; "
          f"different {sum(n for _, _, n in diff)}")
    for a, b, n in sorted(diff):
        print(f"    converted {a!r:28} FM4 {b!r:28} x{n}")
    return 0


def cmd_fm4names(args):
    """Material names used by FM4's own models: every .carbin in the given zips / folders."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from fzip import FZip
    names = set()
    if args.append and Path(args.out).is_file():
        names |= {ln.strip() for ln in Path(args.out).read_text().splitlines() if ln.strip()}
    n = 0
    for src in args.sources:
        src = Path(src)
        zips = sorted(src.glob("*.zip")) if src.is_dir() else [src] if src.suffix.lower() == ".zip" else []
        for z in zips:
            fz = FZip(z)
            for info in fz.infos(["*.carbin"]):
                if info.filename.split("/")[-1].lower().startswith("stripped_"):
                    continue
                try:
                    c = Carbin.parse(fz.read(info, check=False))
                except CarbinError:
                    continue                        # e.g. livery decals, a different layout
                n += 1
                names |= {s.material for p in c.model.parts for s in p.subs}
            fz.close()
        if src.is_dir() and not zips:
            for f in iter_files([src]):
                try:
                    c = load(f)
                except CarbinError:
                    continue
                if c.revision == FM4:
                    n += 1
                    names |= {s.material for p in c.model.parts for s in p.subs}
    Path(args.out).write_text("\n".join(sorted(names, key=str.lower)) + "\n")
    print(f"{len(names)} material names from {n} FM4 models -> {args.out}")
    return 0


def cmd_materials(args):
    where = defaultdict(Counter)
    for f in iter_files(args.files):
        c = load(f)
        for p in c.model.parts:
            for s in p.subs:
                where[s.material][f.name] += 1
    for mat in sorted(where, key=str.lower):
        files = where[mat]
        print(f"{mat:32} {sum(files.values()):5}  {', '.join(sorted(files))[:120]}")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("info")
    p.add_argument("files", nargs="+")
    p.add_argument("--parts", action="store_true")
    p.set_defaults(fn=cmd_info)
    p = sub.add_parser("roundtrip")
    p.add_argument("files", nargs="+")
    p.add_argument("-v", "--verbose", action="store_true")
    p.set_defaults(fn=cmd_roundtrip)
    p = sub.add_parser("hz2fm4")
    p.add_argument("src")
    p.add_argument("dst")
    p.add_argument("--keep-materials", action="store_true", help="do not rename Horizon-only materials")
    p.add_argument("--map", help="material overrides, e.g. indicator_left=textured_reflector,...")
    p.set_defaults(fn=cmd_hz2fm4)
    p = sub.add_parser("move")
    p.add_argument("src", help="file the parts are taken from (e.g. converted _cockpit)")
    p.add_argument("dst", help="file the parts go to (e.g. converted _lod0)")
    p.add_argument("out_src")
    p.add_argument("out_dst")
    p.add_argument("--parts", required=True, help="comma-separated part names")
    p.add_argument("--before", help="insert before this part of dst (default: append)")
    p.set_defaults(fn=cmd_move)
    p = sub.add_parser("verify")
    p.add_argument("files", nargs="+")
    p.add_argument("--like", help="an FM4 file of the same kind to compare statistics with")
    p.add_argument("--game", help="FM4 game root (data\\extracted\\disc1) for the material check")
    p.add_argument("--materials", action="append",
                   help="text file of FM4 material names (one per line) for the material check")
    p.set_defaults(fn=cmd_verify)
    p = sub.add_parser("pair")
    p.add_argument("hz")
    p.add_argument("fm4")
    p.add_argument("--keep-materials", action="store_true")
    p.set_defaults(fn=cmd_pair)
    p = sub.add_parser("materials")
    p.add_argument("files", nargs="+")
    p.set_defaults(fn=cmd_materials)
    p = sub.add_parser("fm4names")
    p.add_argument("out")
    p.add_argument("sources", nargs="+", help="FM4 car / wheel zip folders, zips or carbin folders")
    p.add_argument("--append", action="store_true")
    p.set_defaults(fn=cmd_fm4names)
    args = ap.parse_args()
    try:
        return args.fn(args) or 0
    except CarbinError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
