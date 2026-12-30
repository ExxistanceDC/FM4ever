"""The newer Forza cars' C (setup\\native\\fm4newer.c, in the fm4native library fzip.py loads): ctypes
bindings for fm23car.py and the modules it uses (bcn, model3car's DXT5 encoder, anark's dash textures; fm23car's
backfire point records). Every
function returns None when the library is not there (or FM4_NATIVE_PURE / FM4_NEWER_PURE is set, or it is another
interface version) or when the C declines the input; the caller then runs its own Python, which stays the reference:
the C gives the same bytes.

FM4_NEWER_CHECK=1 runs both and raises on any difference (the proof runs over whole builds).

    python newer_native.py selftest [rounds]     random inputs through every function, the C against the Python
"""
import os

VERSION = 8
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
                    for name, args in (("fm4newer_tga_rle", [p, sz, i, i, p]),
                                       ("fm4newer_damage_mags", [p, sz, i64, p]),
                                       ("fm4newer_round_unique", [p, i64, p])):
                        f = getattr(native, name)
                        f.restype, f.argtypes = i64, args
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
                                                                  p, i, p, p]),
                                       ("fm4newer_backfire_records", [p, i, p]),
                                       ("fm4newer_mesh_tris", [p, sz, i, i64, i64, p, sz, p, i, C.c_double,
                                                               C.c_double, p, p, p]),
                                       ("fm4newer_mesh_uvs", [p, sz, i, i64, i64, i64, p, sz, i, i, p, p]),
                                       ("fm4newer_mesh_morphs", [p, sz, i, i64, i64, i64, p, sz, i, i64, p, i, p, p]),
                                       ("fm4newer_sample_ao", [p, i64, i, i, p, sz, i, C.c_double, C.c_double, p]),
                                       ("fm4newer_part_bounds", [p, i64, p]),
                                       ("fm4newer_part_bounds_end", [p]),
                                       ("fm4newer_pack_sub", [i64] + [p] * 14),
                                       ("fm4newer_emblem", [p, sz, i, i, p, p, p, sz, i, i, i, p]),
                                       ("fm4newer_relief", [p, sz, i, i, p, sz, i, i, i, i, p, p, C.c_double, i, p]),
                                       ("fm4newer_rim_raster", [i, p, p, p, p, p, p, sz, i, C.c_double, C.c_double,
                                                                i, i, p, p]),
                                       ("fm4newer_rim_polar", [p, p, i64, p, i, i, p]),
                                       ("fm4newer_rim_image", [p, p, p, i, i, i, i, p, p, p, C.c_double, C.c_double, i,
                                                               C.c_double, C.c_double, p]),
                                       ("fm4newer_find_free", [p, sz, i, i, i, i, p]),
                                       ("fm4newer_paint_mask", [p, i64, p, p, p]),
                                       ("fm4newer_chart_mask", [p, i64, i, p]),
                                       ("fm4newer_max3x3", [p, sz, i, i, p]),
                                       ("fm4newer_damage_fields", [p, p, p, p, i, i64, p, p, p]),
                                       ("fm4newer_livery_blocks", [p, p, i64, i, C.c_double, p]),
                                       ("fm4newer_surface_heights", [p, i64, C.c_double, p, i64, p])):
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


_executor = None


def pool():
    """A thread pool for C calls that run side by side (ctypes lets go of the GIL during a call): one thread per core,
    at most 16."""
    global _executor
    if _executor is None:
        from concurrent.futures import ThreadPoolExecutor
        _executor = ThreadPoolExecutor(max(1, min(16, os.cpu_count() or 1)))
    return _executor


def workers():
    return max(1, min(16, os.cpu_count() or 1))


def dxt5(rgba, width, height):
    """The BC3 blocks of model3car.dxt5_blocks (square) / anark.xds_dxt5 (a bytearray), or None.  A large picture is
    encoded in bands of block rows on the cores (each block depends on its own texels only: the same bytes)."""
    L = lib()
    if L is None or width <= 0 or height <= 0 or width % 4 or height % 4 or len(rgba) < width * height * 4:
        return None
    hb, k = height // 4, workers()
    if hb < 64 or k == 1:
        out = bytearray(width * height)          # 16 bytes per 4 x 4 block
        if L.fm4newer_dxt5(_ro(rgba), len(rgba), width, height, _rw(out)) != 0:
            return None
    else:
        step = -(-hb // k)
        row = width * 16                         # one row of blocks: 4 texel rows x 4 bytes
        mv = memoryview(rgba if isinstance(rgba, (bytes, bytearray)) else bytes(rgba))

        def band(b0):
            b1 = min(hb, b0 + step)
            src = bytes(mv[b0 * row:b1 * row])
            part = bytearray(width * 4 * (b1 - b0))
            return part if L.fm4newer_dxt5(src, len(src), width, 4 * (b1 - b0), _rw(part)) == 0 else None
        parts = list(pool().map(band, range(0, hb, step)))
        if any(p is None for p in parts):
            return None
        out = bytearray().join(parts)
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


def backfire_records(points):
    """fm23car._backfire_records_py's bytes for points [(x, y, z), ...], or None."""
    L = lib()
    if L is None or not 1 <= len(points) <= 1000 or any(len(q) != 3 for q in points):
        return None
    xyz = _doubles([float(v) for q in points for v in q])
    out = bytearray(0x8C * len(points))
    if L.fm4newer_backfire_records(_ro(xyz), len(points), _rw(out)) != 0:
        return None
    _count("backfire_records")
    return bytes(out)


def _world_rows(world, rows):
    """A bone's world matrix (4 x 4 rows) as `rows` rows of x, y, z (doubles), or zeros without a bone."""
    if world is None:
        return [0.0] * (3 * rows)
    return [float(world[r][j]) for r in range(rows) for j in range(3)]


def mesh_tris(ib, ib_stride, start, count, pb, scale, offset, world, dy, dz):
    """Source.load's triangles of one FM2023 mesh (modelbin.Model.triangles moved by (0, dy, dz), z negated, in Tri's
    corner order): (array('d') of 9 a triangle, array('d') of 4 a triangle: Tri's area and face normal, bytes: 1 where
    the face normal is not None), or None."""
    L = lib()
    if L is None or count < 0 or start < 0 or ib_stride not in (2, 4):
        return None
    import array
    ntri = count // 3
    xa = _doubles([float(v) for v in tuple(scale[:3]) + tuple(offset[:3])] + _world_rows(world, 4))
    pts = array.array("d", bytes(72 * ntri))
    af = array.array("d", bytes(32 * ntri))
    ok = bytearray(ntri)
    if not ntri:
        return pts, af, bytes(ok)
    if L.fm4newer_mesh_tris(_ro(ib), len(ib), ib_stride, start, count, _ro(pb), len(pb), _ro(xa),
                            1 if world is not None else 0, float(dy), float(dz), _ro(pts), _ro(af), _rw(ok)) != 0:
        return None
    _count("mesh_tris")
    return pts, af, bytes(ok)


def mesh_uvs(ib, ib_stride, start, count, base, ab, ab_stride, off, uvxf):
    """modelbin.Model.triangle_uvs of one mesh and TEXCOORD set (uvxf: the mesh's (u offset, u scale, v offset, v scale)),
    in Tri's corner order: array('d') of 6 a triangle, or None."""
    L = lib()
    if L is None or count < 0 or start < 0 or ib_stride not in (2, 4) or ab_stride <= 0 or off < 0:
        return None
    import array
    ntri = count // 3
    ux = _doubles([float(v) for v in uvxf[:4]])
    out = array.array("d", bytes(48 * ntri))
    if not ntri:
        return out
    if L.fm4newer_mesh_uvs(_ro(ib), len(ib), ib_stride, start, count, base, _ro(ab), len(ab), ab_stride, off, _ro(ux),
                           _ro(out)) != 0:
        return None
    _count("mesh_uvs")
    return out


def mesh_morphs(ib, ib_stride, start, count, base, mb, mb_stride, mb_count, world):
    """modelbin.Model.triangle_morphs of one mesh in Tri.dmg's form (corners 0, 2, 1, z negated): (array('d') of 9 a
    triangle, bytes: 1 where a value of the triangle is non-zero), or None."""
    L = lib()
    if L is None or count < 0 or start < 0 or ib_stride not in (2, 4) or mb_stride < 6:
        return None
    import array
    ntri = count // 3
    w9 = _doubles(_world_rows(world, 3))
    out = array.array("d", bytes(72 * ntri))
    nz = bytearray(ntri)
    if not ntri:
        return out, bytes(nz)
    if L.fm4newer_mesh_morphs(_ro(ib), len(ib), ib_stride, start, count, base, _ro(mb), len(mb), mb_stride, mb_count,
                              _ro(w9), 1 if world is not None else 0, _ro(out), _rw(nz)) != 0:
        return None
    _count("mesh_morphs")
    return out, bytes(nz)


def sample_ao(uv, aomap, paint, ao_min, paint_ao):
    """fm23car.sample_ao over the (u, v) pairs of uv (array('d')), with paint's lift on top when paint: array('d'), or
    None."""
    L = lib()
    w, h, g = aomap
    if L is None or w < 1 or h < 1 or len(g) < w * h or len(uv) % 2:
        return None
    import array
    n = len(uv) // 2
    out = array.array("d", bytes(8 * n))
    if not n:
        return out
    if L.fm4newer_sample_ao(_ro(uv), n, w, h, _ro(g), len(g), 1 if paint else 0, float(ao_min), float(paint_ao),
                            _ro(out)) != 0:
        return None
    _count("sample_ao")
    return out


def part_bounds(pos_arrays):
    """make_part's bounds over its corners (each array('d') of x, y, z points, in order): ([min x, y, z], [max x, y, z],
    [sum x, y, z] as Python's min / max / sum give them), or None."""
    L = lib()
    if L is None or not pos_arrays or any(len(a) % 3 for a in pos_arrays):
        return None
    import array
    st = array.array("d", bytes(8 * 15))
    for a in pos_arrays:
        if len(a) and L.fm4newer_part_bounds(_ro(a), len(a) // 3, _ro(st)) != 0:
            return None
    if st[8] == 0 or L.fm4newer_part_bounds_end(_ro(st)) != 0:
        return None
    _count("part_bounds")
    return st[0:3].tolist(), st[3:6].tolist(), [st[6], st[9], st[12]]


def pack_sub(ntri, pos, nrm, ao, dmg_on, dmg, uv0, uv1_on, uv1, prm, tr_head):
    """make_part's loop over one subsection (fm4newer_pack_sub: arrays as it reads them; dmg_on None: no damage pools,
    uv0 None: not tiled, tr_head the swatch cell's tr[0..3]): (tr, vertex bytes, damage word bytes, indices, new
    vertices), or None."""
    L = lib()
    if (L is None or ntri <= 0 or len(pos) != 9 * ntri or len(nrm) != 9 * ntri or len(ao) != 3 * ntri
            or len(uv1_on) != ntri or len(uv1) != 6 * ntri or len(prm) != 11
            or (dmg_on is not None and (len(dmg_on) != ntri or len(dmg) != 9 * ntri))
            or (uv0 is not None and len(uv0) != 6 * ntri) or (uv0 is None and len(tr_head) != 4)):
        return None
    import array
    import ctypes
    nc = 3 * ntri
    tr = array.array("d", list(tr_head) + [0.0] * 4 if uv0 is None else [0.0] * 8)
    pa = _doubles(prm)
    verts = bytearray(32 * nc)
    words = bytearray(4 * nc)
    idx = array.array("q", bytes(8 * (4 * ntri - 1)))
    nnew = array.array("q", [0])
    null = ctypes.c_void_p(0)
    if L.fm4newer_pack_sub(ntri, _ro(pos), _ro(nrm), _ro(ao), _ro(dmg_on) if dmg_on is not None else null,
                           _ro(dmg) if dmg_on is not None else null, _ro(uv0) if uv0 is not None else null,
                           _ro(uv1_on), _ro(uv1), _ro(pa), _ro(tr), _rw(verts), _rw(words), _ro(idx), _ro(nnew)) != 0:
        return None
    _count("pack_sub")
    n = nnew[0]
    return tr.tolist(), bytes(verts[:32 * n]), bytes(words[:4 * n]), idx.tolist(), n


def _rgb_ints(c):
    """Three ints 0..255 (an array for the C), or None when c is not that."""
    import array
    if c is None or len(c) < 3 or not all(type(v) is int and 0 <= v <= 255 for v in c[:3]):
        return None
    return array.array("i", c[:3])


def emblem(px, w, h, flat, tint, mask, size):
    """emblem_picture's picture (a bytearray, size x size RGBA): px the base picture (w x h RGBA) or None with flat (its
    RGB, alpha 255), tint an RGB in place of the picture's or None, mask (mw, mh, RGBA) or None; or None."""
    L = lib()
    if L is None or w <= 0 or h <= 0 or size <= 0 or (px is None and flat is None):
        return None
    import ctypes
    null = ctypes.c_void_p(0)
    fa = _rgb_ints(flat) if px is None else None
    ta = _rgb_ints(tint) if tint is not None else None
    if (px is None and fa is None) or (tint is not None and ta is None):
        return None
    out = bytearray(size * size * 4)
    mw, mh, mpx = mask if mask is not None else (0, 0, None)
    if L.fm4newer_emblem(_ro(px) if px is not None else null, len(px) if px is not None else 0, w, h,
                         _ro(fa) if fa is not None else null, _ro(ta) if ta is not None else null,
                         _ro(mpx) if mpx is not None else null, len(mpx) if mpx is not None else 0, mw, mh, size,
                         _rw(out)) != 0:
        return None
    _count("emblem")
    return out


def relief(npic, src, ch, size, col, ink, gain, blur_r):
    """relief_picture's picture (a bytearray, size x size RGBA): npic (w, h, RGBA) the normal map, src (w, h, RGBA) the
    alpha's picture (channel ch) or None, col / ink the colors; or None."""
    L = lib()
    if L is None or size <= 0 or len(col) < 3 or len(ink) < 3:
        return None
    import ctypes
    nw, nh, npx = npic
    sw, sh, spx = src if src is not None else (0, 0, None)
    if not all(type(v) in (int, float) for v in tuple(col[:3]) + tuple(ink[:3])):
        return None
    ca, ia = _doubles([float(v) for v in col[:3]]), _doubles([float(v) for v in ink[:3]])
    out = bytearray(size * size * 4)
    if L.fm4newer_relief(_ro(npx), len(npx), nw, nh, _ro(spx) if spx is not None else ctypes.c_void_p(0),
                         len(spx) if spx is not None else 0, sw, sh, ch, size, _ro(ca), _ro(ia), float(gain), blur_r,
                         _rw(out)) != 0:
        return None
    _count("relief")
    return out


def rim_raster(pts, face, sw, has_uv, uvs, sheet, sheet_size, radius, disc_uv, s, ss):
    """rim_pictures' depth-buffered faces and their supersampled coverage: (alpha, pre) as array('d') (s x s, 3 x s x s), or
    None.  pts: 9 doubles a face; face / has_uv: bytes; sw: 3 ints a face; uvs: 6 doubles a face."""
    L = lib()
    nf = len(face)
    if L is None or len(pts) != 9 * nf or len(sw) != 3 * nf or len(has_uv) != nf or len(uvs) != 6 * nf:
        return None
    import array
    import ctypes
    alpha = array.array("d", bytes(8 * s * s))
    pre = array.array("d", bytes(24 * s * s))
    null = ctypes.c_void_p(0)
    keep = (pts, sw, uvs)
    if L.fm4newer_rim_raster(nf, _ro(pts) if nf else null, _ro(face) if nf else null, _ro(sw) if nf else null,
                             _ro(has_uv) if nf else null, _ro(uvs) if nf else null,
                             _ro(sheet) if sheet is not None else null, len(sheet) if sheet is not None else 0,
                             sheet_size, float(radius), float(disc_uv), s, ss, _ro(alpha), _ro(pre)) != 0:
        return None
    del keep
    _count("rim_raster")
    return alpha, pre


def rim_polar(alpha, pre, ring, nr, na):
    """rim_pictures' prefix sums (array('d'), nr x (na + 1) x 4) over the polar grid's texels ring (array('q')), or None."""
    L = lib()
    if L is None or len(ring) != nr * na:
        return None
    import array
    cum = array.array("d", bytes(32 * nr * (na + 1)))
    if L.fm4newer_rim_polar(_ro(alpha), _ro(pre), len(alpha), _ro(ring), nr, na, _ro(cum)) != 0:
        return None
    _count("rim_polar")
    return cum


def rim_image(alpha, pre, cum, nr, na, s, half, hyp, kidx, fill, g, lift, cut, fade):
    """One of rim_pictures' pictures (bytes, s x s RGBA), or None."""
    L = lib()
    if L is None or len(hyp) != s * s or len(kidx) != s * s or len(fill) != 3 * nr:
        return None
    out = bytearray(s * s * 4)
    fa = _doubles(fill)
    if L.fm4newer_rim_image(_ro(alpha), _ro(pre), _ro(cum), nr, na, s, half, _ro(hyp), _ro(kidx), _ro(fa), float(g),
                            float(lift), 1 if cut is not None else 0, float(cut) if cut is not None else 0.0,
                            float(fade), _rw(out)) != 0:
        return None
    _count("rim_image")
    return bytes(out)


def tga_rle_body(grey, w, h):
    """tga_rle's packets after its head (bytes), or None."""
    L = lib()
    if L is None or w <= 0 or h <= 0 or len(grey) < w * h:
        return None
    out = bytearray(5 * w * h)
    n = L.fm4newer_tga_rle(_ro(grey), len(grey), w, h, _rw(out))
    if n < 0:
        return None
    _count("tga_rle")
    return bytes(out[:n])


def find_free(grid, g, bw, bh, step):
    """Atlas._find: (bx, by), False when no window is free, or None (the Python then runs)."""
    L = lib()
    if L is None or g <= 0 or step <= 0 or bw <= 0 or bh <= 0 or len(grid) < g * g:
        return None
    import array
    at = array.array("i", [0, 0])
    rc = L.fm4newer_find_free(_ro(grid), len(grid), g, bw, bh, step, _ro(at))
    if rc == 1:
        return None
    _count("find_free")
    return (at[0], at[1]) if rc == 0 else False


def paint_mask(rgba, paint):
    """damage_sheet's (paint mask bytearray, count), or None."""
    L = lib()
    if L is None or len(rgba) % 4 or len(paint) != 4:
        return None
    import array
    n = len(rgba) // 4
    out = bytearray(n)
    cnt = array.array("q", [0])
    if L.fm4newer_paint_mask(_ro(rgba) if n else None, n, bytes(paint), _rw(out) if n else None, _ro(cnt)) != 0:
        return None
    _count("paint_mask")
    return out, cnt[0]


def chart_mask(charts, q):
    """fm23car.chart_mask's bytearray, or None."""
    L = lib()
    if L is None or q <= 0:
        return None
    uv = _uv6(charts)
    if len(uv) != 6 * len(charts):
        return None
    out = bytearray(q * q)
    if L.fm4newer_chart_mask(_ro(uv) if len(uv) else None, len(charts), q, _rw(out)) != 0:
        return None
    _count("chart_mask")
    return out


def damage_fields(blur, cm, layers, weights):
    """damage_sheet's (edge, al_q, grey_q) as array('d'): the edge weight from the blurred chart mask, the noise layers
    summed with their weights, the alpha and the gray; or None."""
    L = lib()
    qq = len(cm)
    if L is None or len(blur) != qq or len(layers) != len(weights) or any(len(v) != qq for v in layers):
        return None
    import array
    bl = _doubles(blur)
    nz = array.array("d")
    for v in layers:
        nz.extend(_doubles(v))
    wg = _doubles([float(w) for w in weights])
    edge, al, grey = (array.array("d", bytes(8 * qq)) for _ in range(3))
    if not qq:
        return edge, al, grey
    if L.fm4newer_damage_fields(_ro(bl), _ro(bytes(cm)), _ro(nz) if len(nz) else None, _ro(wg) if len(wg) else None,
                                len(layers), qq, _ro(edge), _ro(al), _ro(grey)) != 0:
        return None
    _count("damage_fields")
    return edge, al, grey


def _scuff_lib():
    """The library when it has damage_sheet_fm4's functions (an older one of this interface version has not), else None."""
    L = lib()
    if L is None:
        return None
    import ctypes as C
    p, i, i64, d = C.c_void_p, C.c_int, C.c_int64, C.c_double
    try:
        for name, args in (("fm4newer_scuff_map", [p, p, p, i64, i, i, i, p]),
                           ("fm4newer_scuff_edges", [p, i, i, i, d, d, p, p]),
                           ("fm4newer_scuff_wear", [p, p, p, i, i, i, d, C.c_uint32, p, p]),
                           ("fm4newer_scuff_count", [p, p, p, i64, p]),
                           ("fm4newer_scuff_texels", [p, p, p, i64, p, p, p])):
            f = getattr(L, name)
            f.restype, f.argtypes = i, args
    except AttributeError:
        return None
    return L


def _bands(s, call):
    """call(first row, last row + 1) over s rows in bands on the cores; True when every one returned 0."""
    k = min(s, 2 * workers()) if s >= 256 else 1
    return not any(pool().map(lambda b: call(s * b // k, s * (b + 1) // k), range(k)))


def _at(buf, off):
    import ctypes
    return (ctypes.c_char * (len(buf) - off)).from_buffer(buf, off) if off < len(buf) else None


def scuff_map(p, n, uv, s):
    """fm23car._scuff_map_py's bytearray (six int16 a texel), or None. p, n: 9 doubles a triangle, uv: 6."""
    L = _scuff_lib()
    cnt = len(uv) // 6
    if L is None or s <= 0 or len(p) != 9 * cnt or len(n) != 9 * cnt or len(uv) != 6 * cnt:
        return None
    p, n, uv = _doubles(p), _doubles(n), _doubles(uv)
    out = bytearray(12 * s * s)
    a = [_ro(v) if cnt else None for v in (p, n, uv)]
    if not _bands(s, lambda y0, y1: L.fm4newer_scuff_map(*a, cnt, s, y0, y1, _at(out, 12 * s * y0))):
        return None
    _count("scuff_map")
    return out


def scuff_edges(m, s, grow, step, bend, jump):
    """fm23car._scuff_edges_py: (dist, ends) as bytearrays (uint16, uint8), the map m grown in place; or None."""
    L = _scuff_lib()
    if L is None or len(m) != 12 * s * s:
        return None
    dist, ends = bytearray(2 * s * s), bytearray(s * s)
    if L.fm4newer_scuff_edges(_rw(m), s, grow, step, bend, jump, _rw(dist), _rw(ends)) != 0:
        return None
    _count("scuff_edges")
    return dist, ends


def scuff_wear(m, dist, ends, s, scale, seed):
    """fm23car._scuff_wear_py: (high, gray) as bytearrays (uint16, uint8), or None."""
    L = _scuff_lib()
    if L is None or len(m) != 12 * s * s or len(dist) != 2 * s * s or len(ends) != s * s:
        return None
    high, gray = bytearray(2 * s * s), bytearray(s * s)
    a = _ro(m), _ro(dist), _ro(ends)
    if not _bands(s, lambda y0, y1: L.fm4newer_scuff_wear(*a, s, y0, y1, scale, seed, _at(high, 2 * s * y0),
                                                          _at(gray, s * y0))):
        return None
    _count("scuff_wear")
    return high, gray


def scuff_count(paint, ends, high):
    """The paint texels of the charts per strength (a list of 65536), or None."""
    L = _scuff_lib()
    if L is None or len(ends) != len(paint) or len(high) != 2 * len(paint):
        return None
    import array
    out = array.array("q", bytes(8 * 65536))
    if L.fm4newer_scuff_count(_ro(paint), _ro(ends), _ro(high), len(paint), _ro(out)) != 0:
        return None
    _count("scuff_count")
    return out.tolist()


def scuff_texels(paint, high, gray, strength, tone, out):
    """damage_sheet_fm4's texels into out (RGBA bytearray); True, or None."""
    L = _scuff_lib()
    if (L is None or len(high) != 2 * len(paint) or len(gray) != len(paint) or len(out) != 4 * len(paint)
            or len(strength) != 65536 or len(tone) != 65536):
        return None
    if L.fm4newer_scuff_texels(_ro(paint), _ro(high), _ro(gray), len(paint), bytes(strength), bytes(tone), _rw(out)) != 0:
        return None
    _count("scuff_texels")
    return True


def max3x3(g, w, h):
    """Source.ao_maps' opened map (bytes: each texel the largest of its 3 x 3), or None."""
    L = lib()
    if L is None or w <= 0 or h <= 0 or len(g) < w * h:
        return None
    out = bytearray(w * h)
    if L.fm4newer_max3x3(_ro(g), len(g), w, h, _rw(out)) != 0:
        return None
    _count("max3x3")
    return bytes(out)


def livery_blocks(livs, g, point, area):
    """livery_area_exact's triangle loop over livs (each Tri.liv, or None) into the bytearray area (g x g) in place: True,
    or None (area untouched)."""
    L = lib()
    if L is None or g <= 0 or len(area) != g * g:
        return None
    import array
    has = bytes(1 if q else 0 for q in livs)
    try:
        uv = array.array("d", [c for q in livs for corner in (q if q else ((0.0, 0.0),) * 3) for c in corner])
    except TypeError:
        return None
    if len(uv) != 6 * len(livs) or any(q and len(q) != 3 for q in livs):
        return None
    work = bytearray(area)
    if L.fm4newer_livery_blocks(_ro(uv) if len(uv) else None, _ro(has) if has else None, len(livs), g, float(point),
                                _rw(work)) != 0:
        return None
    area[:] = work
    _count("livery_blocks")
    return True


def round_unique(xz):
    """model3car.underside_points' sorted(set((round(x, 4), round(z, 4)) ...)) over xz (array('d') of x, z pairs): a list
    of (x, z) tuples, or None."""
    L = lib()
    if L is None or len(xz) % 2:
        return None
    import array
    n = len(xz) // 2
    out = array.array("d", bytes(16 * n))
    k = L.fm4newer_round_unique(_ro(xz) if n else None, n, _ro(out) if n else None)
    if k < 0:
        return None
    _count("round_unique")
    vals = out[:2 * k].tolist()
    return list(zip(vals[0::2], vals[1::2]))


def damage_mags(data, n):
    """damage_stats' offsets of one damage pool (n words): a list of floats, or None."""
    L = lib()
    if L is None or n < 0 or len(data) < 4 * n:
        return None
    import array
    mags = array.array("d", bytes(8 * n))
    k = L.fm4newer_damage_mags(_ro(data), len(data), n, _ro(mags) if n else None)
    if k < 0:
        return None
    _count("damage_mags")
    return mags[:k].tolist()


def surface_heights(tris, nd, points):
    """fm23car._surface_heights_py: the highest y of the triangles (array('d'), 9 a triangle) under each (x, z) point,
    NaN where none is, positions rounded to nd decimals first (None: as they are): a list of floats, or None.  Many
    points are split over the cores (each point's height is its own: the same values)."""
    L = lib()
    if L is None or len(tris) % 9:
        return None
    import array
    import ctypes
    ntri, n = len(tris) // 9, len(points)
    if n == 0:
        return []
    s10 = 0.0 if nd is None else 10.0 ** int(nd)
    xz = _doubles([float(v) for p in points for v in p[:2]])
    tp = _ro(tris) if ntri else ctypes.c_void_p(0)
    k = workers()
    step = n if n < 64 or k == 1 else -(-n // k)

    def run(i0):
        i1 = min(n, i0 + step)
        part = array.array("d", bytes(8 * (i1 - i0)))
        sub = array.array("d", xz[2 * i0:2 * i1])
        return part if L.fm4newer_surface_heights(tp, ntri, s10, _ro(sub), i1 - i0, _ro(part)) == 0 else None
    parts = [run(0)] if step >= n else list(pool().map(run, range(0, n, step)))
    if any(p is None for p in parts):
        return None
    _count("surface_heights")
    return [v for p in parts for v in p.tolist()]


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
        import array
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
        # the backfire point records: 1-6 points, values that round in float32, 0 / -0, a subnormal
        pts = [tuple(rnd.choice((rnd.uniform(-3, 3), 0.0, -0.0, 0.1, 2.3172, 1e-40)) for _ in range(3))
               for _ in range(rnd.randint(1, 6))]
        same(f"backfire_records {len(pts)}", backfire_records(pts), fm23car._backfire_records_py(pts))
        # Source.load's readers over the same made-up mesh: positions (with and without the bone), UV sets, the
        # damage morph (halves of every kind: zero, -0, subnormal, an index past the MBuf), the AO map
        dy, dz = rnd.choice((0.0, rnd.uniform(-0.5, 0.5))), rnd.uniform(-2, 2)
        wb = rot if mesh["bone"] == 0 else None
        got = mesh_tris(ib, ib_stride, lead, len(idx), fake.buffers[-1].data, mesh["scale"], mesh["offset"], wb, dy, dz)
        fake_tris = [fm23car.Tri(((t[0][0], t[0][1] + dy, -t[0][2] + dz), (t[2][0], t[2][1] + dy, -t[2][2] + dz),
                                  (t[1][0], t[1][1] + dy, -t[1][2] + dz)), None) for t in fake.triangles(mesh)] \
            if not (idx and max(idx) >= nv) else None
        same(f"mesh_tris {ntri}", None if got is None else
             (got[0].tolist(), [(got[1][4 * k], (got[1][4 * k + 1], got[1][4 * k + 2], got[1][4 * k + 3])
                                 if got[2][k] else None) for k in range(len(got[2]))]),
             None if fake_tris is None else ([c for t in fake_tris for p in t.p for c in p],
                                             [(t.area, t.fn) for t in fake_tris]))
        uvxf = tuple(rnd.uniform(-2, 2) for _ in range(4))
        uoff = rnd.choice((0, 4, 8)) if ab_stride >= 12 else 0
        fake.texcoords = {7: {2: uoff}}
        mesh["attr_buffer"], mesh["uv"] = 3, [uvxf] * 5
        okidx = not (idx and max(idx) >= nv)
        got = mesh_uvs(ib, ib_stride, lead, len(idx), base, fake.buffers[3].data, ab_stride, uoff, uvxf)
        want = [c for q in fake.triangle_uvs(mesh, 2) for i in (0, 2, 1) for c in q[i]] if okidx else None
        same(f"mesh_uvs {ntri}", got.tolist() if got is not None and okidx else None, want)
        if got is not None and okidx:
            aw, ah = rnd.randint(1, 9), rnd.randint(1, 9)
            amap = (aw, ah, blob(aw * ah))
            paint = rnd.random() < 0.5
            uv2 = array.array("d", [c * rnd.choice((1.0, 1.0, 3.0, -1.0)) for c in got])
            a1 = sample_ao(uv2, amap, paint, fm23car.AO_MIN, fm23car.PAINT_AO)
            a2 = [fm23car.sample_ao(amap, uv2[2 * k], uv2[2 * k + 1]) for k in range(len(uv2) // 2)]
            if paint:
                a2 = [1.0 - (1.0 - v) * fm23car.PAINT_AO for v in a2]
            same(f"sample_ao {aw}x{ah}", a1.tolist() if a1 is not None else None, a2)
        mcount = rnd.randint(0, nab)
        mstride = rnd.choice((6, 8))
        halves = [rnd.choice((0, 0x8000, 0x0001, 0x8001, 0x3C00, rnd.randrange(0x7C00), 0x8000 | rnd.randrange(0x7C00)))
                  for _ in range(3 * mcount)]
        mbd = bytearray(16 + mstride * mcount)
        for v in range(mcount):
            struct.pack_into("<3H", mbd, 16 + mstride * v, *halves[3 * v:3 * v + 3])
        fake.morphs = {5: Buf(bytes(mbd), mcount, mstride)}
        mesh["morph_buffer"] = 5
        got = mesh_morphs(ib, ib_stride, lead, len(idx), base, bytes(mbd), mstride, mcount, wb)
        want = None
        if okidx:
            want = ([], [])
            for q in fake.triangle_morphs(mesh):
                want[0].extend(c for d in (q[0], q[2], q[1]) for c in (d[0], d[1], -d[2]))
                want[1].append(1 if any(c for d in q for c in d) else 0)
        same(f"mesh_morphs {ntri}", (got[0].tolist(), list(got[1])) if got is not None and okidx else None, want)
        # make_part's bounds and packing: triangles sharing corners (so vertices merge), positions / normals / AO
        # on rounding ties (1/16ths: exact halves of the key's 1e-3 / 1e-2 steps), with and without damage, UV0, own UV1
        pool_p = [tuple(rnd.choice((rnd.uniform(-1, 1), (rnd.randint(-99, 99) + 0.5) / 10000, rnd.randint(-8, 8) / 16, -0.0))
                        for _ in range(3)) for _ in range(rnd.randint(1, 12))]
        def near_tie(s):
            """a value a few ulps round a half step of round(x, nd) (s = 10^nd), or on it"""
            v = (rnd.randint(-int(s) + 1, int(s) - 1) + 0.5) / s
            for _ in range(rnd.randint(0, 3)):
                v = math.nextafter(v, rnd.choice((-math.inf, math.inf)))
            return v
        tie_n = [near_tie(1000) for _ in range(4)]
        pool_n = [rnd.choice(((0.0, 1.0, 0.0), (0.0, 0.0, 0.0), (0.0625, -0.9375, 0.3125), (-0.0, 0.0, -1.0),
                              tuple(rnd.gauss(0, 1) for _ in range(3)), (1.0, 0.0, 0.0), (-0.999, 0.02, 0.0),
                              tuple(rnd.choice(tie_n) for _ in range(3))))
                  for _ in range(rnd.randint(1, 6))]
        tie_ao = [near_tie(100) for _ in range(3)]
        pool_uv = [(rnd.choice((0.0, -0.0, 0.5, rnd.uniform(-3, 3))), rnd.choice((0.0, 1.0, rnd.uniform(-3, 3))))
                   for _ in range(rnd.randint(1, 5))]
        dmgd = rnd.random() < 0.6
        tiled = rnd.random() < 0.5
        tl = []
        for _ in range(rnd.randint(1, 30)):
            t = fm23car.Tri(tuple(rnd.choice(pool_p) for _ in range(3)), None,
                            tuple(rnd.choice((1.0, 0.15, 0.125, 0.375, rnd.random(), rnd.choice(tie_ao)))
                                  for _ in range(3))
                            if rnd.random() < 0.7 else None)
            t.n = [rnd.choice(pool_n) for _ in range(3)]
            if rnd.random() < 0.6:
                t.dmg = tuple(rnd.choice(((0.0, 0.0, 0.0), (0.001, -0.02, 0.003), (0.0, 0.0, 0.0001),
                                          tuple(rnd.uniform(-0.05, 0.05) for _ in range(3)))) for _ in range(3))
            if tiled:
                t.uv = tuple(rnd.choice(pool_uv) for _ in range(3))
            if rnd.random() < 0.3:
                t.uv1 = tuple(rnd.choice(pool_uv) for _ in range(3))
            tl.append(t)
        f = fm23car._flat_tris(tl, dmgd)
        if f is None:
            same("flat_tris", "declined", "arrays")
        else:
            b = part_bounds([f["pos"], f["pos"]])
            allp = [p for _ in range(2) for t in tl for p in t.p]
            same(f"part_bounds {len(tl)}", b, ([min(p[k] for p in allp) for k in range(3)],
                                               [max(p[k] for p in allp) for k in range(3)],
                                               [sum(q[k] for q in allp) for k in range(3)]))
            off = [fm23car.fm3conv.f32(rnd.uniform(-0.2, 0.2)) for _ in range(3)]
            hm, nv0 = rnd.uniform(0.5, 2.0), rnd.randint(0, 100)
            restart = rnd.choice((0xFFFF, 0x00FFFFFF))
            head = None if tiled else [fm23car.fm3conv.f32(rnd.random()), 0.0, fm23car.fm3conv.f32(rnd.random()), 0.0]
            got = pack_sub(len(tl), f["pos"], f["nrm"], f["ao"], f["dmg_on"], f["dmg"], f["uv0"], f["uv1_on"], f["uv1"],
                           off + [hm, fm23car.UV1_SCALE, fm23car.DAMAGE_SCALE, fm23car.DAMAGE_MAX, fm23car.SH_C00,
                                  fm23car.SH_L1, restart, nv0], head)
            try:
                want = fm23car._pack_sub_py(tl, head, dmgd, off, hm, nv0, restart)
            except (ValueError, ZeroDivisionError, OverflowError):
                want = None                            # the Python raises: the C must decline
            same(f"pack_sub {len(tl)} damage {dmgd} tiled {tiled}", got, want)
        # stage 2: the wheel's pictures, the TGA packets, the sheet's free blocks, damage_sheet's masks, the damage
        # offsets
        ew, eh, esz = rnd.randint(1, 40), rnd.randint(1, 40), rnd.randint(1, 12)
        epx = bytes(picture(ew, eh, 0.3, rnd.choice((2, 256))))
        emk = None
        if rnd.random() < 0.5:
            mw_, mh_ = rnd.randint(1, 30), rnd.randint(1, 30)
            emk = (mw_, mh_, bytes(picture(mw_, mh_, 0.3, 256)))
        etint = tuple(rnd.randrange(256) for _ in range(3)) if rnd.random() < 0.3 else None
        if rnd.random() < 0.2 and emk is not None:
            efl = (emk[0], emk[1], tuple(rnd.randrange(256) for _ in range(3)))
            got = emblem(None, efl[0], efl[1], efl[2], etint, emk, esz)
            same(f"emblem flat {esz}", bytes(got) if got is not None else None,
                 bytes(fm23car._emblem_picture_py(None, efl, etint, emk, esz)))
        else:
            got = emblem(epx, ew, eh, None, etint, emk, esz)
            same(f"emblem {ew}x{eh} -> {esz}", bytes(got) if got is not None else None,
                 bytes(fm23car._emblem_picture_py((ew, eh, epx), None, etint, emk, esz)))
        nw_, nh_, rsz = rnd.randint(1, 40), rnd.randint(1, 40), rnd.randint(1, 24)
        npic = (nw_, nh_, bytes(picture(nw_, nh_, 0.2, 256)))
        rmk = rbase = None
        if rnd.random() < 0.4:
            rmk = (rnd.randint(1, 30), rnd.randint(1, 30))
            rmk = rmk + (bytes(picture(rmk[0], rmk[1], 0.3, 256)),)
        elif rnd.random() < 0.6:
            rbase = (rnd.randint(1, 30), rnd.randint(1, 30))
            rbase = rbase + (bytes(picture(rbase[0], rbase[1], 0.3, 256)),)
        rcol = rnd.choice(((40, 40, 40), tuple(rnd.randrange(256) for _ in range(3))))
        got = relief(npic, rmk if rmk is not None else rbase, 0 if rmk is not None else 3, rsz, rcol, fm23car.RELIEF_INK,
                     fm23car.RELIEF_GAIN, fm23car.RELIEF_BLUR)
        same(f"relief {nw_}x{nh_} -> {rsz}", bytes(got) if got is not None else None,
             bytes(fm23car._relief_picture_py(npic, rmk, rbase, rcol, rsz)))
        tw_, th_ = rnd.randint(1, 300), rnd.randint(1, 5)
        grey = bytes(picture(tw_, th_, rnd.choice((0.0, 0.5, 0.9, 0.99)), rnd.choice((2, 3, 256))))[0::4]
        got = tga_rle_body(grey, tw_, th_)
        same(f"tga_rle {tw_}x{th_}", got, fm23car._tga_rle_py(grey, tw_, th_)[18:])
        gg = rnd.randint(1, 40)
        grid = bytearray(1 if rnd.random() < rnd.choice((0.05, 0.3, 0.8)) else 0 for _ in range(gg * gg))
        fa = fm23car.Atlas.__new__(fm23car.Atlas)
        fa.blocks = gg
        for _ in range(3):
            bw_, bh_, st_ = rnd.randint(1, gg + 1), rnd.randint(1, gg + 1), rnd.randint(1, 4)
            got = find_free(grid, gg, bw_, bh_, st_)
            same(f"find_free {gg} {bw_}x{bh_}/{st_}", got if got is not False else None, fa._find_py(grid, bw_, bh_, st_))
        pq = rnd.choice((4, 8, 16))
        prgba = bytearray()
        for _ in range(pq * pq):
            prgba += bytes(fm23car.PAINT) if rnd.random() < 0.5 else bytes(rnd.randrange(256) for _ in range(4))
        got = paint_mask(prgba, bytes(fm23car.PAINT))
        want = bytearray(1 if prgba[4 * k:4 * k + 4] == bytes(fm23car.PAINT) else 0 for k in range(pq * pq))
        same("paint_mask", (bytes(got[0]), got[1]) if got is not None else None, (bytes(want), sum(want)))
        cq = rnd.choice((4, 16, 64))
        charts = [tuple((rnd.choice((rnd.uniform(-0.1, 1.1), rnd.randint(0, cq) / cq, (rnd.randint(0, cq) + 0.5) / cq)),
                         rnd.uniform(-0.1, 1.1)) for _ in range(3)) for _ in range(rnd.randint(0, 12))]
        got = chart_mask(charts, cq)
        same(f"chart_mask {cq}", bytes(got) if got is not None else None, bytes(fm23car._chart_mask_py(charts, cq)))
        nw = rnd.randint(0, 60)
        words = b"".join(struct.pack(">I", rnd.choice((0x3FF, rnd.getrandbits(32), 0, 0x7FF << 11)))
                         for _ in range(nw))
        want = []
        for k in range(nw):
            d = fm23car.decode_damage_word(struct.unpack_from(">I", words, 4 * k)[0])
            mm = math.sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2])
            if mm > 1e-4:
                want.append(mm)
        same(f"damage_mags {nw}", damage_mags(words, nw), want)
        # underside's plan points: values on and a few ulps round round(x, 4)'s half steps, -0.0 and tiny negatives
        # (round to -0.0: the first of equal pairs keeps its bits), repeats
        pool_v = [near_tie(10000) * rnd.choice((1, 3, 17)) for _ in range(5)] + [0.0, -0.0, -0.00001, 0.00004,
                                                                                    rnd.uniform(-2, 2)]
        lites = [fm23car.Lite(tuple(tuple(rnd.choice(pool_v) for _ in range(3)) for _ in range(3)))
                 for _ in range(rnd.randint(1, 20))]
        xz = array.array("d", [v for f in lites for p in f.p for v in (p[0], p[2])])
        got = round_unique(xz)
        same("round_unique", got, model3car.underside_points(lites)[0])
        # an add_meshes grid's heights: faces sharing corners (points on their edges and corners), degenerate and vertical
        # faces, positions on round(x, 5)'s half steps, points off every face (NaN), rounded and not
        pool_s = [tuple(rnd.choice((rnd.uniform(-0.2, 0.2), near_tie(100000), rnd.randint(-4, 4) / 20, -0.0))
                        for _ in range(3)) for _ in range(rnd.randint(1, 10))]
        stris = []
        for _ in range(rnd.randint(0, 24)):
            t = [rnd.choice(pool_s) for _ in range(3)]
            if rnd.random() < 0.1:
                t[2] = (t[1][0], t[2][1], t[1][2])               # flat in plan: |den| below the floor
            stris.append(t)
        sflat = array.array("d", [v for t in stris for p in t for v in p])
        spts = [(rnd.choice((rnd.uniform(-0.25, 0.25), p[0])), rnd.choice((rnd.uniform(-0.25, 0.25), p[2])))
                for p in (rnd.choice(pool_s) for _ in range(rnd.randint(1, 90)))]
        nd = rnd.choice((None, 5, 4))
        same(f"surface_heights {len(stris)} nd {nd}", surface_heights(sflat, nd, spts),
             fm23car._surface_heights_py(sflat, nd, spts))
        fq = rnd.choice((4, 16, 33))
        fcm = bytearray(1 if rnd.random() < 0.6 else 0 for _ in range(fq * fq))
        fbl = [rnd.choice((0.0, 1.0, 0.5, rnd.random(), -0.0)) for _ in range(fq * fq)]
        fly = [[rnd.random() for _ in range(fq * fq)] for _ in range(4)]
        fw = (0.45, 0.3, 0.15, 0.1)
        got = damage_fields(fbl, fcm, fly, fw)
        fe = [min(1.0, max(0.0, (1.0 - b) * 2.0)) if c else 0.0 for b, c in zip(fbl, fcm)]
        fn = [0.0] * (fq * fq)
        for wgt, layer in zip(fw, fly):
            for i, v in enumerate(layer):
                fn[i] += wgt * v
        same(f"damage_fields {fq}", [g.tolist() for g in got] if got is not None else None,
             [fe, [min(0.95, max(0.0, 0.9 * (nz - 0.3) + 0.6 * e)) for nz, e in zip(fn, fe)],
              [min(170.0, max(60.0, 120.0 + 70.0 * (nz - 0.5) - 25.0 * e)) for nz, e in zip(fn, fe)]])
        if _scuff_lib() is not None and r % 10 == 0:
            # damage_sheet_fm4 on a small sheet: random triangles (some shared places, thin, off the sheet), every step
            zs = rnd.choice((8, 24, 40)) if r % 100 else 256
            zt = rnd.randint(0, 9)
            zp = array.array("d", [rnd.choice((rnd.uniform(-2.5, 2.5), 0.0, 0.7)) for _ in range(9 * zt)])
            zn = array.array("d", [rnd.choice((rnd.uniform(-1, 1), 0.0, 1.0)) for _ in range(9 * zt)])
            zu = array.array("d", [rnd.choice((rnd.uniform(-0.1, 1.1), rnd.randint(0, 8) / 8)) for _ in range(6 * zt)])
            g1, w1 = scuff_map(zp, zn, zu, zs), fm23car._scuff_map_py(zp, zn, zu, zs)
            same(f"scuff_map {zs}", bytes(g1), bytes(w1))
            zg, zb, zj = rnd.randint(0, 4), rnd.choice((0.6, -2.0)), rnd.choice((120.0, 1e9))
            g2, w2 = scuff_edges(g1, zs, zg, 3, zb, zj), fm23car._scuff_edges_py(w1, zs, zg, 3, zb, zj)
            same(f"scuff_edges {zs}", [bytes(v) for v in (g1, *g2)], [bytes(v) for v in (w1, *w2)])
            zc = rnd.choice((0.003, 0.02))
            g3s, w3s = scuff_wear(g1, *g2, zs, zc, r), fm23car._scuff_wear_py(w1, *w2, zs, zc, r)
            same(f"scuff_wear {zs}", [bytes(v) for v in g3s], [bytes(v) for v in w3s])
            zpaint = bytearray(rnd.random() < 0.8 for _ in range(zs * zs))
            g4, w4 = scuff_count(zpaint, g2[1], g3s[0]), fm23car._scuff_count_py(zpaint, w2[1], w3s[0])
            same(f"scuff_count {zs}", g4, w4)
            zst, zto = fm23car.scuff_strengths(w4), fm23car.scuff_tones()
            zo1 = bytearray(blob(4 * zs * zs))
            zo2 = bytearray(zo1)
            scuff_texels(zpaint, *g3s, zst, zto, zo1)
            fm23car._scuff_texels_py(zpaint, *w3s, zst, zto, zo2)
            same(f"scuff_texels {zs}", bytes(zo1), bytes(zo2))
        mw3, mh3 = rnd.randint(1, 20), rnd.randint(1, 20)
        g3 = blob(mw3 * mh3)
        want = bytes(max(g3[yy * mw3 + xx] for yy in range(max(0, y - 1), min(mh3, y + 2))
                         for xx in range(max(0, x - 1), min(mw3, x + 2))) for y in range(mh3) for x in range(mw3))
        same(f"max3x3 {mw3}x{mh3}", max3x3(g3, mw3, mh3), want)
        lg = rnd.choice((8, 16, 64))
        livs = [None if rnd.random() < 0.15 else tuple((rnd.choice((rnd.uniform(-0.2, 1.2), rnd.randint(0, lg) / lg,
                                                                   0.5, 0.5)),
                                                       rnd.choice((rnd.uniform(-0.2, 1.2), rnd.randint(0, lg) / lg, 0.5)))
                                                      for _ in range(3)) for _ in range(rnd.randint(0, 25))]
        a1 = bytearray(1 if rnd.random() < 0.1 else 0 for _ in range(lg * lg))
        a2 = bytearray(a1)
        livery_blocks(livs, lg, fm23car.LIVERY_POINT, a1)
        fm23car._livery_blocks_py(livs, lg, a2)
        same(f"livery_blocks {lg}", bytes(a1), bytes(a2))
        if r % 60 == 30:
            # the DXT5 encoder in bands on the cores: a picture tall enough to be split, against the Python
            dw, dh = rnd.choice((256, 64, 128)), rnd.choice((256, 512, 260, 400))
            dpic = picture(dw, dh, rnd.choice((0.0, 0.5, 0.95)), rnd.choice((2, 16, 256)))
            same(f"dxt5 bands {dw}x{dh}", dxt5(dpic, dw, dh), anark.dxt5_blocks_py(dpic, dw, dh))
        if r % 60 == 0:
            # rim_pictures over a few faces (flat and pictured, some outside the disc), a sheet, a cut and a gain
            ssz = rnd.choice((8, 16))
            sheet = bytes(picture(ssz, ssz, 0.3, 256))
            faces = []
            for _ in range(rnd.randint(1, 8)):
                pts3 = tuple((rnd.uniform(0, 0.3), rnd.uniform(-0.16, 0.16), rnd.uniform(-0.16, 0.16)) for _ in range(3))
                faces.append((pts3, rnd.choice(("rim", "chrome_rim", "black")), (rnd.randrange(256), rnd.randrange(256),
                                                                               rnd.randrange(256), 255),
                              tuple((rnd.random(), rnd.random()) for _ in range(3)) if rnd.random() < 0.5 else None))
            cf = rnd.choice((None, 0.12))
            gn = rnd.choice((1.0, 1.6))
            same(f"rim_pictures {len(faces)}", fm23car._rim_pictures_c(sys.modules[__name__], faces, sheet, ssz, 0.14, cf, gn),
                 fm23car._rim_pictures_py(faces, sheet, ssz, 0.14, cf, gn))
    print(f"newer_native selftest: {rounds} rounds, {bad} differences; calls {dict(sorted(stats.items()))}")
    return 1 if bad else 0


if __name__ == "__main__":
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import newer_native     # the module the others import, not __main__: one set of counts
    sys.exit(newer_native.selftest(int(sys.argv[2]) if len(sys.argv) > 2 else 300) if sys.argv[1:2] == ["selftest"] else 2)
