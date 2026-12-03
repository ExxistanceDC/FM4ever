#!/usr/bin/env python3
"""Xbox 360 `.xds` textures (Forza Motorsport 4, Forza Horizon): header info, export to PNG, import
from PNG.

    python xds.py info <file.xds> [...]
    python xds.py export <file.xds> <out.png>          base level -> RGBA PNG
    python xds.py import <in.png> <template.xds> <out.xds>
                                                       RGBA PNG of the template's size -> the
                                                       template's header, format, tiling and endian
    python xds.py roundtrip <file.xds> [...]           export -> import must give the same bytes,
                                                       and export(import(export)) the same pixels

An .xds inside a Forza zip can be named as `<archive.zip>::<member>` (read with fzip.py), e.g.
`data\\extracted\\disc1\\media\\UI\\Textures.zip::Thumbnails/Thumbnail_1131.xds`.  A `.xdc` (the
game's compressed renders, e.g. the garage thumbnails in the profile save) is read as the `.xds`
it inflates to.

Stdlib only (zlib for
PNG). Evidence and layout:

File layout [V]: a 52-byte big-endian header = the XDK's D3DBaseTexture (Common 3, ReferenceCount 1,
Fence, ReadFence, Identifier, BaseFlush, MipFlush) whose last six dwords (0x1C..0x33) are the Xenos
texture fetch constant, then the texture exactly as the GPU reads it, base address 0 = file offset
0x34.  Fetch-constant bit layout: sdk\\rexglue-sdk\\include\\rex\\graphics\\xenos.h
(xe_gpu_texture_fetch_t).  2D tiling: a Python port of GetTiledOffset2D in
sdk\\rexglue-sdk\\src\\graphics\\pipeline\\texture\\util.cpp; base-level size as
GetGuestTextureLayout there (row pitch aligned to 32 blocks, height to 32 blocks, 4 KiB).

Pixel order: the raw level is first endian-swapped as the GPU does (fetch-constant endian field,
on the memory words), then untiled; the swapped texel's components are X, Y, Z, W from the low
bits (for k_8_8_8_8: bytes 0..3), and the fetch constant's swizzle picks R, G, B, A from them.  FM4
thumbnails are k_8_8_8_8, endian 8in32, swizzle ZYXW (octal 3012): the file stores A, R, G, B.

Formats decoded: 8_8_8_8 (and _A, _AS_16_16_16_16), 8, 8_8, 5_6_5, 1_5_5_5, 4_4_4_4, DXT1, DXT2_3,
DXT4_5 (and their _AS_16_16_16_16), DXN, DXT3A, DXT5A.  Import (encode) supports the uncompressed
formats with one mip level (thumbnails, UI art); DXT encoding is not implemented.
"""
import argparse
import struct
import sys
import zlib
from pathlib import Path

HEADER_SIZE = 0x34
FETCH_OFFSET = 0x1C
HEADER_FIELDS = ("Common", "ReferenceCount", "Fence", "ReadFence", "Identifier", "BaseFlush", "MipFlush")

# TextureFormat (xenos.h): name, block width/height, bytes per block, decoder kind
FORMATS = {
    2: ("k_8", 1, 1, 1, "8"),
    3: ("k_1_5_5_5", 1, 1, 2, "1555"),
    4: ("k_5_6_5", 1, 1, 2, "565"),
    6: ("k_8_8_8_8", 1, 1, 4, "8888"),
    10: ("k_8_8", 1, 1, 2, "88"),
    14: ("k_8_8_8_8_A", 1, 1, 4, "8888"),
    15: ("k_4_4_4_4", 1, 1, 2, "4444"),
    18: ("k_DXT1", 4, 4, 8, "dxt1"),
    19: ("k_DXT2_3", 4, 4, 16, "dxt3"),
    20: ("k_DXT4_5", 4, 4, 16, "dxt5"),
    49: ("k_DXN", 4, 4, 16, "dxn"),
    50: ("k_8_8_8_8_AS_16_16_16_16", 1, 1, 4, "8888"),
    51: ("k_DXT1_AS_16_16_16_16", 4, 4, 8, "dxt1"),
    52: ("k_DXT2_3_AS_16_16_16_16", 4, 4, 16, "dxt3"),
    53: ("k_DXT4_5_AS_16_16_16_16", 4, 4, 16, "dxt5"),
    58: ("k_DXT3A", 4, 4, 8, "dxt3a"),
    59: ("k_DXT5A", 4, 4, 8, "dxt5a"),
}
ENCODABLE = ("8888", "8", "88", "565", "1555", "4444")
ENDIANS = ("none", "8in16", "8in32", "16in32")
DIMENSIONS = ("1D", "2D", "3D", "cube")
SWIZZLE_CHARS = "XYZW01??"


def align(v, a):
    return (v + a - 1) // a * a


# ----------------------------------------------------------------------------------------------
# Header

class Fetch:
    """The six fetch-constant dwords, decoded (xenos.h xe_gpu_texture_fetch_t)."""

    def __init__(self, dwords):
        d0, d1, d2, d3, d4, d5 = self.dwords = list(dwords)
        self.type = d0 & 3
        self.clamp = ((d0 >> 10) & 7, (d0 >> 13) & 7, (d0 >> 16) & 7)
        self.pitch = ((d0 >> 22) & 0x1FF) << 5             # texels
        self.tiled = (d0 >> 31) & 1
        self.format = d1 & 0x3F
        self.endian = (d1 >> 6) & 3
        self.stacked = (d1 >> 10) & 1
        self.base_address = (d1 >> 12) << 12
        self.dimension = (d5 >> 9) & 3
        if self.dimension == 2:                             # 3D: 11/11/10 bits
            self.width, self.height, self.depth = (d2 & 0x7FF) + 1, ((d2 >> 11) & 0x7FF) + 1, (d2 >> 22) + 1
        else:
            self.width, self.height, self.depth = (d2 & 0x1FFF) + 1, ((d2 >> 13) & 0x1FFF) + 1, (d2 >> 26) + 1
        self.num_format = d3 & 1
        self.swizzle = [((d3 >> 1) >> (3 * i)) & 7 for i in range(4)]
        self.exp_adjust = ((d3 >> 13) & 0x3F) - (64 if (d3 >> 18) & 1 else 0)
        self.mip_min = (d4 >> 2) & 0xF
        self.mip_max = (d4 >> 6) & 0xF
        self.packed_mips = (d5 >> 11) & 1
        self.mip_address = (d5 >> 12) << 12


class Xds:
    def __init__(self, data, name="<xds>"):
        if len(data) < HEADER_SIZE:
            raise ValueError(f"{name}: {len(data)} bytes, shorter than the 52-byte header")
        self.name = name
        self.data = bytes(data)
        self.header = struct.unpack_from(">7I", data, 0)
        self.fetch = Fetch(struct.unpack_from(">6I", data, FETCH_OFFSET))
        f = self.fetch
        if f.format not in FORMATS:
            self.fmt = None
            return
        self.fmt = FORMATS[f.format]
        _, bw, bh, bpb, _ = self.fmt
        self.wb = (f.width + bw - 1) // bw                   # blocks
        self.hb = (f.height + bh - 1) // bh
        self.pitch_blocks = align((align(f.pitch, bw)) // bw, 32)
        self.row_bytes = self.pitch_blocks * bpb
        self.level_bytes = align(self.row_bytes * align(self.hb, 32), 4096)
        self.base_offset = HEADER_SIZE + f.base_address

    @classmethod
    def load(cls, spec):
        return cls(read_spec(spec), str(spec))

    @property
    def format_name(self):
        return self.fmt[0] if self.fmt else f"format {self.fetch.format}"

    def check(self):
        f = self.fetch
        if self.fmt is None:
            raise ValueError(f"{self.name}: texture format {f.format} not supported")
        if f.dimension != 1 or f.stacked:
            raise ValueError(f"{self.name}: only plain 2D textures are supported ({DIMENSIONS[f.dimension]}, "
                             f"stacked {f.stacked})")
        if self.base_offset + self.level_bytes > len(self.data):
            raise ValueError(f"{self.name}: base level needs {self.level_bytes:#x} bytes at {self.base_offset:#x}, "
                             f"file is {len(self.data):#x}")

    # -- raw level <-> linear blocks (GPU byte order) ------------------------------------------
    def _linear_blocks(self):
        self.check()
        raw = endian_swap(self.data[self.base_offset:self.base_offset + self.level_bytes], self.fetch.endian)
        bpb = self.fmt[3]
        if self.fetch.tiled:
            return untile(raw, self.wb, self.hb, self.pitch_blocks, bpb)
        out = bytearray(self.wb * self.hb * bpb)
        n = self.wb * bpb
        for y in range(self.hb):
            out[y * n:(y + 1) * n] = raw[y * self.row_bytes:y * self.row_bytes + n]
        return out

    def _with_linear_blocks(self, lin):
        """A new file: this one with the base level replaced by `lin` (GPU byte order)."""
        raw = endian_swap(self.data[self.base_offset:self.base_offset + self.level_bytes], self.fetch.endian)
        bpb = self.fmt[3]
        if self.fetch.tiled:
            tile_into(raw, lin, self.wb, self.hb, self.pitch_blocks, bpb)
        else:
            n = self.wb * bpb
            for y in range(self.hb):
                raw[y * self.row_bytes:y * self.row_bytes + n] = lin[y * n:(y + 1) * n]
        out = bytearray(self.data)
        out[self.base_offset:self.base_offset + self.level_bytes] = endian_swap(raw, self.fetch.endian)
        return bytes(out)

    # -- pixels --------------------------------------------------------------------------------
    def decode_rgba(self):
        """(width, height, RGBA bytes) of the base level, swizzle applied."""
        f = self.fetch
        kind = self.fmt[4]
        lin = self._linear_blocks()
        if kind in ("8888", "8", "88", "565", "1555", "4444"):
            comps = unpack_components(lin, kind)                  # XYZW per texel, padded width = wb
            rgba = apply_swizzle(comps, f.swizzle)
            return f.width, f.height, crop(rgba, self.wb, f.width, f.height)
        xyzw = decode_blocks(lin, kind, self.wb, self.hb)          # XYZW, wb*4 x hb*4
        rgba = apply_swizzle(xyzw, f.swizzle)
        return f.width, f.height, crop(rgba, self.wb * 4, f.width, f.height)

    def encode_rgba(self, width, height, rgba):
        """The file bytes with the base level replaced by an RGBA image of the texture's size."""
        f = self.fetch
        kind = self.fmt[4] if self.fmt else None
        if kind not in ENCODABLE:
            raise ValueError(f"{self.name}: import into {self.format_name} is not supported "
                             f"(uncompressed formats only: no DXT encoder)")
        if f.mip_max > 0:
            raise ValueError(f"{self.name}: has {f.mip_max + 1} mip levels; import supports single-level "
                             f"textures only")
        if (width, height) != (f.width, f.height):
            raise ValueError(f"image is {width}x{height}, the texture is {f.width}x{f.height}")
        lin = self._linear_blocks()
        comps = unpack_components(lin, kind)
        full = uncrop(rgba, width, height, self.wb, apply_swizzle(comps, f.swizzle))
        comps = unapply_swizzle(full, f.swizzle, comps)
        return self._with_linear_blocks(pack_components(comps, kind))

    def describe(self):
        f = self.fetch
        lines = [f"{self.name}: {len(self.data):,} bytes"]
        lines.append("  header: " + ", ".join(f"{n} {v:#x}" for n, v in zip(HEADER_FIELDS, self.header)))
        lines.append("  fetch constant: " + " ".join(f"{d:08X}" for d in f.dwords))
        sw = "".join(SWIZZLE_CHARS[s] for s in f.swizzle)
        lines.append(f"  {DIMENSIONS[f.dimension]} {f.width}x{f.height}" + (f"x{f.depth}" if f.dimension == 2 else "")
                     + f", format {f.format} {self.format_name}, endian {f.endian} {ENDIANS[f.endian]}, "
                     f"{'tiled' if f.tiled else 'linear'}, pitch {f.pitch}, swizzle {sw} (R,G,B,A <- "
                     f"{', '.join(SWIZZLE_CHARS[s] for s in f.swizzle)}), num_format {f.num_format}, "
                     f"exp_adjust {f.exp_adjust}")
        lines.append(f"  mips {f.mip_min}..{f.mip_max} ({f.mip_max + 1} level{'s' if f.mip_max else ''}), "
                     f"packed mips {f.packed_mips}, base address {f.base_address:#x}, mip address {f.mip_address:#x}")
        if self.fmt:
            end = self.base_offset + self.level_bytes
            lines.append(f"  base level: {self.wb}x{self.hb} blocks of {self.fmt[3]} bytes, row pitch "
                         f"{self.row_bytes} bytes, {self.level_bytes:,} bytes at file offset {self.base_offset:#x}"
                         f"; mips/rest {len(self.data) - end:,} bytes")
            if f.format == 6 and f.endian == 2 and f.swizzle == [2, 1, 0, 3]:
                lines.append("  byte order in the file: A R G B (D3DFMT_A8R8G8B8, big-endian)")
        if self.fmt and self.fmt[4] in ENCODABLE and f.mip_max == 0 and f.dimension == 1 and not f.stacked:
            lines.append("  import: supported")
        return "\n".join(lines)


# ----------------------------------------------------------------------------------------------
# Endian, tiling

def endian_swap(data, endian):
    b = bytearray(data)
    if endian == 0:
        return b
    out = bytearray(len(b))
    n = len(b) - len(b) % (2 if endian == 1 else 4)
    if endian == 1:                                     # 8in16
        out[0:n:2], out[1:n:2] = b[1:n:2], b[0:n:2]
    elif endian == 2:                                   # 8in32
        out[0:n:4], out[1:n:4], out[2:n:4], out[3:n:4] = b[3:n:4], b[2:n:4], b[1:n:4], b[0:n:4]
    else:                                               # 16in32
        out[0:n:4], out[1:n:4], out[2:n:4], out[3:n:4] = b[2:n:4], b[3:n:4], b[0:n:4], b[1:n:4]
    out[n:] = b[n:]
    return out


# The C of the track importers (track_native: setup\native\fm4track.c) for untile, tile_into and
# decode_blocks, once a track builder turns it on (use_native); the same bytes. Everything else that reads
# textures (the car converters) stays on the Python here.
_NATIVE = None


def use_native(on=True):
    """Turn the C on (when the library is there) or off for this process; returns the bindings or None."""
    global _NATIVE
    _NATIVE = None
    if on:
        try:
            import track_native
        except ImportError:
            return None
        _NATIVE = track_native if track_native.lib() is not None else None
    return _NATIVE


def tiled_offset_2d(x, y, pitch, log2_bpb):
    """Byte offset of block (x, y) in a tiled 2D level (port of texture_util::GetTiledOffset2D;
    `pitch` in blocks)."""
    pitch = align(pitch, 32)
    macro = ((x >> 5) + (y >> 5) * (pitch >> 5)) << (log2_bpb + 7)
    micro = ((x & 7) + ((y & 0xE) << 2)) << log2_bpb
    offset = macro + ((micro & ~0xF) << 1) + (micro & 0xF) + ((y & 1) << 4)
    return (((offset & ~0x1FF) << 3) + ((y & 16) << 7) + ((offset & 0x1C0) << 2)
            + (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (offset & 0x3F))


def _runs(wb, bpb):
    """Blocks per contiguous run: inside an 8-block group, 16 bytes stay contiguous."""
    return max(1, min(8, 16 // bpb))


def untile(raw, wb, hb, pitch_blocks, bpb):
    if _NATIVE is not None:
        out = _NATIVE.untile(raw, wb, hb, pitch_blocks, bpb)
        if out is not None:
            if _NATIVE.CHECK:
                _NATIVE.check("untile", out, untile_py(raw, wb, hb, pitch_blocks, bpb))
            return out
    return untile_py(raw, wb, hb, pitch_blocks, bpb)


def untile_py(raw, wb, hb, pitch_blocks, bpb):
    log2 = bpb.bit_length() - 1
    run = _runs(wb, bpb)
    out = bytearray(wb * hb * bpb)
    row = wb * bpb
    for y in range(hb):
        o = y * row
        for x in range(0, wb, run):
            s = tiled_offset_2d(x, y, pitch_blocks, log2)
            n = min(run, wb - x) * bpb
            out[o + x * bpb:o + x * bpb + n] = raw[s:s + n]
    return out


def tile_into(raw, lin, wb, hb, pitch_blocks, bpb):
    if _NATIVE is not None:
        want = None
        if _NATIVE.CHECK and isinstance(raw, bytearray):
            want = bytearray(raw)
            tile_into_py(want, lin, wb, hb, pitch_blocks, bpb)
        if _NATIVE.tile_into(raw, lin, wb, hb, pitch_blocks, bpb):
            if want is not None:
                _NATIVE.check("tile_into", raw, want)
            return
    tile_into_py(raw, lin, wb, hb, pitch_blocks, bpb)


def tile_into_py(raw, lin, wb, hb, pitch_blocks, bpb):
    log2 = bpb.bit_length() - 1
    run = _runs(wb, bpb)
    row = wb * bpb
    for y in range(hb):
        o = y * row
        for x in range(0, wb, run):
            s = tiled_offset_2d(x, y, pitch_blocks, log2)
            n = min(run, wb - x) * bpb
            raw[s:s + n] = lin[o + x * bpb:o + x * bpb + n]


def selftest_tiling():
    """The 16-byte-run shortcut must equal the per-block function (sizes and bytes per block)."""
    for bpb in (1, 2, 4, 8, 16):
        log2 = bpb.bit_length() - 1
        for wb, hb in ((32, 32), (40, 9), (192, 72), (7, 3)):
            pitch = align(wb, 32)
            size = align(pitch * bpb * align(hb, 32), 4096)
            raw = bytes((i * 7 + (i >> 8)) & 0xFF for i in range(size))
            ref = bytearray()
            for y in range(hb):
                for x in range(wb):
                    s = tiled_offset_2d(x, y, pitch, log2)
                    ref += raw[s:s + bpb]
            if untile(raw, wb, hb, pitch, bpb) != ref:
                raise AssertionError(f"untile shortcut wrong for bpb {bpb}, {wb}x{hb}")
            back = bytearray(size)
            tile_into(back, ref, wb, hb, pitch, bpb)
            if untile(back, wb, hb, pitch, bpb) != ref:
                raise AssertionError(f"tile_into wrong for bpb {bpb}, {wb}x{hb}")
    return True


# ----------------------------------------------------------------------------------------------
# Components (XYZW, 4 bytes per texel) <-> GPU-order texels

def unpack_components(lin, kind):
    n = len(lin) // {"8888": 4, "8": 1, "88": 2, "565": 2, "1555": 2, "4444": 2}[kind]
    out = bytearray(n * 4)
    if kind == "8888":
        return bytearray(lin)
    if kind == "8":                                     # only component replicated (xenos.h k_8_A)
        for c in range(4):
            out[c::4] = lin
        return out
    if kind == "88":
        out[0::4] = lin[0::2]
        out[1::4] = out[2::4] = out[3::4] = lin[1::2]
        return out
    vals = struct.unpack(f"<{n}H", bytes(lin))
    if kind == "565":
        x = bytes((((v & 31) << 3) | ((v & 31) >> 2)) for v in vals)
        y = bytes(((((v >> 5) & 63) << 2) | (((v >> 5) & 63) >> 4)) for v in vals)
        z = bytes(((((v >> 11) & 31) << 3) | (((v >> 11) & 31) >> 2)) for v in vals)
        out[0::4], out[1::4], out[2::4], out[3::4] = x, y, z, z
    elif kind == "1555":
        out[0::4] = bytes((((v & 31) << 3) | ((v & 31) >> 2)) for v in vals)
        out[1::4] = bytes(((((v >> 5) & 31) << 3) | (((v >> 5) & 31) >> 2)) for v in vals)
        out[2::4] = bytes(((((v >> 10) & 31) << 3) | (((v >> 10) & 31) >> 2)) for v in vals)
        out[3::4] = bytes(255 if v >> 15 else 0 for v in vals)
    else:                                               # 4444
        for c in range(4):
            out[c::4] = bytes((((v >> (4 * c)) & 15) * 17) for v in vals)
    return out


def pack_components(comps, kind):
    if kind == "8888":
        return bytearray(comps)
    if kind == "8":
        return bytearray(comps[0::4])
    if kind == "88":
        out = bytearray(len(comps) // 2)
        out[0::2], out[1::2] = comps[0::4], comps[1::4]
        return out
    x, y, z, w = comps[0::4], comps[1::4], comps[2::4], comps[3::4]
    if kind == "565":
        vals = [(a >> 3) | ((b >> 2) << 5) | ((c >> 3) << 11) for a, b, c in zip(x, y, z)]
    elif kind == "1555":
        vals = [(a >> 3) | ((b >> 3) << 5) | ((c >> 3) << 10) | ((d >= 128) << 15) for a, b, c, d in zip(x, y, z, w)]
    else:
        vals = [(a >> 4) | ((b >> 4) << 4) | ((c >> 4) << 8) | ((d >> 4) << 12) for a, b, c, d in zip(x, y, z, w)]
    return bytearray(struct.pack(f"<{len(vals)}H", *vals))


def apply_swizzle(comps, swizzle):
    n = len(comps) // 4
    out = bytearray(n * 4)
    for i, s in enumerate(swizzle):
        if s < 4:
            out[i::4] = comps[s::4]
        elif s == 5:
            out[i::4] = b"\xFF" * n
    return out


def unapply_swizzle(rgba, swizzle, template):
    """Components from an RGBA image; a component no channel selects keeps the template's value."""
    out = bytearray(template)
    for i, s in enumerate(swizzle):
        if s < 4:
            out[s::4] = rgba[i::4]
    return out


def crop(img, stride_px, w, h):
    if stride_px == w and len(img) == w * h * 4:
        return bytes(img)
    out = bytearray(w * h * 4)
    for y in range(h):
        out[y * w * 4:(y + 1) * w * 4] = img[y * stride_px * 4:y * stride_px * 4 + w * 4]
    return bytes(out)


def uncrop(rgba, w, h, stride_px, full):
    out = bytearray(full)
    for y in range(h):
        out[y * stride_px * 4:y * stride_px * 4 + w * 4] = rgba[y * w * 4:(y + 1) * w * 4]
    return out


# ----------------------------------------------------------------------------------------------
# Block-compressed decode (GPU byte order = standard little-endian BC blocks)

def _c565(c):
    r, g, b = (c >> 11) & 31, (c >> 5) & 63, c & 31
    return ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))


def _color_block(blk, four):
    c0, c1, bits = struct.unpack_from("<HHI", blk, 0)
    a, b = _c565(c0), _c565(c1)
    if four or c0 > c1:
        pal = [a + (255,), b + (255,), tuple((2 * p + q) // 3 for p, q in zip(a, b)) + (255,),
               tuple((p + 2 * q) // 3 for p, q in zip(a, b)) + (255,)]
    else:
        pal = [a + (255,), b + (255,), tuple((p + q) // 2 for p, q in zip(a, b)) + (255,), (0, 0, 0, 0)]
    return [pal[(bits >> (2 * t)) & 3] for t in range(16)]


def _alpha_block(blk):
    a0, a1 = blk[0], blk[1]
    bits = int.from_bytes(blk[2:8], "little")
    if a0 > a1:
        pal = [a0, a1] + [((7 - i) * a0 + i * a1) // 7 for i in range(1, 7)]
    else:
        pal = [a0, a1] + [((5 - i) * a0 + i * a1) // 5 for i in range(1, 5)] + [0, 255]
    return [pal[(bits >> (3 * t)) & 7] for t in range(16)]


def decode_blocks(lin, kind, wb, hb):
    if _NATIVE is not None:
        out = _NATIVE.xds_decode_blocks(lin, kind, wb, hb)
        if out is not None:
            if _NATIVE.CHECK:
                _NATIVE.check("xds_decode_blocks", out, decode_blocks_py(lin, kind, wb, hb))
            return out
    return decode_blocks_py(lin, kind, wb, hb)


def decode_blocks_py(lin, kind, wb, hb):
    bpb = 8 if kind in ("dxt1", "dxt3a", "dxt5a") else 16
    w = wb * 4
    out = bytearray(w * hb * 4 * 4)
    for by in range(hb):
        for bx in range(wb):
            blk = lin[(by * wb + bx) * bpb:(by * wb + bx + 1) * bpb]
            if kind == "dxt1":
                tex = _color_block(blk, False)
            elif kind == "dxt3":
                col = _color_block(blk[8:], True)
                tex = [c[:3] + ((((blk[t >> 1] >> (4 * (t & 1))) & 15) * 17),) for t, c in enumerate(col)]
            elif kind == "dxt5":
                al = _alpha_block(blk[:8])
                tex = [c[:3] + (al[t],) for t, c in enumerate(_color_block(blk[8:], True))]
            elif kind == "dxn":
                xs, ys = _alpha_block(blk[:8]), _alpha_block(blk[8:])
                tex = [(xs[t], ys[t], ys[t], ys[t]) for t in range(16)]
            elif kind == "dxt5a":
                al = _alpha_block(blk)
                tex = [(v, v, v, v) for v in al]
            else:                                       # dxt3a: 4-bit values
                tex = [((((blk[t >> 1] >> (4 * (t & 1))) & 15) * 17),) * 4 for t in range(16)]
            for t, px in enumerate(tex):
                o = ((by * 4 + (t >> 2)) * w + bx * 4 + (t & 3)) * 4
                out[o:o + 4] = bytes(px)
    return out


# ----------------------------------------------------------------------------------------------
# PNG (stdlib)

PNG_SIG = b"\x89PNG\r\n\x1a\n"


def _chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


def write_png(path, width, height, rgba):
    """8-bit RGBA, non-interlaced; each row with the Sub filter (smaller files, exact)."""
    rows = bytearray()
    stride = width * 4
    for y in range(height):
        row = rgba[y * stride:(y + 1) * stride]
        sub = bytearray(stride)
        sub[:4] = row[:4]
        sub[4:] = bytes((a - b) & 0xFF for a, b in zip(row[4:], row[:-4]))
        rows += b"\x01" + sub
    data = PNG_SIG + _chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
    data += _chunk(b"IDAT", zlib.compress(bytes(rows), 9)) + _chunk(b"IEND", b"")
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_bytes(data)


def _paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def read_png(path):
    """(width, height, RGBA bytes).  Colour types 0, 2, 3, 4, 6; bit depth 8 or 16 (1/2/4 for grey
    and palette); non-interlaced."""
    data = Path(path).read_bytes()
    if data[:8] != PNG_SIG:
        raise ValueError(f"{path}: not a PNG")
    pos, idat, plte, trns = 8, bytearray(), None, None
    while pos < len(data):
        n, tag = struct.unpack_from(">I4s", data, pos)
        body = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if tag == b"IHDR":
            width, height, depth, ctype, _, _, interlace = struct.unpack(">IIBBBBB", body)
        elif tag == b"PLTE":
            plte = body
        elif tag == b"tRNS":
            trns = body
        elif tag == b"IDAT":
            idat += body
        elif tag == b"IEND":
            break
    if interlace:
        raise ValueError(f"{path}: interlaced PNG; save it non-interlaced")
    chans = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]
    bits = depth * chans
    stride = (width * bits + 7) // 8
    bpp = max(1, bits // 8)
    raw = zlib.decompress(bytes(idat))
    prev = bytearray(stride)
    rows = []
    for y in range(height):
        ft = raw[y * (stride + 1)]
        cur = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if ft == 1:
            for i in range(bpp, stride):
                cur[i] = (cur[i] + cur[i - bpp]) & 0xFF
        elif ft == 2:
            cur = bytearray((a + b) & 0xFF for a, b in zip(cur, prev))
        elif ft == 3:
            for i in range(stride):
                cur[i] = (cur[i] + (((cur[i - bpp] if i >= bpp else 0) + prev[i]) >> 1)) & 0xFF
        elif ft == 4:
            for i in range(stride):
                left = cur[i - bpp] if i >= bpp else 0
                ul = prev[i - bpp] if i >= bpp else 0
                cur[i] = (cur[i] + _paeth(left, prev[i], ul)) & 0xFF
        elif ft != 0:
            raise ValueError(f"{path}: bad filter {ft} in row {y}")
        rows.append(cur)
        prev = cur
    out = bytearray(width * height * 4)
    for y, row in enumerate(rows):
        if depth == 16:
            row = row[0::2]                              # high byte of each sample
        elif depth < 8:
            mask = (1 << depth) - 1
            row = bytearray((row[(x * depth) >> 3] >> (8 - depth - ((x * depth) & 7))) & mask
                            for x in range(width))
            if ctype == 0:
                row = bytearray(v * 255 // mask for v in row)
        o = y * width * 4
        if ctype == 6:
            out[o:o + width * 4] = row[:width * 4]
        elif ctype == 2:
            seg = out[o:o + width * 4]
            seg[0::4], seg[1::4], seg[2::4] = row[0::3], row[1::3], row[2::3]
            seg[3::4] = b"\xFF" * width
            if trns and len(trns) == 6:
                key = (trns[1], trns[3], trns[5]) if depth != 16 else (trns[0], trns[2], trns[4])
                for x in range(width):
                    if tuple(seg[x * 4:x * 4 + 3]) == key:
                        seg[x * 4 + 3] = 0
            out[o:o + width * 4] = seg
        elif ctype == 4:
            seg = out[o:o + width * 4]
            seg[0::4] = seg[1::4] = seg[2::4] = row[0::2]
            seg[3::4] = row[1::2]
            out[o:o + width * 4] = seg
        elif ctype == 0:
            seg = out[o:o + width * 4]
            seg[0::4] = seg[1::4] = seg[2::4] = row[:width]
            seg[3::4] = b"\xFF" * width
            out[o:o + width * 4] = seg
        else:                                           # palette
            for x in range(width):
                i = row[x]
                a = trns[i] if trns and i < len(trns) else 255
                out[o + x * 4:o + x * 4 + 4] = bytes((plte[3 * i], plte[3 * i + 1], plte[3 * i + 2], a))
    has_alpha = ctype in (4, 6) or trns is not None
    return width, height, bytes(out), has_alpha


# ----------------------------------------------------------------------------------------------
# Input helpers, commands

def inflate_xdc(data):
    """A `.xdc` (the game's own renders, e.g. the garage thumbnails it saves in the profile as
    `Thumbnails\\Thumbnail_<garage id>.xdc`) is a compressed `.xds` [V, the player's
    save]: a 20-byte big-endian header - magic `cxds`, 2, uncompressed size, compressed size,
    uncompressed size again - then a raw DEFLATE stream of the whole `.xds` file."""
    magic, _version, usize, csize, _usize2 = struct.unpack(">4sIIII", data[:20])
    if magic != b"cxds":
        return data
    out = zlib.decompress(data[20:20 + csize], -15)
    if len(out) != usize:
        raise SystemExit(f"xdc: inflated {len(out)} bytes, header says {usize}")
    return out


def read_spec(spec):
    """File bytes; `<archive.zip>::<member>` reads a Forza zip entry; a `.xdc` (`cxds`) is
    inflated to its `.xds`."""
    spec = str(spec)
    if "::" in spec:
        arc, member = spec.split("::", 1)
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from fzip import FZip
        z = FZip(arc)
        try:
            return inflate_xdc(z.read(z.find(member)))
        finally:
            z.close()
    return inflate_xdc(Path(spec).read_bytes())


def export_png(spec, out_png):
    x = Xds.load(spec)
    w, h, rgba = x.decode_rgba()
    write_png(out_png, w, h, rgba)
    return x, w, h


def import_png(png, template_spec):
    t = Xds.load(template_spec)
    w, h, rgba, has_alpha = read_png(png)
    return t.encode_rgba(w, h, rgba), has_alpha


def cmd_info(args):
    for s in args.files:
        print(Xds.load(s).describe())
    return 0


def cmd_export(args):
    x, w, h = export_png(args.xds, args.png)
    print(f"{args.png}: {w}x{h} RGBA from {x.format_name}")
    return 0


def cmd_import(args):
    data, has_alpha = import_png(args.png, args.template)
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    Path(args.out).write_bytes(data)
    t = Xds.load(args.template)
    print(f"{args.out}: {len(data):,} bytes, {t.format_name} {t.fetch.width}x{t.fetch.height}, header and "
          f"fetch constant of {args.template}" + ("" if has_alpha else "; WARNING: the PNG has no alpha "
                                                     "channel, alpha set to 255 (opaque)"))
    return 0


def roundtrip(spec, tmp_dir):
    x = Xds.load(spec)
    w, h, rgba = x.decode_rgba()
    png = Path(tmp_dir) / (Path(str(spec).split("::")[-1]).stem + "_rt.png")
    write_png(png, w, h, rgba)
    w2, h2, rgba2, _ = read_png(png)
    if (w2, h2, rgba2) != (w, h, rgba):
        return f"PNG write/read changed pixels"
    if x.fmt[4] not in ENCODABLE or x.fetch.mip_max:
        return "export only (format not encodable)"
    back = x.encode_rgba(w2, h2, rgba2)
    if back != x.data:
        diff = next(i for i in range(min(len(back), len(x.data))) if back[i] != x.data[i])
        return f"import(export(x)) differs from x at byte {diff:#x}"
    if Xds(back).decode_rgba()[2] != rgba:
        return "export(import(export(x))) differs from export(x)"
    return None


def cmd_roundtrip(args):
    selftest_tiling()
    print("tiling: 16-byte-run untile/tile == per-block GetTiledOffset2D for 1/2/4/8/16-byte blocks")
    bad = 0
    for s in args.files:
        err = roundtrip(s, args.tmp)
        print(f"  {s}: {'OK (byte-identical, pixels identical)' if err is None else err}")
        bad += err is not None and not err.startswith("export only")
    print("OK" if not bad else f"{bad} failed")
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("info")
    p.add_argument("files", nargs="+")
    p = sub.add_parser("export")
    p.add_argument("xds")
    p.add_argument("png")
    p = sub.add_parser("import")
    p.add_argument("png")
    p.add_argument("template")
    p.add_argument("out")
    p = sub.add_parser("roundtrip")
    p.add_argument("files", nargs="+")
    p.add_argument("--tmp", default=str(Path(__file__).resolve().parents[2] / "data" / "mods" / "tmp"))
    args = ap.parse_args()
    return {"info": cmd_info, "export": cmd_export, "import": cmd_import, "roundtrip": cmd_roundtrip}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
