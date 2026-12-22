#!/usr/bin/env python3
"""Granny .gr2 files as FM4's car animation loader reads them: a reader for uncompressed files, the curves FM2023's
files use, and a writer for FM4's `car_skeleton_lod05.gr2` / `car_animations_lod05.gr2`.

The layout comes from FM4's own files, read in research (knowledge base
forza\\fm4-granny-animation.md): little-endian, 64-bit pointer slots, 8 sections of which 0 holds the objects and 6 the
type tree, run-time tag 0x80000033.  FM4's are Oodle1-compressed; its loader (`sub_82ACECB8`) copies a type 0 section.

    python -I grannyfile.py dump <file.gr2>     the file's skeletons and animation tracks
"""
import struct
import sys
import zlib

MAGIC = bytes.fromhex("e59b495e6f631f141e13eba990beedc4")
TAG_FM4 = 0x80000033
SECTIONS = 8
HEADER_SIZE = 456
CRC_FROM = 104                 # the CRC covers the file from the section table on

# member kinds of a Granny type (type word of a 44-byte member)
END, INLINE, REF, REF_ARRAY, ARRAY_OF_REFS, VARIANT, _, VARIANT_ARRAY, STRING, TRANSFORM, REAL32 = range(11)
INT8, UINT8, BININT8, NORMUINT8, INT16, UINT16, BININT16, NORMUINT16, INT32, UINT32, REAL16, EMPTY_REF = range(11, 23)
SCALAR = {REAL32: ("f", 4), INT8: ("b", 1), UINT8: ("B", 1), BININT8: ("b", 1), NORMUINT8: ("B", 1), INT16: ("h", 2),
          UINT16: ("H", 2), BININT16: ("h", 2), NORMUINT16: ("H", 2), INT32: ("i", 4), UINT32: ("I", 4),
          REAL16: ("e", 2)}
IDENTITY_TRANSFORM = (0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0)

# The curve formats' numbers (CurveDataHeader.Format) and FM4's table for the packed quaternion curves, pairs of scale
# and offset by selector; the second half is the first negated [V: default.bin file offset 0x1A4E30]
DA_K32F_C32F, DA_IDENTITY, DA_CONSTANT32F, D3_CONSTANT32F, D4_CONSTANT32F = 1, 2, 3, 4, 5
D4N_K16U_C15U, D4N_K8U_C7U, D3I1_K16U_C16U, D3I1_K8U_C8U = 8, 9, 17, 18
D3_K16U_C16U, D3_K8U_C8U = 10, 11
_R2 = 2 ** 0.5
_H = _R2 / 2
QUAT_TABLE = [(_R2, -_H), (_H, -_H / 2), (_H / 2, -_H * 3 / 4), (_H / 2, -_H / 4),
              (_H / 2, _H / 4), (_H / 4, -_H / 4), (_H / 4, -_H / 8), (_H / 4, 0.0)]
QUAT_TABLE += [(-s, -o) for s, o in QUAT_TABLE]


# ---------------------------------------------------------------------------------------------------------------------
# Reading (uncompressed sections)

class File:
    """A gr2 file's sections with its pointers resolved; `tree()` is the root object as nested dicts."""

    def __init__(self, data, sections=None):
        self.data = data
        if data[:16] != MAGIC:
            raise ValueError("not a little-endian 64-bit Granny file")
        (self.version, self.total, self.crc, off, n, self.root_type_sec, self.root_type_off, self.root_sec,
         self.root_off, self.tag) = struct.unpack_from("<10I", data, 32)
        self.headers = [struct.unpack_from("<11I", data, 32 + off + i * 44) for i in range(n)]
        self.sections = []
        self.ptr = {}
        for i, h in enumerate(self.headers):
            comp, doff, size = h[:3]
            if sections is not None:
                self.sections.append(sections[i])
            elif comp != 0 and size:
                raise ValueError(f"section {i}: compression {comp} (only uncompressed files are read here)")
            else:
                self.sections.append(data[doff:doff + size])
            for k in range(h[8]):
                slot, ts, to = struct.unpack_from("<III", data, h[7] + k * 12)
                self.ptr[(i, slot)] = (ts, to)

    def members(self, addr):
        sec, off = addr
        out = []
        while True:
            kind = struct.unpack_from("<I", self.sections[sec], off)[0]
            if kind == END:
                return out
            name = self.ptr.get((sec, off + 4))
            arr = struct.unpack_from("<I", self.sections[sec], off + 20)[0]
            out.append((kind, self.string(name) if name else "", self.ptr.get((sec, off + 12)), arr))
            off += 44

    def string(self, addr):
        d = self.sections[addr[0]]
        return d[addr[1]:d.index(b"\0", addr[1])].decode("latin-1")

    def size_of(self, kind, ref, arr):
        n = max(arr, 1)
        if kind == INLINE:
            return n * sum(self.size_of(k, r, a) for k, _, r, a in self.members(ref))
        return n * {REF: 8, REF_ARRAY: 12, ARRAY_OF_REFS: 12, VARIANT: 16, VARIANT_ARRAY: 20, STRING: 8, TRANSFORM: 68,
                    EMPTY_REF: 8}.get(kind, SCALAR.get(kind, (None, 0))[1])

    def read(self, type_addr, sec, off, stack=()):
        out = {}
        if (type_addr, sec, off) in stack:
            return "<cycle>"
        stack = stack + ((type_addr, sec, off),)
        d = self.sections[sec]
        for kind, name, ref, arr in self.members(type_addr):
            size = self.size_of(kind, ref, arr)
            if kind == INLINE:
                out[name] = self.read(ref, sec, off, stack)
            elif kind == REF:
                p = self.ptr.get((sec, off))
                out[name] = self.read(ref, p[0], p[1], stack) if p else None
            elif kind in (REF_ARRAY, ARRAY_OF_REFS):
                count = struct.unpack_from("<I", d, off)[0]
                p = self.ptr.get((sec, off + 4))
                items = []
                if p:
                    item = 8 if kind == ARRAY_OF_REFS else self.size_of(INLINE, ref, 0)
                    for i in range(count):
                        if kind == REF_ARRAY:
                            items.append(self.read(ref, p[0], p[1] + i * item, stack))
                        else:
                            q = self.ptr.get((p[0], p[1] + i * 8))
                            items.append(self.read(ref, q[0], q[1], stack) if q else None)
                out[name] = items
            elif kind == VARIANT:
                t, v = self.ptr.get((sec, off)), self.ptr.get((sec, off + 8))
                out[name] = dict(self.read(t, v[0], v[1], stack), _type=t) if t and v else None
            elif kind == STRING:
                p = self.ptr.get((sec, off))
                out[name] = self.string(p) if p else None
            elif kind == TRANSFORM:
                out[name] = struct.unpack_from("<I16f", d, off)
            elif kind in SCALAR:
                v = struct.unpack_from("<" + SCALAR[kind][0] * max(arr, 1), d, off)
                out[name] = v if arr else v[0]
            off += size
        return out

    def tree(self):
        return self.read((self.root_type_sec, self.root_type_off), self.root_sec, self.root_off)


def _elements(items, key=None):
    return [it[key or next(iter(it))] for it in items]


def curve_format(curve):
    """(format, degree) of a read curve's dict."""
    head = next(v for k, v in curve.items() if k.startswith("CurveDataHeader"))
    return head["Format"], head["Degree"]


def curve_keys(curve):
    """A read curve as (degree, knots in seconds, controls [tuples]); identity = None."""
    fmt, degree = curve_format(curve)
    if fmt == DA_IDENTITY:
        return None
    if fmt in (D3_CONSTANT32F, D4_CONSTANT32F):
        return 0, [0.0], [tuple(curve["Controls"])]
    if fmt == DA_CONSTANT32F:
        return 0, [0.0], [tuple(_elements(curve["Controls"]))]
    if fmt == DA_K32F_C32F:
        knots, controls = _elements(curve["Knots"]), _elements(curve["Controls"])
        dim = len(controls) // len(knots)
        return degree, knots, [tuple(controls[i * dim:i * dim + dim]) for i in range(len(knots))]
    if fmt in (D4N_K16U_C15U, D4N_K8U_C7U):
        data = _elements(curve["KnotsControls"])
        n = len(data) // 4
        full = 0x7FFF if fmt == D4N_K16U_C15U else 0x7F
        sign = full + 1
        table = [QUAT_TABLE[(curve["ScaleOffsetTableEntries"] >> (4 * i)) & 15] for i in range(4)]
        out = []
        for i in range(n):
            a, b, c = data[n + i * 3:n + i * 3 + 3]
            missing = (2 if b & sign else 0) | (1 if c & sign else 0)
            q = [0.0] * 4
            total = 0.0
            for k, v in zip(range(1, 4), (a, b, c)):
                at = (missing + k) & 3
                scale, offset = table[at]
                q[at] = (v & full) * scale / full + offset
                total += q[at] * q[at]
            w = max(0.0, 1.0 - total) ** 0.5
            q[missing] = -w if a & sign else w
            out.append(tuple(q))
        return degree, [k / curve["OneOverKnotScale"] for k in data[:n]], out
    if fmt in (D3I1_K16U_C16U, D3I1_K8U_C8U):
        data = _elements(curve["KnotsControls"])
        n = len(data) // 2
        # OneOverKnotScaleTrunc: the top 16 bits of a float
        rate = struct.unpack("<f", struct.pack("<I", curve["OneOverKnotScaleTrunc"] << 16))[0]
        scales, offsets = curve["ControlScales"], curve["ControlOffsets"]
        out = [tuple(data[n + i] * s + o for s, o in zip(scales, offsets)) for i in range(n)]
        return degree, [k / rate for k in data[:n]], out
    if fmt in (D3_K16U_C16U, D3_K8U_C8U):
        # three components a knot, each its own scale and offset (D3I1's one shared component per knot, three wide): the
        # knots, then x, y, z per knot (FM2023 scissor doors' position tracks: moving_parts reads every motion file)
        data = _elements(curve["KnotsControls"])
        n = len(data) // 4
        rate = struct.unpack("<f", struct.pack("<I", curve["OneOverKnotScaleTrunc"] << 16))[0]
        scales, offsets = curve["ControlScales"], curve["ControlOffsets"]
        out = [tuple(data[n + i * 3 + k] * scales[k] + offsets[k] for k in range(3)) for i in range(n)]
        return degree, [k / rate for k in data[:n]], out
    raise ValueError(f"curve format {fmt} is not read")


def sample(keys, t):
    """A curve's value at time t (a clamped B-spline of its degree, as Granny stores them; constant at the ends)."""
    degree, knots, controls = keys
    n = len(knots)
    if n == 1 or degree == 0 or t <= knots[0]:
        return controls[0]
    if t >= knots[-1]:
        return controls[-1]
    i = next(k for k in range(1, n) if knots[k] > t)
    if degree == 1:
        u = (t - knots[i - 1]) / (knots[i] - knots[i - 1])
        return tuple(a + (b - a) * u for a, b in zip(controls[i - 1], controls[i]))
    # de Boor, controls i - degree .. i, clamped at the ends

    def kn(j):
        return knots[0] if j < 0 else knots[-1] if j >= n else knots[j]

    def ct(j):
        return controls[max(j, 0)]
    d = [ct(j) for j in range(i - degree, i + 1)]
    for r in range(1, degree + 1):
        for j in range(degree, r - 1, -1):
            lo, hi = kn(i - degree + j - 1), kn(i + j - r)
            u = 0.0 if hi <= lo else (t - lo) / (hi - lo)
            d[j] = tuple(a + (b - a) * u for a, b in zip(d[j - 1], d[j]))
    return d[degree]


# ---------------------------------------------------------------------------------------------------------------------
# The type tree: Granny's file info as FM4's files carry it (the member list is Granny's public structure)

def _m(kind, name, ref=None, arr=0):
    return (kind, name, ref, arr)


HEADER_T = [_m(UINT8, "Format"), _m(UINT8, "Degree")]
REAL32_T = [_m(REAL32, "Real32")]
UINT8_T = [_m(UINT8, "UInt8")]
INT32_T = [_m(INT32, "Int32")]
INT16_T = [_m(INT16, "Int16")]
STRING_T = [_m(STRING, "String")]
ART_TOOL_T = [_m(STRING, "FromArtToolName"), _m(INT32, "ArtToolMajorRevision"), _m(INT32, "ArtToolMinorRevision"),
              _m(INT32, "ArtToolPointerSize"), _m(REAL32, "UnitsPerMeter"), _m(REAL32, "Origin", None, 3),
              _m(REAL32, "RightVector", None, 3), _m(REAL32, "UpVector", None, 3), _m(REAL32, "BackVector", None, 3),
              _m(VARIANT, "ExtendedData")]
EXPORTER_T = [_m(STRING, "ExporterName"), _m(INT32, "ExporterMajorRevision"), _m(INT32, "ExporterMinorRevision"),
              _m(INT32, "ExporterCustomization"), _m(INT32, "ExporterBuildNumber"), _m(VARIANT, "ExtendedData")]
MIP_T = [_m(INT32, "Stride"), _m(REF_ARRAY, "PixelBytes", UINT8_T)]
IMAGE_T = [_m(REF_ARRAY, "MIPLevels", MIP_T)]
LAYOUT_T = [_m(INT32, "BytesPerPixel"), _m(INT32, "ShiftForComponent", None, 4), _m(INT32, "BitsForComponent", None, 4)]
TEXTURE_T = [_m(STRING, "FromFileName"), _m(INT32, "TextureType"), _m(INT32, "Width"), _m(INT32, "Height"),
             _m(INT32, "Encoding"), _m(INT32, "SubFormat"), _m(INLINE, "Layout", LAYOUT_T),
             _m(REF_ARRAY, "Images", IMAGE_T), _m(VARIANT, "ExtendedData")]
MATERIAL_T = []
MAP_T = [_m(STRING, "Usage"), _m(REF, "Map", MATERIAL_T)]
MATERIAL_T += [_m(STRING, "Name"), _m(REF_ARRAY, "Maps", MAP_T), _m(REF, "Texture", TEXTURE_T),
               _m(VARIANT, "ExtendedData")]
BONE_T = [_m(STRING, "Name"), _m(INT32, "ParentIndex"), _m(TRANSFORM, "Transform"),
          _m(REAL32, "InverseWorldTransform", None, 16), _m(REAL32, "LODError"), _m(VARIANT, "ExtendedData")]
SKELETON_T = [_m(STRING, "Name"), _m(REF_ARRAY, "Bones", BONE_T), _m(INT32, "LODType"), _m(VARIANT, "ExtendedData")]
ANNOTATION_T = [_m(STRING, "Name"), _m(VARIANT_ARRAY, "VertexAnnotations"),
                _m(INT32, "IndicesMapFromVertexToAnnotation"), _m(REF_ARRAY, "VertexAnnotationIndices", INT32_T)]
VERTEX_DATA_T = [_m(VARIANT_ARRAY, "Vertices"), _m(REF_ARRAY, "VertexComponentNames", STRING_T),
                 _m(REF_ARRAY, "VertexAnnotationSets", ANNOTATION_T)]
GROUP_T = [_m(INT32, "MaterialIndex"), _m(INT32, "TriFirst"), _m(INT32, "TriCount")]
TRI_ANNOTATION_T = [_m(STRING, "Name"), _m(VARIANT_ARRAY, "TriAnnotations"), _m(INT32, "IndicesMapFromTriToAnnotation"),
                    _m(REF_ARRAY, "TriAnnotationIndices", INT32_T)]
TOPOLOGY_T = [_m(REF_ARRAY, "Groups", GROUP_T), _m(REF_ARRAY, "Indices", INT32_T), _m(REF_ARRAY, "Indices16", INT16_T),
              _m(REF_ARRAY, "VertexToVertexMap", INT32_T), _m(REF_ARRAY, "VertexToTriangleMap", INT32_T),
              _m(REF_ARRAY, "SideToNeighborMap", INT32_T), _m(REF_ARRAY, "BonesForTriangle", INT32_T),
              _m(REF_ARRAY, "TriangleToBoneIndices", INT32_T), _m(REF_ARRAY, "TriAnnotationSets", TRI_ANNOTATION_T)]
MORPH_T = [_m(STRING, "ScalarName"), _m(REF, "VertexData", VERTEX_DATA_T), _m(INT32, "DataIsDeltas")]
MATERIAL_BINDING_T = [_m(REF, "Material", MATERIAL_T)]
BONE_BINDING_T = [_m(STRING, "BoneName"), _m(REAL32, "OBBMin", None, 3), _m(REAL32, "OBBMax", None, 3),
                  _m(REF_ARRAY, "TriangleIndices", INT32_T)]
MESH_T = [_m(STRING, "Name"), _m(REF, "PrimaryVertexData", VERTEX_DATA_T), _m(REF_ARRAY, "MorphTargets", MORPH_T),
          _m(REF, "PrimaryTopology", TOPOLOGY_T), _m(REF_ARRAY, "MaterialBindings", MATERIAL_BINDING_T),
          _m(REF_ARRAY, "BoneBindings", BONE_BINDING_T), _m(VARIANT, "ExtendedData")]
MESH_BINDING_T = [_m(REF, "Mesh", MESH_T)]
MODEL_T = [_m(STRING, "Name"), _m(REF, "Skeleton", SKELETON_T), _m(TRANSFORM, "InitialPlacement"),
           _m(REF_ARRAY, "MeshBindings", MESH_BINDING_T), _m(VARIANT, "ExtendedData")]
CURVE_T = [_m(VARIANT, "CurveData")]
VECTOR_TRACK_T = [_m(STRING, "Name"), _m(UINT32, "TrackKey"), _m(INT32, "Dimension"), _m(INLINE, "ValueCurve", CURVE_T)]
TRANSFORM_TRACK_T = [_m(STRING, "Name"), _m(INT32, "Flags"), _m(INLINE, "OrientationCurve", CURVE_T),
                     _m(INLINE, "PositionCurve", CURVE_T), _m(INLINE, "ScaleShearCurve", CURVE_T)]
TEXT_ENTRY_T = [_m(REAL32, "TimeStamp"), _m(STRING, "Text")]
TEXT_TRACK_T = [_m(STRING, "Name"), _m(REF_ARRAY, "Entries", TEXT_ENTRY_T)]
PERIODIC_LOOP_T = [_m(REAL32, "Radius"), _m(REAL32, "dAngle"), _m(REAL32, "dZ"), _m(REAL32, "BasisX", None, 3),
                   _m(REAL32, "BasisY", None, 3), _m(REAL32, "Axis", None, 3)]
TRACK_GROUP_T = [_m(STRING, "Name"), _m(REF_ARRAY, "VectorTracks", VECTOR_TRACK_T),
                 _m(REF_ARRAY, "TransformTracks", TRANSFORM_TRACK_T), _m(REF_ARRAY, "TransformLODErrors", REAL32_T),
                 _m(REF_ARRAY, "TextTracks", TEXT_TRACK_T), _m(TRANSFORM, "InitialPlacement"),
                 _m(INT32, "AccumulationFlags"), _m(REAL32, "LoopTranslation", None, 3),
                 _m(REF, "PeriodicLoop", PERIODIC_LOOP_T), _m(VARIANT, "ExtendedData")]
ANIMATION_T = [_m(STRING, "Name"), _m(REAL32, "Duration"), _m(REAL32, "TimeStep"), _m(REAL32, "Oversampling"),
               _m(ARRAY_OF_REFS, "TrackGroups", TRACK_GROUP_T)]
FILE_INFO_T = [_m(REF, "ArtToolInfo", ART_TOOL_T), _m(REF, "ExporterInfo", EXPORTER_T), _m(STRING, "FromFileName"),
               _m(ARRAY_OF_REFS, "Textures", TEXTURE_T), _m(ARRAY_OF_REFS, "Materials", MATERIAL_T),
               _m(ARRAY_OF_REFS, "Skeletons", SKELETON_T), _m(ARRAY_OF_REFS, "VertexDatas", VERTEX_DATA_T),
               _m(ARRAY_OF_REFS, "TriTopologies", TOPOLOGY_T), _m(ARRAY_OF_REFS, "Meshes", MESH_T),
               _m(ARRAY_OF_REFS, "Models", MODEL_T), _m(ARRAY_OF_REFS, "TrackGroups", TRACK_GROUP_T),
               _m(ARRAY_OF_REFS, "Animations", ANIMATION_T), _m(VARIANT, "ExtendedData")]
# The curve blocks this writer makes (variant data of a track's curve)
CURVE_DA_K32F_C32F_T = [_m(INLINE, "CurveDataHeader_DaK32fC32f", HEADER_T), _m(INT16, "Padding"),
                        _m(REF_ARRAY, "Knots", REAL32_T), _m(REF_ARRAY, "Controls", REAL32_T)]
CURVE_IDENTITY_T = [_m(INLINE, "CurveDataHeader_DaIdentity", HEADER_T), _m(INT16, "Dimension")]
CURVE_D3_CONSTANT_T = [_m(INLINE, "CurveDataHeader_D3Constant32f", HEADER_T), _m(INT16, "Padding"),
                       _m(REAL32, "Controls", None, 3)]
CURVE_D4_CONSTANT_T = [_m(INLINE, "CurveDataHeader_D4Constant32f", HEADER_T), _m(INT16, "Padding"),
                       _m(REAL32, "Controls", None, 4)]


# ---------------------------------------------------------------------------------------------------------------------
# Writing

class _Writer:
    """Section 0 in FM4's zones (words and pointers; then bytes: the strings and the marshalled curve blocks) and section 6
    (the type tree), each object placed once its size is known; pointers become fixups."""

    def __init__(self):
        self.words = bytearray()         # section 0, 32-bit zone
        self.bytes_ = bytearray()        # section 0, byte zone (after the words)
        self.types = bytearray()         # section 6
        self.strings = {}
        self.type_at = {}
        self.fix = []                    # (zone, slot, target zone, target offset)
        self.fix6 = []                   # (slot, target section zone, target offset)
        self.mix = []                    # (byte zone offset, type offset)

    def string(self, s):
        if s not in self.strings:
            self.strings[s] = len(self.bytes_)
            self.bytes_ += s.encode("latin-1") + b"\0"
            while len(self.bytes_) % 4:
                self.bytes_ += b"\0"
        return ("b", self.strings[s])

    def type_(self, t):
        """Section 6 offset of a member list (types can refer to each other, MATERIAL_T to itself)."""
        key = id(t)
        if key in self.type_at:
            return self.type_at[key]
        at = len(self.types)
        self.type_at[key] = at
        self.types += b"\0" * (44 * (len(t) + 1))
        for i, (kind, name, ref, arr) in enumerate(t):
            o = at + 44 * i
            struct.pack_into("<I", self.types, o, kind)
            struct.pack_into("<I", self.types, o + 20, arr)
            self.fix6.append((o + 4, "s0", self.string(name)))
            if ref is not None:
                self.fix6.append((o + 12, "s6", self.type_(ref)))
        return at

    def alloc(self, n):
        at = len(self.words)
        self.words += b"\0" * n
        return at

    def point(self, slot, target):
        """Word-zone slot -> target: ("w", offset), ("b", offset) or ("t", section 6 offset)."""
        if target is not None:
            self.fix.append(("w", slot, target))

    def put_string(self, slot, s):
        self.point(slot, self.string(s) if s is not None else None)

    def floats(self, values):
        at = self.alloc(4 * len(values))
        struct.pack_into(f"<{len(values)}f", self.words, at, *values)
        return ("w", at)

    def block(self, type_list, payload, pointers=()):
        """A marshalled block (a curve's data) in the byte zone: payload bytes, pointer slots [(offset, target)]."""
        at = len(self.bytes_)
        self.bytes_ += payload
        while len(self.bytes_) % 4:
            self.bytes_ += b"\0"
        self.mix.append((at, self.type_(type_list)))
        for off, target in pointers:
            self.fix.append(("b", at + off, target))
        return ("b", at)

    def assemble(self, root_type, root_at):
        align = (-len(self.words)) % 4
        self.words += b"\0" * align
        base = len(self.words)

        def where(target):
            zone, off = target
            return off + (base if zone == "b" else 0)
        fix0 = sorted(((where((z, s)), 0, where(t)) if t[0] != "t" else (where((z, s)), 6, t[1]))
                      for z, s, t in self.fix)
        fix6 = sorted((s, 0 if kind == "s0" else 6, where(t) if kind == "s0" else t) for s, kind, t in self.fix6)
        mix = sorted((where(("b", at)), type_off) for at, type_off in self.mix)
        sec0, sec6 = bytes(self.words) + bytes(self.bytes_), bytes(self.types)
        pos = HEADER_SIZE
        heads = []
        # data first, then the fixups and marshalling, as FM4's files
        off0 = pos
        pos += len(sec0)
        off6 = pos
        pos += len(sec6)
        fix0_off = pos
        pos += 12 * len(fix0)
        fix6_off = pos
        pos += 12 * len(fix6)
        mix_off = pos
        pos += 16 * len(mix)
        for i in range(SECTIONS):
            if i == 0:
                heads.append((0, off0, len(sec0), len(sec0), 4, base, base, fix0_off, len(fix0), mix_off, len(mix)))
            elif i == 6:
                heads.append((0, off6, len(sec6), len(sec6), 4, len(sec6), len(sec6), fix6_off, len(fix6), pos, 0))
            else:
                heads.append((0, off6 if i < 6 else fix0_off, 0, 0, 32 if i in (1, 3) else 4, 0, 0, fix6_off, 0, pos, 0))
        out = bytearray(pos)
        out[:16] = MAGIC
        struct.pack_into("<II", out, 16, HEADER_SIZE, 0)
        struct.pack_into("<10I", out, 32, 7, pos, 0, 72, SECTIONS, 6, root_type, 0, root_at, TAG_FM4)
        for i, h in enumerate(heads):
            struct.pack_into("<11I", out, 104 + i * 44, *h)
        out[off0:off0 + len(sec0)] = sec0
        out[off6:off6 + len(sec6)] = sec6
        p = fix0_off
        for slot, ts, to in fix0:
            struct.pack_into("<III", out, p, slot, ts, to)
            p += 12
        p = fix6_off
        for slot, ts, to in fix6:
            struct.pack_into("<III", out, p, slot, ts, to)
            p += 12
        p = mix_off
        for at, type_off in mix:
            struct.pack_into("<IIII", out, p, 1, at, 6, type_off)
            p += 16
        struct.pack_into("<I", out, 40, zlib.crc32(bytes(out[CRC_FROM:])) & 0xFFFFFFFF)
        return bytes(out)


def _art_and_exporter(w, slot_art, slot_exporter, slot_name, source_name):
    # FM4's own art-tool block: 3ds Max axes at 20 units a metre, which the rig's numbers are in
    at = w.alloc(92 - 4 + 4)
    w.put_string(at, "FM4ever")
    struct.pack_into("<iiif", w.words, at + 8, 13, 0, 64, 20.0)
    struct.pack_into("<12f", w.words, at + 24, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -1, 0)
    w.point(slot_art, ("w", at))
    ex = w.alloc(8 + 16 + 16)
    w.put_string(ex, "FM4ever")
    struct.pack_into("<iiii", w.words, ex + 8, 2, 8, 0, 40)
    w.point(slot_exporter, ("w", ex))
    w.put_string(slot_name, source_name)


def _root(w):
    return w.alloc(148)


def _array_of_refs(w, slot, targets):
    """An ArrayOfRefs member at slot: count + pointer to an array of pointer slots."""
    struct.pack_into("<I", w.words, slot, len(targets))
    if targets:
        at = w.alloc(8 * len(targets))
        w.point(slot + 4, ("w", at))
        for i, t in enumerate(targets):
            w.point(at + 8 * i, t)


ROOT_FIELDS = {"Textures": 24, "Materials": 36, "Skeletons": 48, "VertexDatas": 60, "TriTopologies": 72, "Meshes": 84,
               "Models": 96, "TrackGroups": 108, "Animations": 120}
_IDENTITY_PACK = struct.pack("<I16f", *IDENTITY_TRANSFORM)


def skeleton_file(models, source_name):
    """car_skeleton_lod05.gr2.  models: [{"name": label, "bones": [{"name", "parent", "transform": 17 values,
    "inverse_world": 16 floats}], "meshes": [names]}]."""
    w = _Writer()
    root = _root(w)
    _art_and_exporter(w, root, root + 8, root + 16, source_name)
    skeletons, meshes, model_refs = [], [], []
    for mod in models:
        sk = w.alloc(40)
        w.put_string(sk, mod["name"])
        bones = w.alloc(164 * len(mod["bones"]))
        struct.pack_into("<I", w.words, sk + 8, len(mod["bones"]))
        w.point(sk + 12, ("w", bones))
        # LODType 1 with the errors falling along the list, as FM4's moving rigs (the Aventador's 43 .. 3.3)
        struct.pack_into("<i", w.words, sk + 20, 1)
        for i, b in enumerate(mod["bones"]):
            at = bones + 164 * i
            w.put_string(at, b["name"])
            struct.pack_into("<i", w.words, at + 8, b["parent"])
            struct.pack_into("<I16f", w.words, at + 12, *b["transform"])
            struct.pack_into("<16f", w.words, at + 80, *b["inverse_world"])
            struct.pack_into("<f", w.words, at + 144, 1000.0 - i)
        skeletons.append(("w", sk))
        mesh_refs = []
        for name in mod["meshes"]:
            m = w.alloc(76)
            w.put_string(m, name)
            mesh_refs.append(("w", m))
        meshes += mesh_refs
        mo = w.alloc(112)
        w.put_string(mo, mod["name"])
        w.point(mo + 8, ("w", sk))
        w.words[mo + 16:mo + 84] = _IDENTITY_PACK
        struct.pack_into("<I", w.words, mo + 84, len(mesh_refs))
        if mesh_refs:
            at = w.alloc(8 * len(mesh_refs))
            w.point(mo + 88, ("w", at))
            for i, t in enumerate(mesh_refs):
                w.point(at + 8 * i, t)
        model_refs.append(("w", mo))
    _array_of_refs(w, root + ROOT_FIELDS["Skeletons"], skeletons)
    _array_of_refs(w, root + ROOT_FIELDS["Meshes"], meshes)
    _array_of_refs(w, root + ROOT_FIELDS["Models"], model_refs)
    return w.assemble(w.type_(FILE_INFO_T), root)


def _curve(w, slot, value, dim):
    """A track's curve at slot.  value: None identity, one tuple a constant, or (knots, [controls]) linear keys."""
    if value is None:
        block = (CURVE_IDENTITY_T, struct.pack("<BBh", DA_IDENTITY, 0, dim), ())
    elif isinstance(value, tuple) and value and isinstance(value[0], float) and len(value) == dim and dim in (3, 4):
        fmt, t = (D3_CONSTANT32F, CURVE_D3_CONSTANT_T) if dim == 3 else (D4_CONSTANT32F, CURVE_D4_CONSTANT_T)
        block = (t, struct.pack(f"<BBh{dim}f", fmt, 0, 0, *value), ())
    else:
        knots, controls = value
        k = w.floats(knots)
        c = w.floats([v for q in controls for v in q])
        # DaK32fC32f, degree 1: {Format, Degree}, Padding, Knots {count, pointer}, Controls {count, pointer}
        payload = struct.pack("<BBh", DA_K32F_C32F, 1, 0) + struct.pack("<I8x", len(knots)) + struct.pack(
            "<I8x", len(controls) * dim)
        block = (CURVE_DA_K32F_C32F_T, payload, ((8, k), (20, c)))
    target = w.block(*block)
    w.point(slot, ("t", w.type_(block[0])))
    w.point(slot + 8, target)


def animation_file(name, duration, groups, source_name):
    """car_animations_lod05.gr2.  groups: [{"name": the Model's name, "tracks": {bone name: (orientation, position)}}], each
    curve None (identity) / a constant tuple / (knots, controls) linear keys (see _curve)."""
    w = _Writer()
    root = _root(w)
    _art_and_exporter(w, root, root + 8, root + 16, source_name)
    group_refs = []
    for g in groups:
        at = w.alloc(164)
        w.put_string(at, g["name"])
        tracks = sorted(g["tracks"])         # sorted by name, as FM4's and FM2023's
        arr = w.alloc(60 * len(tracks))
        struct.pack_into("<I", w.words, at + 20, len(tracks))
        w.point(at + 24, ("w", arr))
        w.words[at + 56:at + 124] = _IDENTITY_PACK
        struct.pack_into("<i", w.words, at + 124, 2)
        for i, tn in enumerate(tracks):
            t = arr + 60 * i
            w.put_string(t, tn)
            ori, pos = g["tracks"][tn]
            _curve(w, t + 12, ori, 4)
            _curve(w, t + 28, pos, 3)
            _curve(w, t + 44, None, 9)
        group_refs.append(("w", at))
    an = w.alloc(32)
    w.put_string(an, name)
    struct.pack_into("<fff", w.words, an + 8, duration, 1.0 / 60.0, 2.0)
    _array_of_refs(w, an + 20, group_refs)
    _array_of_refs(w, root + ROOT_FIELDS["TrackGroups"], group_refs)
    _array_of_refs(w, root + ROOT_FIELDS["Animations"], [("w", an)])
    return w.assemble(w.type_(FILE_INFO_T), root)


def main(argv):
    if len(argv) == 2 and argv[0] == "dump":
        f = File(open(argv[1], "rb").read())
        t = f.tree()
        print("tag", hex(f.tag), "total", f.total)
        for s in t["Skeletons"]:
            print("skeleton", s["Name"], "LODType", s["LODType"])
            for i, b in enumerate(s["Bones"]):
                print(f"  {i:2} {b['Name']} parent {b['ParentIndex']} pos",
                      tuple(round(v, 4) for v in b["Transform"][1:4]))
        for a in t["Animations"]:
            print("animation", a["Name"], "duration", a["Duration"])
            for g in a["TrackGroups"]:
                print(" group", g["Name"])
                for tr in g["TransformTracks"]:
                    print("   ", tr["Name"], *(curve_format(tr[c]["CurveData"]) for c in
                                               ("OrientationCurve", "PositionCurve", "ScaleShearCurve")))
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
