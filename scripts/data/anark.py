#!/usr/bin/env python3
"""FM4's digital-dash scenes: the Anark triplet .bgf / .bsg / .fbf, read, written and built.

A car's cluster screen (cockpit material `digital_gauge`) shows the scene `digitalgauge\\dash_<media>.*` found by
file name (CDigitalGauge).  The three files describe one scene graph:
  .fbf  the objects (layer, light, camera, groups, models, materials, images, texts) and the meshes
  .bsg  the node tree with each node's start transform, and the list of materials and images
  .bgf  the element tree again (by index), each element's property values, the UIContract that binds the game's
        dash values (TEXT_SPEED, CONTROL_PROGRESS_BAR_TACH, ...) to scene paths, keyframe tracks, slide lists,
        event actions, and the string pool
Format, evidence and tags.

    python anark.py dump <scene base path or .bgf>    readable listing of one scene (files next to each other)
    python anark.py roundtrip [--list]                parse and write every FM4 dash scene (disc 1, disc 2 and the
                                                      download packages); each file must come back byte-identical
    python anark.py rebuild [--list]                  every FM4 scene taken apart into elements and built again
                                                      with the builder's own ordering, ids and counts

Stdlib only.  Raises SceneError on anything it does not expect.
"""
import argparse
import math
import struct
import sys
from collections import Counter, OrderedDict
from pathlib import Path

HERE = Path(__file__).resolve().parent
DATA = HERE.parents[1] / "data"


class SceneError(Exception):
    pass


# ----------------------------------------------------------------------------------------------
# Names and property keys
#
# Element names and property names are stored as a 32-bit sdbm hash (x * 65599 + c) over the name and its NUL
# [V: "Scene" -> 068c6274, "Layer" -> 81a3c24f, "Light", "Camera"; every FM4 contract variable name in the
# executable matches a key of the UIContract].  A property key keeps the hash's low 27 bits and puts the value
# type in the top 5 bits [V: the same name appears with different top bits only where its value type differs].

def name_hash(name):
    b = name.encode("latin-1") if isinstance(name, str) else bytes(name)
    h = 0
    for c in b + b"\x00":
        h = (h * 65599 + c) & 0xFFFFFFFF
    return h


T_ANY, T_INT, T_FLOAT, T_BOOL, T_STRING = 0, 1, 3, 4, 5   # value types (top 5 bits of a key)
T_CONTRACT = 0x10                                          # or-ed in for UIContract variables
KEY_MASK = 0x07FFFFFF


def prop_key(name, vtype):
    return (vtype << 27) | (name_hash(name) & KEY_MASK)


PROP_NAMES = """endtime timeoffset transparent position.x position.y position.z rotation.x rotation.y rotation.z
scale.x scale.y scale.z pivot.x pivot.y pivot.z opacity rotationorder orientation priority size font leading
tracking boxwidth boxheight textcolor.r textcolor.g textcolor.b textcolor.a backcolor.r backcolor.g backcolor.b
backcolor.a textstring texttype horzalign vertalign renderstyle wordwrap diffuse.r diffuse.g diffuse.b diffuse.a
lightambient.r lightambient.g lightambient.b lightspecular.r lightspecular.g lightspecular.b fogcolor.r fogcolor.g
fogcolor.b fogcolor.a fogenable fognear fogfar fogmode fogtype fov clipnear clipfar orthographic
AKCustomObjType _AKContractClass""".split()
# FM4's UIContract variables (default.xex strings; the scene's UIContract lists every one of them)
CONTRACT_NAMES = """LIST_SPEED_UNIT LONG_MAX_SPEED BOOLEAN_ANALOG_SPEED_EXISTS CONTROL_PROGRESS_BAR_SPEED
BOOLEAN_TEXT_SPEED_EXISTS TEXT_SPEED BOOLEAN_ODOMETER_EXISTS TEXT_ODOMETER BOOLEAN_TRIPMETER_EXISTS TEXT_TRIPMETER
BOOLEAN_ANALOG_TACH_EXISTS CONTROL_PROGRESS_BAR_TACH BOOLEAN_TEXT_TACH_EXISTS TEXT_TACH LONG_MAX_TACH LIST_TACH_UNIT
BOOLEAN_PROGRESS_BAR_GEAR_EXISTS CONTROL_PROGRESS_BAR_GEAR BOOLEAN_TEXT_GEAR_EXISTS TEXT_GEAR LONG_MIN_GEAR
LONG_MAX_GEAR BOOLEAN_ANALOG_FUEL_EXISTS CONTROL_PROGRESS_BAR_FUEL BOOLEAN_TEXT_FUEL_EXISTS TEXT_FUEL FLOAT_MAX_FUEL
BOOLEAN_ANALOG_BOOST_EXISTS CONTROL_PROGRESS_BAR_BOOST BOOLEAN_TEXT_BOOST_EXISTS TEXT_BOOST FLOAT_MIN_BOOST
FLOAT_MAX_BOOST LIST_BOOST_UNIT BOOLEAN_TEXT_CURRENT_LAP_TIME_EXISTS TEXT_CURRENT_LAP_TIME
BOOLEAN_TEXT_LAST_LAP_TIME_EXISTS TEXT_LAST_LAP_TIME BOOLEAN_TEXT_BEST_LAP_TIME_EXISTS TEXT_BEST_LAP_TIME
BOOLEAN_TEXT_RACE_POSITION_EXISTS TEXT_RACE_POSITION TEXT_MAX_RACE_POSITION BOOLEAN_TEXT_CURRENT_LAP_EXISTS
TEXT_CURRENT_LAP TEXT_MAX_LAPS BOOLEAN_ABS_EXISTS CONTROL_COCKPIT_LIGHT_ABS BOOLEAN_STM_EXISTS
CONTROL_COCKPIT_LIGHT_STM BOOLEAN_TCS_EXISTS CONTROL_COCKPIT_LIGHT_TCS BOOLEAN_SHIFT_EXISTS CONTROL_SHIFT_LIGHTS
BOOLEAN_CLOCK_EXISTS TEXT_CLOCK BOOLEAN_ANALOG_OIL_PRESSURE_EXISTS CONTROL_PROGRESS_BAR_OIL_PRESSURE
BOOLEAN_TEXT_OIL_PRESSURE_EXISTS TEXT_OIL_PRESSURE FLOAT_MIN_OIL_PRESSURE FLOAT_MAX_OIL_PRESSURE
BOOLEAN_ANALOG_OIL_TEMP_EXISTS CONTROL_PROGRESS_BAR_OIL_TEMP BOOLEAN_TEXT_OIL_TEMP_EXISTS TEXT_OIL_TEMP
FLOAT_MIN_OIL_TEMP FLOAT_MAX_OIL_TEMP BOOLEAN_ANALOG_WATER_TEMP_EXISTS CONTROL_PROGRESS_BAR_WATER_TEMP
BOOLEAN_TEXT_WATER_TEMP_EXISTS TEXT_WATER_TEMP FLOAT_MIN_WATER_TEMP FLOAT_MAX_WATER_TEMP
BOOLEAN_ANALOG_TACH_MEMORY_EXISTS CONTROL_PROGRESS_BAR_TACH_MEMORY BOOLEAN_TEXT_EXTERNAL_TEMP_EXISTS
TEXT_EXTERNAL_TEMP LIST_EXTERNAL_TEMP_UNITS BOOLEAN_ANALOG_GEARED_RPM_TACH_EXISTS CONTROL_GEARED_RPM_PROGRESS_BAR
BOOLEAN_ANALOG_G_ACCEL_X_EXISTS CONTROL_PROGRESS_BAR_G_ACCEL_X BOOLEAN_ANALOG_G_ACCEL_Y_EXISTS
CONTROL_PROGRESS_BAR_G_ACCEL_Y BOOLEAN_TEXT_G_ACCEL_EXISTS TEXT_G_ACCEL CAR_PRES_GAUGE_ANIM""".split()
KEY_NAMES = {name_hash(n) & KEY_MASK: n for n in PROP_NAMES + CONTRACT_NAMES}
EVENT_NAMES = {name_hash(n): n for n in ("ON", "OFF", "COMMAND_GOTOSLIDENAME", "FLASH", "PROGRESS")}


def key_name(key):
    return KEY_NAMES.get(key & KEY_MASK, f"{key & KEY_MASK:07x}")


def f2u(f):
    return struct.unpack(">I", struct.pack(">f", f))[0]


def u2f(u):
    return struct.unpack(">f", struct.pack(">I", u & 0xFFFFFFFF))[0]


# ----------------------------------------------------------------------------------------------
# Byte helpers

class Rd:
    def __init__(self, data, pos=0, end=None):
        self.d, self.o, self.end = data, pos, len(data) if end is None else end

    def need(self, n):
        if self.o + n > self.end:
            raise SceneError(f"truncated at {self.o:#x} (need {n} bytes, end {self.end:#x})")

    def u8(self):
        self.need(1)
        self.o += 1
        return self.d[self.o - 1]

    def u16(self):
        self.need(2)
        self.o += 2
        return struct.unpack_from(">H", self.d, self.o - 2)[0]

    def u32(self):
        self.need(4)
        self.o += 4
        return struct.unpack_from(">I", self.d, self.o - 4)[0]

    def i32(self):
        self.need(4)
        self.o += 4
        return struct.unpack_from(">i", self.d, self.o - 4)[0]

    def f32(self):
        self.need(4)
        self.o += 4
        return struct.unpack_from(">f", self.d, self.o - 4)[0]

    def raw(self, n):
        self.need(n)
        self.o += n
        return bytes(self.d[self.o - n:self.o])

    def s32(self):
        """u32-length-prefixed string (bytes)."""
        return self.raw(self.u32())


class Wr:
    def __init__(self):
        self.b = bytearray()

    def u8(self, v):
        self.b.append(v & 0xFF)

    def u16(self, v):
        self.b += struct.pack(">H", v)

    def u32(self, v):
        self.b += struct.pack(">I", v & 0xFFFFFFFF)

    def i32(self, v):
        self.b += struct.pack(">i", v)

    def f32(self, v):
        self.b += struct.pack(">f", v)

    def raw(self, b):
        self.b += b

    def s32(self, s):
        s = s.encode("latin-1") if isinstance(s, str) else bytes(s)
        self.u32(len(s))
        self.b += s

    def bytes(self):
        return bytes(self.b)


# ----------------------------------------------------------------------------------------------
# .bsg: the node tree with start transforms [V: all 390 FM4 scenes parse to the end and write back identical]
#
#   0x00  01 04 00 00 | 00 00 00 18 | "FGBkranA" | u32 2 | u32 2 | u32 0 | u32 0 | u32 8
#   0x24  u32 node count, u32 resource count, u32 96 * node count
#   0x30  nodes (96 bytes each, depth-first pre-order): i32 parent index (-1 for the scene), u32 id, u8 type,
#         3 zero bytes, f32 position[3], rotation[3] (radians), scale[3], pivot[3], bounds min[3], max[3]
#         (an empty box is 1,1,1 / -1,-1,-1), opacity (0..1), u8 flag (ff on the scene), u8 4, u8 (1 on the scene
#         and the layer), u8 0, u32 textured (1 on models with an image and on texts)
#         then u32 5 * resource count and per resource u32 id, u8 type (6 material, 7 image)
BSG_MAGIC = b"\x01\x04\x00\x00\x00\x00\x00\x18FGBkranA" + struct.pack(">5I", 2, 2, 0, 0, 8)
# node types
N_GROUP, N_MODEL, N_CAMERA, N_LIGHT, N_TEXT, N_MATERIAL, N_IMAGE, N_LAYER = 1, 2, 3, 4, 5, 6, 7, 8
EMPTY_BOUNDS = ((1.0, 1.0, 1.0), (-1.0, -1.0, -1.0))


class BsgNode:
    __slots__ = ("parent", "id", "type", "pad", "pos", "rot", "scale", "pivot", "bmin", "bmax", "opacity",
                 "flags", "textured")

    def __init__(self, parent, nid, ntype, pos=(0.0, 0.0, 0.0), rot=(0.0, 0.0, 0.0), scale=(1.0, 1.0, 1.0),
                 pivot=(0.0, 0.0, 0.0), bounds=EMPTY_BOUNDS, opacity=1.0, flags=b"\x00\x04\x00\x00", textured=0,
                 pad=b"\x00\x00\x00"):
        self.parent, self.id, self.type, self.pad = parent, nid, ntype, pad
        self.pos, self.rot, self.scale, self.pivot = tuple(pos), tuple(rot), tuple(scale), tuple(pivot)
        self.bmin, self.bmax = tuple(bounds[0]), tuple(bounds[1])
        self.opacity, self.flags, self.textured = opacity, flags, textured


class Bsg:
    def __init__(self, nodes=None, resources=None):
        self.nodes = nodes or []
        self.resources = resources or []          # [(id, type)]

    @classmethod
    def parse(cls, data):
        if not data.startswith(BSG_MAGIC):
            raise SceneError(".bsg: unexpected header")
        r = Rd(data, len(BSG_MAGIC))
        n, nres, size = r.u32(), r.u32(), r.u32()
        if size != 96 * n:
            raise SceneError(f".bsg: node block {size} bytes for {n} nodes")
        nodes = []
        for _ in range(n):
            par, nid, typ, pad = r.i32(), r.u32(), r.u8(), r.raw(3)
            f = [r.f32() for _ in range(19)]
            flags, tex = r.raw(4), r.u32()
            nodes.append(BsgNode(par, nid, typ, f[0:3], f[3:6], f[6:9], f[9:12], (f[12:15], f[15:18]), f[18], flags,
                                 tex, pad))
        if r.u32() != 5 * nres:
            raise SceneError(".bsg: resource block size")
        res = [(r.u32(), r.u8()) for _ in range(nres)]
        if r.o != len(data):
            raise SceneError(f".bsg: {len(data) - r.o} bytes after the resource list")
        return cls(nodes, res)

    def to_bytes(self):
        w = Wr()
        w.raw(BSG_MAGIC)
        w.u32(len(self.nodes))
        w.u32(len(self.resources))
        w.u32(96 * len(self.nodes))
        for nd in self.nodes:
            w.i32(nd.parent)
            w.u32(nd.id)
            w.u8(nd.type)
            w.raw(nd.pad)
            for v in nd.pos + nd.rot + nd.scale + nd.pivot + nd.bmin + nd.bmax + (nd.opacity,):
                w.f32(v)
            w.raw(nd.flags)
            w.u32(nd.textured)
        w.u32(5 * len(self.resources))
        for nid, typ in self.resources:
            w.u32(nid)
            w.u8(typ)
        return w.bytes()


# ----------------------------------------------------------------------------------------------
# .fbf: objects and meshes [V: every FM4 scene parses to the end and writes back identical]
#
#   u32 revision 0x3EF, u32 object count, objects, then (after the last object, the scene) the meshes.
#   Object: u32 kind, u32 id, str name (u32 length + bytes), then by kind:
#     0 group / component / scene   nothing
#     1 text      u32 0, str default text (FM4: empty), str "" or "NLOC", f32 boxwidth, f32 boxheight, str font,
#                 u32 size, u32 horzalign, u32 vertalign, u32 renderstyle, f32 leading, f32 tracking, f32 0, f32 0,
#                 u8 wordwrap, u8 0 (= the element's properties of those names)
#     2 camera    16 f32;  3 layer  6 f32;  6 light  104 bytes (the same in every scene)
#     4 model     u32 mesh index, f32 1
#     5 material  f32 colour[4] (0..1), f32 [4] (0.502, 0.502, 0.502, 1), 7 x u32 0, f32 1, u32 0, u32 the model's
#                 id, u32 material index on the model, u32 2 0 4 6 7 0 2
#     7 image     u32 the material's id, str path (GAME:\MEDIA\CARS\<CAR>\DIGITALGAUGE\<NAME>.TGA), 24 f32 (an
#                 identity texture transform), u32 4 2 1, u32 wrap u, u32 wrap v (0 or 2)
#   Meshes: u32 count, u32 36 * count, u32 data bytes, per mesh a 96-byte header, per mesh a 36-byte index
#   header, then the data (each mesh: vertices, then indices).  Mesh header: u32 vertex count, u32 1, u32 0,
#   u32 0, f32 bounds min[4], max[4], the D3D vertex buffer (u32 1, 1, 0, 0, 0, 0xFFFF0000, fetch dword 0 =
#   data offset | 3, dword 1 = 0x10000000 | (bytes / 4) << 2 | 2), u32 36 * index, 12 zero bytes.  Index
#   header: u32 index count, D3D index buffer (u32 0x20000002, 1, 0, 0, 0, 0xFFFF0000, data offset, bytes).
#   Vertex: f32 position[3], normal[3], uv[2] (32 bytes); indices u16.
FBF_REVISION = 0x3EF
K_GROUP, K_TEXT, K_CAMERA, K_LAYER, K_MODEL, K_MATERIAL, K_LIGHT, K_IMAGE = range(8)
KIND_TO_NODE = {K_GROUP: N_GROUP, K_TEXT: N_TEXT, K_CAMERA: N_CAMERA, K_LAYER: N_LAYER, K_MODEL: N_MODEL,
                K_MATERIAL: N_MATERIAL, K_LIGHT: N_LIGHT, K_IMAGE: N_IMAGE}
MATERIAL_TAIL = (2, 0, 4, 6, 7, 0, 2)
IMAGE_TRANSFORM = (1.0, 0.0, 0.0, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 1.0, 0.0, 0.0, 0.0,
                   1.0, 1.0, 0.0, 0.0, 0.0)


class FbfObject:
    def __init__(self, kind, nid, name, **kw):
        self.kind, self.id, self.name = kind, nid, name
        self.__dict__.update(kw)


class Mesh:
    def __init__(self, vertices, index_buffers, bmin, bmax):
        self.vertices = vertices                  # bytes, 32 per vertex
        self.index_buffers = index_buffers        # [bytes], u16 indices; one per material of the model
        self.bmin, self.bmax = tuple(bmin), tuple(bmax)   # 4 floats each

    @property
    def vcount(self):
        return len(self.vertices) // 32


def _vb_dwords(offset, size):
    return (offset | 3, 0x10000000 | ((size // 4) << 2) | 2)


class Fbf:
    def __init__(self, objects=None, meshes=None, revision=FBF_REVISION):
        self.objects = objects or []
        self.meshes = meshes or []
        self.revision = revision

    @classmethod
    def parse(cls, data):
        r = Rd(data)
        rev, count = r.u32(), r.u32()
        if rev != FBF_REVISION:
            raise SceneError(f".fbf revision {rev:#x}, expected {FBF_REVISION:#x}")
        objs = []
        for _ in range(count):
            kind, nid, name = r.u32(), r.u32(), r.s32().decode("latin-1")
            if kind == K_GROUP:
                o = FbfObject(kind, nid, name)
            elif kind == K_TEXT:
                u0, default, loc = r.u32(), r.s32(), r.s32()
                bw, bh, font = r.f32(), r.f32(), r.s32()
                size, ha, va, rs = r.u32(), r.u32(), r.u32(), r.u32()
                lead, track, g3, g4 = r.f32(), r.f32(), r.f32(), r.f32()
                wrap, b2 = r.u8(), r.u8()
                o = FbfObject(kind, nid, name, u0=u0, default=default, loc=loc, boxwidth=bw, boxheight=bh,
                              font=font, size=size, horzalign=ha, vertalign=va, renderstyle=rs, leading=lead,
                              tracking=track, g3=g3, g4=g4, wordwrap=wrap, b2=b2)
            elif kind == K_CAMERA:
                o = FbfObject(kind, nid, name, values=[r.f32() for _ in range(16)])
            elif kind == K_LAYER:
                o = FbfObject(kind, nid, name, values=[r.f32() for _ in range(6)])
            elif kind == K_MODEL:
                o = FbfObject(kind, nid, name, mesh=r.u32(), value=r.f32())
            elif kind == K_MATERIAL:
                colour = tuple(r.f32() for _ in range(4))
                colour2 = tuple(r.f32() for _ in range(4))
                mid = r.raw(36)
                owner, index = r.u32(), r.u32()
                tail = tuple(r.u32() for _ in range(7))
                o = FbfObject(kind, nid, name, colour=colour, colour2=colour2, mid=mid, owner=owner, index=index,
                              tail=tail)
            elif kind == K_LIGHT:
                o = FbfObject(kind, nid, name, raw=r.raw(104))
            elif kind == K_IMAGE:
                mat, path = r.u32(), r.s32()
                xf = tuple(r.f32() for _ in range(24))
                c3 = (r.u32(), r.u32(), r.u32())
                wrap = (r.u32(), r.u32())
                o = FbfObject(kind, nid, name, material=mat, path=path, transform=xf, c3=c3, wrap=wrap)
            else:
                raise SceneError(f".fbf: object kind {kind} at {r.o:#x}")
            objs.append(o)
        if not objs or objs[-1].kind != K_GROUP:
            raise SceneError(".fbf: the last object is not the scene")
        n, tbl, size = r.u32(), r.u32(), r.u32()
        heads = []
        nib = 0
        for i in range(n):
            vc, nsub, z1, z2 = r.u32(), r.u32(), r.u32(), r.u32()
            bmin = tuple(r.f32() for _ in range(4))
            bmax = tuple(r.f32() for _ in range(4))
            vb = tuple(r.u32() for _ in range(8))
            ioff, pad = r.u32(), r.raw(12)
            if (z1, z2, vb[:6], ioff, pad) != (0, 0, (1, 1, 0, 0, 0, 0xFFFF0000), 36 * nib, bytes(12)) or nsub < 1:
                raise SceneError(f".fbf: mesh {i} header fields")
            heads.append((vc, nsub, bmin, bmax, vb[6], vb[7]))
            nib += nsub
        if tbl != 36 * nib:
            raise SceneError(".fbf: index-header table size")
        iheads = []
        for i in range(nib):
            ic = r.u32()
            ib = tuple(r.u32() for _ in range(8))
            if ib[:6] != (0x20000002, 1, 0, 0, 0, 0xFFFF0000) or ib[7] != 2 * ic:
                raise SceneError(f".fbf: index buffer {i} header")
            iheads.append((ic, ib[6]))
        base = r.o
        r.need(size)
        meshes = []
        k = 0
        for vc, nsub, bmin, bmax, d0, d1 in heads:
            voff = d0 & ~3
            vbytes = ((d1 >> 2) & 0x3FFFFF) * 4
            if (d0 & 3) != 3 or (d1 & ~(0x3FFFFF << 2)) != 0x10000002 or vbytes != 32 * vc:
                raise SceneError(".fbf: vertex fetch constant")
            ibs = [data[base + ioff:base + ioff + 2 * ic] for ic, ioff in iheads[k:k + nsub]]
            k += nsub
            meshes.append(Mesh(data[base + voff:base + voff + vbytes], ibs, bmin, bmax))
        r.o = base + size
        if r.o != len(data):
            raise SceneError(f".fbf: {len(data) - r.o} bytes after the mesh data")
        fb = cls(objs, meshes, rev)
        if fb._mesh_layout_bytes() != data[base:base + size]:
            raise SceneError(".fbf: mesh data not laid out as vertices then indices per mesh")
        return fb

    def _mesh_layout(self):
        """[(vertex offset, [index buffer offsets])], data bytes: per mesh its vertices, then its index buffers."""
        out, off = [], 0
        for m in self.meshes:
            voff = off
            off += len(m.vertices)
            ioffs = []
            for ib in m.index_buffers:
                ioffs.append(off)
                off += len(ib)
            out.append((voff, ioffs))
        return out, off

    def _mesh_layout_bytes(self):
        return b"".join(m.vertices + b"".join(m.index_buffers) for m in self.meshes)

    def to_bytes(self):
        w = Wr()
        w.u32(self.revision)
        w.u32(len(self.objects))
        for o in self.objects:
            w.u32(o.kind)
            w.u32(o.id)
            w.s32(o.name)
            if o.kind == K_TEXT:
                w.u32(o.u0)
                w.s32(o.default)
                w.s32(o.loc)
                w.f32(o.boxwidth)
                w.f32(o.boxheight)
                w.s32(o.font)
                for v in (o.size, o.horzalign, o.vertalign, o.renderstyle):
                    w.u32(v)
                for v in (o.leading, o.tracking, o.g3, o.g4):
                    w.f32(v)
                w.u8(o.wordwrap)
                w.u8(o.b2)
            elif o.kind in (K_CAMERA, K_LAYER):
                for v in o.values:
                    w.f32(v)
            elif o.kind == K_MODEL:
                w.u32(o.mesh)
                w.f32(o.value)
            elif o.kind == K_MATERIAL:
                for v in o.colour + o.colour2:
                    w.f32(v)
                w.raw(o.mid)
                w.u32(o.owner)
                w.u32(o.index)
                for v in o.tail:
                    w.u32(v)
            elif o.kind == K_LIGHT:
                w.raw(o.raw)
            elif o.kind == K_IMAGE:
                w.u32(o.material)
                w.s32(o.path)
                for v in o.transform:
                    w.f32(v)
                for v in o.c3 + o.wrap:
                    w.u32(v)
        layout, size = self._mesh_layout()
        nib = sum(len(m.index_buffers) for m in self.meshes)
        w.u32(len(self.meshes))
        w.u32(36 * nib)
        w.u32(size)
        k = 0
        for m, (voff, ioffs) in zip(self.meshes, layout):
            w.u32(m.vcount)
            w.u32(len(m.index_buffers))
            w.u32(0)
            w.u32(0)
            for v in m.bmin + m.bmax:
                w.f32(v)
            for v in (1, 1, 0, 0, 0, 0xFFFF0000) + _vb_dwords(voff, len(m.vertices)):
                w.u32(v)
            w.u32(36 * k)
            w.raw(bytes(12))
            k += len(m.index_buffers)
        for m, (voff, ioffs) in zip(self.meshes, layout):
            for ib, ioff in zip(m.index_buffers, ioffs):
                w.u32(len(ib) // 2)
                for v in (0x20000002, 1, 0, 0, 0, 0xFFFF0000, ioff, len(ib)):
                    w.u32(v)
        w.raw(self._mesh_layout_bytes())
        return w.bytes()


# ----------------------------------------------------------------------------------------------
# .bgf [V: every FM4 scene parses to the end and writes back identical]
#
#   0x00  01 04 00 00 00 1a "AnarkBGF" | u32 3 | u32 0 | u16 width 1280 | u16 height 720 | u8 1 | u32 highest id |
#         u8 0 | u32 100 | 0x24: 25 u32 counts (COUNT_FIELDS) | 0x88 u32 string pool bytes
#   0x8c  string pool: u32-length-prefixed strings, in the order the string-valued properties use them
#   elements: u32 bytes, then per element (depth-first pre-order; a component's UIContract / contract object
#         right after it, a model's material right after the model, a material's image right after it):
#         u32 name hash, i32 parent element index, u32 id (0 for contract objects), u8 class, u8 flags (1, or 5 =
#         has a time range), [u8 play mode, u32 end time if flags & 4], u32 n, n x (u32 key, u32 value)
#   contract objects: u32 bytes, then (u32 element index, u32 0) per class-8 element
#   tracks: u32 bytes, then per track u32 element index, u32 key (low 27 bits of the property's hash), u8 1,
#         u8 0, u16 key count, keys of (u32 time ms, f32 value, f32 0, f32 out handle, f32 0, f32 in handle of
#         the next segment)  [I: Bezier control values; straight segments have them at 1/3 and 2/3]
#   actions: u32 bytes, then per object u32 element index, u32 event count, per event u32 event hash, u32 action
#         count, actions of 5 u32 (target index, target index, command hash COMMAND_GOTOSLIDENAME, slide hash, 0)
#   u32 bytes of a section always empty in FM4's scenes
#   slides: u32 bytes, then per slide 16-byte name (NUL-padded), u32 component element index, u8 mode, u32 0,
#         u32 end time, u32 entry count, entries of u32 element index, u8 (0 on a master slide, 1 otherwise),
#         u32 n, n x (u32 key, u32 value), u32 m, m x u32 track ref (track index; | 0x10000 on a non-master slide)
# element classes
C_NODE, C_CAMERA, C_LIGHT, C_TEXT, C_MATERIAL, C_IMAGE, C_COMPONENT, C_CONTRACT = 1, 2, 3, 4, 5, 6, 7, 8
BGF_MAGIC = b"\x01\x04\x00\x00\x00\x1aAnarkBGF"
COUNT_FIELDS = (0x24, 0x28, 0x2C, 0x30, 0x34, 0x38, 0x3C, 0x40, 0x44, 0x48, 0x4C, 0x50, 0x54, 0x58, 0x5C, 0x60, 0x64,
                0x68, 0x6C, 0x70, 0x74, 0x78, 0x7C, 0x80, 0x84)


class Element:
    def __init__(self, namehash, parent, nid, cls, flags=1, mode=None, endtime=None, props=None):
        self.namehash, self.parent, self.id, self.cls = namehash, parent, nid, cls
        self.flags, self.mode, self.endtime = flags, mode, endtime
        self.props = props if props is not None else []      # [(key, u32 value)]

    def get(self, name):
        for k, v in self.props:
            if k & KEY_MASK == name_hash(name) & KEY_MASK:
                return k, v
        return None


class Track:
    def __init__(self, element, key, keys, a=1, b=0):
        self.element, self.key, self.keys, self.a, self.b = element, key, keys, a, b   # keys: [(t, v, z1, h1, z2, h2)]


class Slide:
    def __init__(self, name, component, mode, endtime, entries, c=0, raw_name=None):
        self.name, self.component, self.mode, self.endtime, self.entries, self.c = \
            name, component, mode, endtime, entries, c
        self.raw_name = raw_name               # the 16-byte field as read (None: name + NUL padding)

    def name_field(self):
        if self.raw_name is not None:
            return self.raw_name
        b = self.name.encode("latin-1")
        if len(b) > 15:
            raise SceneError(f"slide name {self.name!r} longer than 15 bytes")
        return b + bytes(16 - len(b))


class Entry:
    def __init__(self, element, master, props=None, tracks=None):
        self.element, self.master = element, master
        self.props = props if props is not None else []
        self.tracks = tracks if tracks is not None else []    # u32 refs


class Bgf:
    def __init__(self):
        self.width, self.height = 1280, 720
        self.strings = []
        self.elements = []
        self.contracts = []          # [(element index, [pool indices of the events it declares])]
        self.tracks = []
        self.actions = []            # [(element index, [(event hash, [(5 u32)])])]
        self.section_b = b""
        self.slides = []
        self.counts = {}             # header count fields as read

    @classmethod
    def parse(cls, data):
        if not data.startswith(BGF_MAGIC):
            raise SceneError("not an AnarkBGF file")
        g = cls()
        r = Rd(data, len(BGF_MAGIC))
        if (r.u32(), r.u32()) != (3, 0):
            raise SceneError(".bgf: header words at 0x0e")
        g.width, g.height = r.u16(), r.u16()
        if r.u8() != 1:
            raise SceneError(".bgf: header byte 0x1a")
        g.max_id = r.u32()
        if (r.u8(), r.u32()) != (0, 100):
            raise SceneError(".bgf: header at 0x1f")
        g.counts = {f: r.u32() for f in COUNT_FIELDS}
        pool = r.u32()
        pend = r.o + pool
        while r.o < pend:
            g.strings.append(r.s32())
        if r.o != pend:
            raise SceneError(".bgf: string pool does not end on a string")
        size = r.u32()
        end = r.o + size
        while r.o < end:
            h, par, nid, c, fl = r.u32(), r.i32(), r.u32(), r.u8(), r.u8()
            mode = endt = None
            if fl & 4:
                mode, endt = r.u8(), r.u32()
            n = r.u32()
            props = [(r.u32(), r.u32()) for _ in range(n)]
            g.elements.append(Element(h, par, nid, c, fl, mode, endt, props))
        if r.o != end:
            raise SceneError(".bgf: element section overruns")
        size = r.u32()
        end = r.o + size
        while r.o < end:
            el = r.u32()
            g.contracts.append((el, [r.u32() for _ in range(r.u32())]))
        if r.o != end:
            raise SceneError(".bgf: contract list overruns")
        size = r.u32()
        end = r.o + size
        while r.o < end:
            el, key, a, b, n = r.u32(), r.u32(), r.u8(), r.u8(), r.u16()
            keys = [(r.u32(), r.f32(), r.f32(), r.f32(), r.f32(), r.f32()) for _ in range(n)]
            g.tracks.append(Track(el, key, keys, a, b))
        if r.o != end:
            raise SceneError(".bgf: track section overruns")
        size = r.u32()
        end = r.o + size
        while r.o < end:
            el, ne = r.u32(), r.u32()
            events = []
            for _ in range(ne):
                ev, na = r.u32(), r.u32()
                events.append((ev, [tuple(r.u32() for _ in range(5)) for _ in range(na)]))
            g.actions.append((el, events))
        if r.o != end:
            raise SceneError(".bgf: action section overruns")
        g.section_b = r.raw(r.u32())
        size = r.u32()
        end = r.o + size
        while r.o < end:
            raw = r.raw(16)
            name = raw.split(b"\x00")[0].decode("latin-1")
            comp, mode, c, endt, n = r.u32(), r.u8(), r.u32(), r.u32(), r.u32()
            entries = []
            for _ in range(n):
                el, fl, np_ = r.u32(), r.u8(), r.u32()
                props = [(r.u32(), r.u32()) for _ in range(np_)]
                trs = [r.u32() for _ in range(r.u32())]
                entries.append(Entry(el, fl, props, trs))
            sl = Slide(name, comp, mode, endt, entries, c, raw)
            if sl.raw_name == name.encode("latin-1") + bytes(16 - len(name)):
                sl.raw_name = None
            g.slides.append(sl)
        if r.o != end or end != len(data):
            raise SceneError(".bgf: slide section does not end the file")
        return g

    # derived header values
    def derived_counts(self):
        els = self.elements
        ncomp = sum(e.cls == C_COMPONENT for e in els)
        ncon = sum(e.cls == C_CONTRACT for e in els)
        nev = sum(len(evs) for _, evs in self.actions)
        nact = sum(len(a) for _, evs in self.actions for _, a in evs)
        c = {
            0x24: len(els) - ncomp,
            0x28: ncomp,
            0x2C: sum(len(e.props) for e in els),
            0x30: ncon,
            0x34: self._count_34(),
            0x38: 0,
            0x3C: len(self.strings),
            0x40: 0,
            0x44: len(self.tracks),
            0x48: sum(len(t.keys) for t in self.tracks),
            0x4C: len(self.actions),
            0x50: nev,
            0x54: nact,
            0x58: 0,
            0x5C: len(self.slides),
            0x60: sum(len(s.entries) for s in self.slides),
            0x64: sum(len(e.props) for s in self.slides for e in s.entries),
            0x68: sum(len(e.tracks) for s in self.slides for e in s.entries),
            0x6C: self._count_6c(),
            0x84: 0,
        }
        for a, b in ((0x70, 0x24), (0x74, 0x28), (0x78, 0x2C), (0x7C, 0x30), (0x80, 0x34)):
            c[a] = c[b]
        return c

    def _count_34(self):
        """The event count [V: 388 of FM4's 390 scenes; the 458 Italia and the FF say 6 for one event of
        another kind]; a parsed scene keeps its own value."""
        if 0x34 in self.counts:
            return self.counts[0x34]
        return sum(len(evs) for _, evs in self.actions)

    def _count_6c(self):
        """[U] what it counts.  A parsed scene keeps its own value; a built one gets the sum over slide entries
        of the animated (element, vector property) groups plus the non-time properties set on the entry, which
        is at least FM4's value in all 390 of FM4's scenes (equal in 187) [V] - a capacity, if it is one, is
        never short."""
        if 0x6C in self.counts:
            return self.counts[0x6C]
        n = 0
        for s in self.slides:
            for en in s.entries:
                n += len({(self.tracks[r & 0xFFFF].element, key_name(self.tracks[r & 0xFFFF].key).split(".")[0])
                          for r in en.tracks if not r >> 24})
                n += sum(1 for k, v in en.props if key_name(k) not in ("endtime", "timeoffset"))
        return n

    def to_bytes(self):
        counts = self.derived_counts()
        w = Wr()
        w.raw(BGF_MAGIC)
        w.u32(3)
        w.u32(0)
        w.u16(self.width)
        w.u16(self.height)
        w.u8(1)
        w.u32(max(e.id for e in self.elements))
        w.u8(0)
        w.u32(100)
        for f in COUNT_FIELDS:
            w.u32(counts[f])
        pool = Wr()
        for s in self.strings:
            pool.s32(s)
        w.u32(len(pool.b))
        w.raw(pool.bytes())
        sec = Wr()
        for e in self.elements:
            sec.u32(e.namehash)
            sec.i32(e.parent)
            sec.u32(e.id)
            sec.u8(e.cls)
            sec.u8(e.flags)
            if e.flags & 4:
                sec.u8(e.mode)
                sec.u32(e.endtime)
            sec.u32(len(e.props))
            for k, v in e.props:
                sec.u32(k)
                sec.u32(v)
        w.u32(len(sec.b))
        w.raw(sec.bytes())
        w.u32(sum(8 + 4 * len(evs) for _, evs in self.contracts))
        for a, evs in self.contracts:
            w.u32(a)
            w.u32(len(evs))
            for v in evs:
                w.u32(v)
        sec = Wr()
        for t in self.tracks:
            sec.u32(t.element)
            sec.u32(t.key)
            sec.u8(t.a)
            sec.u8(t.b)
            sec.u16(len(t.keys))
            for k in t.keys:
                sec.u32(k[0])
                for v in k[1:]:
                    sec.f32(v)
        w.u32(len(sec.b))
        w.raw(sec.bytes())
        sec = Wr()
        for el, events in self.actions:
            sec.u32(el)
            sec.u32(len(events))
            for ev, acts in events:
                sec.u32(ev)
                sec.u32(len(acts))
                for a in acts:
                    for v in a:
                        sec.u32(v)
        w.u32(len(sec.b))
        w.raw(sec.bytes())
        w.u32(len(self.section_b))
        w.raw(self.section_b)
        sec = Wr()
        for s in self.slides:
            sec.raw(s.name_field())
            sec.u32(s.component)
            sec.u8(s.mode)
            sec.u32(s.c)
            sec.u32(s.endtime)
            sec.u32(len(s.entries))
            for en in s.entries:
                sec.u32(en.element)
                sec.u8(en.master)
                sec.u32(len(en.props))
                for k, v in en.props:
                    sec.u32(k)
                    sec.u32(v)
                sec.u32(len(en.tracks))
                for t in en.tracks:
                    sec.u32(t)
        w.u32(len(sec.b))
        w.raw(sec.bytes())
        return w.bytes()

    def string(self, value):
        return self.strings[value].decode("latin-1")


# ----------------------------------------------------------------------------------------------
# Whole scenes

class Scene:
    def __init__(self, bgf, bsg, fbf):
        self.bgf, self.bsg, self.fbf = bgf, bsg, fbf

    @classmethod
    def parse(cls, files):
        """files: {'.bgf': bytes, '.bsg': bytes, '.fbf': bytes}"""
        return cls(Bgf.parse(files[".bgf"]), Bsg.parse(files[".bsg"]), Fbf.parse(files[".fbf"]))

    def to_files(self):
        return {".bgf": self.bgf.to_bytes(), ".bsg": self.bsg.to_bytes(), ".fbf": self.fbf.to_bytes()}

    @classmethod
    def load(cls, base):
        base = Path(base)
        if base.suffix.lower() in (".bgf", ".bsg", ".fbf"):
            base = base.with_suffix("")
        return cls.parse({ext: base.with_suffix(ext).read_bytes() for ext in (".bgf", ".bsg", ".fbf")})

    def dump(self, out=print):
        g = self.bgf
        out(f"scene {g.width} x {g.height}, {len(g.elements)} elements, {len(g.tracks)} tracks, {len(g.slides)} slides, "
            f"{len(g.strings)} strings, {len(self.fbf.meshes)} meshes")
        names = {o.id: o.name for o in self.fbf.objects}
        bnodes = {n.id: n for n in self.bsg.nodes}
        depth = {}
        for i, e in enumerate(g.elements):
            depth[i] = 0 if e.parent < 0 else depth[e.parent] + 1
            nm = names.get(e.id, "UIContract" if i == 1 else "(contract)" if e.cls == C_CONTRACT else f"#{e.namehash:08x}")
            extra = f" mode {e.mode} end {e.endtime}" if e.flags & 4 else ""
            bn = bnodes.get(e.id) if e.cls != C_CONTRACT else None
            xf = ""
            if bn is not None and bn.type not in (N_MATERIAL, N_IMAGE):
                xf = (f" pos {fmt3(bn.pos)} rot {fmt3(bn.rot)} scale {fmt3(bn.scale)} op {bn.opacity:g}")
            out(f"{'  ' * depth[i]}[{i}] {nm} id {e.id} cls {e.cls}{extra}{xf}")
            for k, v in e.props:
                out(f"{'  ' * depth[i]}    {fmt_prop(g, k, v)}")
        for i, t in enumerate(g.tracks):
            keys = ", ".join(f"{k[0]}:{k[1]:g}" for k in t.keys)
            out(f"track {i}: element {t.element} {key_name(t.key)}: {keys}")
        for el, events in g.actions:
            for ev, acts in events:
                out(f"action on element {el} event {EVENT_NAMES.get(ev, hex(ev))}: " +
                    "; ".join(f"{a[0]}/{a[1]} {EVENT_NAMES.get(a[2], hex(a[2]))} {EVENT_NAMES.get(a[3], hex(a[3]))}"
                              for a in acts))
        for s in g.slides:
            out(f"slide {s.name!r} of element {s.component} mode {s.mode} end {s.endtime}: " +
                "; ".join(f"{en.element}" + (f" {{{', '.join(fmt_prop(g, k, v) for k, v in en.props)}}}" if en.props else "")
                          + (f" tracks {[t & 0xFFFF for t in en.tracks]}" if en.tracks else "") for en in s.entries))


def fmt3(v):
    return ",".join(f"{x:g}" for x in v)


def fmt_prop(g, k, v):
    t = k >> 27
    base = t & 0xF
    if base == T_FLOAT:
        val = f"{u2f(v):g}"
    elif base == T_STRING and v < len(g.strings):
        val = repr(g.string(v))
    elif base == T_INT:
        val = str(v if v < 0x80000000 else v - 0x100000000)
    else:
        val = str(v)
    return f"{key_name(k)}={val}"


# ----------------------------------------------------------------------------------------------
# The scene as a tree (the builder's input): every index, id, count, order, string-pool entry and cross
# reference of the three files is derived from it.  decompose() turns a parsed FM4 scene into this form;
# `anark.py rebuild` builds every FM4 scene again from it and compares the bytes.
#
# Rules the builder applies [V: rebuild over FM4's 390 scenes]:
#   .bgf element order   depth-first pre-order from the scene; a component's (and the scene's) contract object is
#                        its first child, a model's materials and a material's image are its children
#   .bsg node order      the same pre-order without contract objects, materials and images; resources: the
#                        materials and images in that order
#   .fbf object order    the layer, then the layer's subtree in post-order (a group after its children; a model
#                        before its materials, a material before its image), then the scene; meshes in the order
#                        of their models
#   string pool          one entry per string-valued property, in element order, then slide-entry order
#   slide entries        a component's slides list the component, its contract object and every element below it
#                        down to (and including) the next components, in pre-order

KIND_CLASS = {"scene": C_COMPONENT, "component": C_COMPONENT, "contract": C_CONTRACT, "layer": C_NODE,
              "light": C_LIGHT, "camera": C_CAMERA, "group": C_NODE, "model": C_NODE, "text": C_TEXT,
              "material": C_MATERIAL, "image": C_IMAGE}
KIND_FBF = {"scene": K_GROUP, "component": K_GROUP, "group": K_GROUP, "layer": K_LAYER, "light": K_LIGHT,
            "camera": K_CAMERA, "model": K_MODEL, "text": K_TEXT, "material": K_MATERIAL, "image": K_IMAGE}
KIND_BSG = {"scene": N_GROUP, "component": N_GROUP, "group": N_GROUP, "layer": N_LAYER, "light": N_LIGHT,
            "camera": N_CAMERA, "model": N_MODEL, "text": N_TEXT}


class Node:
    """One scene element.  props: [(key, value)] with a str value for string-typed keys (the pool is built from
    them).  bsg: a BsgNode for node kinds (parent and id filled in by the builder).  fbf: an FbfObject
    (kind, id, name and the cross references filled in by the builder).  mesh: a Mesh for a model."""

    def __init__(self, kind, name, children=None, props=None, flags=None, mode=None, endtime=None, bsg=None,
                 fbf=None, mesh=None, nid=None, namehash=None):
        self.kind, self.name = kind, name
        self.children = children if children is not None else []
        self.props = props if props is not None else []
        self.flags = flags if flags is not None else (5 if kind in ("scene", "component") else 1)
        self.mode, self.endtime = mode, endtime
        self.bsg, self.fbf, self.mesh = bsg, fbf, mesh
        self.id, self._namehash = nid, namehash

    @property
    def namehash(self):
        return self._namehash if self._namehash is not None else name_hash(self.name)

    def walk(self):
        yield self
        for c in self.children:
            yield from c.walk()

    def find(self, name, kind=None):
        for n in self.walk():
            if n.name == name and (kind is None or n.kind == kind):
                return n
        raise SceneError(f"no element {name!r}")


class TrackSpec:
    def __init__(self, node, key, keys, a=1, b=0):
        self.node, self.key, self.keys, self.a, self.b = node, key, keys, a, b


class SlideSpec:
    """entries: [(node, master, props, refs)]; props as Node.props; refs: [(flags << 16, TrackSpec)] or
    [(flags << 16, ('action', n))] - the u32 written is flags << 16 | index (a track's index in the track list,
    or for 'action' n the n-th action of the scene with bit 24 set)."""

    def __init__(self, component, name, mode, endtime, entries, c=0, raw_name=None):
        self.component, self.name, self.mode, self.endtime, self.entries = component, name, mode, endtime, entries
        self.c, self.raw_name = c, raw_name


class Spec:
    def __init__(self, root, tracks=None, slides=None, actions=None, width=1280, height=720):
        self.root = root
        self.tracks = tracks if tracks is not None else []
        self.slides = slides if slides is not None else []
        self.actions = actions if actions is not None else []    # [(node, [(event hash, [(n1, n2, cmd, arg, z)])])]
        self.width, self.height = width, height
        self.counts = {}            # header values to keep (0x6C of a decomposed FM4 scene)
        self.section_b = b""


def _is_string(key):
    return (key >> 27) & 0x7 == T_STRING


def build(spec):
    """Spec -> Scene (all three files)."""
    root = spec.root
    nodes = list(root.walk())
    # ids: keep given ones, number the rest after the highest (contract objects are 0)
    nxt = max([n.id for n in nodes if n.id] + [0]) + 1
    for n in nodes:
        if n.kind == "contract":
            n.id = 0
        elif n.id is None:
            n.id = nxt
            nxt += 1
    parent = {}
    for n in nodes:
        for c in n.children:
            parent[id(c)] = n
    index = {id(n): i for i, n in enumerate(nodes)}
    g = Bgf()
    g.width, g.height = spec.width, spec.height
    g.counts = dict(spec.counts)
    g.section_b = spec.section_b

    def pool(value):
        g.strings.append(value.encode("latin-1") if isinstance(value, str) else bytes(value))
        return len(g.strings) - 1

    def props_out(props):
        return [(k, pool(v) if _is_string(k) else v) for k, v in props]

    for n in nodes:
        p = parent.get(id(n))
        g.elements.append(Element(n.namehash, index[id(p)] if p is not None else -1, n.id, KIND_CLASS[n.kind],
                                  n.flags, n.mode, n.endtime, props_out(n.props)))
    tindex = {id(t): i for i, t in enumerate(spec.tracks)}
    g.tracks = [Track(index[id(t.node)], t.key, t.keys, t.a, t.b) for t in spec.tracks]
    g.actions = [(index[id(nd)], [(ev, [(index[id(a[0])], index[id(a[1])], a[2], a[3], a[4]) for a in acts])
                                  for ev, acts in events]) for nd, events in spec.actions]
    for s in spec.slides:
        entries = []
        for nd, master, props, refs in s.entries:
            out = []
            for fl, ref in refs:
                if isinstance(ref, tuple):
                    out.append(fl | (1 << 24) | ref[1])
                else:
                    out.append(fl | tindex[id(ref)])
            entries.append(Entry(index[id(nd)], master, props_out(props), out))
        g.slides.append(Slide(s.name, index[id(s.component)], s.mode, s.endtime, entries, s.c, s.raw_name))
    # contract objects with the events they declare (their names end the pool)
    g.contracts = [(index[id(n)], [pool(ev) for ev in getattr(n, "events", [])]) for n in nodes if n.kind == "contract"]
    g.counts[0x34] = sum(len(evs) for _, evs in g.contracts)
    # .bsg
    bnodes, bindex, res = [], {}, []
    for n in nodes:
        if n.kind in KIND_BSG:
            p = parent.get(id(n))
            while p is not None and p.kind not in KIND_BSG:
                p = parent.get(id(p))
            b = n.bsg or BsgNode(0, 0, 0)
            b.parent = bindex[id(p)] if p is not None else -1
            b.id = n.id
            b.type = KIND_BSG[n.kind]
            bindex[id(n)] = len(bnodes)
            bnodes.append(b)
        elif n.kind in ("material", "image"):
            res.append((n.id, N_MATERIAL if n.kind == "material" else N_IMAGE))
    # .fbf
    order = []

    def post(n):
        if n.kind == "model":
            order.append(n)
            for m in n.children:
                order.append(m)
                order.extend(m.children)
        elif n.kind in ("text", "light", "camera"):
            order.append(n)
        elif n.kind in ("group", "component"):
            for c in n.children:
                if c.kind != "contract":
                    post(c)
            order.append(n)
    layers = [c for c in root.children if c.kind == "layer"]
    for layer in layers:
        order.append(layer)
        for c in layer.children:
            post(c)
    order.append(root)
    objs, meshes = [], []
    for n in order:
        o = n.fbf or FbfObject(KIND_FBF[n.kind], 0, "")
        o.kind, o.id, o.name = KIND_FBF[n.kind], n.id, n.name
        if n.kind == "model":
            o.mesh = len(meshes)
            meshes.append(n.mesh)
            for i, m in enumerate(n.children):
                # the material's slot on the model (its index buffer); FM4's Reventon lists slot 1 first
                m.fbf.owner, m.fbf.index = n.id, getattr(m, "slot", i)
        elif n.kind == "material":
            for im in n.children:
                im.fbf.material = n.id
        objs.append(o)
    return Scene(g, Bsg(bnodes, res), Fbf(objs, meshes))


KIND_OF_CLASS = {C_CAMERA: "camera", C_LIGHT: "light", C_TEXT: "text", C_MATERIAL: "material", C_IMAGE: "image",
                 C_CONTRACT: "contract"}


def decompose(scene):
    """A parsed Scene -> Spec (the tree the builder takes)."""
    g, bs, fb = scene.bgf, scene.bsg, scene.fbf
    fobj = {o.id: o for o in fb.objects}
    bnode = {n.id: n for n in bs.nodes}
    model_mesh = {o.id: fb.meshes[o.mesh] for o in fb.objects if o.kind == K_MODEL}
    nodes = []
    for i, e in enumerate(g.elements):
        if e.cls in KIND_OF_CLASS:
            kind = KIND_OF_CLASS[e.cls]
        elif e.cls == C_COMPONENT:
            kind = "scene" if e.parent < 0 else "component"
        else:
            o = fobj.get(e.id)
            kind = {K_LAYER: "layer", K_MODEL: "model"}.get(o.kind, "group") if o else "group"
        o = fobj.get(e.id) if kind != "contract" else None
        name = o.name if o else ("UIContract" if e.namehash == name_hash("UIContract") else "")
        props = [(k, g.string(v) if _is_string(k) else v) for k, v in e.props]
        nd = Node(kind, name, props=props, flags=e.flags, mode=e.mode, endtime=e.endtime, bsg=bnode.get(e.id),
                  fbf=o, mesh=model_mesh.get(e.id), nid=e.id,
                  namehash=None if e.namehash == name_hash(name) else e.namehash)
        if kind == "material":
            nd.slot = o.index
        nodes.append(nd)
        if e.parent >= 0:
            nodes[e.parent].children.append(nd)
    spec = Spec(nodes[0], width=g.width, height=g.height)
    spec.tracks = [TrackSpec(nodes[t.element], t.key, t.keys, t.a, t.b) for t in g.tracks]
    spec.actions = [(nodes[el], [(ev, [(nodes[a[0]], nodes[a[1]], a[2], a[3], a[4]) for a in acts])
                                 for ev, acts in events]) for el, events in g.actions]
    for s in g.slides:
        entries = []
        for en in s.entries:
            props = [(k, g.string(v) if _is_string(k) else v) for k, v in en.props]
            refs = []
            for r in en.tracks:
                if r >> 24:
                    refs.append((r & 0x00FF0000, ("action", r & 0xFFFF)))
                else:
                    refs.append((r & 0xFFFF0000, spec.tracks[r & 0xFFFF]))
            entries.append((nodes[en.element], en.master, props, refs))
        spec.slides.append(SlideSpec(nodes[s.component], s.name, s.mode, s.endtime, entries, s.c, s.raw_name))
    for el, evs in g.contracts:
        if g.elements[el].cls != C_CONTRACT:
            raise SceneError(f"contract list names element {el}, class {g.elements[el].cls}")
        nodes[el].events = [g.string(i) for i in evs]
    spec.counts = {0x6C: g.counts[0x6C]}
    spec.section_b = g.section_b
    return spec


def slide_members(component):
    """The elements a component's slides list: the component, then its subtree in pre-order, a sub-component
    included but not entered."""
    out = [component]

    def rec(n):
        for c in n.children:
            out.append(c)
            if c.kind != "component":
                rec(c)
    rec(component)
    return out


# ----------------------------------------------------------------------------------------------
# Building new scenes (DashBuilder).  The fixed parts are FM4's own values [V: the same in every FM4 scene
# unless noted]; nothing is read from FM4's files.

def _keys(spec):
    """'name:type ...' or '0xKEY' tokens -> [u32 key]"""
    out = []
    for tok in spec.split():
        if tok.startswith("0x"):
            out.append(int(tok, 16))
        else:
            n, t = tok.rsplit(":", 1)
            out.append(prop_key(n, int(t, 16)))
    return out


# the UIContract's variables in FM4's order (198 of FM4's 390 scenes have exactly these 94 keys; older designs
# leave out the geared-rpm, external-temperature and G-acceleration pairs, the LFA adds the tach memory)
UI_KEYS = _keys("""endtime:1 timeoffset:1 AKCustomObjType:15 0xa73f25fb _AKContractClass:15
BOOLEAN_ANALOG_SPEED_EXISTS:14 CONTROL_PROGRESS_BAR_SPEED:15 BOOLEAN_TEXT_SPEED_EXISTS:14 TEXT_SPEED:15
LONG_MAX_SPEED:11 BOOLEAN_ODOMETER_EXISTS:14 TEXT_ODOMETER:15 BOOLEAN_TRIPMETER_EXISTS:14 TEXT_TRIPMETER:15
LIST_SPEED_UNIT:11 BOOLEAN_ANALOG_GEARED_RPM_TACH_EXISTS:14 CONTROL_GEARED_RPM_PROGRESS_BAR:15
BOOLEAN_ANALOG_TACH_EXISTS:14 CONTROL_PROGRESS_BAR_TACH:15 BOOLEAN_TEXT_TACH_EXISTS:14 TEXT_TACH:15 LONG_MAX_TACH:11
LIST_TACH_UNIT:11 BOOLEAN_PROGRESS_BAR_GEAR_EXISTS:14 CONTROL_PROGRESS_BAR_GEAR:15 BOOLEAN_TEXT_GEAR_EXISTS:14
TEXT_GEAR:15 LONG_MIN_GEAR:11 LONG_MAX_GEAR:11 BOOLEAN_ANALOG_FUEL_EXISTS:14 CONTROL_PROGRESS_BAR_FUEL:15
BOOLEAN_TEXT_FUEL_EXISTS:14 TEXT_FUEL:15 FLOAT_MAX_FUEL:13 BOOLEAN_ANALOG_BOOST_EXISTS:14
CONTROL_PROGRESS_BAR_BOOST:15 BOOLEAN_TEXT_BOOST_EXISTS:14 TEXT_BOOST:15 FLOAT_MIN_BOOST:13 FLOAT_MAX_BOOST:13
LIST_BOOST_UNIT:11 BOOLEAN_TEXT_CURRENT_LAP_TIME_EXISTS:14 TEXT_CURRENT_LAP_TIME:15 BOOLEAN_TEXT_LAST_LAP_TIME_EXISTS:14
TEXT_LAST_LAP_TIME:15 BOOLEAN_TEXT_BEST_LAP_TIME_EXISTS:14 TEXT_BEST_LAP_TIME:15 BOOLEAN_TEXT_RACE_POSITION_EXISTS:14
TEXT_RACE_POSITION:15 TEXT_MAX_RACE_POSITION:15 BOOLEAN_TEXT_CURRENT_LAP_EXISTS:14 TEXT_CURRENT_LAP:15
TEXT_MAX_LAPS:15 BOOLEAN_ABS_EXISTS:14 CONTROL_COCKPIT_LIGHT_ABS:15 BOOLEAN_STM_EXISTS:14
CONTROL_COCKPIT_LIGHT_STM:15 BOOLEAN_TCS_EXISTS:14 CONTROL_COCKPIT_LIGHT_TCS:15 BOOLEAN_SHIFT_EXISTS:14
CONTROL_SHIFT_LIGHTS:15 BOOLEAN_CLOCK_EXISTS:14 TEXT_CLOCK:15 BOOLEAN_ANALOG_OIL_PRESSURE_EXISTS:14
CONTROL_PROGRESS_BAR_OIL_PRESSURE:15 BOOLEAN_TEXT_OIL_PRESSURE_EXISTS:14 TEXT_OIL_PRESSURE:15
FLOAT_MIN_OIL_PRESSURE:13 FLOAT_MAX_OIL_PRESSURE:13 BOOLEAN_ANALOG_OIL_TEMP_EXISTS:14
CONTROL_PROGRESS_BAR_OIL_TEMP:15 BOOLEAN_TEXT_OIL_TEMP_EXISTS:14 TEXT_OIL_TEMP:15 FLOAT_MIN_OIL_TEMP:13
FLOAT_MAX_OIL_TEMP:13 0x8cc7b9ae BOOLEAN_ANALOG_WATER_TEMP_EXISTS:14 CONTROL_PROGRESS_BAR_WATER_TEMP:15
BOOLEAN_TEXT_WATER_TEMP_EXISTS:14 TEXT_WATER_TEMP:15 FLOAT_MIN_WATER_TEMP:13 FLOAT_MAX_WATER_TEMP:13 0x89d42193
0xa775a5df 0xa9e4b312 BOOLEAN_TEXT_EXTERNAL_TEMP_EXISTS:14 TEXT_EXTERNAL_TEMP:15 LIST_EXTERNAL_TEMP_UNITS:11
BOOLEAN_ANALOG_G_ACCEL_X_EXISTS:14 BOOLEAN_ANALOG_G_ACCEL_Y_EXISTS:14 CONTROL_PROGRESS_BAR_G_ACCEL_X:15
CONTROL_PROGRESS_BAR_G_ACCEL_Y:15 BOOLEAN_TEXT_G_ACCEL_EXISTS:14 TEXT_G_ACCEL:15""")
UNBOUND = "Scene.UIContract"
TACH_MEMORY_KEYS = {"BOOLEAN_ANALOG_TACH_MEMORY_EXISTS": 0xA523363B, "CONTROL_PROGRESS_BAR_TACH_MEMORY": 0xAA63A72E}
K_ENDTIME, K_TIMEOFFSET = prop_key("endtime", T_INT), prop_key("timeoffset", T_INT)
K_OBJTYPE, K_CLASS = prop_key("AKCustomObjType", 0x15), prop_key("_AKContractClass", 0x15)
LAYER_PROPS = [(K_ENDTIME, 10000), (K_TIMEOFFSET, 0), (prop_key("transparent", T_BOOL), 0)]
LIGHT_PROPS = [(0x1979AD1A, 0), (0x196EAA65, 0), (0x1969A92A, 0), (0x1A41EBC3, 0x437F0000), (0x1A36E90E, 0x437F0000),
               (0x1A31E7D3, 0x437F0000)]
# 389 of 390 cameras (the other has position.y -26)
CAMERA_PROPS = [(0x1B7EF699, 0x47C35000), (0x1C68FF28, 0x41200000), (0x083BF5F8, 0x2710), (0x1EA8C637, 0),
                (0x1E9DC382, 0), (0x1E98C247, 0), (0x1E97C208, 0), (0x249AB91F, 0), (0x18609327, 0x459C4000),
                (0x0B4179DF, 0), (0x1C7C861A, 0), (0x0DE4F468, 2), (0x18D60213, 0x42700000), (0x255BB8E3, 0),
                (0x1FC50A18, 0), (0x1FC60A57, 0), (0x1FC70A96, 0), (0x0C1A90B0, 0), (0x2244BB70, 1), (0x1F811834, 0),
                (0x1F821873, 0), (0x1F8318B2, 0), (0x1A7C230D, 0), (0x1A7D234C, 0), (0x1A7E238B, 0xC4160000),
                (0x1B972110, 0), (0x1B98214F, 0), (0x1B99218E, 0), (0x0C2455BC, 2), (0x1A39EE18, 0), (0x1A3AEE57, 0),
                (0x1A3BEE96, 0), (0x0BCE5F70, 4), (0x1D1A161B, 0), (0x1D1B165A, 0), (0x1D1C1699, 0),
                (0x1C65440C, 0x3F800000), (0x1C66444B, 0x3F800000), (0x1C67448A, 0x3F800000), (0x2793DEB3, 0),
                (0x0CFDD4C0, 0)]
LIGHT_FBF = bytes.fromhex("00000003" + "3f800000" * 8 + "00000000" * 6 + "80000000" * 3 + "3f800000" + "00000000" * 7)
CAMERA_FBF = (1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 600.0, 1.0)
LAYER_FBF = (0.0, 0.0, 0.0, 0.0, 1.0, 1.0)
# contract objects of driven components: name hash, class, the key of their "parent" string
CONTRACT_OBJ = {"PROGRESS_BAR": (0x20B25330, 0xAE9496FF), "SHIFT_LIGHTS": (0xAE4BB809, 0xAA62CD6E)}
SHIFT_MASTER_END = 10000                  # the end time of a shift light component and of its Master Slide
MATERIAL_MID = bytes(28) + struct.pack(">fI", 1.0, 0)
GREY_502 = (0.501961, 0.501961, 0.501961, 1.0)
# a text's 48 properties in FM4's order (key, value); fields the builder sets are named below
TEXT_KEYS = [0x1E90CCE0, 0x1E85CA2B, 0x1E80C8F0, 0x1E7FC8B1, 0x1C79AF8E, 0x196B7105, 0x083BF5F8, 0x2B412331,
             0x08BA002A, 0x1C5B3CC4, 0x1D6A6BDA, 0x1991C315, 0x0C1A90B0, 0x1F811834, 0x1F821873, 0x1F8318B2,
             0x1A7C230D, 0x1A7D234C, 0x1A7E238B, 0x1B972110, 0x1B98214F, 0x1B99218E, 0x0C2455BC, 0x0F567B85,
             0x1A39EE18, 0x1A3AEE57, 0x1A3BEE96, 0x0BCE5F70, 0x1D1A161B, 0x1D1B165A, 0x1D1C1699, 0x1C65440C,
             0x1C66444B, 0x1C67448A, 0x1CF2C81F, 0x1CE9F186, 0x1CDEEED1, 0x1CD9ED96, 0x1CD8ED57, 0x29124062,
             0x0A40ADD9, 0x2793DEB3, 0x0CFDD4C0, 0x1EA25049, 0x2243BACB, 0x0F759C8C, 0x18E8B8E2, 0x2134B04C]
TEXT_DEFAULTS = {0x1E7FC8B1: 0x437F0000, 0x1C79AF8E: 0x3E800000, 0x196B7105: 0x3E800000, 0x083BF5F8: 10000,
                 0x1991C315: 0x42C80000, 0x0C2455BC: 1, 0x0F567B85: 2, 0x0BCE5F70: 4, 0x1C65440C: 0x3F800000,
                 0x1C66444B: 0x3F800000, 0x1C67448A: 0x3F800000, 0x1CD8ED57: 0x437F0000, 0x0F759C8C: 1,
                 0x2134B04C: 1}
FONTS = {"dg1": "dg1_arial bold", "dg2": "dg2_lcd bold", "dg3": "dg3_moire bold", "dg4": "dg4_pf_ronda_seven",
         "dg5": "dg5_quartzms"}
# The dash fonts' metrics: hhea ascent, descent, line gap, cap height, units per em.  FM4's
# media\UI\Fonts.zip dgN_vector_aa.dt and FM2023's media\base\ui\fonts.zip DGn_*.vfont hold the same values [V].
FONT_METRICS = {"dg1": (1854, 434, 67, 1466, 2048), "dg2": (851, 51, 149, 800, 1000),
                "dg3": (1966, 512, 0, 1489, 2048), "dg4": (1375, 250, 43, 875, 1000),
                "dg5": (2181, 283, 0, 1434, 2048)}
# How FM4 draws a text (the glyph draws' constants in an F10 of a built scene):
# the em is the size (fraction dropped) x 4/3 canvas units [V: 4 texts, sizes 22.667 / 32 / 58.667 / 80 drew with
# ems 29.33 / 42.67 / 77.33 / 106.67]; vertalign 1 puts the baseline (ascent - h / 2) below the anchor, h = the
# line's ascent + descent but at most 72 units [V: the 4 texts to 0.1 unit; I: the 72 cap - both dg3 texts, 93.6
# and 129 units tall, centred as 72]; horzalign aligns the advance widths at the anchor [V].
TEXT_EM = 4.0 / 3.0
TEXT_MIDDLE_MAX = 72.0


def font_key(font):
    """'dg3_moire bold' / 'dg3' -> 'dg3' (dg1 for a font outside the dash set)."""
    k = (font or "").strip().lower()[:3]
    return k if k in FONT_METRICS else "dg1"


def text_em(size):
    """A text's em in canvas units (FM4 drops the size's fraction)."""
    return int(size) * TEXT_EM


def text_baseline(font, size):
    """Canvas units from a vertalign-1 text's anchor down to its baseline."""
    asc, desc, _, _, upm = FONT_METRICS[font_key(font)]
    em = text_em(size)
    return asc / upm * em - min((asc + desc) / upm * em, TEXT_MIDDLE_MAX) / 2.0


def standard_rect():
    """FM4's rectangle mesh: 3 x 3 vertices front (normal +z) and back (-z), -50..50, uv 0..1 [V: 7,832 of FM4's
    7,899 meshes are byte-for-byte this one]."""
    verts = bytearray()
    for nz in (1.0, -1.0):
        for i in range(3):
            for j in range(3):
                verts += struct.pack(">8f", -50.0 + 50 * i, -50.0 + 50 * j, 0.0, 0.0, 0.0, nz, 0.5 * i, 0.5 * j)
    idx = []
    for base, flip in ((0, False), (9, True)):
        for i in range(2):
            for j in range(2):
                a, b, c, d = base + 3 * i + j, base + 3 * i + j + 1, base + 3 * (i + 1) + j, base + 3 * (i + 1) + j + 1
                if not flip:
                    idx += [a, d, b, a, c, d]
                else:
                    idx += [a, b, d, a, d, c]
    return Mesh(bytes(verts), [struct.pack(f">{len(idx)}H", *idx)], (-50.0, -50.0, 0.0, 0.0), (50.0, 50.0, 0.0, 0.0))


VEC = {"position": ("x", "y", "z"), "rotation": ("x", "y", "z"), "scale": ("x", "y", "z"), "pivot": ("x", "y", "z"),
       "diffuse": ("r", "g", "b")}


def linear_keys(points, last_handle=-1.0):
    """[(t ms, value)] -> track keys with straight segments (handles at 1/3 and 2/3, FM4's -1 on the last)."""
    out = []
    for i, (t, v) in enumerate(points):
        if i + 1 < len(points):
            d = points[i + 1][1] - v
            out.append((int(round(t)), float(v), 0.0, v + d / 3.0, 0.0, v + 2.0 * d / 3.0))
        else:
            out.append((int(round(t)), float(v), 0.0, last_handle, 0.0, last_handle))
    return out


class DashBuilder:
    """A new dash scene for car `media`: the scene, its UIContract, the layer, light and camera, then the caller's
    groups, components, rectangles (plain or textured), texts, bindings and keyframe tracks.

    Coordinates: canvas units, origin at the centre, y up (section 6 of the doc); z: more negative = in front.
    A rectangle's position is its centre; `pivot` is the point it turns / scales about, relative to the centre in
    unscaled units (FM4's pivot: world = position + R * S * (v - pivot))."""

    def __init__(self, media, width=1280, height=720):
        self.media = media
        self.textures = OrderedDict()           # name (lower) -> (w, h, rgba)
        self.root = Node("scene", "Scene", flags=5, mode=2, endtime=10000,
                         bsg=BsgNode(0, 0, 0, flags=b"\xff\x04\x01\x00"), fbf=FbfObject(K_GROUP, 0, "Scene"))
        ui_props = []
        for k in UI_KEYS:
            t = k >> 27
            if k == K_ENDTIME:
                v = 10000
            elif k == K_OBJTYPE:
                v = "contract"
            elif k == K_CLASS:
                v = "UIContract"
            elif k == 0xA73F25FB:
                v = 1
            elif t & 7 == T_STRING:
                v = UNBOUND
            else:
                v = 0
            ui_props.append((k, v))
        self.ui = Node("contract", "UIContract", props=ui_props)
        self.layer = Node("layer", "Layer", props=list(LAYER_PROPS), bsg=BsgNode(0, 0, 0, flags=b"\x00\x04\x01\x00"),
                          fbf=FbfObject(K_LAYER, 0, "Layer", values=list(LAYER_FBF)))
        light = Node("light", "Light", props=list(LIGHT_PROPS), bsg=BsgNode(0, 0, 0, rot=(-0.0, -0.0, 0.0)),
                     fbf=FbfObject(K_LIGHT, 0, "Light", raw=LIGHT_FBF))
        camera = Node("camera", "Camera", props=list(CAMERA_PROPS),
                      bsg=BsgNode(0, 0, 0, pos=(0.0, 0.0, -600.0), rot=(-0.0, -0.0, 0.0)),
                      fbf=FbfObject(K_CAMERA, 0, "Camera", values=list(CAMERA_FBF)))
        self.layer.children = [light, camera]
        self.root.children = [self.ui, self.layer]
        self.width, self.height = width, height
        self.tracks = []                      # TrackSpec
        self.components = []                  # (node, progress_end)
        self.flash = {}                       # id(shift light component) -> the end of its FLASH slide, ms
        self.animated = {}                    # id(node) -> set of vector bases
        self.ids = 2                          # next id: FM4 numbers the scene 1, the layer 2 ...
        self.priority = 0

    # -- tree ------------------------------------------------------------------------------------
    def _bsg(self, pos=(0.0, 0.0, 0.0), rot=0.0, scale=(1.0, 1.0), pivot=(0.0, 0.0), opacity=100.0):
        return BsgNode(0, 0, 0, pos=tuple(float(v) for v in pos), rot=(-0.0, -0.0, float(rot)),
                       scale=(float(scale[0]), float(scale[1]), 1.0), pivot=(float(pivot[0]), float(pivot[1]), 0.0),
                       opacity=opacity / 100.0)

    def group(self, parent, name, pos=(0.0, 0.0, 0.0)):
        n = Node("group", name, bsg=self._bsg(pos), fbf=FbfObject(K_GROUP, 0, name))
        parent.children.append(n)
        return n

    def component(self, parent, name, progress_end=1000, kind="PROGRESS_BAR", pos=(0.0, 0.0, 0.0)):
        """A component driven by a CONTROL_* contract variable through its PROGRESS slide (0..progress_end ms)."""
        nh, parent_key = CONTRACT_OBJ[kind]
        con = Node("contract", kind, namehash=nh,
                   props=[(K_ENDTIME, progress_end), (K_TIMEOFFSET, 0), (K_OBJTYPE, "contract"), (0xA73F25FB, 1),
                          (K_CLASS, kind), (parent_key, "parent")])
        n = Node("component", name, children=[con], flags=5, mode=2, endtime=progress_end, bsg=self._bsg(pos),
                 fbf=FbfObject(K_GROUP, 0, name))
        parent.children.append(n)
        self.components.append((n, progress_end))
        return n

    def shift_lights(self, parent, name, progress_end=1000, flash_end=600, pos=(0.0, 0.0, 0.0)):
        """A SHIFT_LIGHTS component for CONTROL_SHIFT_LIGHTS.  Its PROGRESS slide is the fill:
        time 0 a standing engine, progress_end 90 % of the car's maximum engine speed.  Above that FM4 plays the FLASH
        slide (0..flash_end ms, over and over) and goes back to PROGRESS below it.  animate() keys one or the other
        (slide=).  As in all 118 of FM4's scenes with shift lights: play mode 3, three slides."""
        nh, parent_key = CONTRACT_OBJ["SHIFT_LIGHTS"]
        end = SHIFT_MASTER_END
        con = Node("contract", "SHIFT_LIGHTS", namehash=nh,
                   props=[(K_ENDTIME, end), (K_OBJTYPE, "contract"), (0xA73F25FB, 1), (K_CLASS, "SHIFT_LIGHTS"),
                          (parent_key, "parent")])
        n = Node("component", name, children=[con], flags=5, mode=3, endtime=end, bsg=self._bsg(pos),
                 fbf=FbfObject(K_GROUP, 0, name))
        parent.children.append(n)
        self.components.append((n, progress_end))
        self.flash[id(n)] = flash_end
        return n

    def rect(self, parent, name, centre, size, z=0.0, colour=(255, 255, 255), opacity=100.0, texture=None,
             rotation=0.0, pivot=(0.0, 0.0), wrap=(0, 0)):
        """A rectangle w x h canvas units centred at `centre` (x, y), turned by `rotation` (radians, positive =
        counter-clockwise) about `pivot` (canvas units from the centre).  colour 0..255; texture: a name added
        with add_texture (the material is then white, the picture's alpha blends)."""
        w, h = size
        sx, sy = w / 100.0, h / 100.0
        piv = (pivot[0] / sx if sx else 0.0, pivot[1] / sy if sy else 0.0)
        pos = (centre[0] + pivot[0], centre[1] + pivot[1], z)
        col = (1.0, 1.0, 1.0, 1.0) if texture else (colour[0] / 255.0, colour[1] / 255.0, colour[2] / 255.0, 1.0)
        mat = Node("material", "Material51",
                   fbf=FbfObject(K_MATERIAL, 0, "Material51", colour=col, colour2=GREY_502, mid=MATERIAL_MID,
                                 owner=0, index=0, tail=MATERIAL_TAIL))
        if texture:
            tex = texture.upper()
            path = f"GAME:\\MEDIA\\CARS\\{self.media.upper()}\\DIGITALGAUGE\\{tex}.TGA"
            img = Node("image", f"{tex}.TGA", namehash=name_hash(tex),
                       fbf=FbfObject(K_IMAGE, 0, f"{tex}.TGA", material=0, path=path.encode("latin-1"),
                                     transform=IMAGE_TRANSFORM, c3=(4, 2, 1), wrap=tuple(wrap)))
            mat.children.append(img)
        m = Node("model", name, children=[mat], bsg=self._bsg(pos, rotation, (sx, sy), piv, opacity),
                 fbf=FbfObject(K_MODEL, 0, name, mesh=0, value=1.0), mesh=standard_rect())
        m.colour = colour
        parent.children.append(m)
        return m

    def text(self, parent, name, pos, size, font="dg1", halign=2, colour=(255, 255, 255), z=0.0, scale=(1.0, 1.0),
             sample="0", opacity=100.0, default=""):
        """A text line anchored at pos (x, y): halign 0 left / 1 centre / 2 right of x, its baseline
        text_baseline(font, size) below y; size: FM4's text size in points (rounded to a whole one: the em is
        size x 4/3 canvas units); font dg1..dg5 or a full FM4 font name.  default: the .fbf node's default text
        (FM4's own scenes leave it empty)."""
        size = int(round(size))
        fname = FONTS.get(font, font)
        self.priority += 1
        vals = dict(TEXT_DEFAULTS)
        vals.update({0x2B412331: fname, 0x08BA002A: halign, 0x1991C315: f2u(opacity),
                     0x1A7C230D: f2u(pos[0]), 0x1A7D234C: f2u(pos[1]), 0x1A7E238B: f2u(z),
                     0x0C2455BC: self.priority, 0x1C65440C: f2u(scale[0]), 0x1C66444B: f2u(scale[1]),
                     0x1CF2C81F: f2u(float(size)), 0x1CE9F186: f2u(float(colour[0])),
                     0x1CDEEED1: f2u(float(colour[1])), 0x1CD9ED96: f2u(float(colour[2])), 0x29124062: sample})
        props = [(k, vals.get(k, 0)) for k in TEXT_KEYS]
        fo = FbfObject(K_TEXT, 0, name, u0=0, default=default.encode("latin-1"), loc=b"", boxwidth=0.25, boxheight=0.25,
                       font=fname.encode("latin-1"), size=int(round(size)), horzalign=halign, vertalign=1,
                       renderstyle=2, leading=0.0, tracking=0.0, g3=0.0, g4=0.0, wordwrap=1, b2=0)
        n = Node("text", name, props=props, bsg=self._bsg((pos[0], pos[1], z), 0.0, scale, opacity=opacity),
                 fbf=fo)
        n.bsg.textured = 1
        parent.children.append(n)
        return n

    def add_texture(self, name, w, h, rgba):
        self.textures[name.lower()] = (w, h, rgba)

    # -- contract ----------------------------------------------------------------------------------
    def path(self, node):
        """The UIContract path of a node: parent.Layer.<groups>.<name>"""
        chain = []

        def find(n, trail):
            if n is node:
                chain.extend(trail + [n])
                return True
            return any(find(c, trail + [n]) for c in n.children)
        if not find(self.layer, []):
            raise SceneError(f"{node.name} is not under the layer")
        # a path part finds the first child of that name [I: anark.check_built resolves paths so]: an element on
        # the path that has an earlier sibling of the same name is renamed
        for parent, n in zip(chain, chain[1:]):
            earlier = {c.namehash for c in parent.children[:parent.children.index(n)]}
            if n.namehash in earlier:
                k, base = 2, n.name
                names = {c.name for c in parent.children}
                while f"{base}_{k}" in names:
                    k += 1
                n.name = f"{base}_{k}"
                if n.fbf is not None:
                    n.fbf.name = n.name
        return ".".join(["parent"] + [n.name for n in chain])

    def set(self, var, value):
        if var in TACH_MEMORY_KEYS and not any(k == TACH_MEMORY_KEYS[var] for k, _ in self.ui.props):
            # the LFA's pair, after FM4's list (the only FM4 scene with a peak-rpm needle)
            self.ui.props += [(TACH_MEMORY_KEYS["BOOLEAN_ANALOG_TACH_MEMORY_EXISTS"], 0),
                              (TACH_MEMORY_KEYS["CONTROL_PROGRESS_BAR_TACH_MEMORY"], UNBOUND)]
        key = None
        for i, (k, v) in enumerate(self.ui.props):
            if k & KEY_MASK == name_hash(var) & KEY_MASK:
                self.ui.props[i] = (k, value)
                key = k
        if key is None:
            raise SceneError(f"no contract variable {var}")

    def bind(self, var, node, exists=None):
        """Bind TEXT_* / CONTROL_* to a node and set its BOOLEAN_*_EXISTS (given, or derived from the name)."""
        self.set(var, self.path(node))
        if exists is None:
            exists = {"TEXT_ODOMETER": "BOOLEAN_ODOMETER_EXISTS", "TEXT_TRIPMETER": "BOOLEAN_TRIPMETER_EXISTS",
                      "CONTROL_PROGRESS_BAR_GEAR": "BOOLEAN_PROGRESS_BAR_GEAR_EXISTS",
                      "CONTROL_COCKPIT_LIGHT_ABS": "BOOLEAN_ABS_EXISTS", "CONTROL_COCKPIT_LIGHT_STM": "BOOLEAN_STM_EXISTS",
                      "CONTROL_COCKPIT_LIGHT_TCS": "BOOLEAN_TCS_EXISTS",
                      "TEXT_CLOCK": "BOOLEAN_CLOCK_EXISTS", "CONTROL_SHIFT_LIGHTS": "BOOLEAN_SHIFT_EXISTS",
                      "TEXT_MAX_RACE_POSITION": None, "TEXT_MAX_LAPS": None}.get(var, "")
            if exists == "":
                if var.startswith("TEXT_"):
                    exists = "BOOLEAN_TEXT_" + var[5:] + "_EXISTS"
                elif var.startswith("CONTROL_PROGRESS_BAR_"):
                    exists = "BOOLEAN_ANALOG_" + var[len("CONTROL_PROGRESS_BAR_"):] + "_EXISTS"
                else:
                    exists = None
        if exists:
            self.set(exists, 1)

    # -- animation ---------------------------------------------------------------------------------
    def animate(self, component, node, prop, points, slide="PROGRESS"):
        """Keyframes on `node` inside `component`, played over its PROGRESS slide, or over its FLASH slide (a
        shift_lights component's; opacity only, and the node's PROGRESS keys come first).  prop: 'rotation' (radians,
        about z), 'position' / 'scale' ((x, y) pairs; z kept), 'opacity' (0..100), 'diffuse' ((r, g, b) 0..255,
        on the node's material).  points: [(t ms, value)], times rising; repeat a time + 1 for a step."""
        if slide != "PROGRESS" and (slide != "FLASH" or id(component) not in self.flash):
            raise SceneError(f"{component.name} has no slide {slide}")
        if id(component) in self.flash and prop != "opacity":
            raise SceneError("shift lights: only opacity is animated")
        if slide == "FLASH" and prop not in self.animated.get(id(node), ()):
            raise SceneError(f"{node.name}: FLASH keys before its PROGRESS keys")
        target = node.children[0] if prop == "diffuse" else node
        b = node.bsg
        if prop == "rotation":
            comps = [[(t, 0.0) for t, _ in points], [(t, 0.0) for t, _ in points], [(t, v) for t, v in points]]
            names = ("rotation.x", "rotation.y", "rotation.z")
            last = math.radians(-1.0)
        elif prop in ("position", "scale", "pivot"):
            z = {"position": b.pos[2], "scale": 1.0, "pivot": 0.0}[prop]
            comps = [[(t, v[0]) for t, v in points], [(t, v[1]) for t, v in points], [(t, z) for t, _ in points]]
            names = tuple(f"{prop}.{c}" for c in "xyz")
            last = -1.0
        elif prop == "opacity":
            comps = [[(t, v) for t, v in points]]
            names = ("opacity",)
            last = -1.0
        elif prop == "diffuse":
            comps = [[(t, v[k]) for t, v in points] for k in range(3)]
            names = ("diffuse.r", "diffuse.g", "diffuse.b")
            last = -1.0
        else:
            raise SceneError(f"cannot animate {prop}")
        for nm, pts in zip(names, comps):
            self.tracks.append(TrackSpec(target, prop_key(nm, T_ANY), linear_keys(pts, last)))
            self.tracks[-1].component = component
            self.tracks[-1].slide = slide
        if slide == "FLASH":                  # the start values stay those of PROGRESS
            return
        self.animated.setdefault(id(target), set()).add(prop)
        # the start values: what the scene shows before the game first sets the value
        v0 = points[0][1]
        if prop == "rotation":
            b.rot = (b.rot[0], b.rot[1], float(v0))
        elif prop == "position":
            b.pos = (float(v0[0]), float(v0[1]), b.pos[2])
        elif prop == "scale":
            b.scale = (float(v0[0]), float(v0[1]), b.scale[2])
        elif prop == "pivot":
            b.pivot = (float(v0[0]), float(v0[1]), 0.0)
        elif prop == "opacity":
            b.opacity = v0 / 100.0
        elif prop == "diffuse":
            target.fbf.colour = (v0[0] / 255.0, v0[1] / 255.0, v0[2] / 255.0, 1.0)

    # -- output ------------------------------------------------------------------------------------
    def _member_props(self):
        """FM4's element properties for members of driven components: endtime (and timeoffset on groups), and the
        master values of every transform an animation touches (bsg and bgf agree)."""
        for comp, end in self.components:
            if id(comp) in self.flash:
                end = SHIFT_MASTER_END
            for n in slide_members(comp)[1:]:
                if n.kind == "contract" or n.kind == "component":
                    continue
                props = [(K_ENDTIME, end)]
                if n.kind == "group" and id(comp) not in self.flash:
                    props.append((K_TIMEOFFSET, 0))
                anim = self.animated.get(id(n), set())
                b = n.bsg
                if n.kind == "material":
                    if "diffuse" in anim:
                        c = n.fbf.colour
                        props += [(prop_key(f"diffuse.{k}", T_FLOAT), f2u(round(c[i] * 255.0))) for i, k in enumerate("rgb")]
                        props.append((prop_key("diffuse.a", T_FLOAT), f2u(255.0)))
                elif id(comp) in self.flash:   # opacity is all that moves
                    if anim:
                        props.append((prop_key("opacity", T_FLOAT), f2u(b.opacity * 100.0)))
                elif anim and b is not None:
                    if "opacity" in anim:
                        props.append((prop_key("opacity", T_FLOAT), f2u(b.opacity * 100.0)))
                    for base, vals in (("pivot", b.pivot), ("position", b.pos), ("rotation", b.rot), ("scale", b.scale)):
                        props += [(prop_key(f"{base}.{c}", T_FLOAT), f2u(v)) for c, v in zip("xyz", vals)]
                if n.kind != "text":
                    n.props = sorted(props, key=lambda kv: _prop_order(kv[0]))

    def build_spec(self):
        self._member_props()
        # ids in pre-order (contract objects 0); FM4 gives a model 3 ids, a material and an image 1
        nid = 1
        for n in self.root.walk():
            if n.kind == "contract":
                continue
            n.id = nid
            nid += {"model": 3, "layer": 2, "light": 2}.get(n.kind, 1)
        for n in self.root.walk():
            if n.kind == "model":
                n.bsg.textured = 1 if n.children[0].children else 0
                n.bsg.bmin, n.bsg.bmax = n.mesh.bmin[:3], n.mesh.bmax[:3]
        spec = Spec(self.root, tracks=self.tracks, width=self.width, height=self.height)
        members = slide_members(self.root)
        spec.slides.append(SlideSpec(self.root, "Master Slide", 0, 10000, [(m, 0, [], []) for m in members]))
        spec.slides.append(SlideSpec(self.root, "Slide1", 0, 10000, [(m, 1, [], []) for m in members]))
        for comp, end in self.components:
            members = slide_members(comp)
            mine = [t for t in self.tracks if t.component is comp]
            if id(comp) in self.flash:
                spec.slides += self._shift_slides(comp, end, members, mine)
                continue
            for slide, flag in (("Master Slide", 0), ("PROGRESS", 1)):
                entries = []
                for m in members:
                    refs = [(flag << 16, t) for t in mine if t.node is m]
                    props = [(K_ENDTIME, end)] if flag and m is not comp else []
                    entries.append((m, flag, props, refs))
                spec.slides.append(SlideSpec(comp, slide, 9, end, entries))
        return spec

    def _shift_slides(self, comp, end, members, tracks):
        """Master Slide (every track), PROGRESS and FLASH (their own tracks) of a shift light component.  A moving node's
        entries carry the opacity the slide starts with."""
        opacity = prop_key("opacity", T_FLOAT)
        out = []
        for slide, flag, mode, stop in (("Master Slide", 0, 9, SHIFT_MASTER_END), ("PROGRESS", 1, 9, end),
                                        ("FLASH", 1, 0, self.flash[id(comp)])):
            entries = []
            for m in members:
                mine = [t for t in tracks if t.node is m]
                refs = [(flag << 16, t) for t in mine if not flag or t.slide == slide]
                props = [(K_ENDTIME, stop)] if flag and m is not comp else []
                if mine:
                    first = refs[0][1].keys[0][1] if flag and refs else m.bsg.opacity * 100.0
                    props.append((opacity, f2u(first)))
                entries.append((m, flag, props, refs))
            out.append(SlideSpec(comp, slide, mode, stop, entries))
        return out

    def build(self):
        """{file name (lower case, as in digitalgauge/): bytes}: the scene triplet and the textures."""
        scene = build(self.build_spec())
        files = OrderedDict()
        low = self.media.lower()
        for ext, data in scene.to_files().items():
            files[f"dash_{low}{ext}"] = data
        for name, (w, h, rgba) in self.textures.items():
            files[f"{name}.xds"] = xds_dxt5(rgba, w, h)
        return files


def _prop_order(key):
    """FM4's property order on an element: by name, vector components x y z / r g b a in that order."""
    name = key_name(key)
    base, _, comp = name.partition(".")
    return (base, "xyzrgba".find(comp) if comp else -1)


# ----------------------------------------------------------------------------------------------
# Dash textures: FM4's form [V: every .xds of the LFA's and the Prius's dash] - DXT5 (format 53, endian 8in16),
# power-of-two width and height (not necessarily square), one level, tiled, the packed-mip bit set.  Only sizes of
# 64 texels and up are written (a 16-wide one sits in the packed-mip tail: fm4-car-porting-rules.md).

def resample(rgba, w, h, nw, nh):
    """Bilinear resample of straight-alpha RGBA (premultiplied while filtering): the C (newer_native, FM4ever Setup's
    fm4native) when it is there, the same bytes; else resample_py."""
    try:
        import newer_native
    except ImportError:
        newer_native = None
    if newer_native is not None:
        out = newer_native.resample(rgba, w, h, nw, nh)
        if out is not None:
            if newer_native.CHECK:
                newer_native.check("resample", out, resample_py(rgba, w, h, nw, nh))
            return out
    return resample_py(rgba, w, h, nw, nh)


def resample_py(rgba, w, h, nw, nh):
    """resample in Python (the reference)."""
    src = rgba
    out = bytearray(nw * nh * 4)
    for y in range(nh):
        fy = (y + 0.5) * h / nh - 0.5
        y0 = min(h - 1, max(0, int(math.floor(fy))))
        y1 = min(h - 1, y0 + 1)
        ay = min(1.0, max(0.0, fy - y0))
        for x in range(nw):
            fx = (x + 0.5) * w / nw - 0.5
            x0 = min(w - 1, max(0, int(math.floor(fx))))
            x1 = min(w - 1, x0 + 1)
            ax = min(1.0, max(0.0, fx - x0))
            acc = [0.0, 0.0, 0.0, 0.0]
            for xx, yy, wt in ((x0, y0, (1 - ax) * (1 - ay)), (x1, y0, ax * (1 - ay)), (x0, y1, (1 - ax) * ay),
                               (x1, y1, ax * ay)):
                if wt <= 0.0:
                    continue
                o = (yy * w + xx) * 4
                a = src[o + 3] * wt
                acc[0] += src[o] * a
                acc[1] += src[o + 1] * a
                acc[2] += src[o + 2] * a
                acc[3] += a
            o = (y * nw + x) * 4
            if acc[3] > 1e-6:
                out[o:o + 4] = bytes((min(255, int(acc[0] / acc[3] + 0.5)), min(255, int(acc[1] / acc[3] + 0.5)),
                                      min(255, int(acc[2] / acc[3] + 0.5)), min(255, int(acc[3] + 0.5))))
    return bytes(out)


def pow2_size(w, h, lo=64, hi=1024):
    def p2(v):
        s = lo
        while s < v and s < hi:
            s *= 2
        return s
    return p2(w), p2(h)


def dxt5_blocks_py(pix, nw, nh):
    """The BC3 blocks (row-major) of an nw x nh RGBA picture, model3car's encoder per block (the reference of the
    C, newer_native.dxt5)."""
    sys.path.insert(0, str(HERE))
    import model3car
    wb, hb = nw // 4, nh // 4
    lin = bytearray(wb * hb * 16)
    cache = {}
    for by in range(hb):
        for bx in range(wb):
            px, al = [], []
            for j in range(4):
                o = ((by * 4 + j) * nw + bx * 4) * 4
                for i in range(4):
                    px.append((pix[o + 4 * i], pix[o + 4 * i + 1], pix[o + 4 * i + 2]))
                    al.append(pix[o + 4 * i + 3])
            key = (tuple(px), tuple(al)) if px.count(px[0]) == 16 and al.count(al[0]) == 16 else None
            blk = cache.get(key) if key else None
            if blk is None:
                blk = model3car._bc3_alpha(al) + model3car._bc1_colour(px)
                if key:
                    cache[key] = blk
            lin[(by * wb + bx) * 16:(by * wb + bx + 1) * 16] = blk
    return lin


def xds_dxt5(rgba, w, h):
    """An FM4 dash .xds of an RGBA picture (any size; resampled to power-of-two dimensions, the quad it is drawn on
    gives the shape). The blocks by the C (newer_native, FM4ever Setup's fm4native) when it is there, the same bytes."""
    sys.path.insert(0, str(HERE))
    import xds
    nw, nh = pow2_size(w, h)
    pix = rgba if (nw, nh) == (w, h) else resample(rgba, w, h, nw, nh)
    wb, hb = nw // 4, nh // 4
    try:
        import newer_native
    except ImportError:
        newer_native = None
    lin = newer_native.dxt5(pix, nw, nh) if newer_native is not None else None
    if lin is None:
        lin = dxt5_blocks_py(pix, nw, nh)
    elif newer_native.CHECK:
        newer_native.check("dxt5", lin, dxt5_blocks_py(pix, nw, nh))
    pitch = max(32, xds.align(wb, 32))
    raw = bytearray(xds.align(pitch * xds.align(hb, 32) * 16, 4096))
    xds.tile_into(raw, lin, wb, hb, pitch, 16)
    d0 =0x800000FE | ((xds.align(nw, 32) // 32) << 22)
    d1 = (1 << 6) | 53
    d2 = (nw - 1) | ((nh - 1) << 13)
    header = struct.pack(">7I", 3, 1, 0, 0, 0, 0xFFFF0000, 0xFFFF0000)
    return header + struct.pack(">6I", d0, d1, d2, 0x00000D10, 0, 0x00000A00) + bytes(xds.endian_swap(raw, 1))


# ----------------------------------------------------------------------------------------------
# Corpus: FM4's own scenes (hzdash's readers: disc 1 and the car packages of disc 2 and the downloads)

def fm4_scenes():
    """{media (lower): (name, {ext: bytes}, source)}: disc 1 first, then the packages for cars not on disc 1."""
    sys.path.insert(0, str(HERE))
    import hzdash
    out = {}
    for media, (name, files) in hzdash.disc_scenes(DATA / "extracted" / "disc1").items():
        out[media] = (name, files, "disc 1")
    disc2 = DATA / "extracted" / "disc2" / "content" / "0000000000000000" / "4d530910" / "00000002"
    for media, (name, files) in hzdash.fm4_pack_scenes(disc2, DATA / "dlc").items():
        out.setdefault(media, (name, files, "package"))
    return out


def cmd_roundtrip(args):
    scenes = fm4_scenes()
    bad = 0
    count_diff = Counter()
    sources = Counter(src for _, _, src in scenes.values())
    for media, (name, files, src) in sorted(scenes.items()):
        missing = [e for e in (".bgf", ".bsg", ".fbf") if e not in files]
        if missing:
            print(f"  {name}: no {', '.join(missing)}")
            bad += 1
            continue
        try:
            sc = Scene.parse(files)
            back = sc.to_files()
        except SceneError as e:
            print(f"  {name} ({src}): {e}")
            bad += 1
            continue
        diff = [e for e in back if back[e] != files[e]]
        for f, v in sc.bgf.derived_counts().items():
            if sc.bgf.counts.get(f) != v:
                count_diff[f] += 1
        if diff:
            bad += 1
            print(f"  {name} ({src}): {', '.join(diff)} differ")
        elif args.list:
            print(f"  {name} ({src}): identical")
    print(f"{len(scenes)} scenes ({', '.join(f'{v} {k}' for k, v in sources.items())}), "
          f"{len(scenes) - bad} written back byte-identical (all three files)")
    if count_diff:
        print("header counts not derived: " + ", ".join(f"{f:#x} in {n}" for f, n in sorted(count_diff.items())))
    return 1 if bad or count_diff else 0


def bsg_rule(node):
    """(flags, textured, bounds) the builder gives a node of a new scene."""
    flags = {"scene": b"\xff\x04\x01\x00", "layer": b"\x00\x04\x01\x00"}.get(node.kind, b"\x00\x04\x00\x00")
    textured = 1 if node.kind == "text" or (node.kind == "model" and any(m.children for m in node.children)) else 0
    bounds = (node.mesh.bmin[:3], node.mesh.bmax[:3]) if node.kind == "model" else EMPTY_BOUNDS
    return flags, textured, bounds


def cmd_rebuild(args):
    scenes = fm4_scenes()
    bad = 0
    rules = Counter()
    for media, (name, files, src) in sorted(scenes.items()):
        sc = Scene.parse(files)
        spec = decompose(sc)
        for n in spec.root.walk():
            if n._namehash is not None:
                rules[f"name hash not of the name ({n.kind})"] += 1
            if n.kind in KIND_BSG and n.kind != "scene":
                f, t, b = bsg_rule(n)
                if (n.bsg.flags, n.bsg.textured) != (f, t):
                    rules[f"bsg flags / textured rule ({n.kind})"] += 1
                if (n.bsg.bmin, n.bsg.bmax) != (tuple(b[0]), tuple(b[1])):
                    rules[f"bsg bounds rule ({n.kind})"] += 1
        for s in spec.slides:
            if [e[0] for e in s.entries] != slide_members(s.component):
                rules["slide entries are not the component's members"] += 1
        back = build(spec).to_files()
        diff = [e for e in back if back[e] != files[e]]
        if diff:
            bad += 1
            print(f"  {name} ({src}): {', '.join(diff)} differ")
        elif args.list:
            print(f"  {name} ({src}): identical")
    print(f"{len(scenes)} scenes rebuilt from their element trees, {len(scenes) - bad} byte-identical (all three files)")
    for k, v in sorted(rules.items()):
        print(f"  rule exception: {k}: {v}")
    return 1 if bad else 0


def minimal_scene(media="TST_DASH_00"):
    """A small new scene for the self-test: a textured face, a plain bar, a needle turned by the tach and a speed
    text."""
    b = DashBuilder(media)
    face = bytearray()
    for y in range(64):
        for x in range(96):
            face += bytes((x * 255 // 95, y * 255 // 63, 128, 255 if (x - 48) ** 2 + (y - 32) ** 2 < 900 else 0))
    b.add_texture(f"{media}_face", 96, 64, bytes(face))
    b.rect(b.layer, "Face", (0.0, 0.0), (300.0, 200.0), z=-1.0, texture=f"{media}_face")
    b.rect(b.layer, "Bar", (0.0, -150.0), (400.0, 20.0), z=-1.5, colour=(240, 142, 16))
    tach = b.component(b.layer, "Gauge_Tach", progress_end=1000)
    needle = b.rect(tach, "Needle", (0.0, 60.0), (8.0, 120.0), z=-5.0, colour=(250, 40, 40), pivot=(0.0, -60.0))
    b.animate(tach, needle, "rotation", [(0, math.pi * 0.75), (1000, -math.pi * 0.75)])
    b.bind("CONTROL_PROGRESS_BAR_TACH", tach)
    b.set("LONG_MAX_TACH", 9000)
    text = b.text(b.layer, "TEXT_SPEED", (100.0, 0.0), 48, font="dg3", halign=2, z=-10.0)
    b.bind("TEXT_SPEED", text)
    return b


def shift_scene(media="TST_DASH_01"):
    """A small new scene for the self-test: three shift lights (an unlit and a lit rectangle each) that fill at 70, 80 and
    90 % of the PROGRESS slide and flash together, and a gear text."""
    b = DashBuilder(media)
    lights = b.shift_lights(b.layer, "METER_SHIFT_LIGHTS", progress_end=1000, flash_end=300)
    for i, col in enumerate(((40, 255, 60), (255, 150, 0), (255, 24, 24))):
        g = b.group(lights, f"LIGHT_{i + 1}")
        at = (-100.0 + 100.0 * i, 0.0)
        b.rect(g, "OFF", at, (60.0, 60.0), z=-1.0, colour=tuple(c * 0.06 for c in col))
        on = b.rect(g, "ON", at, (60.0, 60.0), z=-2.0, colour=col)
        t = 700 + 100 * i
        b.animate(lights, on, "opacity", [(t, 0.0), (t + 4, 100.0)])
        b.animate(lights, on, "opacity", [(0, 100.0), (180, 100.0), (184, 0.0)], slide="FLASH")
    b.bind("CONTROL_SHIFT_LIGHTS", lights)
    b.bind("TEXT_GEAR", b.text(b.layer, "TEXT_GEAR", (0.0, -120.0), 80, font="dg5", halign=1, z=-10.0))
    return b


def shift_problems(files, media):
    """What a scene's shift lights lack of FM4's form; [] for a scene without any."""
    low = media.lower()
    spec = decompose(Scene.parse({e: files[f"dash_{low}{e}"] for e in (".bgf", ".bsg", ".fbf")}))
    ui = dict(spec.root.children[0].props)
    key = next(k for k in UI_KEYS if k & KEY_MASK == name_hash("CONTROL_SHIFT_LIGHTS") & KEY_MASK)
    if ui.get(key) in (UNBOUND, "this"):
        return []
    out = []
    node = spec.root
    for part in ui[key].split(".")[1:]:
        node = next((c for c in node.children if c.namehash == name_hash(part)), None)
        if node is None:
            return [f"CONTROL_SHIFT_LIGHTS: {ui[key]} does not resolve"]
    con = next((c for c in node.children if c.kind == "contract"), None)
    if node.kind != "component" or con is None or con.namehash != CONTRACT_OBJ["SHIFT_LIGHTS"][0]:
        return [f"{ui[key]} is not a SHIFT_LIGHTS component"]
    slides = {s.name: s for s in spec.slides if s.component is node}
    if list(slides) != ["Master Slide", "PROGRESS", "FLASH"]:
        return [f"shift lights: slides {', '.join(slides)}"]
    refs = {n: {id(t) for e in s.entries for _, t in e[3]} for n, s in slides.items()}
    if not refs["PROGRESS"] or not refs["FLASH"]:
        out.append("shift lights: a slide without keys")
    if refs["PROGRESS"] & refs["FLASH"] or refs["PROGRESS"] | refs["FLASH"] != refs["Master Slide"]:
        out.append("shift lights: the Master Slide's keys are not those of PROGRESS and FLASH")
    for n in ("PROGRESS", "FLASH"):
        last = max((k[0] for e in slides[n].entries for _, t in e[3] for k in t.keys), default=0)
        if last > slides[n].endtime:
            out.append(f"shift lights: {n} ends at {slides[n].endtime} ms, its last key is at {last}")
    return out


def check_built(files, media, defaults=False):
    """Problems of a built dash (the triplet and textures as {name: bytes}): FM4's checks (hzdash), a parse /
    write / rebuild round, the UIContract against FM4's variable list, the textures the .fbf loads.  defaults:
    text nodes may keep a default text (hzdash.check_fm4)."""
    sys.path.insert(0, str(HERE))
    import hzdash
    import xds
    low = media.lower()
    probs = []
    trip = {ext: files.get(f"dash_{low}{ext}") for ext in (".bgf", ".bsg", ".fbf")}
    if any(v is None for v in trip.values()):
        return [f"dash_{low}.* incomplete"]
    for ext in (".fbf", ".bgf"):
        probs += [f"{ext}: {p}" for p in hzdash.check_fm4(f"dash_{low}{ext}", trip[ext], defaults)]
    sc = Scene.parse(trip)
    if sc.to_files() != trip:
        probs.append("does not write back identical")
    if build(decompose(sc)).to_files() != trip:
        probs.append("does not rebuild identical from its tree")
    ui = sc.bgf.elements[1]
    if [k for k, v in ui.props] != UI_KEYS:
        probs.append("UIContract keys differ from FM4's list")
    for k, v in ui.props:
        if (k >> 27) == 0x15 and sc.bgf.string(v) != UNBOUND:
            path = sc.bgf.string(v).split(".")[1:]
            node, ok = 0, True
            for part in path:
                kids = [i for i, e in enumerate(sc.bgf.elements) if e.parent == node and e.namehash == name_hash(part)]
                if not kids:
                    ok = False
                    break
                node = kids[0]
            if not ok:
                probs.append(f"{key_name(k)}: path {sc.bgf.string(v)} does not resolve")
    probs += shift_problems(files, media)
    for car, tex in hzdash.texture_refs(trip[".fbf"]):
        if car.upper() != media.upper():
            probs.append(f"texture {tex} of another car ({car})")
        data = files.get(f"{tex.lower()}.xds")
        if data is None:
            probs.append(f"texture {tex}.xds missing")
            continue
        x = xds.Xds(data, tex)
        x.check()
        if x.fetch.format != 53 or x.fetch.mip_max != 0:
            probs.append(f"texture {tex}: not one-level DXT5")
    return probs


def cmd_selftest(args):
    rc = 0
    print("round trip:")
    rc |= cmd_roundtrip(argparse.Namespace(list=False))
    print("rebuild from element trees:")
    rc |= cmd_rebuild(argparse.Namespace(list=False))
    for what, make in (("a new scene (builder):", minimal_scene), ("a new scene with shift lights:", shift_scene)):
        print(what)
        b = make()
        files = b.build()
        probs = check_built(files, b.media)
        for p in probs:
            print("  PROBLEM " + p)
        print(f"  {len(files)} files, {sum(len(v) for v in files.values()):,} bytes; " + ("OK" if not probs else "FAILED"))
        if args.out:
            out = Path(args.out)
            out.mkdir(parents=True, exist_ok=True)
            for n, d in files.items():
                (out / n).write_bytes(d)
        rc |= 1 if probs else 0
    bad = sum(1 for media, (_, files, _) in fm4_scenes().items()
              if shift_problems({f"dash_{media}{e}": d for e, d in files.items()}, media))
    print(f"FM4's own scenes looser than the builder's shift light form: {bad} (11 known)")
    return rc


def cmd_dump(args):
    Scene.load(args.scene).dump()
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("dump")
    p.add_argument("scene")
    p = sub.add_parser("roundtrip")
    p.add_argument("--list", action="store_true")
    p = sub.add_parser("rebuild")
    p.add_argument("--list", action="store_true")
    p = sub.add_parser("selftest")
    p.add_argument("--out", help="also write the self-test's new scene into this folder")
    args = ap.parse_args()
    return {"dump": cmd_dump, "roundtrip": cmd_roundtrip, "rebuild": cmd_rebuild, "selftest": cmd_selftest}[args.cmd](args)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except SceneError as e:
        sys.exit(f"anark: {e}")
