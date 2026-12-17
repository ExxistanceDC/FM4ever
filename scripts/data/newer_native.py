"""The newer Forza cars' C (setup\\native\\fm4newer.c, in the fm4native library fzip.py loads): ctypes
bindings for fm23car.py and the modules it uses (bcn, model3car's DXT5 encoder, anark's dash textures). Every
function returns None when the library is not there (or FM4_NATIVE_PURE / FM4_NEWER_PURE is set, or it is another
interface version) or when the C declines the input; the caller then runs its own Python, which stays the reference:
the C gives the same bytes.

FM4_NEWER_CHECK=1 runs both and raises on any difference (the proof runs over whole builds).

    python newer_native.py selftest [rounds]     random inputs through every function, the C against the Python
"""
import os

VERSION = 4
BCN_FORMATS = {"bc1": 0, "bc3": 1, "bc4": 2, "bc5": 3, "bc7": 4}
CHECK = bool(os.environ.get("FM4_NEWER_CHECK"))
_lib = None
stats = {}


def lib():
    """The bound library, or None."""
    global _lib
    if _lib is None:
        _lib = False
        import fzip
        native = None if os.environ.get("FM4_NEWER_PURE") else fzip.load_native()
        if native is not None:
            import ctypes as C
            try:
                native.fm4newer_version.restype = C.c_int
                native.fm4newer_version.argtypes = []
                if native.fm4newer_version() == VERSION:
                    p, sz, i, i64 = C.c_void_p, C.c_size_t, C.c_int, C.c_int64
                    for name, args in (("fm4newer_bcn_decode", [p, sz, i, i, i, p]),
                                       ("fm4newer_dxt5", [p, sz, i, i, p]),
                                       ("fm4newer_nearest_tris", [p, p, i64, p, i64, p, p, p]),
                                       ("fm4newer_resample", [p, sz, i, i, i, i, p]),
                                       ("fm4newer_value_noise", [p, i, i, p]),
                                       ("fm4newer_box_blur", [p, i, i, p]),
                                       ("fm4newer_damage_texels", [p, i, i, p, p, p, p]),
                                       ("fm4newer_damage_alpha", [p, p, p, i, i, p, p]),
                                       ("fm4newer_decal_pixels", [i] + [p, sz, i, i, p] * 3 + [p] + [i] * 8 + [p]),
                                       ("fm4newer_fill_opaque", [p, i64, i, p, C.c_double, p]),
                                       ("fm4newer_cover_probe", [p, i64, i, p, p]),
                                       ("fm4newer_weave_sums", [p, p, i64, p]),
                                       ("fm4newer_metal_badge", [p, sz, i, i, p, sz, i, i, p, p, p]),
                                       ("fm4newer_mesh_normals", [p, sz, i, i64, i64, p, sz, i64, p, sz, i, i64, i64, i,
                                                                  p, i, p, p])):
                        f = getattr(native, name)
                        f.restype, f.argtypes = C.c_int, args
                    _lib = native
            except AttributeError:
                pass
    return _lib or None


if CHECK:
    import atexit
    atexit.register(lambda: print(f"newer_native: calls {dict(sorted(stats.items()))}", flush=True))


def _count(name):
    stats[name] = stats.get(name, 0) + 1


def _ro(b):
    """A read-only buffer argument: bytes as they are; a bytearray / array by its buffer, no copy."""
    if isinstance(b, bytes):
        return b
    import ctypes
    if isinstance(b, bytearray):
        return (ctypes.c_char * len(b)).from_buffer(b) if len(b) else b""
    import array
    if isinstance(b, array.array):
        return b.buffer_info()[0]
    return bytes(b)


def _rw(b):
    import ctypes
    return (ctypes.c_char * len(b)).from_buffer(b)


def _doubles(values):
    import array
    return values if isinstance(values, array.array) and values.typecode == "d" else array.array("d", values)


def bcn_decode(fmt, data, width, height):
    """bcn.decode's bytes, or None."""
    L = lib()
    k = BCN_FORMATS.get(fmt)
    if L is None or k is None or width < 0 or height < 0:
        return None
    out = bytearray(width * height * 4)
    if out and L.fm4newer_bcn_decode(_ro(data), len(data), k, width, height, _rw(out)) != 0:
        return None
    if not out:
        return None
    _count("bcn_decode")
    return bytes(out)


def dxt5(rgba, width, height):
    """The BC3 blocks of model3car.dxt5_blocks (square) / anark.xds_dxt5 (a bytearray), or None."""
    L = lib()
    if L is None or width <= 0 or height <= 0 or width % 4 or height % 4 or len(rgba) < width * height * 4:
        return None
    out = bytearray(width * height)          # 16 bytes per 4 x 4 block
    if L.fm4newer_dxt5(_ro(rgba), len(rgba), width, height, _rw(out)) != 0:
        return None
    _count("dxt5")
    return out


def nearest_tris(cent, tris, points):
    """sticker_shading's nearest for each point (x, y, z) over one part's triangles (cent: 3 doubles each, tris: 9,
    array('d')): [(index or -1, squared distance, (w0, w1, w2))], or None."""
    L = lib()
    if L is None:
        return None
    import array
    import ctypes
    nt, n = len(cent) // 3, len(points)
    if len(tris) != 9 * nt or n == 0:
        return None
    pts = _doubles([c for p in points for c in p])
    best = array.array("q", bytes(8 * n))
    dist = array.array("d", bytes(8 * n))
    w = array.array("d", bytes(24 * n))
    cp = _ro(cent) if nt else ctypes.c_void_p(0)
    tp = _ro(tris) if nt else ctypes.c_void_p(0)
    if L.fm4newer_nearest_tris(cp, tp, nt, _ro(pts), n, _ro(best), _ro(dist), _ro(w)) != 0:
        return None
    _count("nearest_tris")
    return [(best[k], dist[k], (w[3 * k], w[3 * k + 1], w[3 * k + 2])) for k in range(n)]


def resample(rgba, w, h, nw, nh):
    """anark.resample's bytes, or None."""
    L = lib()
    if L is None or min(w, h, nw, nh) <= 0 or len(rgba) < w * h * 4:
        return None
    out = bytearray(nw * nh * 4)
    if L.fm4newer_resample(_ro(rgba), len(rgba), w, h, nw, nh, _rw(out)) != 0:
        return None
    _count("resample")
    return bytes(out)


def value_noise(grid, q, period):
    """damage_sheet's _value_noise (a list of floats) from its grid, or None."""
    L = lib()
    g = q // period if period > 0 else 0
    if L is None or q <= 0 or g <= 0 or len(grid) != g * g:
        return None
    import array
    gd = _doubles(grid)
    out = array.array("d", bytes(8 * q * q))
    if L.fm4newer_value_noise(_ro(gd), q, period, _ro(out)) != 0:
        return None
    _count("value_noise")
    return out.tolist()


def box_blur(img, q, r):
    """damage_sheet's _box_blur (a list of floats), or None."""
    L = lib()
    if L is None or q <= 0 or r < 0 or len(img) != q * q:
        return None
    import array
    src = _doubles(img)
    out = array.array("d", bytes(8 * q * q))
    if L.fm4newer_box_blur(_ro(src), q, r, _ro(out)) != 0:
        return None
    _count("box_blur")
    return out.tolist()


def damage_texels(paint, s, f, grey_q, al_q, out, alpha):
    """damage_sheet's texel loop into the bytearrays out (RGBA) and alpha in place: True, or None (nothing written)."""
    L = lib()
    q = s // f if f > 0 else 0
    if (L is None or q <= 0 or len(paint) < s * s or len(out) < 4 * s * s or len(alpha) < s * s
            or len(grey_q) != q * q or len(al_q) != q * q):
        return None
    pm = paint if isinstance(paint, (bytes, bytearray)) else bytes(paint)
    gq, aq = _doubles(grey_q), _doubles(al_q)         # kept alive through the call (_ro hands the C their address)
    if L.fm4newer_damage_texels(_ro(pm), s, f, _ro(gq), _ro(aq), _rw(out), _rw(alpha)) != 0:
        return None
    _count("damage_texels")
    return True


def damage_alpha(paint, alpha, cm, s, f, out, hist=True):
    """damage_sheet's last loop into out (RGBA) in place and, with hist, the report's 8-bin histogram (a list): the
    list (or True), or None (nothing written)."""
    L = lib()
    q = s // f if f > 0 else 0
    if L is None or q <= 0 or len(paint) < s * s or len(alpha) < s * s or len(cm) < q * q or len(out) < 4 * s * s:
        return None
    import array
    import ctypes
    h = array.array("q", bytes(64))
    if L.fm4newer_damage_alpha(_ro(paint), _ro(alpha), _ro(cm), s, f, _rw(out),
                               _ro(h) if hist else ctypes.c_void_p(0)) != 0:
        return None
    _count("damage_alpha")
    return h.tolist() if hist else True


DECAL_KINDS = {"gauge": 1, "perforated": 2}   # every other kind is drawn as a label (texel_rgba)


def decal_pixels(kind, base, mask, emis, lut, emboss, tw, th, x0, y0, w, h, f):
    """fm23car.decal_pixels's RGBA (a bytearray) over texel_rgba's samplers, each (RGBA bytes or None, width, height,
    the colour without a picture), and its table (3 x 256 ints), or None."""
    L = lib()
    if L is None or tw <= 0 or th <= 0 or w < 0 or h < 0 or f < 1 or len(lut) != 768:
        return None
    import array
    import ctypes
    args, keep = [], []
    for px, sw, sh, colour in (base, mask, emis):
        if px is None:
            if colour is None or len(colour) != 4:
                return None
            c = array.array("i", colour)
            keep.append(c)
            args += [ctypes.c_void_p(0), 0, 0, 0, _ro(c)]
        else:
            if sw <= 0 or sh <= 0 or len(px) < sw * sh * 4:
                return None
            args += [_ro(px), len(px), sw, sh, ctypes.c_void_p(0)]
    lt = array.array("i", lut)
    out = bytearray(w * h * 4)
    if not out:
        return None
    if L.fm4newer_decal_pixels(DECAL_KINDS.get(kind, 0), *args, _ro(lt), 1 if emboss else 0, tw, th, x0, y0, w, h, f,
                               _rw(out)) != 0:
        return None
    _count("decal_pixels")
    return out


def _uv6(tris):
    """[((u, v),) * 3] -> an array of n x 6 doubles."""
    import array
    return array.array("d", [c for q in tris for corner in q for c in corner])


def fill_opaque(img, size, tris, rgba, grow):
    """fm23car.fill_opaque into img (a bytearray, size x size RGBA) in place: True, or None (the caller's Python)."""
    L = lib()
    if L is None or size <= 0 or not isinstance(img, bytearray) or len(img) != size * size * 4 or len(rgba) != 4:
        return None
    uv = _uv6(tris)
    if len(uv) != 6 * len(tris):
        return None
    if L.fm4newer_fill_opaque(_ro(uv), len(tris), size, bytes(bytearray(rgba)), float(grow), _rw(img)) != 0:
        return None
    _count("fill_opaque")
    return True


def cover_probe(tris, size, cover):
    """build_models' off_shared test: a bytes of 0 / 1 per face (its livery UVs on cover's opaque texels), or None."""
    L = lib()
    if L is None or size <= 0 or len(cover) != size * size * 4:
        return None
    uv = _uv6(tris)
    if len(uv) != 6 * len(tris):
        return None
    out = bytearray(len(tris))
    if L.fm4newer_cover_probe(_ro(uv), len(tris), size, _ro(cover), _rw(out) if out else None) != 0:
        return None
    _count("cover_probe")
    return bytes(out)


def weave_sums(areas, scales):
    """source_weave's (area sum, area x 2 x scale sum), or None."""
    L = lib()
    if L is None or len(areas) != len(scales):
        return None
    import array
    a, s = _doubles(areas), _doubles(scales)
    out = array.array("d", [0.0, 0.0])
    if L.fm4newer_weave_sums(_ro(a), _ro(s), len(a), _ro(out)) != 0:
        return None
    _count("weave_sums")
    return out[0], out[1]


def metal_badge(px, tw, th, rpx, rw, rh, lut, rgb):
    """Source.metal_badges' picture (a bytearray, tw x th RGBA), or None."""
    L = lib()
    if (L is None or min(tw, th, rw, rh) <= 0 or len(px) < tw * th * 4 or len(rpx) < rw * rh * 4 or len(lut) != 768
            or len(rgb) != 3):
        return None
    import array
    lt, cr = array.array("i", lut), _doubles([float(v) for v in rgb])
    out = bytearray(tw * th * 4)
    if L.fm4newer_metal_badge(_ro(px), len(px), tw, th, _ro(rpx), len(rpx), rw, rh, _ro(lt), _ro(cr), _rw(out)) != 0:
        return None
    _count("metal_badge")
    return out


def mesh_normals(ib, ib_stride, start, count, pb, pb_count, ab, ab_stride, ab_count, base, nrm_off, scale, offset, world):
    """fm23car._mesh_normals_py's (array('d') of 9 a triangle, triangles flipped) for one FM2023 mesh: ib / pb / ab the
    IndB / VerB -1 / attribute VerB chunk data, world the bone's 4 x 4 rows or None; or None."""
    L = lib()
    if L is None or count < 0 or start < 0 or ib_stride not in (2, 4):
        return None
    import array
    import ctypes
    xf = [float(v) for v in tuple(scale[:3]) + tuple(offset[:3])]
    if world is not None:
        xf += [float(world[r][j]) for r in range(4) for j in range(3)]
    else:
        xf += [0.0] * 12
    xa = _doubles(xf)
    out = array.array("d", bytes(8 * 9 * (count // 3)))
    flipped = array.array("q", [0])
    if L.fm4newer_mesh_normals(_ro(ib), len(ib), ib_stride, start, count, _ro(pb), len(pb), pb_count, _ro(ab), len(ab),
                               ab_stride, ab_count, base, nrm_off, _ro(xa), 1 if world is not None else 0,
                               _ro(out) if len(out) else ctypes.c_void_p(0), _ro(flipped)) != 0:
        return None
    _count("mesh_normals")
    return out, flipped[0]


def same_value(a, b):
    """The same type and value; floats bit for bit (so -0.0 differs from 0.0), lists and tuples item by item."""
    import struct
    if type(a) is not type(b):
        return False
    if isinstance(a, float):
        return struct.pack("<d", a) == struct.pack("<d", b)
    if isinstance(a, (list, tuple)):
        return len(a) == len(b) and all(same_value(x, y) for x, y in zip(a, b))
    return a == b


def check(name, got, want):
    """FM4_NEWER_CHECK: the C's result against the Python's."""
    if got is not None and not same_value(got, want):
        raise AssertionError(f"newer_native.{name}: the C differs from the Python")
    _count("checked " + name)


def selftest(rounds=300, seed=176):
    """Random inputs through every function, the C against the Python (also inputs the C must decline). Returns the
    number of differences."""
    import random
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import anark
    import bcn
    import fm23car
    import model3car
    if lib() is None:
        print("no fm4native library with the newer cars' functions: nothing to test")
        return 1
    rnd = random.Random(seed)
    bad = 0

    def same(what, a, b):
        nonlocal bad
        if not same_value(a, b):
            bad += 1
            print("DIFFER:", what)

    def blob(n):
        return bytes(rnd.getrandbits(8) for _ in range(n))

    def picture(w, h, flat=0.3, levels=256):
        """RGBA with flat runs (the encoder's equal-texel cases) and few levels (ties)."""
        out = bytearray()
        c = (0, 0, 0, 0)
        for _ in range(w * h):
            if rnd.random() > flat:
                c = tuple(rnd.randrange(levels) * (255 // max(1, levels - 1)) for _ in range(4))
            out += bytes(c)
        return out

    class FakeTex:
        """fm23car.TexCache's two calls, over made-up pictures and flat colours."""
        def __init__(self, pics, flats):
            self.pics, self.flats = pics, flats

        def get(self, path):
            return self.pics.get(path) if path else None

        def flat(self, path):
            return self.flats.get(path) if path else None

    for r in range(rounds):
        # decal_pixels: every kind, pictures of other sizes than the base's, flat and missing samplers, f 1-6
        pics, flats = {}, {}
        for name in ("b", "m", "e"):
            pw, ph = rnd.randint(1, 20), rnd.randint(1, 20)
            pics[name] = (pw, ph, bytes(picture(pw, ph, 0.3, rnd.choice((2, 256)))))
        flats["fb"] = tuple(rnd.uniform(0, 255) for _ in range(4))
        tex = FakeTex(pics, flats)
        kind = rnd.choice(("label", "gauge", "perforated", "label"))
        base = rnd.choice(("b", "b", "fb", None))
        mask = rnd.choice(("m", None, "fb"))
        emis = rnd.choice(("e", "fb", None)) if kind == "gauge" else None
        if base is None and mask is None:
            mask = "m"
        style = (kind, base, mask, emis, tuple(rnd.uniform(0.2, 1.4) for _ in range(3)), rnd.random() < 0.5)
        size = fm23car.decal_size(tex, style)
        if size:
            fr = rnd.randint(1, 6)
            x0, y0 = rnd.randint(-2, size[0]), rnd.randint(-2, size[1])
            rect = (x0, y0, x0 + rnd.randint(1, 18), y0 + rnd.randint(1, 18))
            same(f"decal_pixels {kind} f{fr}", fm23car.decal_pixels(tex, style, rect, fr),
                 fm23car._decal_pixels_py(tex, style, rect, fr))
        # bcn: every format, sizes with partial edge blocks, BC7 blocks of every mode
        for fmt in ("bc1", "bc3", "bc4", "bc5", "bc7"):
            w, h = rnd.randint(1, 24), rnd.randint(1, 24)
            n = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * bcn.BLOCK_BYTES[fmt]
            data = bytearray(blob(n))
            if fmt == "bc7":
                for o in range(0, n, 16):
                    m = rnd.randrange(9)
                    data[o] = (data[o] & ~((1 << (m + 1)) - 1) & 0xFF) | (1 << m) if m < 8 else 0
            data = bytes(data)
            same(f"bcn {fmt} {w}x{h}", bcn_decode(fmt, data, w, h), bcn.decode_py(fmt, data, w, h))
        same("bcn declines a short buffer", bcn_decode("bc1", blob(7), 4, 4), None)
        # the DXT5 encoder: random pictures, flat ones, few levels
        w, h = 4 * rnd.randint(1, 8), 4 * rnd.randint(1, 8)
        pic = picture(w, h, rnd.choice((0.0, 0.5, 0.95)), rnd.choice((2, 3, 16, 256)))
        if w == h:
            same(f"dxt5 {w}", dxt5(pic, w, h), model3car.dxt5_blocks_py(pic, w))
        same(f"dxt5 {w}x{h}", dxt5(pic, w, h), anark.dxt5_blocks_py(pic, w, h))
        same("dxt5 declines 6x4", dxt5(bytes(96), 6, 4), None)
        # nearest: triangles in a box, points round them (some outside every box)
        tris = [tuple(tuple(rnd.uniform(-0.6, 0.6) for _ in range(3)) for _ in range(3)) for _ in range(rnd.randint(0, 30))]
        if r % 7 == 0 and tris:
            tris.append(tris[0])                       # a repeated triangle: ties keep the first
            tris.append((tris[0][0], tris[0][0], tris[0][1]))   # a degenerate one
        pts = [tuple(rnd.uniform(-1.2, 1.2) for _ in range(3)) for _ in range(rnd.randint(1, 12))]
        cents = [tuple((t[0][k] + t[1][k] + t[2][k]) / 3 for k in range(3)) for t in tris]
        got = nearest_tris(_doubles([c for ce in cents for c in ce]), _doubles([c for t in tris for p in t for c in p]), pts)
        want = []
        try:
            for p in pts:
                best = None
                for gi, (t, c) in enumerate(zip(tris, cents)):
                    if abs(c[0] - p[0]) > 0.5 or abs(c[1] - p[1]) > 0.5 or abs(c[2] - p[2]) > 0.5:
                        continue
                    q, wt = fm23car.closest_on_tri(p, t)
                    d = fm23car.dot(fm23car.vsub(q, p), fm23car.vsub(q, p))
                    if best is None or d < best[0]:
                        best = (d, gi, wt)
                want.append(None if best is None else (best[1], best[0], best[2]))
        except ZeroDivisionError:
            want = None                                # a degenerate triangle: the C declines, the Python raises
        same("nearest_tris", [(i, d, w) if i >= 0 else None for i, d, w in got] if got is not None else None, want)
        # anark's resample: up and down, alpha 0 regions
        w, h = rnd.randint(1, 40), rnd.randint(1, 40)
        nw, nh = rnd.choice((64, 32, w * 2, max(1, w // 2))), rnd.choice((64, 16, h, max(1, h * 3 // 2)))
        pic = picture(w, h, 0.4, rnd.choice((2, 256)))
        same(f"resample {w}x{h} -> {nw}x{nh}", resample(pic, w, h, nw, nh), anark.resample_py(pic, w, h, nw, nh))
        # damage_sheet's pieces at small sizes
        q = rnd.choice((8, 16, 32, 64))
        per = rnd.choice((2, 3, 4, 8))
        if q // per:
            grid = [rnd.random() for _ in range((q // per) ** 2)]
            same(f"value_noise {q}/{per}", value_noise(grid, q, per), fm23car._value_noise_py(q, per, grid))
        img = [float(rnd.random() < 0.4) if r % 2 else rnd.random() for _ in range(q * q)]
        rad = rnd.randint(1, 6)
        same(f"box_blur {q} r{rad}", box_blur(img, q, rad), fm23car._box_blur_py(img, q, rad))
        s, f = 4 * q, 4
        paint = bytearray(1 if rnd.random() < 0.6 else 0 for _ in range(s * s))
        cm = bytearray(1 if rnd.random() < 0.7 else 0 for _ in range(q * q))
        gq = [rnd.uniform(60.0, 170.0) for _ in range(q * q)]
        aq = [rnd.uniform(0.0, 0.95) for _ in range(q * q)]
        o1, a1 = bytearray(blob(4 * s * s)), bytearray(s * s)
        o2, a2 = bytearray(o1), bytearray(s * s)
        damage_texels(paint, s, f, gq, aq, o1, a1)
        fm23car._damage_texels_py(paint, s, f, gq, aq, o2, a2)
        same(f"damage_texels {s}", (bytes(o1), bytes(a1)), (bytes(o2), bytes(a2)))
        h1 = damage_alpha(paint, a1, cm, s, f, o1)
        h2 = fm23car._damage_alpha_py(paint, a2, cm, s, f, o2)
        same(f"damage_alpha {s}", (bytes(o1), h1), (bytes(o2), h2))
        # the opaque fill: thin and degenerate triangles, corners off the sheet, grow 0-3
        size = rnd.choice((16, 32, 64))
        tris = []
        for _ in range(rnd.randint(0, 12)):
            a = (rnd.uniform(-0.2, 1.2), rnd.uniform(-0.2, 1.2))
            kind = rnd.random()
            b = a if kind < 0.1 else (a[0] + rnd.uniform(-0.3, 0.3), a[1] + rnd.uniform(-0.01, 0.01) if kind < 0.4
                                      else a[1] + rnd.uniform(-0.3, 0.3))
            c = (rnd.uniform(-0.2, 1.2), rnd.uniform(-0.2, 1.2))
            tris.append((a, b, c))
        grow = rnd.choice((0.0, 1.0, 1.5, 3.0, rnd.uniform(0, 3)))
        rgba = tuple(rnd.randrange(256) for _ in range(4))
        i1 = bytearray(blob(size * size * 4))
        i2 = bytearray(i1)
        if fill_opaque(i1, size, tris, rgba, grow):
            fm23car._fill_opaque_py(i2, size, tris, rgba, grow)
            same(f"fill_opaque {size} g{grow:.2f}", bytes(i1), bytes(i2))
        # the cover probe over that sheet (alphas 0 and not), faces round and off the sheet
        cover = bytes(bytearray(rnd.choice((0, 0, 255, 7)) for _ in range(size * size * 4)))
        faces = [tuple((rnd.uniform(-0.1, 1.1), rnd.uniform(-0.1, 1.1)) for _ in range(3)) for _ in range(rnd.randint(0, 20))]
        same(f"cover_probe {size}", cover_probe(faces, size, cover), fm23car._cover_probe_py(faces, size, cover))
        # the weave sums: areas round the 1e-8 floor, scales of 1.5-50
        areas = [rnd.choice((0.0, 5e-9, 1e-8, rnd.uniform(0, 0.01))) for _ in range(rnd.randint(0, 40))]
        scales = [rnd.choice((50.0, 1.5, 5.0, rnd.uniform(1, 60))) for _ in areas]
        same("weave_sums", weave_sums(areas, scales), fm23car._weave_sums_py(areas, scales))
        # the metal badge: pictures and rmao maps of other sizes, tints, colours (also the 0..255 edges)
        tw, th, rw, rh = rnd.randint(1, 24), rnd.randint(1, 24), rnd.randint(1, 24), rnd.randint(1, 24)
        px = bytes(picture(tw, th, 0.3, rnd.choice((2, 256))))
        rpx = bytes(picture(rw, rh, 0.3, rnd.choice((2, 3, 256))))
        tint = [rnd.uniform(0.0, 1.0) for _ in range(3)]
        lut = [fm23car._srgb(tint[k] * fm23car._lin(v)) for k in range(3) for v in range(256)]
        rgb = [rnd.choice((0, 255, 205, rnd.randrange(256), rnd.uniform(0, 255))) for _ in range(3)]
        got = metal_badge(px, tw, th, rpx, rw, rh, lut, rgb)
        same(f"metal_badge {tw}x{th} / {rw}x{rh}", bytes(got) if got is not None else None,
             bytes(fm23car._metal_badge_py(px, tw, th, rpx, rw, rh, lut, rgb)))
        # FM2023's mesh normals: a made-up mesh (16 / 32-bit indices, a turned bone or none, repeated corners, now and then
        # an index past the buffers or a stored length far off 1: both decline), against modelbin + _mesh_normals_py
        import math
        import struct
        import modelbin

        class Buf:
            def __init__(self, data, count, stride):
                self.data, self.count, self.stride = data, count, stride
        nv = rnd.randint(1, 30)
        nab = nv + rnd.randint(0, 6)
        base = rnd.randint(0, nab - nv)
        ab_stride, noff = rnd.choice(((24, 0), (32, 0), (32, 4)))
        pos, attr = bytearray(16), bytearray(16 + ab_stride * nab)
        for v in range(nv):
            if rnd.random() < 0.03:
                q = [rnd.randint(-32768, 32767) for _ in range(3)]          # not a unit vector
            else:
                q = [rnd.gauss(0, 1) for _ in range(3)]
                ln = math.sqrt(sum(x * x for x in q)) or 1.0
                q = [max(-32768, min(32767, round(x / ln * 32767))) for x in q]
            pos += struct.pack("<4h", *(rnd.randint(-32768, 32767) for _ in range(3)), q[0])
            struct.pack_into("<2h", attr, 16 + ab_stride * (v + base) + noff, q[1], q[2])
        ib_stride = rnd.choice((2, 4))
        ntri = rnd.randint(0, 25)
        idx = [rnd.randrange(nv) for _ in range(3 * ntri)]
        if idx and rnd.random() < 0.05:
            idx[rnd.randrange(len(idx))] = nv + rnd.randint(0, 3)            # past the position buffer
        if ntri and rnd.random() < 0.2:
            idx[1] = idx[0]                                                   # a degenerate triangle
        lead = rnd.randint(0, 3)
        ib = bytes(16) + bytes(ib_stride * lead) + b"".join(struct.pack("<I" if ib_stride == 4 else "<H", i) for i in idx)
        fake = modelbin.Model.__new__(modelbin.Model)
        fake.index = Buf(ib, lead + len(idx), ib_stride)
        fake.buffers = {-1: Buf(bytes(pos), nv, 8), 3: Buf(bytes(attr), nab, ab_stride)}
        fake.normal_offsets = {7: noff}
        qa = [rnd.gauss(0, 1) for _ in range(4)]
        ql = math.sqrt(sum(x * x for x in qa))
        w_, x_, y_, z_ = (x / ql for x in qa)
        rot = [[1 - 2 * (y_ * y_ + z_ * z_), 2 * (x_ * y_ + w_ * z_), 2 * (x_ * z_ - w_ * y_), 0.0],
               [2 * (x_ * y_ - w_ * z_), 1 - 2 * (x_ * x_ + z_ * z_), 2 * (y_ * z_ + w_ * x_), 0.0],
               [2 * (x_ * z_ + w_ * y_), 2 * (y_ * z_ - w_ * x_), 1 - 2 * (x_ * x_ + y_ * y_), 0.0],
               [rnd.uniform(-2, 2), rnd.uniform(-1, 1), rnd.uniform(-2, 2), 1.0]]
        fake.bones = [{"name": "b", "world": rot}]
        mesh = {"layout": 7, "attr_buffer": 3, "start": lead, "count": len(idx), "base": base,
                "bone": rnd.choice((0, -1)), "scale": tuple(rnd.uniform(0.01, 2.0) for _ in range(3)) + (0.0,),
                "offset": tuple(rnd.uniform(-1.0, 1.0) for _ in range(3)) + (0.0,)}
        got = mesh_normals(ib, ib_stride, lead, len(idx), fake.buffers[-1].data, nv, fake.buffers[3].data, ab_stride, nab,
                           base, noff, mesh["scale"], mesh["offset"], rot if mesh["bone"] == 0 else None)
        same(f"mesh_normals {ntri} triangles", (got[0].tolist(), got[1]) if got is not None else None,
             fm23car._mesh_normals_py(fake, mesh))
    print(f"newer_native selftest: {rounds} rounds, {bad} differences; calls {dict(sorted(stats.items()))}")
    return 1 if bad else 0


if __name__ == "__main__":
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import newer_native     # the module the others import, not __main__: one set of counts
    sys.exit(newer_native.selftest(int(sys.argv[2]) if len(sys.argv) > 2 else 300) if sys.argv[1:2] == ["selftest"] else 2)
