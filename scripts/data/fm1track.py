#!/usr/bin/env python3
"""Forza Motorsport 1 (original Xbox, 2005) track data: reader for the player's own disc files.

    python fm1track.py info  <archive>                    header, entry count, class summary
    python fm1track.py ls    <archive> [--grep S]         entries: index, name, stored / raw size
    python fm1track.py get   <archive> <name> <out>       one entry's bytes (zlib entries inflated)
    python fm1track.py model <xb2> [--grep S]             mesh records of a track pack: name, strips / lists,
                                                          vertices, triangles, diffuse / lightmap entries
    python fm1track.py tex   <xb2> <name-substring> <out.png>
                                                          decode one texture (size inferred) to PNG
    python fm1track.py texstats <xb2>                     texture format / size distribution
    python fm1track.py ai    <geometry.bin>               AI line (MLP file, little-endian)
    python fm1track.py col   <QuickPreview1.col>          collision grid and triangle count
    python fm1track.py check <xb2>                        consistency checks over every mesh and texture

Formats, from our own reading of the files on the disc; stdlib only:
  * Cabinets (`.ca2`) and track packs (`QuickPreview1.xb2`) are zlib chunks (each 4 MiB raw, starting on
    a 2 KiB boundary, zero padded between).  The inflated image starts `u32 0xC0C0AAAA, u32 version,
    u32 entries`; the entry table is at 0x132, 24 bytes per entry (u32 offset into the image, stored
    size, raw size, name offset, aux, hash), names follow the table as NUL-separated strings.  In a `.ca2`
    an entry is its own zlib stream when stored size < raw size; in an `.xb2` entries are raw.
  * Track pack resources: `model_quickpreview` (mesh table), `meshnametable_track`, `vbuff_...` (vertex
    block + u16 indices), `tex_...` (headerless DXT1 / DXT5 with mips), `texcoordscale`.
  * Texture size is not stored: the byte size of a DXT chain fixes format and pixel count; a width / height
    swap is settled by decoding both ways and keeping the smoother image.
  * Mesh records are variable length (24, 28, 32, 44 bytes).  Entry numbers in a record index the table.
"""
import argparse
import collections
import re
import struct
import sys
import zlib
from pathlib import Path

MAGIC = 0xC0C0AAAA
TABLE = 0x132
CHUNK = 0x400000


# -- container ---------------------------------------------------------------------------------------
def inflate_chunks(blob):
    """Concatenate the zlib chunks of a `.ca2` / `.xb2` file."""
    out, pos = [], 0
    while pos < len(blob):
        if blob[pos:pos + 2] != b"\x78\xda":
            q = pos
            while q < len(blob) and blob[q] == 0:
                q += 1
            if q >= len(blob):
                break
            if blob[q:q + 2] != b"\x78\xda":
                raise ValueError(f"unexpected bytes at 0x{q:x}")
            pos = q
        d = zlib.decompressobj()
        out.append(d.decompress(blob[pos:]))
        pos = len(blob) - len(d.unused_data)
    return b"".join(out)


class Archive:
    """An inflated `.ca2` / `.xb2`: `entries` in table order, each a dict with name / off / cs / us / aux.
    `data`: the file's bytes when already read (e.g. from the disc image), else read from `path`."""

    def __init__(self, path, data=None):
        self.path = str(path)
        self.img = inflate_chunks(data if data is not None else Path(path).read_bytes())
        magic, self.version, self.count = struct.unpack_from("<3I", self.img, 0)
        if magic != MAGIC:
            raise ValueError("not a FM1 container")
        end = TABLE + 24 * self.count
        self.entries = []
        for k in range(self.count):
            off, cs, us, no, aux, h = struct.unpack_from("<6I", self.img, TABLE + 24 * k)
            e = self.img.index(b"\0", end + no)
            self.entries.append({"i": k, "off": off, "cs": cs, "us": us, "aux": aux, "hash": h,
                                 "name": self.img[end + no:e].decode("latin-1")})
        self.by_name = {e["name"]: e for e in self.entries}

    def data(self, entry):
        if isinstance(entry, (int, str)):
            entry = self.entries[entry] if isinstance(entry, int) else self.by_name[entry]
        d = self.img[entry["off"]:entry["off"] + entry["cs"]]
        return zlib.decompress(d) if entry["cs"] != entry["us"] else d


# -- meshes ------------------------------------------------------------------------------------------
class Mesh:
    """One record of `model_quickpreview`.  `vb` is the vertex-block entry, `diffuse` / `lightmap` entries
    (or None), `alpha_test` from the material word, `kind` 'strip' or 'list'."""

    def __init__(self, arc, index, name, rec):
        self.index, self.name, self.rec = index, name, rec
        self.length = len(rec)
        (self.flags, self.tag, self.nidx, self.vbytes, self.vb,
         self.vclass, self.material) = struct.unpack_from("<IIIIHHH", rec, 0)
        self.arc = arc
        offs = {24: (22,), 28: (22, 24, 26), 32: (22, 28), 44: (40, 42)}.get(self.length, ())
        slots = [struct.unpack_from("<H", rec, o)[0] for o in offs]
        names = [arc.entries[s]["name"] if s < len(arc.entries) else "" for s in slots]
        self.diffuse = next((s for s, n in zip(slots, names) if n.startswith("tex_") and "missingtexture" not in n and "lightingmap" not in n and "shadows" not in n), None)
        self.lightmap = next((s for s, n in zip(slots, names) if "lightingmap" in n or "shadows" in n), None)
        self.alpha_test = (self.material & 0xFF00) == 0x0100
        self.stride = None
        self.kind = "list" if self.length >= 32 and self.vbytes and self._is_list() else "strip"

    def _is_list(self):
        # crowd cards (stride 40) and tree cards (stride 44) are triangle lists of quads
        d = self.arc.data(self.vb)
        idx = struct.unpack_from(f"<{self.nidx}H", d, self.vbytes)
        return self.nidx % 3 == 0 and self.length in (32, 44) and tuple(idx[:6]) == (0, 1, 2, 0, 2, 3)

    def blocks(self):
        """(vertex bytes, stride, indices); stride = vertex bytes / (highest index + 1)."""
        d = self.arc.data(self.vb)
        idx = struct.unpack_from(f"<{self.nidx}H", d, self.vbytes)
        nv = max(idx) + 1
        if self.vbytes % nv:
            raise ValueError(f"{self.name}: vertex bytes {self.vbytes} not a multiple of {nv}")
        self.stride = self.vbytes // nv
        return d[:self.vbytes], self.stride, idx

    def triangles(self, idx):
        if self.kind == "list":
            tri = [tuple(idx[i:i + 3]) for i in range(0, len(idx) - 2, 3)]
        else:
            tri = []
            for i in range(len(idx) - 2):
                a, b, c = idx[i], idx[i + 1], idx[i + 2]
                if a != b and b != c and a != c:
                    tri.append((a, c, b) if i & 1 else (a, b, c))
        return tri

    def positions(self):
        vb, s, _ = self.blocks()
        return [struct.unpack_from("<3f", vb, i * s) for i in range(len(vb) // s)]


def read_model(arc):
    mdl = arc.data("model_quickpreview")
    names = arc.data("meshnametable_track")
    n = struct.unpack_from("<I", mdl, 0)[0]
    offs = struct.unpack_from(f"<{n}I", mdl, 4)
    noff = struct.unpack_from(f"<{n}I", names, 4)
    out = []
    for i in range(n):
        end = offs[i + 1] if i + 1 < n else len(mdl)
        nm = names[noff[i]:names.index(b"\0", noff[i])].decode("latin-1")
        out.append(Mesh(arc, i, nm, mdl[offs[i]:end]))
    return out


def tree_instance(arc, mesh):
    """(M, t, s) of a 44-byte tree record: a prototype point A sits at A M + t (row vectors), s = per-axis scale.
    Record bytes 24-29 = s16 x, y, z of a unit quaternion (w positive), 30-35 = u16 x, y, z of the position, 36-39 =
    10-bit scales (x bits 20-29, y 10-19, z 0-9), on the frame `instrangetrans` / `instoffsettrans` / `instscalescale`
    [V: Forza.xbe 0x1E2570, 0x1E2600, 0xF7720]."""
    rng = struct.unpack("<3f", arc.data("instrangetrans")[:12])
    off = struct.unpack("<3f", arc.data("instoffsettrans")[:12])
    scs = struct.unpack("<3f", arc.data("instscalescale")[:12])
    x, y, z = (v / 32767.0 for v in struct.unpack_from("<3h", mesh.rec, 24))
    w = max(0.0, 1.0 - x * x - y * y - z * z) ** 0.5
    t = [v * r / 65535.0 - o for v, r, o in zip(struct.unpack_from("<3H", mesh.rec, 30), rng, off)]
    u = struct.unpack_from("<I", mesh.rec, 36)[0]
    s = [((u >> sh) & 1023) * c / 1023.0 for sh, c in zip((20, 10, 0), scs)]
    r = ((1 - 2 * y * y - 2 * z * z, 2 * x * y + 2 * z * w, 2 * x * z - 2 * y * w),
         (2 * x * y - 2 * z * w, 1 - 2 * x * x - 2 * z * z, 2 * y * z + 2 * x * w),
         (2 * x * z + 2 * y * w, 2 * y * z - 2 * x * w, 1 - 2 * x * x - 2 * y * y))
    return [[c * s[i] for c in r[i]] for i in range(3)], t, s


def unpack_normal(u):
    """Xbox NORMPACKED3: 11 / 11 / 10 bit signed fields, each divided by its positive maximum."""
    def sg(v, b):
        return v - (1 << b) if v >= 1 << (b - 1) else v
    return (sg(u & 0x7FF, 11) / 1023.0, sg((u >> 11) & 0x7FF, 11) / 1023.0, sg((u >> 22) & 0x3FF, 10) / 511.0)


def uv_scale(arc):
    return struct.unpack("<2f", arc.data("texcoordscale"))


# Surface meshes' uv sets [V, corrected]: uv = (s16 + 32768) / 512, so a lightmap
# chart lies in 0..1 (over 300 lightmapped objects: covered area median 0.71, largest coordinate median 1.00; with
# s16 / 256 the charts would cover each lightmap about three times over). Tiling sets differ from s16 / 512 only by
# the whole number 64. Exactly, uv = (s16 + 32768) x texcoordscale / 65536 per axis [V, FM1 track-port
# notes 10.6]: the scale is 127-128 on most packs (Tokyo 126.98 / 127.83), so / 512 is within 1 % there; on a pack with
# 120.65 it is 6 % out (fm1env.fm1_uv, cfg "fm1_uv_scale").
UV_DIV = 512.0


def surface_uv(raw_s16):
    """(n, 2) float uv of (n, 2) signed 16-bit surface-mesh coordinates."""
    return [((u + 32768) / UV_DIV, (v + 32768) / UV_DIV) for u, v in raw_s16]


# -- textures ----------------------------------------------------------------------------------------
def _chain(w, h, bpb):
    out = []
    while True:
        out.append((w, h, max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * bpb))
        if w == 1 and h == 1:
            return out
        w, h = max(1, w // 2), max(1, h // 2)


_SIZES = collections.defaultdict(set)
for _lw in range(2, 12):
    for _lh in range(2, 12):
        if abs(_lw - _lh) <= 6:
            for _f, _b in (("DXT1", 8), ("DXT5", 16)):
                _SIZES[sum(c[2] for c in _chain(1 << _lw, 1 << _lh, _b))].add((_f, 1 << _lw, 1 << _lh))


def texture_candidates(nbytes):
    """[(format, w, h)] whose full mip chain is `nbytes` long (a transposed pair shares the size)."""
    return sorted(_SIZES.get(nbytes, ()))


def _c565(v):
    return ((v >> 11 & 31) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31)


# The C of the track importers (scripts\data\track_native.py: setup\native\fm4track.c) for decode_dxt
# and _mip_mismatch when the fm4native library is there (FM4ever Setup's converter folder); the same bytes. The
# Python below stays the fallback and the reference.
_NATIVE = None


def _native():
    global _NATIVE
    if _NATIVE is None:
        _NATIVE = False
        try:
            import track_native
            if track_native.lib() is not None:
                _NATIVE = track_native
        except ImportError:
            pass
    return _NATIVE or None


def decode_dxt(data, w, h, fmt):
    """RGBA bytes (w * h * 4) of one mip level; DXT1 colour 3 = transparent when c0 <= c1."""
    nat = _native()
    if nat is not None:
        out = nat.fm1_decode_dxt(data, w, h, fmt)
        if out is not None:
            if nat.CHECK:
                nat.check("fm1_decode_dxt", out, decode_dxt_py(data, w, h, fmt))
            return out
    return decode_dxt_py(data, w, h, fmt)


def decode_dxt_py(data, w, h, fmt):
    """decode_dxt in Python (the reference of the C)."""
    bw, bh = max(1, (w + 3) // 4), max(1, (h + 3) // 4)
    bs = 8 if fmt == "DXT1" else 16
    out = bytearray(bw * 4 * bh * 4 * 4)
    stride = bw * 16
    for by in range(bh):
        for bx in range(bw):
            p = (by * bw + bx) * bs
            c0, c1, bits = struct.unpack_from("<HHI", data, p + bs - 8)
            a, b = _c565(c0), _c565(c1)
            if c0 > c1 or fmt == "DXT5":
                pal = [a, b, tuple((2 * x + y) // 3 for x, y in zip(a, b)), tuple((x + 2 * y) // 3 for x, y in zip(a, b))]
                opaque3 = True
            else:
                pal = [a, b, tuple((x + y) // 2 for x, y in zip(a, b)), (0, 0, 0)]
                opaque3 = False
            al = None
            if fmt == "DXT5":
                a0, a1 = data[p], data[p + 1]
                ib = int.from_bytes(data[p + 2:p + 8], "little")
                tab = [a0, a1]
                if a0 > a1:
                    tab += [((6 - i) * a0 + (1 + i) * a1) // 7 for i in range(6)]
                else:
                    tab += [((4 - i) * a0 + (1 + i) * a1) // 5 for i in range(4)] + [0, 255]
                al = [tab[(ib >> (3 * i)) & 7] for i in range(16)]
            for i in range(16):
                ci = (bits >> (2 * i)) & 3
                px = pal[ci]
                av = al[i] if al else (0 if (not opaque3 and ci == 3) else 255)
                o = (by * 4 + i // 4) * stride + (bx * 4 + i % 4) * 4
                out[o:o + 4] = bytes((px[0], px[1], px[2], av))
    # crop the block padding (sizes below 4 pixels)
    if bw * 4 != w or bh * 4 != h:
        rows = [bytes(out[y * stride:y * stride + w * 4]) for y in range(h)]
        return b"".join(rows)
    return bytes(out)


def _mip_mismatch(data, w, h, fmt, rgba0):
    """How far level 1 is from a 2 x 2 box average of level 0 (wrong width / height give garbage)."""
    nat = _native()
    if nat is not None:
        r = nat.fm1_mismatch(data, w, h, fmt, rgba0)
        if r is not None:
            tot, n = r
            out = tot / max(1, n)
            if nat.CHECK:
                nat.check("fm1_mismatch", out, _mip_mismatch_py(data, w, h, fmt, rgba0))
            return out
    return _mip_mismatch_py(data, w, h, fmt, rgba0)


def _mip_mismatch_py(data, w, h, fmt, rgba0):
    """_mip_mismatch in Python (the reference of the C)."""
    bpb = 8 if fmt == "DXT1" else 16
    l0 = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * bpb
    w1, h1 = max(1, w // 2), max(1, h // 2)
    rgba1 = decode_dxt_py(data[l0:], w1, h1, fmt)
    tot = n = 0
    for y in range(0, h1, max(1, h1 // 48)):
        for x in range(0, w1, max(1, w1 // 48)):
            for c in range(3):
                s = 0
                for dy in (0, 1):
                    for dx in (0, 1):
                        yy, xx = min(h - 1, 2 * y + dy), min(w - 1, 2 * x + dx)
                        s += rgba0[(yy * w + xx) * 4 + c]
                tot += abs(s // 4 - rgba1[(y * w1 + x) * 4 + c])
                n += 1
    return tot / max(1, n)


def decode_texture(data):
    """(format, w, h, rgba of the base level); w / h of the equal-size candidates are told apart by how well
    level 1 matches level 0 (the chain is stored, so only the true size is self-consistent)."""
    cands = texture_candidates(len(data))
    if not cands:
        return None
    best = None
    for fmt, w, h in cands:
        rgba = decode_dxt(data, w, h, fmt)
        r = _mip_mismatch(data, w, h, fmt, rgba) if len(cands) > 1 else 0
        if best is None or r < best[0]:
            best = (r, fmt, w, h, rgba)
    return best[1:]

# Uncompressed textures [V, FM1 track-port notes 3.2: a track's 1024 x 256 sky and a 128 x 128 lit facade]: X8R8G8B8,
# 4 bytes a pixel (B, G, R, unused), Xbox-swizzled, a full mip chain down to 1 x 1, levels one after another. A level's
# pixel (x, y) is at the index whose bits take one bit of x, then one of y, while both have bits left, then the longer
# side's remaining bits. Sizes are told from the byte count alone (no DXT chain has the same length: texture_chain
# tries DXT first).
def _chain32(w, h):
    out = []
    while True:
        out.append((w, h, w * h * 4))
        if w == 1 and h == 1:
            return out
        w, h = max(1, w // 2), max(1, h // 2)


_SIZES32 = collections.defaultdict(set)
for _lw in range(2, 12):
    for _lh in range(2, 12):
        if abs(_lw - _lh) <= 6:
            _SIZES32[sum(c[2] for c in _chain32(1 << _lw, 1 << _lh))].add(("X8R8G8B8", 1 << _lw, 1 << _lh))


def _swizzle_index(x, y, w, h):
    """Index of pixel (x, y) in a swizzled w x h level (powers of two)."""
    i, bit, sx, sy = 0, 0, 1, 1
    while sx < w or sy < h:
        if sx < w:
            i |= (1 if x & sx else 0) << bit
            bit += 1
            sx <<= 1
        if sy < h:
            i |= (1 if y & sy else 0) << bit
            bit += 1
            sy <<= 1
    return i


def decode_x8r8g8b8(level, w, h):
    """RGBA bytes (w * h * 4, alpha 255) of one swizzled X8R8G8B8 level."""
    xs = [_swizzle_index(x, 0, w, h) for x in range(w)]
    ys = [_swizzle_index(0, y, w, h) for y in range(h)]
    out = bytearray(w * h * 4)
    o = 0
    for y in range(h):
        yi = ys[y]
        for x in range(w):
            p = (xs[x] | yi) * 4
            out[o:o + 4] = bytes((level[p + 2], level[p + 1], level[p], 255))
            o += 4
    return bytes(out)


def x8r8g8b8_chain(data):
    """(w, h, [level bytes, base first]) of an uncompressed swizzled texture (the size from the byte count: of two
    sizes with the same count, the wider: FM1's are wider than tall), or None."""
    cands = sorted(_SIZES32.get(len(data), ()), key=lambda c: (-c[1], -c[2]))
    if not cands:
        return None
    _f, w, h = cands[0]
    out, p = [], 0
    for _lw, _lh, n in _chain32(w, h):
        out.append(data[p:p + n])
        p += n
    return w, h, out


def texture_chain(data):
    """(format, w, h, [level bytes, base first]) of a DXT texture (size inferred as decode_texture does), or
    None. Each level is linear DXT blocks, standard (little-endian) block layout, down to 1 x 1. An uncompressed
    swizzled texture (x8r8g8b8_chain) is ("X8R8G8B8", w, h, levels)."""
    cands = texture_candidates(len(data))
    if not cands:
        r = x8r8g8b8_chain(data)
        return ("X8R8G8B8",) + r if r is not None else None
    if len(cands) == 1:
        fmt, w, h = cands[0]
    else:
        fmt, w, h, _rgba = decode_texture(data)
    out, p = [], 0
    for _lw, _lh, n in _chain(w, h, 8 if fmt == "DXT1" else 16):
        out.append(data[p:p + n])
        p += n
    return fmt, w, h, out


def write_png(path, w, h, rgba):
    raw = b"".join(b"\0" + rgba[y * w * 4:(y + 1) * w * 4] for y in range(h))

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d))
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", w, h, 8, 6, 0, 0, 0))
                           + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


# -- AI line (MLP) and collision -----------------------------------------------------------------------
def read_mlp(data):
    """MLP file as FM3 / FM4 use it, arrays little-endian in FM1: {name: list}."""
    end = data.find(b"MLPDataEnd:\n")
    if not data.startswith(b"MLPDataStart:") or end < 0:
        raise ValueError("not an MLP file")
    fmts = {"float": "f", "int32": "i", "uint32": "I", "int8": "b", "uint8": "B", "int16": "h", "uint16": "H"}
    out = {}
    for line in data[:end].decode("latin-1").split("\n")[1:]:
        if not line.strip():
            continue
        name, typ, n, m, off = line.split(":")
        n, m, off = int(n), int(m), int(off)
        if typ == "char":
            out[name] = data[off:off + n * m].split(b"\0")[0].decode("latin-1")
        else:
            out[name] = list(struct.unpack_from(f"<{n * m}{fmts[typ]}", data, off))
    return out


def ai_line(data):
    """[(x, y, z)] waypoints, z = height (the AI frame); mesh frame is (x, z, y)."""
    m = read_mlp(data)
    return list(zip(m["fWaypointX"], m["fWaypointY"], m["fWaypointZ"]))


def read_col(data):
    """FM1 `.col`: FM3 / FM4's grid layout, little-endian; 16-byte vertices (float3 + NaN), 28-byte triangle
    records from the triangle offset: u32 kind, 3 x u32 vertex offsets (from the cell start), float3 normal.
    The kind leads, as in FM3 / FM4's 32-byte records [across the 11,032 edges two triangles share, 84 % of
    the pairs carry the same kind read so, 41 % with the kind read as the record's last word, which also gave
    stray values]; FM1's kind is FM4's 16-bit kind in the record's first two bytes read big-endian (byte 1 of
    the little-endian word: 0x0900 is kind 9). Returns (header dict, [(kind, (v0, v1, v2), normal)]);
    positions are (x, height, z) of the mesh frame, which is also FM4's collision frame (z = +AI y)."""
    cols, rows, x0, z0, x1, z1, cw, ch = struct.unpack_from("<2I6f", data, 0)
    size, ver, magic = struct.unpack_from("<3I", data, 0x28)
    if magic != 0xABCD1234:
        raise ValueError("bad .col magic")
    n = struct.unpack_from("<I", data, 0x4C)[0]
    tris = []
    for k in range(n):
        off = struct.unpack_from("<I", data, 0x54 + 24 * k)[0]
        nv, nt, vo, to = struct.unpack_from("<4I", data, off)
        for t in range(nt):
            q = off + to + 28 * t
            kind = struct.unpack_from(">H", data, q)[0]
            a, b, c = struct.unpack_from("<3I", data, q + 4)
            nrm = struct.unpack_from("<3f", data, q + 16)
            pts = tuple(struct.unpack_from("<3f", data, off + o) for o in (a, b, c))   # offsets from the cell start
            tris.append((kind, pts, nrm))
    return {"cols": cols, "rows": rows, "bounds": (x0, z0, x1, z1), "cell": (cw, ch), "cells": n}, tris


# -- commands ------------------------------------------------------------------------------------------
def cmd_info(a):
    arc = Archive(a.archive)
    cls = collections.Counter(e["name"].split("_")[0] if "_" in e["name"] else e["name"].split("\\")[0]
                              for e in arc.entries)
    print(f"{a.archive}: version {arc.version}, {arc.count} entries, image {len(arc.img):,} bytes")
    for k, v in cls.most_common(12):
        print(f"  {v:6d}  {k}")


def cmd_ls(a):
    arc = Archive(a.archive)
    for e in arc.entries:
        if not a.grep or a.grep.lower() in e["name"].lower():
            print(f"{e['i']:6d} {e['cs']:10d} {e['us']:10d}  {e['name']}")


def cmd_get(a):
    arc = Archive(a.archive)
    Path(a.out).write_bytes(arc.data(arc.by_name[a.name]))


def cmd_model(a):
    arc = Archive(a.archive)
    tot = [0, 0]
    for m in read_model(arc):
        if a.grep and a.grep.lower() not in m.name.lower():
            continue
        try:
            vb, s, idx = m.blocks()
            tri = m.triangles(idx)
        except ValueError as e:
            print(f"{m.index:5d} {m.name}: {e}")
            continue
        tot[0] += len(vb) // s
        tot[1] += len(tri)
        print(f"{m.index:5d} {m.name:32s} rec{m.length} {m.kind:5s} stride {s:2d} verts {len(vb) // s:5d} tris {len(tri):5d}"
              f"  diffuse {m.diffuse} lightmap {m.lightmap} alphatest {int(m.alpha_test)}")
    print(f"total {tot[0]} vertices, {tot[1]} triangles (per record, shared buffers counted per use)")


def cmd_tex(a):
    arc = Archive(a.archive)
    e = next(e for e in arc.entries if e["name"].startswith("tex_") and a.pattern in e["name"])
    r = decode_texture(arc.data(e))
    if r is None:
        sys.exit(f"{e['name']}: {e['us']} bytes fits no DXT chain")
    fmt, w, h, rgba = r
    write_png(a.out, w, h, rgba)
    print(f"{e['name']}  {fmt} {w}x{h}")


def cmd_texstats(a):
    arc = Archive(a.archive)
    fm, sz, miss = collections.Counter(), collections.Counter(), 0
    for e in arc.entries:
        if not e["name"].startswith("tex_"):
            continue
        c = texture_candidates(e["us"])
        if not c:
            miss += 1
            continue
        fm[c[0][0]] += 1
        sz[max(c[0][1], c[0][2])] += 1
    print("formats", dict(fm), "undecoded", miss)
    print("longest side", sorted(sz.items()))


def cmd_ai(a):
    pts = ai_line(Path(a.file).read_bytes())
    length = sum(((pts[i][0] - pts[i - 1][0]) ** 2 + (pts[i][1] - pts[i - 1][1]) ** 2) ** 0.5 for i in range(1, len(pts)))
    print(f"{len(pts)} waypoints, line {length:,.1f} m, first {pts[0]}")


def cmd_col(a):
    hd, tris = read_col(Path(a.file).read_bytes())
    kinds = collections.Counter(k for k, _p, _n in tris)
    print(hd, f"{len(tris)} triangles, kinds {sorted(kinds.items(), key=lambda kv: -kv[1])}")


def cmd_check(a):
    arc = Archive(a.archive)
    meshes = read_model(arc)
    bad = 0
    for m in meshes:
        try:
            vb, s, idx = m.blocks()
            if len(arc.data(m.vb)) != m.vbytes + 2 * m.nidx or max(m.triangles(idx), default=(0,))[0] < 0:
                raise ValueError("size")
        except Exception as e:
            bad += 1
            print("mesh", m.index, m.name, e)
    nt = sum(1 for e in arc.entries if e["name"].startswith("tex_"))
    nd = sum(1 for e in arc.entries if e["name"].startswith("tex_") and texture_candidates(e["us"]))
    print(f"{len(meshes)} meshes ({bad} bad), {nd} of {nt} textures have a DXT chain size")
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sp = ap.add_subparsers(dest="cmd", required=True)
    for name, fn, args in (("info", cmd_info, ["archive"]), ("ls", cmd_ls, ["archive"]),
                           ("get", cmd_get, ["archive", "name", "out"]), ("model", cmd_model, ["archive"]),
                           ("tex", cmd_tex, ["archive", "pattern", "out"]), ("texstats", cmd_texstats, ["archive"]),
                           ("ai", cmd_ai, ["file"]), ("col", cmd_col, ["file"]), ("check", cmd_check, ["archive"])):
        p = sp.add_parser(name)
        for x in args:
            p.add_argument(x)
        if name in ("ls", "model"):
            p.add_argument("--grep")
        p.set_defaults(func=fn)
    a = ap.parse_args()
    return a.func(a) or 0


if __name__ == "__main__":
    sys.exit(main())
