#!/usr/bin/env python3
"""Read Forza Motorsport (2023) car models and textures: ForzaTech 'Grub' bundles (.modelbin, .swatchbin).

    python modelbin.py info <file|car zip> [entry pattern ...]     chunks, materials, meshes, buffers, bones
    python modelbin.py budget <car zip|car dir> [...]               triangles per LOD level, stock vs body kit
    python modelbin.py textures <car zip|car dir> [...]             every .swatchbin: size, mips, format code
    python modelbin.py obj <file|car zip> <out.obj> [--lod 0|1|..|S] [--all-parts]
                                                                    positions as Wavefront OBJ (bones applied)

A car zip is read in memory through fzip.py (method 21 = the same LZX as FM4's archives); nothing is
written next to the input.  Stdlib only.  Layout from our own analysis of the 2016 Acura NSX
(acu_nsx_16) and the 458 Italia (fer_f142_10) of the Steam build.

Format notes (little-endian throughout):
  * Bundle header: 'Grub' (bytes 'burG'), u32 version 0x101, u32 header size, u32 file size, u32 chunk
    count; then 24-byte chunk entries: tag (4 bytes, reversed), u32 version, u32 metadata offset,
    u32 data offset, u32 size, u32 unpacked size (equal in every file seen).
  * Metadata (between the table and the header end): per chunk a run of 8-byte entries - tag (4,
    reversed: 'Name', 'Id  ', 'BBox', 'TRef', 'TXCH', 'UQXT'), u16 = size << 4, u16 data offset from
    that entry - followed by the data; the first entry's offset / 8 is the entry count.
  * Chunks of a model: Skel, Mrph, MatI (one per material, Name + Id), Mesh (one per material per LOD
    and part), IndB, VLay (D3D12 input layouts, semantic names + DXGI formats), VerB, MBuf, Modl
    (BBox; TRef = u32 count + texture hashes).  Buffer chunks start with u32 count, u32 bytes,
    u16 stride, u16 ?, u32 DXGI format.  Meta 'Id' -1 marks the position buffer (R16G16B16A16_SNORM,
    8 bytes per vertex, one buffer per file); the attribute buffers (Id 0..) hold normals, UVs and
    tangents (24 or 32 bytes); MBuf holds 16 bytes per attribute vertex (R16G16B16A16_FLOAT; Mesh tail [10]
    names it): the damage morph - x, y, z = the vertex's offset at full damage in metres, in the mesh's
    space before its bone (the car's: front +z), w 0 [V: every exterior part file of acu_nsx_16 and
    fer_f142_10; offsets point into the car (bumpers along z, sides in x, the hood buckling up), 1-3 cm
    at the 90th percentile; FM4's own dents on the same car (fer_f142_10) run about 4x deeper; glass,
    interior and brakes have none].  Indices are u32 triangle
    lists into the position buffer.
  * Mrph: u16 target count; per target u32 length + name ('weight[0]' on every body file; the wheels'
    two, 'weight[0]' / 'weight[1]', are their rim-size morphs); meta Name = a material name.
  * Mesh record: i16 material Id, i16 bone index (Skel), ..., at +25: u32 index start, i32 base vertex
    (attribute index = position index + base), u32 index count, u32 triangle count, at +45 u32 vertex
    count; at +49 twelve i32 (layout Id, ?, -1, 0, position stride 8, position byte offset, attribute
    buffer Id, ?, attribute stride, 0, morph buffer Id, ?); the record ends with float4 scale and
    float4 offset: position = snorm16 / 32767 * scale + offset, then the bone's world matrix.  Forza Horizon 5's
    Mesh chunk (version 0x20901, MESH_FH5) is 6 bytes longer before `start`, the material at +2 and the bone at +8.
  * Mesh names end in _LOD<levels>: every character is a level the mesh serves - S the showroom model
    (the separate <part>__SLOD.modelbin files), 0-5 the race LODs (_LODS0 = showroom and LOD0,
    _LOD123 = LODs 1-3).  'Shadow' meshes reuse the same index ranges.
  * Skel: u16 bone count; per bone u32 name length, name, i16 parent, i16 first child, i16 next
    sibling, 16 floats (row-major, translation in the last row, relative to the parent).
  * Texture (.swatchbin): one chunk TXCB (version 1 or 2; 2 adds a 'UQXT' meta entry).  TXCH meta data:
    +0x08 16-byte GUID, +0x18 u32 width, height, depth, +0x24 u16 array size, u16 mip count, +0x40 u32
    format code (0 BC1, 2 BC3, 3 BC4 (AO, livery masks), 4 / 6 signed BC4 / BC5, 5 BC5, 9 / 22 BC7, 13 RGBA8, 19
    R8, 21 R8G8, 11 = 64 bits per pixel, not read; SWATCH_FORMATS, RAW_FORMATS), +0x4C a mip table (u32 size,
    u32 offset, u32 next entry).  Pixel data = the chunk data, mips in order, packed (no row padding, also at sizes that are no power of two).
"""
import argparse
import fnmatch
import os
import re
import struct
import sys
from collections import Counter, defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fzip  # noqa: E402


# ---------------------------------------------------------------- bundle

class Chunk:
    def __init__(self, b, o):
        self.tag = b[o:o + 4][::-1].decode("latin1")
        self.ver, self.moff, self.doff, self.size, self.usize = struct.unpack_from("<5I", b, o + 4)
        self.data = b[self.doff:self.doff + self.size]
        self.meta = {}

    def id(self):
        v = self.meta.get("Id")
        return struct.unpack("<i", v[0])[0] if v and len(v[0]) == 4 else None

    def name(self):
        v = self.meta.get("Name")
        return v[0].decode("latin1") if v else ""


def _meta(b, start, end):
    out = {}
    if end - start < 8:              # no entries (a material's MTPR chunk: a 1-byte gap)
        return out
    count = struct.unpack_from("<H", b, start + 6)[0] // 8
    for k in range(count):
        o = start + 8 * k
        tag = b[o:o + 4][::-1].decode("latin1").strip()
        a, rel = struct.unpack_from("<HH", b, o + 4)
        out.setdefault(tag, []).append(b[o + rel:o + rel + (a >> 4)])
    return out


def bundle(b):
    magic, ver, hsize, tsize, n = struct.unpack_from("<4sIIII", b, 0)
    if magic != b"burG":
        raise ValueError("not a Grub bundle")
    chunks = [Chunk(b, 0x14 + 24 * k) for k in range(n)]
    starts = sorted(set(c.moff for c in chunks)) + [hsize]
    for c in chunks:
        c.meta = _meta(b, c.moff, starts[starts.index(c.moff) + 1])
    return chunks


# ---------------------------------------------------------------- materials

# A model's MatI chunk is itself a bundle: MATI (the base material's game path) and MTPR (parameter
# overrides).  A base material (.materialbin, media\base\cars\_library\materials.zip) is a bundle of MATL
# (its shader's game path), MTPR (its parameters) and EXPO.  Strings are a varint length and the text.
# MTPR: u8 count; per parameter u16 (3), u32 name hash, u8 type, 16-byte GUID, then the value [V on the
# 195 materials of the 2016 NSX and their bases]: type 0 / 1 float4 (1 = a colour, linear), 2 float,
# 3 / 4 u32, 6 texture (string + u32 hash), 11 float2.
PARAM_COLOUR = 0x53A946B6        # the base colour (tint), float4, linear [I: near-black on black trims]
PARAM_BASE_TEXTURE = 0x85E937A9  # the base colour / alpha texture (a ..._basecoloralpha swatchbin)


def _varint(b, o):
    v = s = 0
    while True:
        x = b[o]
        o += 1
        v |= (x & 0x7F) << s
        s += 7
        if not x & 0x80:
            return v, o


def game_string(data, o=0):
    n, o = _varint(data, o)
    return data[o:o + n].decode("latin1")


def material_params(data):
    """{name hash: (type, value)} of an MTPR chunk.  Forza Horizon 5's parameter records start u16 0x0103
    where FM2023's and FM7's start u16 3: after the hash a flag byte, and
    with the flag 1 a second u32 before the type [V: all 7,950 FH5 base
    materials parse to the 12-byte trailer after the last parameter]."""
    fh5 = len(data) > 2 and data[0] and data[1] == 3 and data[2] == 1
    out, o = {}, 1
    for _ in range(data[0]):
        h = struct.unpack_from("<I", data, o + 2)[0]
        if fh5:
            if data[o + 6] not in (0, 1):
                raise ValueError(f"material parameter flag {data[o + 6]}")
            o += 5 if data[o + 6] else 1
        t = data[o + 6]
        o += 23
        if t in (0, 1):
            v = struct.unpack_from("<4f", data, o)
            o += 16
        elif t == 2:
            v = struct.unpack_from("<f", data, o)[0]
            o += 4
        elif t in (3, 4):
            v = struct.unpack_from("<I", data, o)[0]
            o += 4
        elif t == 11:
            v = struct.unpack_from("<2f", data, o)
            o += 8
        elif t == 7:
            # three u32 (flags; 1 / 1 / 0-1) [I: 6 of FM7's 5,596 base materials and 1 of FM2023's 2,874, lit-glass
            # masks, always the last parameter, so the size is not proven by a following one]
            v = struct.unpack_from("<3I", data, o)
            o += 12
        elif t == 6:
            v = game_string(data, o)
            o = _varint(data, o)[1] + len(v) + 4
        else:
            raise ValueError(f"material parameter type {t}")
        out[h] = (t, v)
    return out


def material_instance(data):
    """(base material game path, overrides) of a model's MatI chunk data, or None when it is empty."""
    if len(data) < 20:
        return None
    ch = bundle(data)
    return (game_string(next(c for c in ch if c.tag == "MATI").data),
            material_params(next(c for c in ch if c.tag == "MTPR").data))


def material_base(data):
    """(shader game path, parameters) of a .materialbin."""
    ch = bundle(data)
    return (game_string(next(c for c in ch if c.tag == "MATL").data),
            material_params(next(c for c in ch if c.tag == "MTPR").data))


# ---------------------------------------------------------------- textures

# TXCH format code -> pixel format.  Block formats (bcn.py): [V] 9: BC7 (bcn.py's decode equals a reference
# decoder's on the NSX's detail and gauge maps); [I] 3: BC4 (4 bits per pixel, single-channel AO and livery masks
# decode to grey occlusion islands; BC1 gives colour noise).  [V] 5: BC5, two channels (normal maps: 1,015 of the
# library's `_nrml` textures sampled; the NSX's `_bn` bent normals decode smooth, mean neighbour difference 0.2-10
# levels, against 53-61 as BC7, which was noise; a wire wheel's knock-off normal map decodes to its
# lettering).  Green is "up" (OpenGL): on such maps, a badge's and the hexagon grille's, the cross-derivatives
# of R and G correlate at -0.43 to -0.48 with y down the image.  Earlier taken for BC7, on the 16-byte block size.
# Uncompressed, one row after another, no padding (TXCH mip table: level 0's size is width x height x bytes per
# pixel, also at sizes that are no power of two):
#   13 = RGBA8, R first [V: the NSX's UI\textures (804 x 475 tach face, needles), 1,527,600 bytes = 804 x 475 x 4;
#        the red needle reads red, the tach face's alpha cuts its dial out];
#   19 = R8, one grey channel [V: Textures\gauges\digitalgaugecapture 640 x 360 (230,400 bytes) shows the
#        cluster's tach screen; driverviewprojection_* 1680 x 1050; decoded as BC7 they gave 88 % all-zero blocks
#        and the rest random mode bits, i.e. noise].  Earlier taken for BC7 on its size alone.
# 11 (64 bits per pixel, only proxylod.swatchbin) is not handled: as RGBA16F it decodes to NaNs [U]; an integer RGBA16
# [S], never read by a conversion.
# 0 = BC1 [V: an analog cluster's gauge_emissive 2048 x 2048, 12 levels = 2,796,528 bytes = BC1's 4 bits per pixel; it
#     decodes to the dials' glowing numerals and scale marks over black, lined up with the base-colour face].
# (sizes checked on FH5's and FM7's libraries, the decodes on their car
# zips): 2 = BC3; 4 / 6 = signed BC4 / BC5 whose content is 0..127 (decoded as unsigned a code-6 normal map's flat
# value is 64, half a code-5 map's 128): bcn's "bc4s" / "bc5s" scale it to 0..255, so they read as codes 3 / 5;
# 22 = BC7 (the high-quality encoder's, the same blocks); 21 = R8G8, two bytes a pixel (R, G, 0, 255).
SWATCH_FORMATS = {0: "bc1", 2: "bc3", 3: "bc4", 4: "bc4s", 5: "bc5", 6: "bc5s", 9: "bc7", 22: "bc7"}
RAW_FORMATS = {13: 4, 19: 1, 21: 2}      # code -> bytes per pixel


def swatch_info(data):
    """(width, height, mips, format code, texture data) of a .swatchbin."""
    ch = bundle(data)[0]
    t = ch.meta["TXCH"][0]
    w, h = struct.unpack_from("<II", t, 0x18)
    mips = struct.unpack_from("<H", t, 0x26)[0]
    code = struct.unpack_from("<I", t, 0x40)[0]
    return w, h, mips, code, ch.data


def _level_bytes(w, h, fmt):
    import bcn
    if isinstance(fmt, int):                         # uncompressed: bytes per pixel
        return w * h * fmt
    return max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * bcn.BLOCK_BYTES[fmt]


def swatch_levels(w, h, mips, fmt):
    """[(offset, width, height)] of each mip level, largest first, packed one after another [V: the
    TXCH mip table of _fmnext\\plastic\\swatches\\smooth_basecoloralpha (1024, 11 levels) lists these; of
    digitalgaugecapture (R8, 640 x 360): 230,400 then 57,600 bytes].  fmt: a bcn.py block format, or the
    bytes per pixel of an uncompressed one."""
    out, off = [], 0
    for _ in range(max(1, mips)):
        out.append((off, w, h))
        off += _level_bytes(w, h, fmt)
        w, h = max(1, w // 2), max(1, h // 2)
    return out


def swatch_rgba(data, level=0):
    """(width, height, RGBA8 bytes) of one mip level of a .swatchbin (block-compressed, RGBA8, or R8 as grey
    with alpha 255)."""
    import bcn
    w, h, mips, code, tex = swatch_info(data)
    fmt = SWATCH_FORMATS.get(code, RAW_FORMATS.get(code))
    if fmt is None:
        raise ValueError(f"swatchbin format code {code} not handled")
    off, lw, lh = swatch_levels(w, h, mips, fmt)[min(level, max(1, mips) - 1)]
    n = _level_bytes(lw, lh, fmt)
    if fmt == 4:
        return lw, lh, bytearray(tex[off:off + n])
    if fmt == 1:
        out = bytearray(b"\xff" * (lw * lh * 4))
        g = tex[off:off + n]
        out[0::4], out[1::4], out[2::4] = g, g, g
        return lw, lh, out
    if fmt == 2:                                     # R8G8: blue 0, alpha 255 (as bcn's BC5)
        out = bytearray(lw * lh * 4)
        rg = tex[off:off + n]
        out[0::4], out[1::4], out[3::4] = rg[0::2], rg[1::2], b"\xff" * (lw * lh)
        return lw, lh, out
    return lw, lh, bcn.decode(fmt, tex[off:off + n], lw, lh)


def swatch_mean(data):
    """Mean RGBA of a texture from its smallest mip level."""
    w, h, mips, code, tex = swatch_info(data)
    lw, lh, px = swatch_rgba(data, level=max(1, mips) - 1)
    n = lw * lh
    return tuple(sum(px[k::4]) / n for k in range(4))


# ---------------------------------------------------------------- model

SUFFIX = re.compile(r"_LOD([S0-9]+)$", re.I)
KIT = re.compile(r"(_race|_wide|damage_)", re.I)


def levels(name):
    out = set()
    for part in name.split("|"):
        m = SUFFIX.search(part)
        if m:
            out |= set(m.group(1).upper())
    return out


# Mesh chunk version of Forza Horizon 5 (FM2023 / FM7: 0x20801): the record is 6 bytes longer before `start`; an int16
# (-1 on every mesh seen) at +0, the material Id at +2, an int32 (-1) at +4, the bone at +8, a u16 (2 / 3 / 4) at +10
# [V: the material at +2 runs over a file's MatI ids and names carPaint on the body's largest mesh, the bone at +8 names
# boneDoorLF / boneHood on those parts; positions and UVs decode exactly with the shift (12 cars, 0 meshes with count
# != 3 x triangles)]
MESH_FH5 = 0x20901


def _mat_mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


class Model:
    def __init__(self, data):
        self.chunks = bundle(data)
        self.materials = {c.id(): c.name() for c in self.chunks if c.tag == "MatI"}
        self.material_data = {c.id(): c.data for c in self.chunks if c.tag == "MatI"}
        self.buffers = {}
        self.morphs = {}                     # MBuf id -> chunk (the damage morph, per attribute vertex)
        self.morph_targets = []              # Mrph target names
        self.index = None
        for c in self.chunks:
            if c.tag in ("VerB", "IndB", "MBuf"):
                c.count, c.bytes, c.stride, c.unk, c.fmt = struct.unpack_from("<IIHHI", c.data, 0)
                if c.tag == "VerB":
                    self.buffers[c.id()] = c
                elif c.tag == "IndB":
                    self.index = c
                else:
                    self.morphs[c.id()] = c
            elif c.tag == "Mrph" and len(c.data) >= 2:
                o = 2
                for _ in range(struct.unpack_from("<H", c.data, 0)[0]):
                    ln = struct.unpack_from("<I", c.data, o)[0]
                    self.morph_targets.append(c.data[o + 4:o + 4 + ln].decode("latin1"))
                    o += 4 + ln
        # vertex layouts: {VLay id: {TEXCOORD index: byte offset in the attribute vertex}} (slot 1 elements in
        # order: R16G16 / R10G10B10A2 are 4 bytes, the four-component 16-bit formats 8)
        self.texcoords = {}
        self.normal_offsets = {}             # VLay id -> byte offset of NORMAL (R16G16_SNORM: y, z) in the attribute vertex
        for c in self.chunks:
            if c.tag != "VLay":
                continue
            d, o = c.data, 2
            names = []
            for _ in range(struct.unpack_from("<H", d, 0)[0]):
                ln = struct.unpack_from("<I", d, o)[0]
                names.append(d[o + 4:o + 4 + ln].decode("latin1"))
                o += 4 + ln
            n = struct.unpack_from("<H", d, o)[0]
            o += 2
            off, tc = 0, {}
            for _ in range(n):
                sn, si, slot, _, fmt = struct.unpack_from("<HHHHI", d, o)
                o += 20
                if slot == 1:
                    if names[sn] == "TEXCOORD":
                        tc[si] = off
                    elif names[sn] == "NORMAL" and si == 0 and fmt == 37:
                        self.normal_offsets[c.id()] = off
                    off += 8 if fmt in (10, 11, 13) else 4
            self.texcoords[c.id()] = tc
        self.bones = []
        sk = next((c for c in self.chunks if c.tag == "Skel"), None)
        if sk is not None:
            d, o = sk.data, 2
            for _ in range(struct.unpack_from("<H", d, 0)[0]):
                ln = struct.unpack_from("<I", d, o)[0]
                nm = d[o + 4:o + 4 + ln].decode("latin1")
                o += 4 + ln
                parent, child, sibling = struct.unpack_from("<hhh", d, o)
                m = struct.unpack_from("<16f", d, o + 6)
                o += 70
                local = [list(m[r * 4:r * 4 + 4]) for r in range(4)]
                world = local if parent < 0 else _mat_mul(local, self.bones[parent]["world"])
                self.bones.append({"name": nm, "parent": parent, "world": world})
        self.meshes = []
        for c in self.chunks:
            if c.tag != "Mesh":
                continue
            d = c.data
            m = {"name": c.name()}
            if c.ver == MESH_FH5:
                # Forza Horizon 5's record: 6 bytes longer before `start`, the material at +2, the bone at +8
                m["material"], m["bone"] = struct.unpack_from("<h", d, 2)[0], struct.unpack_from("<h", d, 8)[0]
                o = 6
            else:
                m["material"], m["bone"] = struct.unpack_from("<hh", d, 0)
                o = 0
            m["start"], m["base"], m["count"], m["tris"] = struct.unpack_from("<IiII", d, 25 + o)
            m["verts"] = struct.unpack_from("<I", d, 45 + o)[0]
            tail = struct.unpack_from("<12i", d, 49 + o)
            m["layout"], m["attr_buffer"], m["morph_buffer"] = tail[0], tail[6], tail[10]
            # five UV transforms (u offset, u scale, v offset, v scale), one per TEXCOORD set, before the
            # position scale / offset [V: set 2 is the part's AO-map layout on the NSX: 0.1-2.6 % of vertices
            # land on the map's empty background, against 20-99 % for the other sets]
            m["uv"] = [struct.unpack_from("<4f", d, len(d) - 112 + 16 * k) for k in range(5)]
            m["scale"] = struct.unpack_from("<4f", d, len(d) - 32)
            m["offset"] = struct.unpack_from("<4f", d, len(d) - 16)
            m["levels"] = levels(m["name"])
            self.meshes.append(m)

    def triangle_uvs(self, m, uvset):
        """Yield ((u, v) * 3) of one TEXCOORD set, in the order triangles() yields the corners, or None
        when the mesh's layout has no such set."""
        tc = self.texcoords.get(m["layout"], {})
        ab = self.buffers.get(m["attr_buffer"])
        if uvset not in tc or ab is None:
            return None
        ib, off = self.index, tc[uvset]
        fmt = "<I" if ib.stride == 4 else "<H"
        uo, us, vo, vs = m["uv"][uvset]

        def gen():
            for t in range(m["count"] // 3):
                tri = []
                for k in range(3):
                    i = struct.unpack_from(fmt, ib.data, 16 + ib.stride * (m["start"] + 3 * t + k))[0] + m["base"]
                    u, v = struct.unpack_from("<2H", ab.data, 16 + ab.stride * i + off)
                    tri.append((uo + u / 65535.0 * us, vo + v / 65535.0 * vs))
                yield tri
        return gen()

    def triangle_morphs(self, m):
        """Yield ((dx, dy, dz) * 3) - each corner's damage-morph offset (MBuf, metres) turned by the mesh's bone
        into model space - in the order triangles() yields the corners, or None when the mesh has no morph
        buffer (glass, interior)."""
        mb, ib = self.morphs.get(m["morph_buffer"]), self.index
        if mb is None or ib is None or mb.stride < 6:
            return None
        fmt = "<I" if ib.stride == 4 else "<H"
        w = self.bones[m["bone"]]["world"] if 0 <= m["bone"] < len(self.bones) else None

        def gen():
            for t in range(m["count"] // 3):
                tri = []
                for k in range(3):
                    i = struct.unpack_from(fmt, ib.data, 16 + ib.stride * (m["start"] + 3 * t + k))[0] + m["base"]
                    d = struct.unpack_from("<3e", mb.data, 16 + mb.stride * i) if 0 <= i < mb.count else (0.0, 0.0, 0.0)
                    if w is not None:
                        d = tuple(d[0] * w[0][j] + d[1] * w[1][j] + d[2] * w[2][j] for j in range(3))
                    tri.append(d)
                yield tri
        return gen()

    def triangle_normals(self, m):
        """Yield ((nx, ny, nz) * 3) - each corner's own vertex normal turned by the mesh's bone into model space (the
        car's axes, front +z) - in the order triangles() yields the corners, None for a triangle with a corner outside
        the buffers; or None when the mesh's layout has no NORMAL element.  FM2023 splits a normal over two buffers
        [V: mcl_wellington_18, acu_nsx_16, fer_f142_10, 600 meshes each]: x = the
        position buffer's 4th int16 (w) / 32767, y and z = the attribute buffer's NORMAL element (R16G16_SNORM, the first
        slot-1 element) / 32767, at the attribute vertex = position index + base (as the UVs), each clamped at -1; unit
        length as stored.  In the mesh's own space in metres: the mesh's scale / offset do not apply, the bone's 3 x 3
        does (as for positions, no translation; every bone seen has det +1)."""
        noff = self.normal_offsets.get(m["layout"])
        ib, pb, ab = self.index, self.buffers.get(-1), self.buffers.get(m["attr_buffer"])
        if noff is None or ib is None or pb is None or ab is None:
            return None
        fmt = "<I" if ib.stride == 4 else "<H"
        w = self.bones[m["bone"]]["world"] if 0 <= m["bone"] < len(self.bones) else None

        def gen():
            for t in range(m["count"] // 3):
                tri = []
                for k in range(3):
                    i = struct.unpack_from(fmt, ib.data, 16 + ib.stride * (m["start"] + 3 * t + k))[0]
                    a = i + m["base"]
                    if not (0 <= i < pb.count and 0 <= a < ab.count):
                        tri = None
                        break
                    x = struct.unpack_from("<h", pb.data, 16 + 8 * i + 6)[0]
                    y, z = struct.unpack_from("<2h", ab.data, 16 + ab.stride * a + noff)
                    n = (max(x / 32767.0, -1.0), max(y / 32767.0, -1.0), max(z / 32767.0, -1.0))
                    if w is not None:
                        n = tuple(n[0] * w[0][j] + n[1] * w[1][j] + n[2] * w[2][j] for j in range(3))
                    tri.append(n)
                yield tri
        return gen()

    def triangles(self, m):
        """Yield ((x,y,z) * 3) in model space for one mesh."""
        ib, pb = self.index, self.buffers.get(-1)
        if ib is None or pb is None:
            return
        fmt = "<I" if ib.stride == 4 else "<H"
        sc, of = m["scale"], m["offset"]
        w = self.bones[m["bone"]]["world"] if 0 <= m["bone"] < len(self.bones) else None
        for t in range(m["count"] // 3):
            tri = []
            for k in range(3):
                i = struct.unpack_from(fmt, ib.data, 16 + ib.stride * (m["start"] + 3 * t + k))[0]
                x, y, z, _ = struct.unpack_from("<4h", pb.data, 16 + 8 * i)
                p = [x / 32767.0 * sc[0] + of[0], y / 32767.0 * sc[1] + of[1], z / 32767.0 * sc[2] + of[2]]
                if w is not None:
                    p = [p[0] * w[0][j] + p[1] * w[1][j] + p[2] * w[2][j] + w[3][j] for j in range(3)]
                tri.append(p)
            yield tri


# ---------------------------------------------------------------- inputs

def entries(path, patterns=("*.modelbin",)):
    """Yield (relative name, bytes) from a car zip or a directory (read-only)."""
    if os.path.isdir(path):
        for dp, dn, fn in os.walk(path):
            for f in sorted(fn):
                rel = os.path.relpath(os.path.join(dp, f), path).replace("\\", "/")
                if any(fnmatch.fnmatchcase(rel.lower(), p.lower()) for p in patterns):
                    with open(os.path.join(dp, f), "rb") as fh:
                        yield rel, fh.read()
    elif path.lower().endswith(".zip"):
        z = fzip.FZip(path)
        try:
            for info in z.infos(patterns):
                yield info.filename, z.read(info)
        finally:
            z.close()
    else:
        with open(path, "rb") as fh:
            yield os.path.basename(path), fh.read()


# ---------------------------------------------------------------- commands

def cmd_info(args):
    for rel, data in entries(args.input, args.patterns or ("*.modelbin",)):
        md = Model(data)
        print("==", rel, len(data), "bytes,", len(md.chunks), "chunks:",
              ", ".join("%s %d" % kv for kv in Counter(c.tag for c in md.chunks).items()))
        print("  materials:", ", ".join("%d %s" % kv for kv in sorted(md.materials.items())))
        for c in md.chunks:
            if c.tag in ("VerB", "IndB", "MBuf"):
                print("  %s id %s: %d x %d bytes, DXGI format %d" % (c.tag, c.id(), c.count, c.stride, c.fmt))
        if md.morph_targets:
            print("  morph targets (Mrph):", ", ".join(md.morph_targets))
        if md.bones:
            print("  bones:", ", ".join(b["name"] for b in md.bones))
        for m in md.meshes:
            print("  mesh %-36s levels %-6s material %-28s bone %-14s %6d tris %6d verts" % (
                m["name"][:36], "".join(sorted(m["levels"])) or "-",
                md.materials.get(m["material"], "-")[:28],
                md.bones[m["bone"]]["name"][:14] if 0 <= m["bone"] < len(md.bones) else "-",
                m["tris"], m["verts"]))


def cmd_budget(args):
    for path in args.inputs:
        res = defaultdict(Counter)
        for rel, data in entries(path):
            low = rel.lower()
            area = "interior" if "/interior/" in low else ("wheels+brakes" if "_library/" in low else "exterior")
            md = Model(data)
            for m in md.meshes:
                kit = "kit" if (KIT.search(rel) or KIT.search(m["name"])) else "stock"
                for lv in m["levels"]:
                    res[(area, kit)][lv] += m["tris"]
        print("==", path)
        for (area, kit), c in sorted(res.items()):
            print("  %-14s %-5s %s" % (area, kit, "  ".join("%s=%d" % (l, c[l]) for l in "S012345" if c[l])))


def cmd_textures(args):
    for path in args.inputs:
        total = 0
        for rel, data in entries(path, ("*.swatchbin",)):
            ch = bundle(data)[0]
            t = ch.meta["TXCH"][0]
            w, h, dep = struct.unpack_from("<III", t, 0x18)
            arr, mips = struct.unpack_from("<HH", t, 0x24)
            code = struct.unpack_from("<I", t, 0x40)[0]
            total += ch.size
            print("%-64s %5dx%-5d mips %2d  format %2d  %9d bytes" % (rel[:64], w, h, mips, code, ch.size))
        print("==", path, total, "bytes of texture data")


def cmd_obj(args):
    want = args.lod.upper()
    vcount = 0
    with open(args.output, "w") as out:
        out.write("# FM2023 modelbin -> OBJ, level %s (modelbin.py)\n" % want)
        for rel, data in entries(args.input):
            if not args.all_parts and KIT.search(rel):
                continue
            md = Model(data)
            for m in md.meshes:
                if want not in m["levels"] or (not args.all_parts and KIT.search(m["name"])):
                    continue
                out.write("o %s/%s_%s\n" % (rel, m["name"], md.materials.get(m["material"], "")))
                for tri in md.triangles(m):
                    for p in tri:
                        out.write("v %.5f %.5f %.5f\n" % tuple(p))
                    out.write("f %d %d %d\n" % (vcount + 1, vcount + 2, vcount + 3))
                    vcount += 3
    print("wrote", args.output, vcount // 3, "triangles")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("info"); p.add_argument("input"); p.add_argument("patterns", nargs="*")
    p.set_defaults(fn=cmd_info)
    p = sub.add_parser("budget"); p.add_argument("inputs", nargs="+"); p.set_defaults(fn=cmd_budget)
    p = sub.add_parser("textures"); p.add_argument("inputs", nargs="+"); p.set_defaults(fn=cmd_textures)
    p = sub.add_parser("obj"); p.add_argument("input"); p.add_argument("output")
    p.add_argument("--lod", default="0"); p.add_argument("--all-parts", action="store_true")
    p.set_defaults(fn=cmd_obj)
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
