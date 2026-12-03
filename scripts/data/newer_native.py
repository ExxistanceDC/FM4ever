"""The newer Forza cars' C (setup\\native\\fm4newer.c, in the fm4native library fzip.py loads): ctypes
bindings for fm23car.py and the modules it uses (bcn, model3car's DXT5 encoder, anark's dash textures). Every
function returns None when the library is not there (or FM4_NATIVE_PURE / FM4_NEWER_PURE is set, or it is another
interface version) or when the C declines the input; the caller then runs its own Python, which stays the reference:
the C gives the same bytes.

FM4_NEWER_CHECK=1 runs both and raises on any difference (the proof runs over whole builds).

    python newer_native.py selftest [rounds]     random inputs through every function, the C against the Python
"""
import os

VERSION = 1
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
                                       ("fm4newer_decal_pixels", [i] + [p, sz, i, i, p] * 3 + [p] + [i] * 8 + [p])):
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
    print(f"newer_native selftest: {rounds} rounds, {bad} differences; calls {dict(sorted(stats.items()))}")
    return 1 if bad else 0


if __name__ == "__main__":
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import newer_native     # the module the others import, not __main__: one set of counts
    sys.exit(newer_native.selftest(int(sys.argv[2]) if len(sys.argv) > 2 else 300) if sys.argv[1:2] == ["selftest"] else 2)
