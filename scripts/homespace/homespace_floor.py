#!/usr/bin/env python3
"""A real floor model for photo homespaces: a flat ground mesh round the car, textured
with a tiling patch of the place's own paving taken from the panorama, faded into the dome's photo
at its edge, drawn with Mountain Pass's road-blend shader (the car's shadow, the scene's light).

    python homespace_floor.py patch <room-key> [--out DIR]       the paving patch: top-down view of
                                                                the panorama's floor, the tile,
                                                                previews (no build)
    python homespace_floor.py build [--rooms k1,k2] [--registry R] [--out DIR]
                                                                homespace.py build, with every room
                                                                that has a "floor" block in its
                                                                registry entry built on Mountain
                                                                Pass's render archive (below); the
                                                                other rooms as homespace.py builds
                                                                them. Default out: homespace.py's
                                                                (data\\mods\\homespaces)
    python homespace_floor.py view <room-key> [--out DIR]       offline views through the room's
                                                                dome (walls, no objects) and a flat
                                                                approximation of the floor (tile,
                                                                round fade), menu-like cameras
    python homespace_floor.py bix-check                          round trips of the texture codec on
                                                                Mountain Pass's own textures
    python homespace_floor.py pack install|uninstall <content root> [--registry R] [--out DIR]
                               [--allow-player-profile]         as homespace.py pack (refuses
                                                                data\\user without the flag)

The room's "floor" block (scripts\\data\\homespaces.json):
    "floor": {"radius": 16.5, "fade": 3.0, "patch": [0.0, 0.3, 2.4]}
  radius   the floor's outer edge, metres from the car (the panorama's centre). Where the dome's
           wall stands nearer, the floor stays opaque up to it (the wall hides the rest); where
           the place is open, the vertex alpha falls smoothly to 0 over the last `fade` metres
  patch    [x, z, side(, angle)]: the square of the panorama's floor the paving tile is cut from
           (x right, z forward of the panorama's first view, metres; within ~2.5 m of the camera,
           where its pixels are 3-7 mm); angle: the rows' direction, measured when left out
  optional: "texture" 4096 (the floor plan's side, texels), "texel_mm" 5 / "sharp_m" 8 (its texels
           near the car, and how far out they stay that size), "brightness" 1.0, "reflection" 0.0
           (the road shader's cube-map reflection), "dome_objects" false (true: the dome keeps
           its standees and clone patches, the floor lies 1 cm above the patches)
  `homespace.py build` refuses a room with the block (--ignore-floor: the Hangar-based dome
  without the floor); `homespace_floor.py build` honours it.

How it is built (from Mountain Pass, HomeSpace07):
  * the room's render archive is Mountain Pass's bin.zip, not the Hangar's: its dome object
    (SKY_HS07_Skydome_001, the Hangar's layout) gets the room's dome mesh and panorama as before;
    its road object SKY_HS07_Skydome_RD_002 (shader HS_RDBLND_REFLNORM_ANISO_VALPHA_4: a floor
    alpha-blended over the dome by its vertex alpha, receiving the shadow map) gets the floor mesh;
    its wear map (_0x00000010) becomes the floor plan - the paving tile laid out over the whole
    floor at 4096 x 4096 - and its diffuse (_0x0000000F) one flat colour;
  * the visibility file is Mountain Pass's with every section showing only those two objects."""
import argparse
import json
import math
import shutil
import struct
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "scripts" / "data"))
sys.path.insert(0, str(HERE))
import fzip                                              # noqa: E402
import xds                                               # noqa: E402

MEDIA = ROOT / "data" / "extracted" / "disc1" / "media"


# -- textures: BIX1 files (track textures), DXT encoding, Xenos mip layout --------------------------
# A track texture is two files [V, Mountain Pass's 16 .bix]: <id>.bix = 'BIX1', u32 width, height,
# mip count, the fetch constant's format dword (format, endian), the total bytes (base + mips), the
# base level's bytes, then the mip levels 1.. as the GPU reads them; <id>_B.bix = the base level.
# Levels are tiled, each in its own 4 KiB-aligned stride, the small ones packed in one tile (port of
# GetGuestTextureLayout / GetPackedMipOffset, sdk\rexglue-sdk\src\graphics\pipeline\texture\util.cpp).
BIX_HEADER = 0x1C
BLOCK = {18: (8, "dxt1"), 19: (16, "dxt3"), 20: (16, "dxt5"), 49: (16, "dxn"), 59: (8, "dxt5a")}


def _log2_ceil(v):
    return max(0, (int(v) - 1).bit_length())


def _next_pow2(v):
    return 1 << _log2_ceil(v)


def packed_mip_level(w, h):
    s = _log2_ceil(min(w, h))
    return s - 4 if s > 4 else 0


def packed_mip_offset(w, h, mip):
    """(x, y) in 4x4 blocks of a packed mip inside the tail tile, or None (not packed)."""
    lw, lh = _log2_ceil(w), _log2_ceil(h)
    ls = min(lw, lh)
    if ls > 4 + mip:
        return None
    base = ls - 4 if ls > 4 else 0
    p = mip - base
    if p < 3:
        x, y = (0, 16 >> p) if lw > lh else (16 >> p, 0)
    else:
        if lw > lh:
            x, y = (1 << (lw - base)) >> (p - 2), 0
        else:
            x, y = 0, (1 << (lh - base)) >> (p - 2)
    return x // 4, y // 4


def mip_layout(w, h, mips, bpb):
    """[(level, byte offset in the mip data, pitch in blocks, [(sublevel, x0, y0)])] of levels 1..,
    and the mip data's length; the packed tail is one entry holding its sublevels."""
    out = []
    off = 0
    packed = packed_mip_level(w, h)
    level = 1
    while level < mips:
        pitch = xds.align(max(1, (_next_pow2(w) >> level) + 3) // 4, 32)
        rows = xds.align(max(1, (_next_pow2(h) >> level) + 3) // 4, 32)
        if level >= packed:
            subs = []
            for s in range(level, mips):
                x0, y0 = packed_mip_offset(w, h, s)
                subs.append((s, x0, y0))
            ext = 0
            for s, x0, y0 in subs:
                wb = (max(1, w >> s) + 3) // 4
                hb = (max(1, h >> s) + 3) // 4
                ext = max(ext, xds.tiled_offset_2d(x0 + wb - 1, y0 + hb - 1, pitch, bpb.bit_length() - 1) + bpb)
            out.append((level, off, pitch, subs))
            off += xds.align(ext, 4096)
            break
        out.append((level, off, pitch, [(level, 0, 0)]))
        off += xds.align(pitch * rows * bpb, 4096)
        level += 1
    return out, off


def read_bix(path):
    """dict(width, height, mips, fw, format, endian, base=bytes, mipdata=bytes)."""
    p = Path(path)
    d = p.read_bytes()
    magic, w, h, mips, fw, total, base_len = struct.unpack_from(">4s6I", d, 0)
    if magic != b"BIX1":
        raise ValueError(f"{p}: not a BIX1 texture")
    b = p.with_name(p.stem + "_B.bix").read_bytes()
    return {"width": w, "height": h, "mips": mips, "fw": fw, "format": fw & 0x3F, "endian": (fw >> 6) & 3,
            "total": total, "base_len": base_len, "base": b, "mipdata": d[BIX_HEADER:]}


def _level_blocks(raw, wb, hb, pitch, bpb, x0=0, y0=0):
    nat = xds._NATIVE           # the track importers' C, when a track builder turned it on (xds.use_native)
    if nat is not None:
        out = nat.untile_blocks(raw, wb, hb, pitch, bpb, x0, y0)
        if out is not None:
            if nat.CHECK:
                nat.check("untile_blocks", out, _level_blocks_py(raw, wb, hb, pitch, bpb, x0, y0))
            return out
    return _level_blocks_py(raw, wb, hb, pitch, bpb, x0, y0)


def _level_blocks_py(raw, wb, hb, pitch, bpb, x0=0, y0=0):
    log2 = bpb.bit_length() - 1
    out = bytearray(wb * hb * bpb)
    for y in range(hb):
        for x in range(wb):
            s = xds.tiled_offset_2d(x0 + x, y0 + y, pitch, log2)
            out[(y * wb + x) * bpb:(y * wb + x + 1) * bpb] = raw[s:s + bpb]
    return out


def bix_levels(t):
    """Every level's linear blocks (GPU byte order): [(width, height, bytes)]."""
    bpb, _ = BLOCK[t["format"]]
    w, h = t["width"], t["height"]
    levels = []
    wb, hb = (w + 3) // 4, (h + 3) // 4
    base = xds.endian_swap(t["base"], t["endian"])
    levels.append((w, h, xds.untile(bytes(base) + bytes(max(0, xds.align(wb, 32) * xds.align(hb, 32) * bpb - len(base))),
                                     wb, hb, xds.align(wb, 32), bpb)))
    lay, _ = mip_layout(w, h, t["mips"], bpb)
    md = xds.endian_swap(t["mipdata"], t["endian"])
    for level, off, pitch, subs in lay:
        for s, x0, y0 in subs:
            sw, sh = max(1, w >> s), max(1, h >> s)
            raw = bytes(md[off:off + 1 << 22])
            levels.append((sw, sh, _level_blocks(raw, (sw + 3) // 4, (sh + 3) // 4, pitch, bpb, x0, y0)))
    return levels


def _tile_blocks_py(md, off, lin, swb, shb, pitch, bpb, log2, x0, y0):
    for y in range(shb):
        for x in range(swb):
            q = off + xds.tiled_offset_2d(x0 + x, y0 + y, pitch, log2)
            md[q:q + bpb] = lin[(y * swb + x) * bpb:(y * swb + x + 1) * bpb]


def write_bix(t, levels):
    """(<id>.bix bytes, <id>_B.bix bytes): t's header (size, format, endian, mip count) with the
    given levels' linear blocks (GPU order, as bix_levels returns them) tiled into place."""
    bpb, _ = BLOCK[t["format"]]
    w, h = t["width"], t["height"]
    wb, hb = (w + 3) // 4, (h + 3) // 4
    pitch0 = xds.align(wb, 32)
    base = bytearray(len(t["base"]))
    xds.tile_into(base, levels[0][2], wb, hb, pitch0, bpb)
    lay, n = mip_layout(w, h, t["mips"], bpb)
    md = bytearray(max(n, len(t["mipdata"])))
    log2 = bpb.bit_length() - 1
    for level, off, pitch, subs in lay:
        for s, x0, y0 in subs:
            sw, sh = max(1, w >> s), max(1, h >> s)
            swb, shb = (sw + 3) // 4, (sh + 3) // 4
            lin = levels[s][2]
            nat = xds._NATIVE   # the track importers' C (xds.use_native); the same bytes
            if nat is not None:
                want = None
                if nat.CHECK:
                    want = bytearray(md)
                    _tile_blocks_py(want, off, lin, swb, shb, pitch, bpb, log2, x0, y0)
                if nat.tile_blocks(md, off, lin, swb, shb, pitch, bpb, x0, y0):
                    if want is not None:
                        nat.check("tile_blocks", md, want)
                    continue
            _tile_blocks_py(md, off, lin, swb, shb, pitch, bpb, log2, x0, y0)
    md = md[:len(t["mipdata"])]
    head = struct.pack(">4s6I", b"BIX1", w, h, t["mips"], t["fw"], t["total"], t["base_len"])
    return head + bytes(xds.endian_swap(md, t["endian"])), bytes(xds.endian_swap(base, t["endian"]))


def decode_level(fmt, w, h, lin):
    """RGBA uint8 array (h, w, 4) of linear blocks."""
    _, kind = BLOCK[fmt]
    wb, hb = (w + 3) // 4, (h + 3) // 4
    rgba = np.frombuffer(bytes(xds.decode_blocks(lin, kind, wb, hb)), np.uint8).reshape(hb * 4, wb * 4, 4)
    return rgba[:h, :w]


def _blocks(img):
    """(h/4 * w/4, 16, C) float blocks of an (h, w, C) image (h, w multiples of 4)."""
    h, w, c = img.shape
    return img.reshape(h // 4, 4, w // 4, 4, c).transpose(0, 2, 1, 3, 4).reshape(-1, 16, c)


def _enc_565(c):
    c = np.clip(np.rint(c), 0, 255).astype(np.int32)
    return ((c[:, 0] >> 3) << 11) | ((c[:, 1] >> 2) << 5) | (c[:, 2] >> 3)


def _dec_565(v):
    r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
    return np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1).astype(np.float64)


def encode_color_blocks(rgb):
    """BC1 colour halves (4-colour mode) of (n, 16, 3) float 0-255 blocks: (n, 8) uint8."""
    nat = xds._NATIVE           # the track importers' C (xds.use_native); the same bytes
    if nat is not None:
        out = nat.encode_color_blocks(rgb)
        if out is not None:
            if nat.CHECK:
                nat.check("encode_color_blocks", out, encode_color_blocks_py(rgb))
            return out
    return encode_color_blocks_py(rgb)


def encode_color_blocks_py(rgb):
    """encode_color_blocks in numpy (the reference of the C). Its sums of three products (einsum) come out in the
    order numpy's SIMD code adds them, which depends on the CPU (fm4track.c)."""
    n = rgb.shape[0]
    mean = rgb.mean(1, keepdims=True)
    cen = rgb - mean
    cov = np.einsum("nki,nkj->nij", cen, cen)
    axis = np.ones((n, 3)) / math.sqrt(3)
    for _ in range(8):                                   # power iteration: the principal axis
        axis = np.einsum("nij,nj->ni", cov, axis)
        axis /= np.maximum(np.linalg.norm(axis, axis=1, keepdims=True), 1e-9)
    t = np.einsum("nki,ni->nk", cen, axis)
    lo = mean[:, 0] + axis * t.min(1, keepdims=True)
    hi = mean[:, 0] + axis * t.max(1, keepdims=True)
    inset = (hi - lo) / 32.0                             # a small inset, as common encoders do
    c0, c1 = _enc_565(hi - inset), _enc_565(lo + inset)
    swap = c0 < c1
    c0, c1 = np.where(swap, c1, c0), np.where(swap, c0, c1)
    eq = c0 == c1                                        # flat block: 4-colour mode needs c0 > c1
    c1 = np.where(eq & (c0 > 0), c0 - 1, c1)
    c0 = np.where(eq & (c0 == 0), 1, c0)
    p0, p1 = _dec_565(c0), _dec_565(c1)
    pal = np.stack([p0, p1, (2 * p0 + p1) / 3, (p0 + 2 * p1) / 3], 1)          # (n, 4, 3)
    dist = ((rgb[:, :, None, :] - pal[:, None, :, :]) ** 2).sum(-1)            # (n, 16, 4)
    idx = dist.argmin(-1).astype(np.uint32)
    bits = (idx << (2 * np.arange(16, dtype=np.uint32))).sum(1).astype(np.uint32)
    out = np.zeros((n, 8), np.uint8)
    out[:, 0], out[:, 1] = c0 & 0xFF, c0 >> 8
    out[:, 2], out[:, 3] = c1 & 0xFF, c1 >> 8
    for k in range(4):
        out[:, 4 + k] = (bits >> (8 * k)) & 0xFF
    return out


def encode_alpha_blocks(a):
    """BC4 / DXT5 alpha halves of (n, 16) float 0-255 blocks: (n, 8) uint8 (8-value mode)."""
    n = a.shape[0]
    a0 = np.clip(np.rint(a.max(1)), 0, 255).astype(np.int32)
    a1 = np.clip(np.rint(a.min(1)), 0, 255).astype(np.int32)
    flat = a0 == a1
    a0 = np.where(flat & (a0 < 255), a0 + 1, a0)
    a1 = np.where(flat & (a0 == 255) & (a1 == 255), 254, a1)
    k = np.arange(8)
    w0 = np.array([7, 0, 6, 5, 4, 3, 2, 1]) / 7.0
    pal = a0[:, None] * w0[None, :] + a1[:, None] * (1 - w0[None, :])         # codes 0..7
    idx = np.abs(a[:, :, None] - pal[:, None, :]).argmin(-1).astype(np.uint64)
    bits = (idx << (3 * np.arange(16, dtype=np.uint64))).sum(1)
    out = np.zeros((n, 8), np.uint8)
    out[:, 0], out[:, 1] = a0, a1
    for q in range(6):
        out[:, 2 + q] = ((bits >> np.uint64(8 * q)) & np.uint64(0xFF)).astype(np.uint8)
    del k
    return out


def encode_level(fmt, img):
    """Linear blocks (GPU byte order = little-endian BC blocks) of an (h, w, 4) float 0-255 image
    for format `fmt`: DXT1, DXT5 or DXT5A (k_DXT5A: one BC4 channel, from R)."""
    h, w, _ = img.shape
    ph, pw = xds.align(h, 4), xds.align(w, 4)
    if (ph, pw) != (h, w):
        img = np.pad(img, ((0, ph - h), (0, pw - w), (0, 0)), mode="edge")
    b = _blocks(img.astype(np.float64))
    if fmt == 18:
        return encode_color_blocks(b[:, :, :3]).tobytes()
    if fmt == 20:
        return np.concatenate([encode_alpha_blocks(b[:, :, 3]), encode_color_blocks(b[:, :, :3])], 1).tobytes()
    if fmt == 59:
        return encode_alpha_blocks(b[:, :, 0]).tobytes()
    raise ValueError(f"no encoder for texture format {fmt}")


def mip_chain(img, mips):
    """Box-filtered levels of an (h, w, 4) float image (wrapping: a tiling texture)."""
    out = [img]
    for _ in range(1, mips):
        p = out[-1]
        h, w = p.shape[:2]
        if h == 1 and w == 1:
            out.append(p)
            continue
        nat = xds._NATIVE       # the track importers' C (xds.use_native); the same values
        q = nat.mip_step(p) if nat is not None else None
        if q is not None:
            if nat.CHECK:
                ref = 0.5 * (p[0::2] + p[1::2]) if h > 1 else p
                nat.check("mip_step", q, 0.5 * (ref[:, 0::2] + ref[:, 1::2]) if w > 1 else ref)
            out.append(q)
            continue
        if h > 1:
            p = 0.5 * (p[0::2] + p[1::2])
        if w > 1:
            p = 0.5 * (p[:, 0::2] + p[:, 1::2])
        out.append(p)
    return out


def bix_from_image(t, img):
    """New (.bix, _B.bix) bytes: template t's header and layout, the image (h, w, 4 float 0-255, the
    template's size) and its box-filtered mips, encoded in the template's format."""
    if img.shape[:2] != (t["height"], t["width"]):
        raise ValueError(f"image {img.shape[1]}x{img.shape[0]}, texture {t['width']}x{t['height']}")
    levels = [(lv.shape[1], lv.shape[0], encode_level(t["format"], lv)) for lv in mip_chain(img, t["mips"])]
    return write_bix(t, levels)


def cmd_bix_check(args):
    """Mountain Pass's textures: decode every level with our layout, re-tile the decoded blocks
    (must give the files back byte for byte), and encode the base level (error against it)."""
    z = fzip.FZip(MEDIA / "tracks" / "HomeSpace07" / "bin.zip")
    tmp = Path(args.out)
    tmp.mkdir(parents=True, exist_ok=True)
    ok = True
    for name in ("_0x0000000F", "_0x00000010", "_0x0000000C", "_0x00000012", "_0x00000007"):
        for suffix in (".bix", "_B.bix"):
            (tmp / (name + suffix)).write_bytes(z.read(name + suffix))
        t = read_bix(tmp / (name + ".bix"))
        levels = bix_levels(t)
        a, b = write_bix(t, levels)
        same = a == (tmp / (name + ".bix")).read_bytes() and b == (tmp / (name + "_B.bix")).read_bytes()
        ok &= same
        base = decode_level(t["format"], *levels[0]).astype(np.float64)
        if t["format"] in (18, 20, 59):
            enc = encode_level(t["format"], base)
            err = np.abs(decode_level(t["format"], t["width"], t["height"], enc).astype(np.float64) - base).mean()
            note = f"re-encode mean error {err:.2f}"
        else:
            note = "no encoder"
        tail = decode_level(t["format"], *levels[-1])
        print(f"{name}: {t['width']}x{t['height']} format {t['format']} mips {t['mips']}: re-tiled "
              f"{'identical' if same else 'DIFFERENT'}; {note}; smallest level {levels[-1][0]}x{levels[-1][1]} "
              f"mean {tail.reshape(-1, 4).mean(0).round(0)}")
        if args.png:
            from PIL import Image
            for i, (w, h, lin) in enumerate(levels[:6]):
                Image.fromarray(decode_level(t["format"], w, h, lin)).save(tmp / f"{name}-L{i}.png")
        for suffix in (".bix", "_B.bix"):
            (tmp / (name + suffix)).unlink()
    return 0 if ok else 1


# -- the paving tile ---------------------------------------------------------------------------------
# The panorama's floor seen straight down: a ground point (x, 0, z) (x right, z forward of the room's
# first view) is seen from (0, height, 0) in the direction (x, -height, z); the panorama ("viewer"
# layout, its first view at the centre column) is sampled there. Near the centre one panorama pixel
# covers 3-7 mm of ground (the nadir is the photographer's painted patch), so the tile comes from
# within ~2.5 m of the camera.
def floor_view(pano, height, centre, size, angle_deg, step, yaw=0.0):
    """(n, n, 3) top-down image of a size x size square of floor centred at `centre` (x, z), turned
    by angle_deg (counter-clockwise seen from above) so a row direction at that angle runs along the
    image's x; image row 0 at the far (+z') side."""
    import panorama as P
    n = int(round(size / step))
    s = (np.arange(n) + 0.5) * step - size / 2
    a, b = np.meshgrid(s, -s)                           # a: along the rows, b: across (up = +b)
    t = math.radians(angle_deg)
    x = centre[0] + a * math.cos(t) - b * math.sin(t)
    z = centre[1] + a * math.sin(t) + b * math.cos(t)
    d = np.stack([x, -height * np.ones_like(x), z], -1)
    d /= np.linalg.norm(d, axis=-1, keepdims=True)
    return P.sample_equirect(pano, d, yaw)


def row_sharpness(pano, height, centre, size, angle, yaw, step=0.005):
    """How sharp the paving's rows are when the floor square is turned by `angle` and averaged
    along its x: the long joints add up only when they run exactly along x."""
    v = floor_view(pano, height, centre, size, angle, step, yaw)
    prof = np.log(np.maximum(v.mean(-1), 1e-6)).mean(1)
    hp = prof - np.convolve(prof, np.ones(9) / 9, "same")
    return float(hp[10:-10].std())


def row_angle(pano, height, centre, size, yaw):
    """The paving rows' direction (degrees; floor_view's angle that lays them along x): the angle
    of the sharpest row profile, every 2 degrees, then every 0.1 around the best. (A gradient
    structure tensor was tried first: the short joints pulled it 6 degrees off.)"""
    coarse = max((row_sharpness(pano, height, centre, size, a, yaw, 0.01), a) for a in range(-90, 90, 2))[1]
    return max((row_sharpness(pano, height, centre, size, a, yaw), float(a))
               for a in np.arange(coarse - 2.0, coarse + 2.01, 0.1))[1]


def blur(img, sigma_px):
    """Gaussian blur (wrapping) of an (h, w, c) image by FFT."""
    h, w = img.shape[:2]
    fy = np.fft.fftfreq(h)[:, None]
    fx = np.fft.fftfreq(w)[None, :]
    g = np.exp(-2 * (math.pi * sigma_px) ** 2 * (fx * fx + fy * fy))
    return np.real(np.fft.ifft2(np.fft.fft2(img, axes=(0, 1)) * g[..., None], axes=(0, 1)))


def _min_cut(err):
    """Column index per row of the cheapest top-to-bottom path through an (h, o) error map."""
    h, o = err.shape
    cost = err.copy()
    back = np.zeros((h, o), np.int64)
    for y in range(1, h):
        prev = cost[y - 1]
        cand = np.stack([np.r_[np.inf, prev[:-1]], prev, np.r_[prev[1:], np.inf]])
        k = cand.argmin(0)
        cost[y] += cand[k, np.arange(o)]
        back[y] = np.arange(o) + k - 1
    path = np.zeros(h, np.int64)
    path[-1] = int(cost[-1].argmin())
    for y in range(h - 1, 0, -1):
        path[y - 1] = back[y, path[y]]
    return path


def wrap_x(img, t, o):
    """A t-wide image that wraps horizontally, from an image t + o wide: the first o columns are
    taken from columns t..t+o (continuous with column t - 1 when wrapped) left of a minimum-error
    seam and kept right of it."""
    a = img[:, t:t + o]
    b = img[:, :o]
    err = np.log(np.maximum(a.mean(-1), 1e-6)) - np.log(np.maximum(b.mean(-1), 1e-6))
    path = _min_cut(err * err)
    out = img[:, :t].copy()
    cols = np.arange(o)[None, :]
    take_a = cols < path[:, None]
    out[:, :o] = np.where(take_a[..., None], a, b)
    # a 2-pixel feather across the seam
    for y in range(out.shape[0]):
        p = path[y]
        if 1 <= p < o:
            out[y, p - 1:p + 1] = 0.5 * (a[y, p - 1:p + 1] + b[y, p - 1:p + 1])
    return out, path


def best_period(img, t_min, t_max, o, axis):
    """The tile length (pixels, t_min..t_max) whose overlap matches best: the mean squared log
    difference between img[t:t+o] and img[0:o] along `axis` (for rows of slabs: rows line up)."""
    lum = np.log(np.maximum(img.mean(-1), 1e-6))
    if axis == 0:
        lum = lum.T
    best = None
    for t in range(t_min, t_max + 1):
        e = ((lum[:, t:t + o] - lum[:, :o]) ** 2).mean()
        if best is None or e < best[1]:
            best = (t, e)
    return best


def paving_tile(pano, height, patch, step, overlap_m=0.25, search_m=0.2, yaw=0.0):
    """The tiling paving texture: (tile float RGB image, facts). The floor square `patch`
    [x, z, size, angle] (angle None: measured), flat-fielded (the light's slow gradient over the
    square divided out, its mean kept), wrapped both ways with minimum-error seams; the tile's
    side is chosen within +-search_m of the size where the rows line up best."""
    x, z, size, angle = patch
    if angle is None:
        angle = row_angle(pano, height, (x, z), size, yaw)
    o = int(round(overlap_m / step))
    srch = int(round(search_m / step))
    t0 = int(round(size / step))
    span = size + 2 * search_m + overlap_m + 0.02
    big = floor_view(pano, height, (x, z), span, angle, step, yaw)
    span = big.shape[0] * step
    low = blur(big, 0.4 / step)
    mean = big.reshape(-1, 3).mean(0)
    flat = big / np.maximum(low, 1e-9) * mean
    ty, ey = best_period(flat, t0 - srch, t0 + srch, o, 0)
    tx, ex = best_period(flat, t0 - srch, t0 + srch, o, 1)
    img = flat[:ty + o, :tx + o]
    img, _ = wrap_x(img, tx, o)
    img = img.transpose(1, 0, 2)
    img, _ = wrap_x(img, ty, o)
    img = img.transpose(1, 0, 2)
    # the tile's texel (0, 0) corner on the floor, in the turned frame (a along the rows, b across):
    # the view's top-left corner
    return img, {"angle_deg": round(float(angle), 2), "tile_px": [tx, ty], "tile_m": [tx * step, ty * step],
                 "centre": [x, z], "origin_ab": [-span / 2, span / 2],
                 "row_match": [round(float(ex), 4), round(float(ey), 4)], "mean": mean.tolist()}


def tile_uv(facts, x, z):
    """Texture coordinates (in tiles) of floor points: the tile lies on the floor where it was cut,
    so near the patch the floor model continues the photo's own slabs."""
    t = math.radians(facts["angle_deg"])
    cx, cz = facts["centre"]
    a = (x - cx) * math.cos(t) + (z - cz) * math.sin(t)
    b = -(x - cx) * math.sin(t) + (z - cz) * math.cos(t)
    return (a - facts["origin_ab"][0]) / facts["tile_m"][0], (facts["origin_ab"][1] - b) / facts["tile_m"][1]


def resample_square(img, n):
    """An (h, w, c) image resampled to n x n (bilinear, wrapping: the tile stays seamless)."""
    h, w = img.shape[:2]
    ys = (np.arange(n) + 0.5) * h / n - 0.5
    xs = (np.arange(n) + 0.5) * w / n - 0.5
    y0 = np.floor(ys).astype(int)
    x0 = np.floor(xs).astype(int)
    fy = (ys - y0)[:, None, None]
    fx = (xs - x0)[None, :, None]
    y0m, y1m = y0 % h, (y0 + 1) % h
    x0m, x1m = x0 % w, (x0 + 1) % w
    a = img[y0m][:, x0m]
    b = img[y0m][:, x1m]
    c = img[y1m][:, x0m]
    d = img[y1m][:, x1m]
    return (a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy


def preview_png(img, path, ref=None, tiles=1):
    """A tone-mapped PNG (median -> 0.25, gamma 2.2) of a linear image, repeated tiles x tiles."""
    from PIL import Image
    v = np.tile(img, (tiles, tiles, 1)) / ((ref if ref is not None else np.median(img)) * 4)
    Image.fromarray((np.clip(v, 0, 1) ** (1 / 2.2) * 255 + 0.5).astype(np.uint8)).save(path)


# -- the floor mesh ------------------------------------------------------------------------------------
# Mountain Pass's road object SKY_HS07_Skydome_RD_002 [V, Homespace07out.00016.rmb.bin]: 346 vertices
# of 32 bytes - float3 position; DEC3N normal (x bits 0-9, y 10-19, z 20-29, signed /511); u16 u, v
# (the sub-mesh's uv box, the last 4 floats of the 16 u32 after its name: uv = u16 / 65535 *
# box.zw + box.xy, the vertex shader's c0 [V, F10-style dump of the career home: 0.052 0.032 0.999 0.999]); colour 0xAARRGGBB (RGB white everywhere; A painted: 255 near the car, 0 on
# its outer ring at 5.9-8.4 m); two more DEC3N (tangent, binormal); u, v a planar projection of
# x, z (u = 0.0626 x + 0.568, v = 0.0805 z + 0.421). 860 indices: triangle strips with 0xFFFF
# restarts whose even triangles (s[k], s[k+1], s[k+2]) face up ((B - A) x (C - A) along +y: all 553).
FLOOR_TEMPLATE = "HomeSpace07"
FLOOR_OBJECT_FILE = "Homespace07out.00016.rmb.bin"
FLOOR_OBJECT = "SKY_HS07_Skydome_RD_002"
DOME_OBJECT_FILE = "Homespace07out.00015.rmb.bin"
DOME_OBJECT = "SKY_HS07_Skydome_001"
FLOOR_MODEL, DOME_MODEL = 16, 15                     # render file numbers = PVS model indices
FLOOR_INSTANCE, DOME_INSTANCE = 119, 120             # their instances in Mountain Pass's .pvs
PAVING_TEXTURE = "_0x0000000F"                       # the road's diffuse (Blend_B), 512 x 512 DXT5
FLOOR_Y = 0.02     # above the dome's floor (y = 0) and its clone patches (y = 0.01, homespace.shaped_dome)


def rmb_object(data):
    """Offsets of a render object's mesh: the vertex block, the uv box, the index block."""
    nlen = struct.unpack_from(">I", data, 0xB0)[0]
    at = 0xB4 + nlen
    kind, count, stride = struct.unpack_from(">3I", data, at)
    vstart = at + 12
    vend = vstart + count * stride
    snl = struct.unpack_from(">I", data, vend + 16)[0]
    mid = vend + 20 + snl
    ik, icount, isize = struct.unpack_from(">3I", data, mid + 64)
    if (kind, ik, isize) != (2, 3, 2):
        raise ValueError("not a one-mesh render object with 16-bit indices")
    return {"name": data[0xB4:0xB4 + nlen].decode("ascii"), "count": count, "stride": stride,
            "vcount_at": at + 4, "vstart": vstart, "vend": vend, "uvbox_at": mid + 48,
            "index_at": mid + 64, "icount": icount, "iend": mid + 76 + 2 * icount}


def dec3n(x, y, z):
    def c(v):
        return int(round(max(-1.0, min(1.0, v)) * 511)) & 0x3FF
    return c(x) | (c(y) << 10) | (c(z) << 20)


def floor_mesh(radius, fade, uv_of, rings_in=0.35, rings_fade=0.2, columns=144, alpha_of=None):
    """(vertices, strips) of a flat disc: vertices (x, y, z, u, v, alpha 0-255). Alpha is 255 out
    to radius - fade and falls with a smoothstep to 0 at the edge (the GPU interpolates it
    linearly between rings 0.2 m apart there)."""
    inner = radius - fade
    radii = [0.0]
    n_in = max(1, int(math.ceil(inner / rings_in)))
    radii += [inner * (k + 1) / n_in for k in range(n_in)]
    n_f = max(1, int(math.ceil(fade / rings_fade)))
    radii += [inner + fade * (k + 1) / n_f for k in range(n_f)]
    verts = []
    index = {}
    for i, r in enumerate(radii):
        t = 0.0 if r <= inner else min(1.0, (r - inner) / max(fade, 1e-6))
        alpha = 255.0 * (1.0 - t * t * (3 - 2 * t))
        for j in range(1 if r == 0 else columns):
            a = 2 * math.pi * j / columns
            x, z = r * math.sin(a), r * math.cos(a)
            u, v = uv_of(x, z)
            index[(i, j)] = len(verts)
            verts.append((x, FLOOR_Y, z, u, v, alpha if alpha_of is None else alpha_of(x, z, alpha)))
    strips = [[0, 0]]                                  # an empty first strip, as the domes
    for i in range(len(radii) - 1):
        s = []
        for j in range(columns + 1):
            jj = j % columns
            s += [index[(i, 0)] if i == 0 else index[(i, jj)], index[(i + 1, jj)]]
        strips.append(s)
    # face up: even triangles (s[k], s[k+1], s[k+2]) with (B - A) x (C - A) along +y; swapping each
    # (inner, outer) pair turns every triangle of a strip over
    for s in strips[1:]:
        for k in range(0, len(s) - 2, 2):
            a, b, c = (verts[s[k]], verts[s[k + 1]], verts[s[k + 2]])
            ny = (b[2] - a[2]) * (c[0] - a[0]) - (b[0] - a[0]) * (c[2] - a[2])
            if abs(ny) > 1e-12:
                if ny < 0:
                    for q in range(0, len(s) - 1, 2):
                        s[q], s[q + 1] = s[q + 1], s[q]
                break
    return verts, strips, {"rings": len(radii), "columns": columns}


def strip_facing(verts, strips):
    """(up, down) counts of the strips' non-degenerate triangles as the GPU winds them."""
    up = down = 0
    for s in strips:
        for k in range(len(s) - 2):
            a, b, c = (s[k], s[k + 1], s[k + 2]) if k % 2 == 0 else (s[k], s[k + 2], s[k + 1])
            pa, pb, pc = verts[a], verts[b], verts[c]
            ny = (pb[2] - pa[2]) * (pc[0] - pa[0]) - (pb[0] - pa[0]) * (pc[2] - pa[2])
            if ny > 1e-12:
                up += 1
            elif ny < -1e-12:
                down += 1
    return up, down


def floor_rmb(data, verts, strips, reflection=0.0):
    """The road object's file with its mesh replaced (as homespace.dome_rmb does for the dome: the
    bounds, the vertex and index blocks, the uv box, and the five draws' vertex fetch sizes and
    index counts)."""
    o = rmb_object(data)
    tmpl = o["vstart"] + 3 * o["stride"]               # a flat vertex near the car: its tangent, binormal
    tan_bin = data[tmpl + 24:tmpl + 32]
    tail = bytearray(data[o["iend"]:])
    indices = []
    for s in strips:
        if indices:
            indices.append(0xFFFF)
        indices += s
    nv, ni = len(verts), len(indices)
    if nv > 65534 or ni > 65535:
        raise SystemExit(f"floor mesh too big: {nv} vertices, {ni} indices")
    fetch, draws = [], []
    p = tail.find(b"\xff\xff\xff\xff")
    while p >= 0:
        if p + 8 <= len(tail):
            d1 = struct.unpack_from(">I", tail, p + 4)[0]
            if (d1 >> 2) & 0xFFFFFF == o["count"] * o["stride"] // 4 and d1 & 3 == 2:
                fetch.append(p + 4)
        p = tail.find(b"\xff\xff\xff\xff", p + 1)
    draw = struct.pack(">4I", 0, (o["icount"] << 16) | 6, 0xFFFFFFFF, 0x40000000 | o["icount"])
    p = tail.find(draw)
    while p >= 0:
        draws.append(p)
        p = tail.find(draw, p + 1)
    if len(fetch) != 5 or len(draws) != 5:
        raise SystemExit(f"{o['name']}: {len(fetch)} vertex fetches / {len(draws)} draws, the template has 5 / 5")
    for q in fetch:
        d1 = struct.unpack_from(">I", tail, q)[0]
        struct.pack_into(">I", tail, q, (d1 & ~(0xFFFFFF << 2)) | ((nv * o["stride"] // 4) << 2))
    for q in draws:
        struct.pack_into(">4I", tail, q, 0, (ni << 16) | 6, 0xFFFFFFFF, 0x40000000 | ni)
    us = [v[3] for v in verts]
    vs = [v[4] for v in verts]
    box = (min(us), min(vs), max(us), max(vs))
    lo = [min(v[k] for v in verts) for k in range(3)]
    hi = [max(v[k] for v in verts) for k in range(3)]
    ctr = [(lo[k] + hi[k]) / 2 for k in range(3)]
    half = [(hi[k] - lo[k]) / 2 for k in range(3)]
    out = bytearray(data[:o["vstart"]])
    struct.pack_into(">4f4f", out, 0x04, *lo, 0.0, *hi, 0.0)
    struct.pack_into(">12f", out, 0x7C, *ctr, 0.0, *(-x for x in half), 0.0, *half, 0.0)
    struct.pack_into(">I", out, o["vcount_at"], nv)
    normal = dec3n(0.0, 1.0, 0.0)
    for x, y, z, u, v, a in verts:
        qu = int(round((u - box[0]) / max(box[2] - box[0], 1e-9) * 65535))
        qv = int(round((v - box[1]) / max(box[3] - box[1], 1e-9) * 65535))
        colour = (int(round(a)) << 24) | 0xFFFFFF
        out += struct.pack(">3fI2HI", x, y, z, normal, qu, qv, colour) + tan_bin
    mid = bytearray(data[o["vend"]:o["index_at"]])
    # [V] the vertex shader decodes uv = u16 / 65535 * box.zw + box.xy (C87F91747146226B, its c0)
    struct.pack_into(">4f", mid, o["uvbox_at"] - o["vend"], box[0], box[1], box[2] - box[0], box[3] - box[1])
    # The command buffers load the vertex shader's c0 (the uv box) and the pixel shader's c0-c3
    # themselves [V: five copies of the box at 0x2C72 (the sub-mesh's), 0x3F80, 0x4320, 0x4740,
    # 0x4BD0, 0x4FC0; the pixel constants as `80000000 x3, 000F4400` + 16 dwords, the dump's ps
    # c0 0 0 0 1, c1 1 1 1 1, c2 0 0 0 1, c3 1 1 0 0]. ps c1.w scales the cube map's reflection
    # (6B956AE965F732BB: r0.w = c1.w * gloss -> r5.w -> the reflection's weight); the wear map
    # (here the paving) also feeds that gloss, so its joints would shine: c1.w = 0.
    old_box = bytes(data[o["uvbox_at"]:o["uvbox_at"] + 16])
    new_box = struct.pack(">4f", box[0], box[1], box[2] - box[0], box[3] - box[1])
    boxes = tail.count(old_box)
    tail = bytearray(bytes(tail).replace(old_box, new_box))
    ps_head = struct.pack(">4I", 0x80000000, 0x80000000, 0x80000000, 0x000F4400)
    ps_tmpl = struct.pack(">16f", 0, 0, 0, 1, 1, 1, 1, 1, 0, 0, 0, 1, 1, 1, 0, 0)
    ps_hits = 0
    p = tail.find(ps_head)
    while p >= 0:
        if bytes(tail[p + 16:p + 80]) == ps_tmpl:
            struct.pack_into(">f", tail, p + 16 + 16 + 12, reflection)
            ps_hits += 1
        p = tail.find(ps_head, p + 1)
    if boxes != 5 or ps_hits != 5:
        raise SystemExit(f"{o['name']}: {boxes} uv-box constants / {ps_hits} pixel constant blocks, the template has 5 / 5")
    out += mid + struct.pack(">III", 3, ni, 2) + struct.pack(f">{ni}H", *indices) + tail
    return bytes(out), (lo, hi)


# -- the visibility file ---------------------------------------------------------------------------------
def floor_pvs(data, boxes):
    """Mountain Pass's .pvs with every section showing only the dome and the floor (their instances,
    models, textures; the weights kept), and those two models' boxes set to the new meshes
    (axis-aligned, as homespace.pvs_bounds). boxes: {model: (lo, hi)}."""
    from fm3track import Pvs
    p = Pvs(data)
    keep = (FLOOR_INSTANCE, DOME_INSTANCE)
    _, model_tex = pvs_models(data)
    models = [p.inst_model(i) for i in keep]
    if models != [FLOOR_MODEL, DOME_MODEL]:
        raise SystemExit(f"Mountain Pass's .pvs: instances {keep} are models {models}, not the road and the dome")
    sections, weights = [], []
    for k, (a, b, c, d) in enumerate(p.sections):
        tex = [t for m in models for t in model_tex[m]]
        sections.append(([i for i in keep], list(models), tex, [0] * len(tex)))
        if p.weights is not None:
            w = p.weights[k]
            weights.append([w[a.index(i)] if i in a else 1000 for i in keep])
    p.sections = sections
    if p.weights is not None:
        p.weights = weights
    out = bytearray(p.to_bytes())
    model_at, _ = pvs_models(out)
    for m, (lo, hi) in boxes.items():
        ctr = [(lo[k] + hi[k]) / 2 for k in range(3)]
        half = [(hi[k] - lo[k]) / 2 for k in range(3)]
        struct.pack_into(">20f", out, model_at[m], 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, *ctr, 1.0, *half, 0.0)
    Pvs(bytes(out))                                      # parses to its last byte
    return bytes(out)


def pvs_models(data):
    """({model: offset of its 4x4 matrix + extents}, {model: texture slots}) of a .pvs (the layout
    fm3track.Pvs reads)."""
    from fm3track import _Rd
    r = _Rd(bytes(data))
    r.take("III")
    r.take("IHH")
    for _ in range(r.take("I")):
        r.vec("H"), r.vec("H"), r.vec("I"), r.vec("B")
    r.blob_vec(lambda: r.take("IIffffI"))
    for _ in range(r.take("I")):
        r.string()
    r.o += 4 + 68 * r.take("I")
    model_at, model_tex = {}, {}
    for m in range(r.take("I")):
        model_tex[m] = r.vec("I")
        r.vec("I")
        model_at[m] = r.o
        r.take("16f")
        r.take("4f")
    return model_at, model_tex


# -- building ------------------------------------------------------------------------------------------
def _homespace():
    import homespace
    return homespace


def load_pano(room):
    """The room's panorama (linear, as the dome shows it: viewer layout, its first view at the
    centre) and its .json info."""
    import panorama as P
    hs = _homespace()
    pano_path = hs.ROOT / room["pano"]
    info_path = pano_path.with_suffix(".json")
    info = json.loads(info_path.read_text()) if info_path.is_file() else {}
    return P.read_hdr(pano_path), info


def room_tile(room, pano, height):
    """(tile image, facts) for a room's "floor" block, from the dome's own panorama."""
    fl = room["floor"]
    x, z, size = fl["patch"][:3]
    angle = fl["patch"][3] if len(fl["patch"]) > 3 else None
    return paving_tile(pano, height, [x, z, size, angle], float(fl.get("step", 0.0025)))


def ring_mean(pano, height, r0, r1, step=0.05):
    """The panorama floor's mean colour between radii r0 and r1 (where the floor fades into it)."""
    xs = np.arange(-r1, r1 + step, step)
    x, z = np.meshgrid(xs, xs)
    r = np.hypot(x, z)
    m = (r >= r0) & (r <= r1)
    d = np.stack([x[m], -height * np.ones(m.sum()), z[m]], -1)
    d /= np.linalg.norm(d, axis=-1, keepdims=True)
    import panorama as P
    return P.sample_equirect(pano, d[None], 0.0)[0].mean(0)


def build_floor_zip(room, dz, height, front, log):
    """The room's render archive on Mountain Pass's: its dome object with the room's dome mesh and
    panorama, its road object with the floor, the paving texture; returns the room's .pvs."""
    hs = _homespace()
    fl = room["floor"]
    z = fzip.FZip(MEDIA / "tracks" / FLOOR_TEMPLATE / "bin.zip")
    names = [i.filename for i in z.infos()]
    dome_rmb = z.read(DOME_OBJECT_FILE)
    u0 = hs.dome_u0(dome_rmb, DOME_OBJECT)
    dome_room = room_for_dome(room)
    if dome_room.get("dome"):
        verts, strips, facts = hs.room_dome(dome_room, height, front, u0)
        dome_rmb, dome_box = hs.dome_rmb(dome_rmb, DOME_OBJECT, verts, strips)
        log(f"  {room['key']}: dome {len(verts)} vertices ({'with' if dome_room['dome'].get('objects') else 'no'} "
            f"objects), walls {facts['nearest_m']:.1f}-{facts['farthest_m']:.1f} m")
    else:
        dome_rmb = hs.dome_reproject(dome_rmb, DOME_OBJECT, height)
        first, count = hs.dome_vertices(dome_rmb, DOME_OBJECT)
        pts = [struct.unpack_from(">3f", dome_rmb, first + 16 * i) for i in range(count)]
        dome_box = ([min(p[k] for p in pts) for k in range(3)], [max(p[k] for p in pts) for k in range(3)])
    # the panorama on the dome
    tex_name = max((n for n in names if n.startswith("_0x") and n.endswith(".bin")), key=lambda n: z.find(n).file_size)
    head, fw, w, h, _ = hs.caff_texture(z.read(tex_name))
    pw, ph, lin = hs.dome_texture(hs.ROOT / room["pano"], u0, front)
    if (pw, ph) != (w, h):
        raise SystemExit(f"{room['pano']}: {pw}x{ph}, the dome's texture is {w}x{h}")
    raw = bytearray(w * h * 4)
    xds.tile_into(raw, lin, w, h, w, 4)
    pano_tex = head + bytes(xds.endian_swap(raw, (fw >> 6) & 3))
    # the floor: tile, texture, mesh
    pano, _ = load_pano(room)
    tile, tf = room_tile(room, pano, height)
    radius, fade = float(fl["radius"]), float(fl["fade"])
    ring = ring_mean(pano, height, radius - fade, radius)
    sky = sky_scale(hs.track_settings(room, load_pano(room)[1], front))
    # The wear map's sampler clamps [V: in game, mesh uv outside 0-1 smeared its edge texels into
    # streaks], so it is one texture over the whole floor (the floor plan), not a repeating tile.
    size = int(fl.get("texture", 4096))
    warp = RadialWarp(radius, size, float(fl.get("texel_mm", 5.0)) / 1000.0, float(fl.get("sharp_m", 8.0)))
    wall = hs.wall_distance(dome_room["dome"], height) if dome_room.get("dome") else None
    plan, _ = floor_plan(pano, height, tile, tf, front, warp, size, wall)
    chroma = np.asarray(tf["mean"]) / np.mean(tf["mean"])      # the paving's own colour
    textures, tex_facts = floor_textures(z, plan, fl, chroma, sky)
    tex_facts["texel_mm"] = [round(warp.t0 * 1000, 2), round(warp.t1 * 1000, 2)]

    def alpha_of(x, zz, fade_alpha):
        # Where the dome's wall stands inside the floor's edge the floor stays opaque up to it
        # (beyond, the wall hides it): the flattened lower parts of lamps and planters on the
        # dome's floor are covered right to the wall. Where the place is open it fades at the edge.
        if wall is None:
            return fade_alpha
        a = math.radians(front) - math.atan2(x, zz)
        a = (a + math.pi) % (2 * math.pi) - math.pi
        s = min(1.0, max(0.0, (wall(a) - (radius - 0.3)) / 2.0))
        w_open = s * s * (3 - 2 * s)
        return 255.0 - w_open * (255.0 - fade_alpha)
    fverts, fstrips, mf = floor_mesh(radius, fade, warp.uv, alpha_of=alpha_of)
    floor_bytes, floor_box = floor_rmb(z.read(FLOOR_OBJECT_FILE), fverts, fstrips, float(fl.get("reflection", 0.0)))
    up, down = strip_facing(fverts, fstrips)
    log(f"  {room['key']}: floor r {radius:g} m (fade {fade:g} m), {len(fverts)} vertices, {mf['rings']} rings x "
        f"{mf['columns']}, {up} triangles up / {down} down; paving tile {tf['tile_m'][0]:.2f} x "
        f"{tf['tile_m'][1]:.2f} m from ({tf['centre'][0]:g}, {tf['centre'][1]:g}), rows at {tf['angle_deg']:.1f} deg; "
        f"tile mean {np.round(tf['mean'], 4).tolist()}, the photo's floor at the fade ring {np.round(ring, 4).tolist()}")
    replace = {DOME_OBJECT_FILE: dome_rmb, tex_name: pano_tex, FLOOR_OBJECT_FILE: floor_bytes}
    replace.update(textures)
    ents = []
    folder = room["folder"]
    for n in names:
        if n.endswith(("build_report.html", "buildNumber.txt", "VersionData.xml")):
            continue
        data = replace.get(n)
        if data is None:
            data = z.read(n)
        ents.append((n, data))
        if n.lower().startswith(FLOOR_TEMPLATE.lower()):
            ents.append((folder + n[len(FLOOR_TEMPLATE):], data))
    fzip.write_zip(dz / f"{folder}_pri_65.zip", ents)
    pvs = (MEDIA / "tracks" / FLOOR_TEMPLATE / "Ribbon_00" / f"{FLOOR_TEMPLATE.lower()}_00.pvs").read_bytes()
    return floor_pvs(pvs, {FLOOR_MODEL: floor_box, DOME_MODEL: dome_box}), {
        "tile": tf, "ring_mean": ring.tolist(), "vertices": len(fverts), "textures": tex_facts}


# The road's pixel shader (6B956AE965F732BB, disassembled from an F10-style dump of Mountain Pass's
# career home; its constants from the same draw) [V]:
#   colour = Blend_B(world x, z * c1.x) * Blend_Value(mesh uv) * lightmap colour, the shadow map's
#            dark side lerped towards ShadowColor (c240, 0.41), plus the cube map's reflection
#            (fresnel- and gloss-weighted), fogged; written as sqrt (the scene's gamma-2 target);
#   alpha  = the vertex colour's alpha (blend SRC_ALPHA, INV_SRC_ALPHA: over the dome).
#   Blend_B = _0x0000000F (t0, 512^2 DXT5, gamma), Blend_Value = _0x00000010 (t1, 1024^2 DXT5A,
#   linear), Light_Map = _0x0000000C (t7, white), cube = _0x00000011, normal map = _0x00000012;
#   the lightmap colour of a white lightmap is c248 (1.025, 1.025, 0.950), c1 = (1, 1, 1, 1).
# The dome's (19596BCE89F6A0AF): the LogLuv panorama * skyScale (c222.x, TrackSettings' 1.3) and the
# same shadow lerp. Blend_B is mapped by world position (1 m tiles, axis-aligned), the wear map by
# the mesh's uv - so the paving goes into the wear map (one channel: the slabs' luminance, in the
# mesh's own turned and scaled tile coordinates) and Blend_B carries a flat colour.
WEAR_TEXTURE = "_0x00000010"
LIGHTMAP_COLOUR = np.array([1.02475, 1.02475, 0.950495])


def sky_scale(settings_xml):
    import re
    m = re.search(rb'<skyScale value="([^"]+)"', settings_xml)
    return float(m.group(1)) if m else 1.0


def bix_template(t, w, h):
    """A BIX template like t (format, endian) for a w x h texture with a full mip chain."""
    bpb, _ = BLOCK[t["format"]]
    mips = max(w, h).bit_length()
    base_len = xds.align(xds.align((w + 3) // 4, 32) * xds.align((h + 3) // 4, 32) * bpb, 4096)
    _, n = mip_layout(w, h, mips, bpb)
    fw = t["fw"]
    return {"width": w, "height": h, "mips": mips, "fw": fw, "format": t["format"], "endian": t["endian"],
            "total": base_len + n, "base_len": base_len, "base": bytes(base_len), "mipdata": bytes(n)}


class RadialWarp:
    """The floor texture's own radial scale: texels of t0 metres out to r1, then growing linearly
    to t1 at the floor's edge R, so one 4096 x 4096 texture keeps the paving sharp near the car
    and still reaches the walls (t1 solved so the edge lands on the texture's border). The mesh's
    uv = 0.5 + rho(r) / (2 rho(R)) * (x, -z) / r (rings 0.35 m apart: the linear interpolation
    inside a triangle stays well under a texel)."""

    def __init__(self, radius, size, t0=0.005, r1=8.0):
        self.R, self.n = radius, size / 2.0
        self.t0, self.r1 = t0, min(r1, radius)
        if self.r1 / t0 >= self.n or self.r1 >= radius:
            self.t0 = radius / self.n                   # plain linear: everything fits
            self.r1, self.t1 = radius, self.t0
            return
        lo, hi = t0 * 1.0001, 10.0
        for _ in range(100):                            # rho(R) = n
            t1 = 0.5 * (lo + hi)
            if self.r1 / t0 + (radius - self.r1) / (t1 - t0) * math.log(t1 / t0) > self.n:
                lo = t1
            else:
                hi = t1
        self.t1 = 0.5 * (lo + hi)

    def rho(self, r):
        r = np.asarray(r, float)
        if self.t1 == self.t0:
            return r / self.t0
        k = (self.t1 - self.t0) / (self.R - self.r1)
        out = np.where(r <= self.r1, r / self.t0,
                       self.r1 / self.t0 + np.log(np.maximum(self.t0 + k * (r - self.r1), self.t0) / self.t0) / k)
        return out

    def r_of(self, rho):
        rho = np.asarray(rho, float)
        if self.t1 == self.t0:
            return rho * self.t0
        k = (self.t1 - self.t0) / (self.R - self.r1)
        t = self.t0 * np.exp(np.maximum(rho - self.r1 / self.t0, 0.0) * k)
        return np.where(rho <= self.r1 / self.t0, rho * self.t0, self.r1 + (t - self.t0) / k)

    def uv(self, x, z):
        r = math.hypot(x, z)
        if r < 1e-9:
            return 0.5, 0.5
        f = float(self.rho(r)) / (2 * self.n) / r
        return 0.5 + x * f, 0.5 - z * f


def floor_plan(pano, height, tile, tf, front, warp, size, wall=None, lowpass_m=1.0, ratio=(0.85, 1.15)):
    """The floor seen from above in the dome's frame through `warp` (texel row 0 at +z): the paving
    tile laid where it was cut and repeated, its brightness following the photo's own floor slowly
    (the photo's top-down luminance, only where it is floor - nearer than the dome's wall `wall`
    (az in the panorama's frame) - against the tile's mean, clamped to `ratio` so a flattened lamp
    or planter does not print a shadow, blurred over lowpass_m). Returns the plan (scene units)."""
    import panorama as P
    lum = tile.mean(-1).astype(np.float32)
    th, tw_ = lum.shape
    pad = np.concatenate([np.concatenate([lum, lum[:, :1]], 1), np.concatenate([lum[:1], lum[:1, :1]], 1)], 0)
    # the brightness map on a coarse polar-free grid (5 cm) in the dome's frame
    R = warp.R
    cs = 0.05
    cn = int(round(2 * R / cs))
    cc = (np.arange(cn) + 0.5) * cs - R
    CX, CZ = np.meshgrid(cc, -cc)
    cr, cy = np.hypot(CX, CZ), np.arctan2(CX, CZ)
    ca = math.radians(front) - cy
    d = np.stack([cr * np.sin(ca), -height * np.ones_like(cr), cr * np.cos(ca)], -1)
    d /= np.linalg.norm(d, axis=-1, keepdims=True)
    photo = P.sample_equirect(pano, d, 0.0).mean(-1)
    floor = np.ones_like(cr)
    if wall is not None:
        az = (ca + math.pi) % (2 * math.pi) - math.pi
        tab_a = np.linspace(-math.pi, math.pi, 1441)
        tab_w = np.array([wall(a) for a in tab_a])
        floor = (cr < np.interp(az, tab_a, tab_w) - 0.5).astype(float)
    k0 = np.clip(blur(photo[..., None], 0.15 / cs)[..., 0] / float(lum.mean()), *ratio) * floor
    num = blur(k0[..., None], lowpass_m / cs)[..., 0]
    den = blur(floor[..., None], lowpass_m / cs)[..., 0]
    k = np.clip(np.where(den > 1e-3, num / np.maximum(den, 1e-3), 1.0), *ratio).astype(np.float32)
    plan = np.empty((size, size), np.float32)
    rho_c = (np.arange(size) + 0.5) - size / 2.0           # texel centres, texels from the middle
    for r0 in range(0, size, 256):                       # in bands of rows (memory)
        PX, PZ = np.meshgrid(rho_c, -rho_c[r0:r0 + 256])
        rho = np.hypot(PX, PZ)
        r = warp.r_of(rho)
        f = np.where(rho > 1e-9, r / np.maximum(rho, 1e-9), warp.t0)
        X, Z = PX * f, PZ * f                            # metres, dome frame
        rr, yaw = np.hypot(X, Z), np.arctan2(X, Z)
        a = math.radians(front) - yaw                   # the panorama's direction there (mirrored)
        u, v = tile_uv(tf, rr * np.sin(a), rr * np.cos(a))
        band = P.bilinear(pad[..., None], np.mod(u * tw_, tw_), np.mod(v * th, th))[..., 0]
        kb = P.bilinear(k[..., None], np.clip((X + R) / cs - 0.5, 0, cn - 1), np.clip((R - Z) / cs - 0.5, 0, cn - 1))[..., 0]
        plan[r0:r0 + 256] = band * kb
    return plan, k

def floor_textures(z, plan, fl, chroma, sky):
    """{zip entry: bytes} of the floor's textures and facts: the wear map = the floor plan's
    luminance (normalised to its 99.9th percentile), Blend_B = the flat colour that turns it back
    into the photo's floor in the dome's output units (* skyScale, the photo's mean chromaticity,
    over the white lightmap's colour)."""
    out = {}
    tw = bix_template(read_bix_bytes(z.read(WEAR_TEXTURE + ".bix"), z.read(WEAR_TEXTURE + "_B.bix")),
                      plan.shape[1], plan.shape[0])
    top = float(np.percentile(plan, 99.9))
    wear = np.clip(plan / top, 0.0, 1.0)
    out[WEAR_TEXTURE + ".bix"], out[WEAR_TEXTURE + "_B.bix"] = bix_from_image(tw, (wear * 255.0)[..., None].astype(np.float32))
    tb = read_bix_bytes(z.read(PAVING_TEXTURE + ".bix"), z.read(PAVING_TEXTURE + "_B.bix"))
    lin = sky * np.asarray(chroma) * top * float(fl.get("brightness", 1.0)) / LIGHTMAP_COLOUR.mean()
    target = lin * LIGHTMAP_COLOUR * float(wear.mean())
    if lin.max() > 1.0:
        raise SystemExit(f"floor colour {lin} over 1: the wear map's normalisation leaves no headroom")
    g = float(fl.get("tex_gamma", 2.2))
    b = np.empty((tb["height"], tb["width"], 4))
    b[..., :3] = (lin ** (1.0 / g)) * 255.0
    b[..., 3] = float(fl.get("tex_alpha", 0.0))
    if fl.get("diag_grid"):                              # a diagnostic: Blend_B's 1 m world tiles
        b[:3, :, :3] = 0.0
        b[:, :3, :3] = 0.0
    out[PAVING_TEXTURE + ".bix"], out[PAVING_TEXTURE + "_B.bix"] = bix_from_image(tb, b)
    return out, {"wear_top": top, "wear_mean": float(wear.mean()), "blend_b_linear": lin.tolist(),
                 "blend_b_8bit": np.round(b[0, 5, :3] if not fl.get("diag_grid") else (lin ** (1 / g)) * 255).tolist(),
                 "target": np.asarray(target).tolist()}


def read_bix_bytes(bix, bix_b):
    magic, w, h, mips, fw, total, base_len = struct.unpack_from(">4s6I", bix, 0)
    return {"width": w, "height": h, "mips": mips, "fw": fw, "format": fw & 0x3F, "endian": (fw >> 6) & 3,
            "total": total, "base_len": base_len, "base": bix_b, "mipdata": bix[BIX_HEADER:]}


def room_for_dome(room):
    """The room as its dome is built: without the dome's "objects" (standees, clone patches) when
    the floor block says "dome_objects": false (the default)."""
    fl = room.get("floor") or {}
    if fl and room.get("dome") and not fl.get("dome_objects", False):
        return dict(room, dome={k: v for k, v in room["dome"].items() if k != "objects"})
    return room


def install_build_hook(registry=None, out=None):
    """homespace.py's build, with rooms that have a "floor" block built on Mountain Pass's archive
    (the hook homespace.build_room needs)."""
    hs = _homespace()
    if registry:
        hs.REGISTRY72 = Path(registry).resolve()
    if out:
        hs.PACK72_OUT = Path(out).resolve()
    hs.FLOOR_BUILDER = True
    orig = hs.build_room

    def build_room(room, reg, dz, main_files, log):
        u0, height = orig(room_for_dome(room), reg, dz, main_files, log)
        if room.get("floor"):
            front = hs.MENU_VIEW_YAW + float(room.get("facing_deg", 0.0))
            pvs, facts = build_floor_zip(room, dz, height, front, log)
            lo = room["folder"].lower()
            name = f"media/Tracks/{room['folder']}/Ribbon_00/{lo}_00.pvs"
            main_files[:] = [(n, d) for n, d in main_files if n != name] + [(name, pvs)]
            (Path(hs.PACK72_OUT) / f"{room['key']}-floor.json").write_text(json.dumps(facts, indent=1))
        return u0, height
    hs.build_room = build_room
    return hs


def cmd_build(args):
    hs = install_build_hook(args.registry, args.out)
    Path(hs.PACK72_OUT).mkdir(parents=True, exist_ok=True)
    return hs.cmd_build(argparse.Namespace(rooms=args.rooms))


def cmd_pack(args):
    hs = install_build_hook(args.registry, args.out)
    return hs.cmd_install72(argparse.Namespace(action=args.action, root=args.root,
                                               allow_player_profile=args.allow_player_profile))


def cmd_patch(args):
    hs = install_build_hook(args.registry, args.out)
    room = next(r for r in hs.load_rooms()["rooms"] if r["key"] == args.key)
    pano, info = load_pano(room)
    height = float(room.get("height") or info.get("height") or 1.1)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    tile, tf = room_tile(room, pano, height)
    fl = room["floor"]
    ring = ring_mean(pano, height, fl["radius"] - fl["fade"], fl["radius"])
    ref = float(np.median(tile))
    preview_png(tile, out / f"{room['key']}-tile.png", ref)
    preview_png(resample_square(tile, 512), out / f"{room['key']}-tile-3x3.png", ref, tiles=3)
    big = floor_view(pano, height, tuple(fl["patch"][:2]), 2 * fl["radius"] + 2, 0.0, 0.01)
    preview_png(big, out / f"{room['key']}-floor-topdown.png", ref)
    print(json.dumps(dict(tf, ring_mean=ring.tolist()), indent=1))
    return 0


# -- offline views ---------------------------------------------------------------------------------------
def render_view(pano, height, wall, tile, tf, fl, eye, target, fov_v=26.0, size=(1280, 720), scale=1.0):
    """Linear image of the room from a camera: the dome (its floor at y = 0 out to the walls, vertical
    walls at wall(az), a 45 m ceiling; textured exactly from (0, height, 0), as the mesh is) and, if
    fl, the floor model over it (the tile on the floor, alpha-blended with its vertex alpha)."""
    import panorama as P
    w, h = size
    eye = np.asarray(eye, float)
    fwd = np.asarray(target, float) - eye
    fwd /= np.linalg.norm(fwd)
    right = np.cross(fwd, [0.0, 1.0, 0.0])
    right /= np.linalg.norm(right)
    up = np.cross(right, fwd)
    t = math.tan(math.radians(fov_v) / 2)
    ys = (1 - 2 * (np.arange(h) + 0.5) / h) * t
    xs = (2 * (np.arange(w) + 0.5) / w - 1) * t * w / h
    X, Y = np.meshgrid(xs, ys)
    d = fwd[None, None] + X[..., None] * right[None, None] - Y[..., None] * (-up[None, None])
    d /= np.linalg.norm(d, axis=-1, keepdims=True)
    az_tab = np.linspace(-math.pi, math.pi, 2881)
    w_tab = np.array([wall(a) for a in az_tab])

    def wall_at(x, z):
        return np.interp(np.arctan2(x, z), az_tab, w_tab)
    # march to the first point outside the walls (or under the floor, or over the ceiling)
    tmax = 220.0
    ts = np.concatenate([np.linspace(0.0, 30.0, 600), np.linspace(30.0, tmax, 400)[1:]])
    def outside(q):
        return (np.hypot(q[..., 0], q[..., 2]) >= wall_at(q[..., 0], q[..., 2])) | (q[..., 1] <= 0.0) | (q[..., 1] >= 45.0)
    lo = np.zeros((h, w))
    hi = np.full((h, w), tmax)
    found = np.zeros((h, w), bool)
    prev = 0.0
    for tt in ts[1:]:
        live = ~found
        new = np.zeros((h, w), bool)
        new[live] = outside(eye + tt * d[live])
        lo[new], hi[new] = prev, tt
        found |= new
        prev = tt
        if found.all():
            break
    for _ in range(18):
        mid = 0.5 * (lo + hi)
        o = outside(eye + mid[..., None] * d)
        hi = np.where(o, mid, hi)
        lo = np.where(o, lo, mid)
    hit_t = hi
    p = eye + hit_t[..., None] * d
    dirs = p - np.array([0.0, height, 0.0])
    dirs /= np.linalg.norm(dirs, axis=-1, keepdims=True)
    img = P.sample_equirect(pano, dirs, 0.0)
    if fl:
        tf_ = d[..., 1] < 0
        t0 = np.where(tf_, (eye[1] - FLOOR_Y) / np.maximum(-d[..., 1], 1e-9), 0.0)
        q = eye + t0[..., None] * d
        r = np.hypot(q[..., 0], q[..., 2])
        R, F = float(fl["radius"]), float(fl["fade"])
        vis = tf_ & (r < R) & (t0 <= hit_t + 1e-3) & (t0 > 0)
        s = np.clip((r - (R - F)) / F, 0, 1)
        alpha = np.where(vis, 1 - s * s * (3 - 2 * s), 0.0)
        u, v = tile_uv(tf, q[..., 0], q[..., 2])
        th, tw = tile.shape[:2]
        col = P.bilinear(np.concatenate([np.concatenate([tile, tile[:, :1]], 1),
                                         np.concatenate([tile[:1], tile[:1, :1]], 1)], 0),
                         np.mod(np.nan_to_num(u) * tw, tw), np.mod(np.nan_to_num(v) * th, th))
        img = alpha[..., None] * col * scale + (1 - alpha[..., None]) * img
    return img


def menu_cameras():
    """Views like the menus' (HomeSpaceCams.xml: 4-11 m out, 0.1-1 m up, 10-40 degree lenses):
    (name, eye, target, vertical fov), the panorama's frame (x right, z forward of the first view)."""
    cams = []
    for name, az, dist, y, fov in (("front", 0, 7.9, 0.7, 26), ("side-right", 90, 7.9, 0.7, 26),
                                   ("back", 180, 7.9, 0.7, 26), ("side-left", -90, 7.9, 0.7, 26),
                                   ("low-wide-front-left", -40, 5.0, 0.3, 40), ("high-right", 130, 10.5, 1.0, 20)):
        a = math.radians(az + 180)                       # the camera stands opposite the view
        cams.append((name, (dist * math.sin(a), y + 0.0, dist * math.cos(a)), (0.0, 0.45, 0.0), fov))
    cams.append(("floor-edge", (0.0, 1.0, 1.0), (5.5 * math.sin(math.radians(60)), 0.0, 5.5 * math.cos(math.radians(60))), 30))
    cams.append(("floor-edge-lamp", (0.0, 1.0, -0.5), (-5.6 * math.sin(math.radians(14)), 0.0, -5.6 * math.cos(math.radians(14))), 30))
    return cams


def cmd_view(args):
    from PIL import Image, ImageDraw
    hs = install_build_hook(args.registry, args.out)
    room = next(r for r in hs.load_rooms()["rooms"] if r["key"] == args.key)
    pano, info = load_pano(room)
    height = float(room.get("height") or info.get("height") or 1.1)
    fl = room.get("floor")
    shape = room_for_dome(room).get("dome")
    wall = hs.wall_distance(shape, height) if shape else (lambda a: 10.5)
    tile, tf = room_tile(room, pano, height)
    ring = ring_mean(pano, height, fl["radius"] - fl["fade"], fl["radius"])
    scale = float(np.mean(ring) / np.mean(tf["mean"])) if fl.get("match_ring", True) else 1.0
    out = Path(args.out) / "views"
    out.mkdir(parents=True, exist_ok=True)
    ref = float(np.median(pano)) * 4
    rows = []
    for name, eye, target, fov in menu_cameras():
        if args.only and name not in args.only.split(","):
            continue
        a = render_view(pano, height, wall, None, None, None, eye, target, fov, (args.width, args.width * 9 // 16))
        b = render_view(pano, height, wall, tile, tf, fl, eye, target, fov, (args.width, args.width * 9 // 16), scale)
        pair = []
        for img, label in ((a, "dome only (no objects)"), (b, f"with the floor model, r {fl['radius']:g} m, fade {fl['fade']:g} m")):
            im = Image.fromarray((np.clip(img / ref, 0, 1) ** (1 / 2.2) * 255 + 0.5).astype(np.uint8))
            ImageDraw.Draw(im).text((8, 8), f"{name}: {label}", fill=(255, 255, 0))
            pair.append(im)
        sheet = Image.new("RGB", (pair[0].width, pair[0].height * 2 + 4), (0, 0, 0))
        sheet.paste(pair[0], (0, 0))
        sheet.paste(pair[1], (0, pair[0].height + 4))
        sheet.save(out / f"{room['key']}-{name}.png")
        rows.append(name)
    print(f"{len(rows)} views in {out} (floor brightness x{scale:.3f} to the photo's floor at the fade ring)")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("bix-check")
    p.add_argument("--out", default=str(ROOT / "out" / "homespace-76" / "floor" / "bix-check"))
    p.add_argument("--png", action="store_true")
    for name in ("build", "patch", "pack", "view"):
        p = sub.add_parser(name)
        if name in ("patch", "view"):
            p.add_argument("key")
        if name == "view":
            p.add_argument("--width", type=int, default=960)
            p.add_argument("--only", help="camera names, comma-separated")
        if name == "build":
            p.add_argument("--rooms")
        if name == "pack":
            p.add_argument("action", choices=("install", "uninstall"))
            p.add_argument("root")
            p.add_argument("--allow-player-profile", action="store_true",
                           help="allow data\\user (the player's save), when the player asked for it; back up first")
        p.add_argument("--registry", help="a homespaces.json (default scripts\\data\\homespaces.json)")
        if name in ("build", "pack"):
            p.add_argument("--out", help="where the pack is built (default homespace.py's: data\\mods\\homespaces, "
                                         "or FM4_HOMESPACES_OUT)")
        else:
            p.add_argument("--out", default=str(ROOT / "out" / "homespace-76" / "floor"),
                           help="where the previews go (default out\\homespace-76\\floor)")
    args = ap.parse_args()
    return {"bix-check": cmd_bix_check, "build": cmd_build, "patch": cmd_patch,
            "pack": cmd_pack, "view": cmd_view}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
