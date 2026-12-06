#!/usr/bin/env python3
"""Block-compressed texture decoding (BC1, BC3, BC4, BC5, BC7, signed BC4 / BC5), stdlib only.

    import bcn
    rgba = bcn.decode(fmt, data, width, height)      # bytes, width * height * 4 (RGBA8)
    px = bcn.decode_block(fmt, block)                # 16 RGBA tuples of one 4 x 4 block

fmt is "bc1", "bc3", "bc4", "bc5", "bc7", "bc4s" or "bc5s"; blocks in row-major order (the PC / DXGI layout).  BC5
gives R = x, G = y, B = 0, A = 255; BC4 gives grey.  bc4s / bc5s: the signed forms, their non-negative half scaled to
0..255 (_bc4s_values).  Used for Forza Motorsport 2023's .swatchbin textures (modelbin.py, fm23car.py).

Written from the formats as Microsoft documents them (Direct3D 11 "Texture Block Compression": BC1-BC5, and
the BC7 format: eight modes, endpoint p-bits, partition and anchor tables, index weights 2 / 3 / 4 bits,
channel rotation, index selection).  The 2-subset partition and anchor tables are the published ones; the
3-subset partition table was measured (scripts\\data\\bcn.py's selftest crafts one block per partition
and decodes it with a reference decoder).  `python bcn.py selftest` checks every partition and anchor
against Pillow's decoder (Tools\\py) and, given swatchbin files, whole textures texel by texel.
"""
import struct
import sys

# ---------------------------------------------------------------------------------------------- BC1-BC5

def _565(c):
    r, g, b = (c >> 11) & 31, (c >> 5) & 63, c & 31
    return ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))


def _bc1_colours(block, opaque_only):
    c0, c1, bits = struct.unpack_from("<HHI", block, 0)
    a, b = _565(c0), _565(c1)
    if c0 > c1 or opaque_only:
        # interpolation truncated (the formats leave the rounding open; Pillow's decoder truncates)
        cols = [a + (255,), b + (255,),
                tuple((2 * a[k] + b[k]) // 3 for k in range(3)) + (255,),
                tuple((a[k] + 2 * b[k]) // 3 for k in range(3)) + (255,)]
    else:
        cols = [a + (255,), b + (255,), tuple((a[k] + b[k]) // 2 for k in range(3)) + (255,), (0, 0, 0, 0)]
    return [cols[(bits >> (2 * i)) & 3] for i in range(16)]


def _bc4_values(block):
    a0, a1 = block[0], block[1]
    bits = int.from_bytes(block[2:8], "little")
    if a0 > a1:
        v = [a0, a1] + [((7 - k) * a0 + k * a1) // 7 for k in range(1, 7)]
    else:
        v = [a0, a1] + [((5 - k) * a0 + k * a1) // 5 for k in range(1, 5)] + [0, 255]
    return [v[(bits >> (3 * i)) & 7] for i in range(16)]


def _bc4s_values(block):
    """A signed BC4 block (BC4_SNORM: int8 endpoints, -128 read as -127; the six-value form's extra values -127 and
    127) as bytes 0..255 of its non-negative half: value * 255 / 127, rounded, negatives 0.  The newer Forza games store
    LDR maps this way with their content in 0..127 (TXCH codes 4 and 6: a flat normal reads 64 decoded as unsigned, 128
    here, as a code-5 map's) [V: FH5's and FM7's car zips and libraries]."""
    a0, a1 = max(-127, block[0] - 256 * (block[0] > 127)), max(-127, block[1] - 256 * (block[1] > 127))
    bits = int.from_bytes(block[2:8], "little")
    if a0 > a1:
        v = [7 * a0, 7 * a1] + [(7 - k) * a0 + k * a1 for k in range(1, 7)]
        d = 7
    else:
        v = [5 * a0, 5 * a1] + [(5 - k) * a0 + k * a1 for k in range(1, 5)] + [-5 * 127, 5 * 127]
        d = 5
    out = [min(255, (2 * max(0, x) * 255 + d * 127) // (2 * d * 127)) for x in v]
    return [out[(bits >> (3 * i)) & 7] for i in range(16)]


# ---------------------------------------------------------------------------------------------- BC7

# mode: subsets, partition bits, rotation bits, index-selection bits, colour bits, alpha bits,
#       endpoint p-bits, shared p-bits, index bits, secondary index bits
_MODES = [(3, 4, 0, 0, 4, 0, 1, 0, 3, 0), (2, 6, 0, 0, 6, 0, 0, 1, 3, 0), (3, 6, 0, 0, 5, 0, 0, 0, 2, 0),
          (2, 6, 0, 0, 7, 0, 1, 0, 2, 0), (1, 0, 2, 1, 5, 6, 0, 0, 2, 3), (1, 0, 2, 0, 7, 8, 0, 0, 2, 2),
          (1, 0, 0, 0, 7, 7, 1, 0, 4, 0), (2, 6, 0, 0, 5, 5, 1, 0, 2, 0)]
_WEIGHTS = {2: [0, 21, 43, 64], 3: [0, 9, 18, 27, 37, 46, 55, 64],
            4: [0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64]}

# 2 subsets: bit i set = texel i is in subset 1
_P2 = [0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80, 0xC800, 0xFFEC, 0xFE80, 0xE800, 0xFFE8,
       0xFF00, 0xFFF0, 0xF000, 0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310, 0x3100, 0x8CCE, 0x088C, 0x3110,
       0x6666, 0x366C, 0x17E8, 0x0FF0, 0x718E, 0x399C, 0xAAAA, 0xF0F0, 0x5A5A, 0x33CC, 0x3C3C, 0x55AA, 0x9696,
       0xA55A, 0x73CE, 0x13C8, 0x324C, 0x3BDC, 0x6996, 0xC33C, 0x9966, 0x0660, 0x0272, 0x04E4, 0x4E40, 0x2720,
       0xC936, 0x936C, 0x39C6, 0x639C, 0x9336, 0x9CC6, 0x817E, 0xE718, 0xCCF0, 0x0FCC, 0x7744, 0xEE22]
_A2 = [15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2, 8, 2, 2, 8, 8, 15, 2, 8, 2, 2, 8, 8,
       2, 2, 15, 15, 6, 8, 2, 8, 15, 15, 2, 8, 2, 2, 2, 15, 15, 6, 6, 2, 6, 8, 15, 15, 2, 2, 15, 15, 15, 15, 15, 2,
       2, 15]
_A3A = [3, 3, 15, 15, 8, 3, 15, 15, 8, 8, 6, 6, 6, 5, 3, 3, 3, 3, 8, 15, 3, 3, 6, 10, 5, 8, 8, 6, 8, 5, 15, 15,
        8, 15, 3, 5, 6, 10, 8, 15, 15, 3, 15, 5, 15, 15, 15, 15, 3, 15, 5, 5, 5, 8, 5, 10, 5, 10, 8, 13, 15, 12, 3, 3]
_A3B = [15, 8, 8, 3, 15, 15, 3, 8, 15, 15, 15, 15, 15, 15, 15, 8, 15, 8, 15, 3, 15, 8, 15, 8, 3, 15, 6, 10, 15, 15,
        10, 8, 15, 3, 15, 10, 10, 8, 9, 10, 6, 15, 8, 15, 3, 6, 6, 8, 15, 3, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
        3, 15, 15, 8]
# 3 subsets: 16 texels, 2 bits each (subset of texel i in bits 2i..2i+1); measured, see the module docstring
_P3 = [0xAA685050, 0x6A5A5040, 0x5A5A4200, 0x5450A0A8, 0xA5A50000, 0xA0A05050, 0x5555A0A0, 0x5A5A5050,
       0xAA550000, 0xAA555500, 0xAAAA5500, 0x90909090, 0x94949494, 0xA4A4A4A4, 0xA9A59450, 0x2A0A4250,
       0xA5945040, 0x0A425054, 0xA5A5A500, 0x55A0A0A0, 0xA8A85454, 0x6A6A4040, 0xA4A45000, 0x1A1A0500,
       0x0050A4A4, 0xAAA59090, 0x14696914, 0x69691400, 0xA08585A0, 0xAA821414, 0x50A4A450, 0x6A5A0200,
       0xA9A58000, 0x5090A0A8, 0xA8A09050, 0x24242424, 0x00AA5500, 0x24924924, 0x24499224, 0x50A50A50,
       0x500AA550, 0xAAAA4444, 0x66660000, 0xA5A0A5A0, 0x50A050A0, 0x69286928, 0x44AAAA44, 0x66666600,
       0xAA444444, 0x54A854A8, 0x95809580, 0x96969600, 0xA85454A8, 0x80959580, 0xAA141414, 0x96960000,
       0xAAAA1414, 0xA05050A0, 0xA0A5A5A0, 0x96000000, 0x40804080, 0xA9A8A9A8, 0xAAAAAA44, 0x2A4A5254]


def _subsets(ns, part):
    if ns == 1:
        return [0] * 16, [0]
    if ns == 2:
        m = _P2[part]
        return [(m >> i) & 1 for i in range(16)], [0, _A2[part]]
    v = _P3[part]
    return [(v >> (2 * i)) & 3 for i in range(16)], [0, _A3A[part], _A3B[part]]


def _expand(v, n):
    v <<= 8 - n
    return v | (v >> n)


def _bc7_block(block):
    bits = int.from_bytes(block, "little")
    pos = 0

    def take(n):
        nonlocal pos
        v = (bits >> pos) & ((1 << n) - 1)
        pos += n
        return v
    mode = 0
    while mode < 8 and not (bits >> mode) & 1:
        mode += 1
    if mode == 8:
        return [(0, 0, 0, 0)] * 16
    pos = mode + 1
    ns, pb, rb, isb, cb, ab, epb, spb, ib, ib2 = _MODES[mode]
    part, rot, isel = take(pb), take(rb), take(isb)
    ep = [[0, 0, 0, 0] for _ in range(2 * ns)]
    for ch in range(3):
        for e in range(2 * ns):
            ep[e][ch] = take(cb)
    for e in range(2 * ns):
        ep[e][3] = take(ab) if ab else 255
    cbits, abits = cb, ab
    if epb:
        for e in range(2 * ns):
            p = take(1)
            for ch in range(3 if not ab else 4):
                ep[e][ch] = (ep[e][ch] << 1) | p
        cbits += 1
        abits += 1 if ab else 0
    elif spb:
        for s in range(ns):
            p = take(1)
            for e in (2 * s, 2 * s + 1):
                for ch in range(3 if not ab else 4):
                    ep[e][ch] = (ep[e][ch] << 1) | p
        cbits += 1
        abits += 1 if ab else 0
    for e in ep:
        for ch in range(3):
            e[ch] = _expand(e[ch], cbits)
        if ab:
            e[3] = _expand(e[3], abits)
    sub, anchors = _subsets(ns, part)
    idx = [take(ib - 1 if i in anchors else ib) for i in range(16)]
    idx2 = [take(ib2 - 1 if i == 0 else ib2) for i in range(16)] if ib2 else None
    w1, w2 = _WEIGHTS[ib], _WEIGHTS[ib2] if ib2 else None
    out = []
    for i in range(16):
        s = sub[i]
        e0, e1 = ep[2 * s], ep[2 * s + 1]
        if idx2 is None:
            wc = wa = w1[idx[i]]
        elif isel:
            wc, wa = w2[idx2[i]], w1[idx[i]]
        else:
            wc, wa = w1[idx[i]], w2[idx2[i]]
        px = [((64 - wc) * e0[ch] + wc * e1[ch] + 32) >> 6 for ch in range(3)]
        px.append(((64 - wa) * e0[3] + wa * e1[3] + 32) >> 6)
        if rot:
            px[rot - 1], px[3] = px[3], px[rot - 1]
        out.append(tuple(px))
    return out


# ---------------------------------------------------------------------------------------------- API

BLOCK_BYTES = {"bc1": 8, "bc4": 8, "bc3": 16, "bc5": 16, "bc7": 16, "bc4s": 8, "bc5s": 16}


def decode_block(fmt, block):
    if fmt == "bc1":
        return _bc1_colours(block, False)
    if fmt == "bc3":
        a = _bc4_values(block[:8])
        return [c[:3] + (a[i],) for i, c in enumerate(_bc1_colours(block[8:], True))]
    if fmt == "bc4":
        return [(v, v, v, 255) for v in _bc4_values(block)]
    if fmt == "bc5":
        r, g = _bc4_values(block[:8]), _bc4_values(block[8:])
        return [(r[i], g[i], 0, 255) for i in range(16)]
    if fmt == "bc4s":
        return [(v, v, v, 255) for v in _bc4s_values(block)]
    if fmt == "bc5s":
        r, g = _bc4s_values(block[:8]), _bc4s_values(block[8:])
        return [(r[i], g[i], 0, 255) for i in range(16)]
    if fmt == "bc7":
        if _P3 is None:
            raise RuntimeError("bcn: the 3-subset partition table is not filled in")
        return _bc7_block(block)
    raise ValueError(fmt)


def _selftest(files):
    """Against Pillow's decoder (Tools\\py; reference only, never needed to decode): every BC7 partition and
    anchor through crafted blocks, 1,000 random blocks per BC7 mode and per BC1-BC5 format, and the first
    level of the given .swatchbin files."""
    import io
    import random
    from PIL import Image
    dxgi = {"bc1": 71, "bc3": 77, "bc4": 80, "bc5": 83, "bc7": 98}

    def ref(fmt, data, w, h):
        hdr = bytearray(124)
        struct.pack_into("<7I", hdr, 0, 124, 0x81007, h, w, len(data), 0, 1)
        struct.pack_into("<2I4s", hdr, 72, 32, 4, b"DX10")
        struct.pack_into("<I", hdr, 104, 0x1000)
        f = io.BytesIO(b"DDS " + bytes(hdr) + struct.pack("<5I", dxgi[fmt], 3, 0, 1, 0) + data)
        return Image.open(f).convert("RGBA").tobytes()
    bad = 0
    rnd = random.Random(176)
    for fmt in ("bc1", "bc3", "bc4", "bc5"):
        for _ in range(1000):
            blk = rnd.randbytes(BLOCK_BYTES[fmt])
            bad += decode(fmt, blk, 4, 4) != ref(fmt, blk, 4, 4)
    for m in range(8):
        for _ in range(1000):
            blk = bytearray(rnd.randbytes(16))
            blk[0] = (blk[0] & ~((1 << (m + 1)) - 1) & 0xFF) | (1 << m)
            bad += decode("bc7", bytes(blk), 4, 4) != ref("bc7", bytes(blk), 4, 4)
    print(f"random blocks: {bad} of 12,000 differ from the reference")
    for path in files:
        import modelbin
        ch = modelbin.bundle(open(path, "rb").read())[0]
        t = ch.meta["TXCH"][0]
        w, h = struct.unpack_from("<II", t, 0x18)
        fmt = modelbin.SWATCH_FORMATS.get(struct.unpack_from("<I", t, 0x40)[0])
        if fmt is None:
            continue
        n = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * BLOCK_BYTES[fmt]
        a, b = decode(fmt, ch.data[:n], w, h), ref(fmt, ch.data[:n], w, h)
        # an invalid all-zero BC7 block: zeros here (the format's rule), opaque black in Pillow
        diff = sum(1 for i in range(0, len(a), 4) if a[i:i + 4] != b[i:i + 4]
                   and not (a[i:i + 4] == b"\0\0\0\0" and b[i:i + 4] == b"\0\0\0\xff"))
        print(f"{path}: {fmt} {w}x{h}, {diff} texels differ")
    return 1 if bad else 0


_NATIVE = None


def _native():
    """newer_native (setup\\native\\fm4newer.c in FM4ever Setup's fm4native library) when it is there and
    has the library, else False: decode then runs decode_py, the reference."""
    global _NATIVE
    if _NATIVE is None:
        try:
            import newer_native
        except ImportError:
            newer_native = None
        _NATIVE = newer_native if newer_native is not None and newer_native.lib() is not None else False
    return _NATIVE


def decode(fmt, data, width, height):
    """RGBA8 bytes of a width x height image (blocks row-major; partial edge blocks cropped): the C when it is there
    (the same bytes), else decode_py."""
    nat = _native()
    if nat:
        out = nat.bcn_decode(fmt, data, width, height)
        if out is not None:
            if nat.CHECK:
                nat.check("bcn_decode", out, decode_py(fmt, data, width, height))
            return out
    return decode_py(fmt, data, width, height)


def decode_py(fmt, data, width, height):
    """decode in Python (the reference)."""
    bb = BLOCK_BYTES[fmt]
    bw, bh = max(1, (width + 3) // 4), max(1, (height + 3) // 4)
    out = bytearray(width * height * 4)
    o = 0
    for by in range(bh):
        for bx in range(bw):
            px = decode_block(fmt, data[o:o + bb])
            o += bb
            for i, c in enumerate(px):
                x, y = bx * 4 + (i & 3), by * 4 + (i >> 2)
                if x < width and y < height:
                    q = (y * width + x) * 4
                    out[q:q + 4] = bytes(c)
    return bytes(out)


if __name__ == "__main__":
    if len(sys.argv) >= 2 and sys.argv[1] == "selftest":
        sys.exit(_selftest(sys.argv[2:]))
    print(__doc__)
