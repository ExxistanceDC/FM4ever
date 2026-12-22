"""The track importers' C (setup\\native\\fm4track.c, in the fm4native library fzip.py loads): ctypes
bindings for fm1track, xds and homespace_floor. Every function returns None when the library is not there (or
FM4_NATIVE_PURE / FM4_TRACK_PURE is set, or it is another interface version) or when the C declines the input;
the caller then runs its own Python, which stays the reference: the C gives the same bytes.

FM4_TRACK_CHECK=1 runs both and raises on any difference (the proof runs).

    python track_native.py selftest [rounds]     random inputs through every function, the C against the Python
"""
import os

VERSION = 7
XDS_KINDS = {"dxt1": 0, "dxt3": 1, "dxt5": 2, "dxn": 3, "dxt5a": 4, "dxt3a": 5}
CHECK = bool(os.environ.get("FM4_TRACK_CHECK"))
_lib = None
_why = None             # why lib() is None (require's message)
stats = {}


def lib():
    """The bound library, or None."""
    global _lib, _why
    if _lib is None:
        _lib = False
        import fzip
        native = None if os.environ.get("FM4_TRACK_PURE") else fzip.load_native()
        if native is None:
            _why = ("FM4_TRACK_PURE is set" if os.environ.get("FM4_TRACK_PURE") else "FM4_NATIVE_PURE is set"
                    if os.environ.get("FM4_NATIVE_PURE") else "no fm4native library found or it would not load (FM4_NATIVE_LIB: "
                    + (os.environ.get("FM4_NATIVE_LIB") or "not set") + ")")
        if native is not None:
            import ctypes as C
            try:
                native.fm4track_version.restype = C.c_int
                native.fm4track_version.argtypes = []
                _why = f"fm4native is interface {native.fm4track_version()}, these scripts need {VERSION}: rebuild it from setup\\native"
                if native.fm4track_version() == VERSION:
                    p, sz, i, i64 = C.c_void_p, C.c_size_t, C.c_int, C.c_int64
                    for name, args in (("fm4track_fm1_decode_dxt", [p, sz, i, i, i, p]),
                                       ("fm4track_fm1_mismatch", [p, sz, i, i, i, p, p, p]),
                                       ("fm4track_xds_decode_blocks", [p, sz, i, i, i, p]),
                                       ("fm4track_tile_into", [p, sz, p, sz, i, i, i64, i]),
                                       ("fm4track_untile", [p, sz, i, i, i64, i, p]),
                                       ("fm4track_tile_blocks", [p, sz, i64, p, sz, i, i, i64, i, i, i]),
                                       ("fm4track_untile_blocks", [p, sz, i, i, i64, i, i, i, p])):
                        f = getattr(native, name)
                        f.restype, f.argtypes = C.c_int, args
                    native.fm4track_tiled_offset_2d.restype = i64
                    native.fm4track_tiled_offset_2d.argtypes = [i64, i64, i64, i]
                    native.fm4track_ray_first.restype = i
                    native.fm4track_ray_first.argtypes = [p, i64, p, p, p, p, i64, C.c_double, p, p]
                    native.fm4track_encode_color_blocks.restype = i
                    native.fm4track_encode_color_blocks.argtypes = [p, i64, i, p]
                    native.fm4track_encode_dxt1a_holes.restype = i
                    native.fm4track_encode_dxt1a_holes.argtypes = [p, i64, p]
                    native.fm4track_open_behind.restype = i
                    native.fm4track_open_behind.argtypes = [p, p, p, i64, p, p, p, p, p, i64, C.c_double, C.c_double, p, p]
                    native.fm4track_point_tri_dist.restype = i
                    native.fm4track_point_tri_dist.argtypes = [p, i64, p, p, p, i64, p]
                    native.fm4track_tangents.restype = i
                    native.fm4track_tangents.argtypes = [p, p, p, i64, p, i64, p, p]
                    native.fm4track_fill_unused.restype = i
                    native.fm4track_fill_unused.argtypes = [p, p, i64, i64, i64, i, p]
                    native.fm4track_mip_step.restype = i
                    native.fm4track_mip_step.argtypes = [p, i64, i64, i64, p, p]
                    native.fm4track_pvs_models.restype = i
                    native.fm4track_pvs_models.argtypes = [p, sz, i64, i64, p, p, i64, p, p, p]
                    native.fm4track_occ_new.restype = i64
                    native.fm4track_occ_new.argtypes = [p, p, p, p, p, i64, C.c_double]
                    native.fm4track_occ_free.restype = None
                    native.fm4track_occ_free.argtypes = [i64]
                    native.fm4track_road_rays.restype = i
                    native.fm4track_road_rays.argtypes = [i64, p, i64, p, C.c_double, C.c_double, p, p]
                    native.fm4track_shade_at.restype = i
                    native.fm4track_shade_at.argtypes = [p, i64, p, p, i64, i64, p]
                    native.fm4track_bake_heights.restype = i
                    native.fm4track_bake_heights.argtypes = [p, p, p, i64, C.c_double, C.c_double, C.c_double, i64, i64, p]
                    native.fm4track_bake_blur.restype = i
                    native.fm4track_bake_blur.argtypes = [p, i64, i64, p, i64, p]
                    native.fm4track_pvs_lookahead.restype = i
                    native.fm4track_pvs_lookahead.argtypes = [i64, p, p, p, p, p, p, p, i64, p, p, i64, p, p, i64, p, i,
                                                              C.c_double, i, i64, i64, p, p, i64, p, p, p, i64, p]
                    native.fm4track_bake_ids.restype = i
                    native.fm4track_bake_ids.argtypes = [p, p, p, i64, C.c_double, C.c_double, C.c_double, i64, i64, p, p, p, p]
                    native.fm4track_bake_reach.restype = i
                    native.fm4track_bake_reach.argtypes = [p, p, p, i64, i64, i64, C.c_double, p]
                    native.fm4track_place_insts.restype = i
                    native.fm4track_place_insts.argtypes = [p, i64, p, p, p, p, p, p, p]
                    _lib = native
                    _why = None
            except AttributeError as e:
                _why = f"fm4native lacks a function these scripts need ({e}): rebuild it from setup\\native"
    return _lib or None


def require():
    """The bound library, or a RuntimeError saying why there is none. The track builders' rule (the C
    builder only): a build never falls back to the Python quietly when the library is missing, will not load or is another
    interface; the Python stays the reference of FM4_TRACK_CHECK and the selftest."""
    L = lib()
    if L is None:
        raise RuntimeError(f"the track builder needs the C library fm4native: {_why}. Build it (cmake --build out\\fm4 "
                           "--target fm4native) and set FM4_NATIVE_LIB to its fm4native.dll")
    return L


if CHECK:
    import atexit
    atexit.register(lambda: print(f"track_native: calls {dict(sorted(stats.items()))}", flush=True))


def _count(name):
    stats[name] = stats.get(name, 0) + 1


def _ro(b):
    """A read-only buffer argument: bytes as they are; a bytearray (writable) by its buffer, no copy."""
    if isinstance(b, bytes):
        return b
    if isinstance(b, bytearray):
        import ctypes
        return (ctypes.c_char * len(b)).from_buffer(b) if len(b) else b""
    return bytes(b)


def _rw(b):
    import ctypes
    return (ctypes.c_char * len(b)).from_buffer(b)


def fm1_decode_dxt(data, w, h, fmt):
    """fm1track.decode_dxt's bytes, or None."""
    L = lib()
    if L is None or fmt not in ("DXT1", "DXT5") or w < 1 or h < 1:
        return None
    import ctypes
    out = ctypes.create_string_buffer(w * h * 4)
    d = _ro(data)
    if L.fm4track_fm1_decode_dxt(d, len(data), w, h, fmt == "DXT5", out) != 0:
        return None
    _count("fm1_decode_dxt")
    return out.raw


def fm1_mismatch(data, w, h, fmt, rgba0):
    """(tot, n) of fm1track._mip_mismatch, or None."""
    L = lib()
    if L is None or fmt not in ("DXT1", "DXT5") or w < 1 or h < 1 or len(rgba0) < w * h * 4:
        return None
    import ctypes
    tot, n = ctypes.c_int64(), ctypes.c_int64()
    if L.fm4track_fm1_mismatch(_ro(data), len(data), w, h, fmt == "DXT5", _ro(rgba0), ctypes.byref(tot),
                               ctypes.byref(n)) != 0:
        return None
    _count("fm1_mismatch")
    return tot.value, n.value


def xds_decode_blocks(lin, kind, wb, hb):
    """xds.decode_blocks's bytearray, or None."""
    L = lib()
    k = XDS_KINDS.get(kind)
    if L is None or k is None or wb < 0 or hb < 0:
        return None
    out = bytearray(wb * 4 * hb * 4 * 4)
    if not out:
        return None
    if L.fm4track_xds_decode_blocks(_ro(lin), len(lin), k, wb, hb, _rw(out)) != 0:
        return None
    _count("xds_decode_blocks")
    return out


def tile_into(raw, lin, wb, hb, pitch_blocks, bpb):
    """xds.tile_into into the bytearray `raw` in place: True, or None (nothing written)."""
    L = lib()
    if L is None or not isinstance(raw, bytearray) or not raw or wb <= 0 or hb <= 0 or bpb < 1:
        return None
    if L.fm4track_tile_into(_rw(raw), len(raw), _ro(lin), len(lin), wb, hb, pitch_blocks, bpb) != 0:
        return None
    _count("tile_into")
    return True


def untile(raw, wb, hb, pitch_blocks, bpb):
    """xds.untile's bytearray, or None."""
    L = lib()
    if L is None or wb <= 0 or hb <= 0 or bpb < 1:
        return None
    out = bytearray(wb * hb * bpb)
    if L.fm4track_untile(_ro(raw), len(raw), wb, hb, pitch_blocks, bpb, _rw(out)) != 0:
        return None
    _count("untile")
    return out


def tile_blocks(dst, off, lin, wb, hb, pitch, bpb, x0, y0):
    """homespace_floor.write_bix's block loop into the bytearray `dst` in place: True, or None (nothing written)."""
    L = lib()
    if L is None or not isinstance(dst, bytearray) or not dst or wb <= 0 or hb <= 0 or bpb < 1:
        return None
    if L.fm4track_tile_blocks(_rw(dst), len(dst), off, _ro(lin), len(lin), wb, hb, pitch, bpb, x0, y0) != 0:
        return None
    _count("tile_blocks")
    return True


def untile_blocks(raw, wb, hb, pitch, bpb, x0, y0):
    """homespace_floor._level_blocks's bytearray, or None."""
    L = lib()
    if L is None or wb <= 0 or hb <= 0 or bpb < 1:
        return None
    out = bytearray(wb * hb * bpb)
    if L.fm4track_untile_blocks(_ro(raw), len(raw), wb, hb, pitch, bpb, x0, y0, _rw(out)) != 0:
        return None
    _count("untile_blocks")
    return out


def ray_first(o, dv, v0, e1, e2, tmin, index=False):
    """fm1env._ray_first's distances (index: _ray_hit's (distances, triangles)), or None: the rays (n, 3) from the
    origins `o` in the one direction `dv` (3,) against the triangles (corners v0, edges e1, e2: (m, 3)), float64."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    arrs = [np.asarray(x) for x in (o, dv, v0, e1, e2)]
    if any(a.dtype != np.float64 for a in arrs) or arrs[1].shape != (3,) or arrs[0].ndim != 2 or arrs[0].shape[1] != 3 \
            or any(a.ndim != 2 or a.shape[1] != 3 or len(a) != len(arrs[2]) for a in arrs[2:]):
        return None
    o, dv, v0, e1, e2 = (np.ascontiguousarray(a) for a in arrs)
    t = np.empty(len(o), np.float64)
    j = np.empty(len(o), np.int64) if index else None
    if L.fm4track_ray_first(o.ctypes.data, len(o), dv.ctypes.data, v0.ctypes.data, e1.ctypes.data, e2.ctypes.data,
                            len(v0), float(tmin), t.ctypes.data, j.ctypes.data if index else None) != 0:
        return None
    _count("ray_first")
    return (t, j) if index else t


OCC_CELL = 4.0          # m: the occluder index's grid (fm4track_occ_new)
_occ = {}               # id(occ dict) -> (handle, the dict: kept alive with its handle)


def _occ_handle(occ):
    """The C index of fm1env.road_occluders' dict `occ` (made once, freed at exit), or None."""
    L = lib()
    if L is None:
        return None
    key = id(occ)
    if key in _occ and _occ[key][1] is occ:
        return _occ[key][0]
    arrs = [_f64(occ[k], 3) for k in ("V0", "E1", "E2", "lo", "hi")]
    if any(a is None for a in arrs) or any(len(a) != len(arrs[0]) for a in arrs):
        return None
    h = L.fm4track_occ_new(*(a.ctypes.data for a in arrs), len(arrs[0]), OCC_CELL)
    if not h:
        return None
    if not _occ:
        import atexit
        atexit.register(lambda: [L.fm4track_occ_free(v[0]) for v in _occ.values()])
    _occ[key] = (h, occ)
    return h


def road_rays(o, occ, sun, cover_h, tmin=0.3):
    """fm1env.road_rays' (to_sun, cover) for the points `o` (n, 3), or None (sun None: to_sun all False, as the Python)."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    o = _f64(o, 3)
    h = _occ_handle(occ)
    if o is None or h is None:
        return None
    s = None
    if sun is not None:
        s = np.ascontiguousarray(np.asarray(sun, np.float64).reshape(3))
    to_sun, cover = np.zeros(len(o), np.uint8), np.zeros(len(o), np.uint8)
    if L.fm4track_road_rays(h, o.ctypes.data, len(o), s.ctypes.data if s is not None else None, float(cover_h), float(tmin),
                            to_sun.ctypes.data, cover.ctypes.data) != 0:
        return None
    _count("road_rays")
    return to_sun.astype(bool), cover.astype(bool)


def shade_at(q, pts, shade, k=6):
    """fm1env road_parts' shade_at (the k nearest map points' weighted value per point of `q`), or None."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    q, pts = _f64(q, 3), _f64(pts, 3)
    shade = np.ascontiguousarray(np.asarray(shade, np.float64))
    if q is None or pts is None or shade.ndim != 1 or len(shade) != len(pts) or not 1 <= k <= min(16, len(pts)):
        return None
    out = np.empty(len(q), np.float64)
    if L.fm4track_shade_at(q.ctypes.data, len(q), pts.ctypes.data, shade.ctypes.data, len(pts), int(k), out.ctypes.data) != 0:
        return None
    _count("shade_at")
    return out


def bake_heights(A, B, C, x0, z0, t, w, h, y):
    """fm1env._bake_heights_py into the (h, w) float64 grid `y` (in place), or None."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    A, B, C = _f64(A, 3), _f64(B, 3), _f64(C, 3)
    if A is None or B is None or C is None or not (len(A) == len(B) == len(C)) or not isinstance(y, np.ndarray) \
            or y.dtype != np.float64 or y.shape != (h, w) or not y.flags.c_contiguous:
        return None
    if L.fm4track_bake_heights(A.ctypes.data, B.ctypes.data, C.ctypes.data, len(A), float(x0), float(z0), float(t), int(w), int(h),
                               y.ctypes.data) != 0:
        return None
    _count("bake_heights")
    return y


def bake_ids(A, B, C, x0, z0, t, w, h):
    """fm1env._bake_ids_py's (heights, triangle ids, u, v) grids, or None."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    A, B, C = _f64(A, 3), _f64(B, 3), _f64(C, 3)
    if A is None or B is None or C is None or not (len(A) == len(B) == len(C)):
        return None
    y = np.full((h, w), -np.inf)
    ids = np.full((h, w), -1, np.int64)
    bu, bv = np.zeros((h, w)), np.zeros((h, w))
    if L.fm4track_bake_ids(A.ctypes.data, B.ctypes.data, C.ctypes.data, len(A), float(x0), float(z0), float(t), int(w), int(h),
                           y.ctypes.data, ids.ctypes.data, bu.ctypes.data, bv.ctypes.data) != 0:
        return None
    _count("bake_ids")
    return y, ids, bu, bv


def bake_reach(seed, want, y, rad, dz):
    """fm1env._bake_reach_py's grid, or None."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    seed = np.ascontiguousarray(np.asarray(seed, bool)).view(np.uint8)
    want = np.ascontiguousarray(np.asarray(want, bool)).view(np.uint8)
    y = np.ascontiguousarray(np.asarray(y, np.float64))
    if seed.ndim != 2 or seed.shape != want.shape or y.shape != seed.shape or not seed.size or rad < 0:
        return None
    out = np.empty(seed.shape)
    if L.fm4track_bake_reach(seed.ctypes.data, want.ctypes.data, y.ctypes.data, seed.shape[0], seed.shape[1], int(rad), float(dz),
                             out.ctypes.data) != 0:
        return None
    _count("bake_reach")
    return out


def bake_blur(a, k):
    """fm1env._bake_blur_py's grid, or None."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    a = np.ascontiguousarray(np.asarray(a, np.float64))
    k = np.ascontiguousarray(np.asarray(k, np.float64))
    if a.ndim != 2 or k.ndim != 1 or not len(k) or not a.size:
        return None
    out = np.empty_like(a)
    if L.fm4track_bake_blur(a.ctypes.data, a.shape[0], a.shape[1], k.ctypes.data, len(k), out.ctypes.data) != 0:
        return None
    _count("bake_blur")
    return out


def _f64(a, cols):
    """`a` as a C-contiguous float64 (n, cols) array, or None when it isn't one already in value (other dtypes and
    shapes stay with the Python, whose numpy rules for them the C doesn't follow)."""
    import numpy as np
    a = np.asarray(a)
    if a.dtype != np.float64 or a.ndim != 2 or a.shape[1] != cols:
        return None
    return np.ascontiguousarray(a)


def open_behind(ctr, dn, todo, nn, op, v0, e1, e2, tmin, near):
    """fm1env.backing_depths' first pass: (room, seen) for the triangles `todo` marks, or None."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    arrs = [_f64(x, 3) for x in (ctr, dn, nn, v0, e1, e2)]
    todo, op = np.asarray(todo), np.asarray(op)
    if any(a is None for a in arrs) or todo.dtype != bool or op.dtype != bool or len(todo) != len(arrs[0]) \
            or len(arrs[1]) != len(arrs[0]) or len(op) != len(arrs[2]) or any(len(a) != len(arrs[2]) for a in arrs[3:]):
        return None
    ctr, dn, nn, v0, e1, e2 = arrs
    td, o = np.ascontiguousarray(todo, np.uint8), np.ascontiguousarray(op, np.uint8)
    room, seen = np.empty(len(ctr), np.float64), np.empty(len(ctr), np.uint8)
    if L.fm4track_open_behind(ctr.ctypes.data, dn.ctypes.data, td.ctypes.data, len(ctr), nn.ctypes.data, o.ctypes.data,
                              v0.ctypes.data, e1.ctypes.data, e2.ctypes.data, len(nn), float(tmin), float(near),
                              room.ctypes.data, seen.ctypes.data) != 0:
        return None
    _count("open_behind")
    return room, seen.astype(bool)


def point_tri_dist(P, A, B, C):
    """fm1env._point_tri_dist's distances, or None."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    arrs = [_f64(x, 3) for x in (P, A, B, C)]
    if any(a is None for a in arrs) or not (len(arrs[1]) == len(arrs[2]) == len(arrs[3])):
        return None
    P, A, B, C = arrs
    out = np.empty(len(P), np.float64)
    if L.fm4track_point_tri_dist(P.ctypes.data, len(P), A.ctypes.data, B.ctypes.data, C.ctypes.data, len(A),
                                 out.ctypes.data) != 0:
        return None
    _count("point_tri_dist")
    return out


def tangents(pos, nrm, uv, tri_list):
    """rmb_convert.tangents's (T, B), or None."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    pos, nrm, uv = _f64(pos, 3), _f64(nrm, 3), _f64(uv, 2)
    if pos is None or nrm is None or uv is None or not (len(pos) == len(nrm) == len(uv)):
        return None
    try:
        tris = np.asarray(tri_list)
    except ValueError:
        return None
    if tris.size == 0:
        tris = np.zeros((0, 3), np.int64)
    if tris.dtype.kind not in "iu" or tris.ndim != 2 or tris.shape[1] != 3:
        return None
    tris = np.ascontiguousarray(tris, np.int64)
    T, B = np.empty_like(pos), np.empty_like(pos)
    if L.fm4track_tangents(pos.ctypes.data, nrm.ctypes.data, uv.ctypes.data, len(pos), tris.ctypes.data, len(tris),
                           T.ctypes.data, B.ctypes.data) != 0:
        return None
    _count("tangents")
    return T, B


def decode_dxt_image(data, w, h, fmt):
    """fm1env.decode_dxt_np's (h, w, 4) uint8 (the same texels as fm1track.decode_dxt), or None."""
    L = lib()
    if L is None or fmt not in ("DXT1", "DXT5") or w < 1 or h < 1:
        return None
    import numpy as np
    out = np.empty((h, w, 4), np.uint8)
    if L.fm4track_fm1_decode_dxt(_ro(data), len(data), w, h, fmt == "DXT5", out.ctypes.data) != 0:
        return None
    _count("decode_dxt_image")
    return out


def fill_unused(img, cover, rounds):
    """fm1env.fill_unused's (h, w, c) float64, or None."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    a, cv = np.asarray(img), np.asarray(cover)
    # (k, 1): numpy sums the covered texels pairwise, not row by row as the C does; so one channel stays with numpy
    if a.dtype != np.float64 or a.ndim != 3 or not 2 <= a.shape[2] <= 16 or cv.dtype != bool or cv.shape != a.shape[:2] \
            or not isinstance(rounds, int):
        return None
    a = np.ascontiguousarray(a)
    cv = np.ascontiguousarray(cv, np.uint8)
    out = np.empty_like(a)
    if L.fm4track_fill_unused(a.ctypes.data, cv.ctypes.data, a.shape[0], a.shape[1], a.shape[2], rounds, out.ctypes.data) != 0:
        return None
    _count("fill_unused")
    return out


def mip_step(p):
    """One level of homespace_floor.mip_chain (float64 (h, w, c), h and w even or 1), or None."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    a = np.asarray(p)
    if a.dtype != np.float64 or a.ndim != 3:
        return None
    h, w, c = a.shape
    if h < 1 or w < 1 or (h > 1 and h % 2) or (w > 1 and w % 2):
        return None
    a = np.ascontiguousarray(a)
    tmp = np.empty((max(1, h // 2), w, c))
    out = np.empty((max(1, h // 2), max(1, w // 2), c))
    if L.fm4track_mip_step(a.ctypes.data, h, w, c, tmp.ctypes.data, out.ctypes.data) != 0:
        return None
    _count("mip_step")
    return out


def pvs_lookahead(secs, inst_model, big, model_tex, size_of, cap, k, max_models, max_inst):
    """fm3env.pvs_lookahead's per-section result [(extra instances, added slots, their flags, streamed total)], or
    None. secs: [(instances, models, slots, flags)]; big: a bool per instance; size_of: an int per texture slot (0
    past the end); cap: None or the streamed-bytes cap."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    n = len(secs)
    if not all(isinstance(v, int) for v in size_of) or len(big) != len(inst_model) \
            or (cap is not None and not isinstance(cap, (int, float))) or abs(cap or 0) >= 2 ** 53:
        return None

    def flat(lists, dtype):
        off = np.zeros(len(lists) + 1, np.int64)
        off[1:] = np.cumsum([len(v) for v in lists]) if lists else []
        allv = np.array([x for v in lists for x in v], dtype) if off[-1] else np.zeros(1, dtype)
        return off, allv
    try:
        a_off, a_all = flat([s[0] for s in secs], np.uint16)
        b_off, b_all = flat([s[1] for s in secs], np.uint16)
        c_off, c_all = flat([s[2] for s in secs], np.uint32)
        _f, f_all = flat([s[3] for s in secs], np.uint8)
        mt_off, mt_all = flat(model_tex, np.uint32)
        im = np.array(inst_model if inst_model else [0], np.uint16)
        bg = np.array(big if big else [False], np.uint8)
        so = np.array(size_of if size_of else [0], np.int64)
    except OverflowError:
        return None
    if not np.array_equal(_f, c_off):
        return None
    distinct = len({t for s in secs for t in s[2]})
    extra_cap, add_cap = max(1, n * max(0, int(max_inst))), max(1, n * distinct)
    extra_off, add_off = np.zeros(n + 1, np.int64), np.zeros(n + 1, np.int64)
    extra_all, add_c, add_f = np.zeros(extra_cap, np.uint16), np.zeros(add_cap, np.uint32), np.zeros(add_cap, np.uint8)
    tot = np.zeros(max(1, n), np.int64)
    rc = L.fm4track_pvs_lookahead(n, a_off.ctypes.data, a_all.ctypes.data, b_off.ctypes.data, b_all.ctypes.data,
                                  c_off.ctypes.data, c_all.ctypes.data, f_all.ctypes.data, len(inst_model), im.ctypes.data,
                                  bg.ctypes.data, len(model_tex), mt_off.ctypes.data, mt_all.ctypes.data, len(size_of),
                                  so.ctypes.data, cap is not None, float(cap or 0), int(k), int(max_models), int(max_inst),
                                  extra_off.ctypes.data, extra_all.ctypes.data, extra_cap, add_off.ctypes.data,
                                  add_c.ctypes.data, add_f.ctypes.data, add_cap, tot.ctypes.data)
    if rc != 0:
        return None
    _count("pvs_lookahead")
    return [([int(x) for x in extra_all[extra_off[j]:extra_off[j + 1]]], [int(x) for x in add_c[add_off[j]:add_off[j + 1]]],
             [int(x) for x in add_f[add_off[j]:add_off[j + 1]]], int(tot[j])) for j in range(n)]


def pvs_models(data, at, nm):
    """fm3track.Pvs's model records ([(textures, others, 16 floats, 4 floats)]) from offset `at`, and the offset past
    them; or None."""
    L = lib()
    if L is None or not isinstance(data, bytes) or at < 0 or nm < 0 or nm * 88 > len(data) - at:
        return None
    import numpy as np
    vcap = max(1, (len(data) - at) // 4)
    counts, vals = np.zeros(max(1, 2 * nm), np.int64), np.zeros(vcap, np.uint32)
    mats, exts = np.zeros((max(1, nm), 16)), np.zeros((max(1, nm), 4))
    import ctypes
    end = ctypes.c_int64()
    if L.fm4track_pvs_models(data, len(data), at, nm, counts.ctypes.data, vals.ctypes.data, vcap, mats.ctypes.data,
                             exts.ctypes.data, ctypes.byref(end)) != 0:
        return None
    cl, ml, el = counts.tolist(), mats.tolist(), exts.tolist()
    vl = vals[:int(counts[:2 * nm].sum())].tolist()
    models, p = [], 0
    for m in range(nm):
        a, b = cl[2 * m], cl[2 * m + 1]
        models.append((vl[p:p + a], vl[p + a:p + a + b], tuple(ml[m]), tuple(el[m])))
        p += a + b
    _count("pvs_models")
    return models, end.value


def place_insts(rec, model, R, pos, lo=None, hi=None):
    """fm1env.place_records' records ((n, 68) uint8) and, with lo / hi, place_boxes' boxes ((n, 6)); or None."""
    L = lib()
    if L is None or len(rec) != 68:
        return None
    import numpy as np
    n = len(model)
    md = np.ascontiguousarray(model, np.uint16).reshape(-1)
    Rr = np.ascontiguousarray(R, np.float64).reshape(-1)
    P = np.ascontiguousarray(pos, np.float64).reshape(-1)
    if len(md) != n or len(Rr) != 9 * n or len(P) != 3 * n:
        return None
    out = np.zeros((max(n, 1), 68), np.uint8)
    box = None
    if lo is not None:
        A = np.ascontiguousarray(lo, np.float64).reshape(-1)
        B = np.ascontiguousarray(hi, np.float64).reshape(-1)
        if len(A) != 3 * n or len(B) != 3 * n:
            return None
        box = np.zeros((max(n, 1), 6))
    if n == 0:
        return (out[:0], None if box is None else box[:0])
    rc = L.fm4track_place_insts(bytes(rec), n, md.ctypes.data, Rr.ctypes.data, P.ctypes.data,
                                None if box is None else A.ctypes.data, None if box is None else B.ctypes.data,
                                out.ctypes.data, None if box is None else box.ctypes.data)
    if rc != 0:
        return None
    _count("place_insts")
    return out, box


def encode_color_blocks(rgb):
    """homespace_floor.encode_color_blocks's (n, 8) uint8, or None: (n, 16, 3) float64 blocks."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    a = np.asarray(rgb)
    if a.dtype != np.float64 or a.ndim != 3 or a.shape[1:] != (16, 3):
        return None
    a = np.ascontiguousarray(a)
    out = np.zeros((len(a), 8), np.uint8)
    if len(a) and L.fm4track_encode_color_blocks(a.ctypes.data, len(a), 3, out.ctypes.data) != 0:
        return None
    _count("encode_color_blocks")
    return out


def encode_dxt1a_holes(blocks, out):
    """fm1env.encode_dxt1a's pass over the blocks with a hole, into `out` ((n, 8) uint8, contiguous) in place: True,
    or None (then some blocks may be written: the Python's pass writes every such block again)."""
    L = lib()
    if L is None:
        return None
    import numpy as np
    b = np.asarray(blocks)
    if b.dtype != np.float64 or b.ndim != 3 or b.shape[1:] != (16, 4) or out.dtype != np.uint8 \
            or out.shape != (len(b), 8) or not out.flags.c_contiguous:
        return None
    b = np.ascontiguousarray(b)
    if len(b) and L.fm4track_encode_dxt1a_holes(b.ctypes.data, len(b), out.ctypes.data) != 0:
        return None
    _count("encode_dxt1a_holes")
    return True


def same_array(a, b):
    """The same dtype, shape and bytes (so -0.0 differs from 0.0, as a later step could tell them apart)."""
    import numpy as np
    a, b = np.asarray(a), np.asarray(b)
    return a.dtype == b.dtype and a.shape == b.shape and a.tobytes() == b.tobytes()


def check(name, got, want):
    """FM4_TRACK_CHECK: the C's result against the Python's."""
    if got is not None:
        if isinstance(want, tuple):
            ok = len(got) == len(want) and all(same_array(g, w) for g, w in zip(got, want))
        elif type(want).__module__ == "numpy":
            ok = same_array(got, want)
        else:
            ok = got == want
        if not ok:
            raise AssertionError(f"track_native.{name}: the C differs from the Python")
    _count("checked " + name)


def selftest(rounds=300, seed=14):
    """Random inputs through every function, the C against the Python (also inputs the C must decline: buffers too
    short, where a Python slice shortens or grows its buffer). Returns the number of differences."""
    import random
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "homespace"))
    import fm1track
    import homespace_floor as hf
    import xds
    if lib() is None:
        print("no fm4native library with the track functions: nothing to test")
        return 1
    rnd = random.Random(seed)
    bad = 0

    def same(what, a, b):
        nonlocal bad
        if a != b:
            bad += 1
            print("DIFFER:", what)

    def blob(n):
        return bytes(rnd.getrandbits(8) for _ in range(n))

    for r in range(rounds):
        # FM1's levels, sizes with block padding too
        w, h, fmt = rnd.randint(1, 70), rnd.randint(1, 70), rnd.choice(("DXT1", "DXT5"))
        bs = 8 if fmt == "DXT1" else 16
        n0 = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * bs
        n1 = max(1, (max(1, w // 2) + 3) // 4) * max(1, (max(1, h // 2) + 3) // 4) * bs
        data = blob(n0 + n1)
        rgba = fm1_decode_dxt(data, w, h, fmt)
        same(f"fm1 decode {fmt} {w}x{h}", rgba, fm1track.decode_dxt_py(data, w, h, fmt))
        tn = fm1_mismatch(data, w, h, fmt, rgba)
        same(f"fm1 mismatch {fmt} {w}x{h}", tn[0] / max(1, tn[1]), fm1track._mip_mismatch_py(data, w, h, fmt, rgba))
        same("fm1 decode, data short: declined", fm1_decode_dxt(data[:n0 - 1], w, h, fmt), None)
        # Xenos blocks
        kind = rnd.choice(tuple(XDS_KINDS))
        wb, hb = rnd.randint(1, 12), rnd.randint(1, 12)
        bpb = 8 if kind in ("dxt1", "dxt3a", "dxt5a") else 16
        lin = blob(wb * hb * bpb)
        same(f"xds decode {kind} {wb}x{hb}", xds_decode_blocks(lin, kind, wb, hb), xds.decode_blocks_py(lin, kind, wb, hb))
        # tiling: pitch aligned or not, buffers long enough or not (then the public functions fall back)
        xds.use_native(True)
        bpb = rnd.choice((1, 2, 4, 8, 16))
        wb, hb = rnd.randint(1, 80), rnd.randint(1, 80)
        pitch = xds.align(wb, 32) if r % 3 else rnd.randint(1, 100)
        size = xds.align(xds.align(pitch, 32) * bpb * xds.align(hb, 32), 4096)
        size = size if r % 5 else rnd.randint(1, size)
        raw = blob(size)
        lin = blob(wb * hb * bpb if r % 7 else rnd.randint(0, wb * hb * bpb))
        same(f"untile {bpb} {wb}x{hb} pitch {pitch} raw {size}", xds.untile(raw, wb, hb, pitch, bpb),
             xds.untile_py(raw, wb, hb, pitch, bpb))
        a, b = bytearray(raw), bytearray(raw)
        xds.tile_into(a, lin, wb, hb, pitch, bpb)
        xds.tile_into_py(b, lin, wb, hb, pitch, bpb)
        same(f"tile_into {bpb} {wb}x{hb} pitch {pitch} raw {size} lin {len(lin)}", a, b)
        x0, y0 = rnd.randint(0, 40), rnd.randint(0, 40)
        off = rnd.randint(0, 64) * 16
        same(f"untile_blocks {bpb} {wb}x{hb} at {x0},{y0}", hf._level_blocks(raw, wb, hb, pitch, bpb, x0, y0),
             hf._level_blocks_py(raw, wb, hb, pitch, bpb, x0, y0))
        a, b = bytearray(raw), bytearray(raw)
        log2 = bpb.bit_length() - 1
        if tile_blocks(a, off, lin, wb, hb, pitch, bpb, x0, y0) is None:
            hf._tile_blocks_py(a, off, lin, wb, hb, pitch, bpb, log2, x0, y0)
        hf._tile_blocks_py(b, off, lin, wb, hb, pitch, bpb, log2, x0, y0)
        same(f"tile_blocks {bpb} {wb}x{hb} at {x0},{y0} +{off}", a, b)
        same("tiled_offset_2d", _lib.fm4track_tiled_offset_2d(wb * 37, hb * 53, pitch, log2),
             xds.tiled_offset_2d(wb * 37, hb * 53, pitch, log2))
    # the floating-point parts: rays (fm1env) and the DXT1 encoder (homespace_floor, fm1env), whose reductions follow
    # numpy's order on the developer's PC (fm4track.c); random scenes and pictures, flat and integer ones too
    import numpy as np
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tracks"))
    import fm1env
    g = np.random.default_rng(seed)
    for r in range(max(1, rounds // 10)):
        nt, nr = int(g.integers(0, 300)), int(g.integers(1, 40))
        v0 = g.normal(0, 20, (nt, 3))
        e1, e2 = g.normal(0, 5, (nt, 3)), g.normal(0, 5, (nt, 3))
        if r % 4 == 0 and nt:
            e2[: nt // 3] = e1[: nt // 3] * 2.0             # degenerate triangles
        o = g.normal(0, 20, (nr, 3))
        dv = g.normal(0, 1, 3) if r % 3 else np.array([0.0, -1.0, 0.0])
        tmin = float(g.choice([0.3, 0.02, 0.01, 0.0]))
        same(f"ray_first {nr} x {nt}", True, same_array(ray_first(o, dv, v0, e1, e2, tmin), fm1env._ray_first_py(o, dv, v0, e1, e2, tmin)))
        got, want = ray_first(o, dv, v0, e1, e2, tmin, index=True), fm1env._ray_hit_py(o, dv, v0, e1, e2, tmin)
        same(f"ray_hit {nr} x {nt}", True, same_array(got[0], want[0]) and same_array(got[1], want[1]))
        n = int(g.integers(1, 400))
        kind = r % 4
        rgb = g.random((n, 16, 4)) * 255.0
        if kind == 1:
            rgb = np.floor(rgb)
        elif kind == 2:
            rgb[:] = np.floor(g.random((n, 1, 4)) * 255.0)       # flat blocks
        elif kind == 3:
            rgb = np.floor(rgb / 64.0) * 64.0 + 0.5 * (g.random((n, 16, 4)) < 0.5)
        rgb[..., 3] = np.where(g.random((n, 16)) < (0.1 * kind), 0.0, 255.0)
        rgb[: n // 8, :, 3] = 0.0                                  # whole holes
        out = hf.encode_color_blocks_py(rgb[:, :, :3])
        same(f"encode_color_blocks {n} kind {kind}", True, same_array(encode_color_blocks(rgb[:, :, :3]), out))
        a, b = out.copy(), out.copy()
        encode_dxt1a_holes(rgb, a)
        fm1env._encode_dxt1a_holes_py(rgb, b)
        same(f"encode_dxt1a_holes {n} kind {kind}", True, same_array(a, b))
    # placed instance records (fm1env): halves at every scale (ties, subnormals, overflow), the boxes
    for r in range(max(1, rounds // 10)):
        n = int(g.integers(0, 300))
        rec = bytes(g.integers(0, 256, 68, dtype=np.uint8))
        model = g.integers(0, 65536, n)
        R = g.normal(0, 1, (n, 9)) * np.exp2(g.integers(-30, 20, (n, 9)))
        R[: n // 4] = np.float16(g.normal(0, 1, (n // 4, 9))).astype(np.float64) * (1 + 2.0 ** -11)   # ties
        pos = g.normal(0, 500, (n, 3))
        lo = g.normal(0, 5, (n, 3))
        hi = lo + g.random((n, 3)) * 10
        got = place_insts(rec, model, R, pos, lo, hi)
        same(f"place_insts {n}", True, got is not None and same_array(got[0], fm1env.place_records_py(rec, model, R, pos))
             and same_array(got[1], fm1env.place_boxes_py(R, pos, lo, hi)))
    # tangents (rmb_convert), point to triangle and the backings' first pass (fm1env)
    import rmb_convert
    for r in range(max(1, rounds // 10)):
        n = int(g.integers(3, 200))
        pos, nrm = g.normal(0, 10, (n, 3)), g.normal(0, 1, (n, 3))
        if r % 3 == 0:
            nrm[: n // 4] = [0.0, 0.0, 1.0]                    # the fallback's cross product is zero there
            nrm[n // 4: n // 3] = [0.0, -0.0, -1.0]
        uv = g.random((n, 2)) if r % 2 else np.floor(g.random((n, 2)) * 4) / 4   # repeated uv: zero determinants
        tri = [tuple(int(x) for x in g.integers(0, n, 3)) for _ in range(int(g.integers(0, 300)))]
        got, want = tangents(pos, nrm, uv, tri), rmb_convert.tangents_py(pos, nrm, uv, tri)
        same(f"tangents {n} / {len(tri)}", True, got is not None and all(same_array(a, b) for a, b in zip(got, want)))
        nt, m = int(g.integers(0, 120)), int(g.integers(1, 60))
        A, B, C = (g.normal(0, 10, (nt, 3)) for _ in range(3))
        if nt > 3:
            C[:2] = A[:2] + (B[:2] - A[:2]) * 2.0                  # degenerate
        P = np.concatenate([g.normal(0, 10, (m, 3)), (A[: m] + B[: m] + C[: m]) / 3 + g.normal(0, 0.1, (min(m, nt), 3))])
        same(f"point_tri_dist {len(P)} x {nt}", True, same_array(point_tri_dist(P, A, B, C), fm1env._point_tri_dist_py(P, A, B, C)))
        ctr, dn = g.normal(0, 10, (m, 3)), g.normal(0, 1, (m, 3))
        dn /= np.maximum(np.linalg.norm(dn, axis=1, keepdims=True), 1e-9)
        todo, op = g.random(m) < 0.7, g.random(nt) < 0.8
        nn = g.normal(0, 1, (nt, 3))
        e1, e2 = B - A, C - A
        room, seen = np.full(m, np.inf), np.zeros(m, bool)
        for k in range(m):
            if todo[k]:
                dv = -dn[k]
                f = op & ((nn * dv).sum(1) < 0)
                room[k] = fm1env._ray_first_py(ctr[k:k + 1], dv, A[f], e1[f], e2[f], tmin=0.01)[0]
                seen[k] = room[k] > 0.6
        got = open_behind(ctr, dn, todo, nn, op, A, e1, e2, 0.01, 0.6)
        same(f"open_behind {m} x {nt}", True, got is not None and same_array(got[0], room) and same_array(got[1], seen))
    # pictures: FM1's decoder as numpy arrays, the hole fill, a mip level
    for r in range(max(1, rounds // 10)):
        w, h, fmt = int(g.integers(1, 70)), int(g.integers(1, 70)), ("DXT1", "DXT5")[r % 2]
        data = g.integers(0, 256, max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * (8 if fmt == "DXT1" else 16), np.uint8).tobytes()
        same(f"decode_dxt_image {fmt} {w}x{h}", True,
             same_array(decode_dxt_image(data, w, h, fmt), np.ascontiguousarray(fm1env.decode_dxt_np_py(data, w, h, fmt))))
        hh, ww, c = int(g.integers(1, 40)), int(g.integers(1, 40)), (4, 3, 1)[r % 3]
        img = np.floor(g.random((hh, ww, c)) * 256.0) if r % 2 else g.random((hh, ww, c)) * 255.0
        cover = g.random((hh, ww)) < (0.0, 0.02, 0.3, 0.9)[r % 4]
        rr = int(g.choice([256, 3, 1]))
        same(f"fill_unused {hh}x{ww}x{c} rounds {rr}", True,
             same_array(fm1env.fill_unused(img, cover, rr), fm1env.fill_unused_py(img, cover, rr)))
        ph, pw = (1, 2, 4, 64)[r % 4], (1, 2, 8, 32)[(r // 4) % 4]
        if ph * pw > 1:
            p = g.random((ph, pw, 4)) * 255.0
            want = 0.5 * (p[0::2] + p[1::2]) if ph > 1 else p
            want = 0.5 * (want[:, 0::2] + want[:, 1::2]) if pw > 1 else want
            same(f"mip_step {ph}x{pw}", True, same_array(mip_step(p), want))
    # FM3's look-ahead (fm3env.pvs_lookahead) over made-up version-24 visibility files, the C on and off
    import contextlib
    import io
    import struct
    import fm3env
    for r in range(max(1, rounds // 20)):
        rr = random.Random(seed * 1000 + r)
        ns, ni, nm, nt = rr.randint(1, 30), rr.randint(1, 300), rr.randint(1, 60), rr.randint(1, 200)
        d = bytearray(struct.pack(">IIIHH", 0x46505653, 24, 0, 0, 0) + struct.pack(">I", ns))
        for _ in range(ns):
            a = [rr.randrange(ni) for _ in range(rr.randint(0, 60))]
            b = sorted({rr.randrange(nm) for _ in range(rr.randint(0, 20))})
            c = [rr.randrange(nt + 20) for _ in range(rr.randint(0, 40))]       # some slots past the table, some twice
            f = [rr.randrange(4) for _ in c]
            for fmt, v in (("H", a), ("H", b), ("I", c), ("B", f)):
                d += struct.pack(f">I{len(v)}{fmt}", len(v), *v)
        d += struct.pack(">I", nt) + b"".join(struct.pack(">IIffffI", 1000 + q, 0, 1, 1, 0, 0, 0) for q in range(nt))
        d += struct.pack(">I", 0) + struct.pack(">I", ni)
        d += b"".join(struct.pack(">H", rr.randrange(nm + 5)) + bytes(54) for _ in range(ni))
        d += struct.pack(">I", nm)
        for _ in range(nm):
            tex = [rr.randrange(nt + 20) for _ in range(rr.randint(0, 8))]
            d += struct.pack(f">I{len(tex)}I", len(tex), *tex) + struct.pack(">I", 0) + bytes(80)
        d += bytes(56) + struct.pack(">I", 0) + struct.pack(">I", 0) + bytes(80) + struct.pack(">I", 0)
        d += struct.pack(">I", 0) + bytes(2) + struct.pack(">I", 0)
        d += struct.pack(">I", ns) + b"".join(struct.pack(">I2H", 2, rr.randrange(9), rr.randrange(9)) for _ in range(ns))
        boxes = {m: ((0.0, 0.0, 0.0), (rr.uniform(0, 40), rr.uniform(0, 40), rr.uniform(0, 40))) for m in range(nm) if rr.random() < 0.8}
        sizes = {1000 + q: rr.randrange(1, 3 << 20) for q in range(nt)} if r % 3 else None
        cap_mb = rr.choice([None, 4, 2.5, 50]) if sizes else None
        k, ms = rr.randint(1, 6), rr.choice([5.0, 20.0, 35.0])
        got = []
        caps = (fm3env.LOOKAHEAD_MAX_MODELS, fm3env.LOOKAHEAD_MAX_INSTANCES)
        if r % 2:                                               # the model and instance caps reached too
            fm3env.LOOKAHEAD_MAX_MODELS, fm3env.LOOKAHEAD_MAX_INSTANCES = rr.randint(2, 30), rr.randint(10, 100)
        for on in (True, False):
            xds.use_native(on)
            with contextlib.redirect_stdout(io.StringIO()):
                got.append(fm3env.pvs_lookahead(bytes(d), boxes, k, ms, [], sizes, cap_mb))
        fm3env.LOOKAHEAD_MAX_MODELS, fm3env.LOOKAHEAD_MAX_INSTANCES = caps
        same(f"pvs_lookahead {ns} sections, {ni} instances", got[0], got[1])
    xds.use_native(True)
    # FM4 visibility files' model records (fm3track.Pvs), also cut short
    import fm3track
    for r in range(max(1, rounds // 20)):
        rr = random.Random(seed * 7 + r)
        nm = rr.randint(0, 50)
        d = bytes(rr.randrange(256) for _ in range(rr.randint(0, 9)))
        at = len(d)
        for _ in range(nm):
            for _v in range(2):
                v = [rr.randrange(1 << 32) for _ in range(rr.randint(0, 6))]
                d += struct.pack(f">I{len(v)}I", len(v), *v)
            d += struct.pack(">20f", *(rr.uniform(-1e4, 1e4) for _ in range(20)))
        if r % 4 == 3 and len(d) > at:
            d = d[:rr.randrange(at, len(d))]
        rd = fm3track._Rd(d)
        rd.o = at
        try:
            want = [[(rd.vec("I"), rd.vec("I"), rd.take("16f"), rd.take("4f")) for _ in range(nm)], 0]
            want[1] = rd.o
        except struct.error:
            want = None
        got = pvs_models(d, at, nm)
        same(f"pvs_models {nm}", list(got) if got is not None else None, want)
    # the street's sun map: road_rays over random walls and roofs, shade_at over random map points with equal distances
    import numpy as np
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tracks"))
    import fm1env
    for r in range(max(1, rounds // 30)):
        g = np.random.default_rng(seed * 11 + r)
        m = int(g.integers(1, 400))
        V0 = g.uniform(-60, 60, (m, 3)); V0[:, 1] = g.uniform(-3, 30, m)
        E1, E2 = g.uniform(-12, 12, (m, 3)), g.uniform(-12, 12, (m, 3))
        if r % 3 == 0:
            E1[:, 1] = 0.0; E2[:, 1] = 0.0          # flat roofs: the straight-up rule's hits
        lo = np.minimum(V0, np.minimum(V0 + E1, V0 + E2)); hi = np.maximum(V0, np.maximum(V0 + E1, V0 + E2))
        occ = {"V0": V0, "E1": E1, "E2": E2, "lo": lo, "hi": hi, "cen": (lo + hi) / 2, "rad": np.linalg.norm(hi - lo, axis=1) / 2}
        o = g.uniform(-80, 80, (int(g.integers(1, 300)), 3)); o[:, 1] = g.uniform(-5, 5, len(o))
        sun = g.normal(size=3); sun[1] = abs(sun[1]) + 0.05; sun /= np.linalg.norm(sun)
        got = road_rays(o, occ, sun if r % 4 else None, fm1env.ROAD_COVER_H)
        want = fm1env._road_rays_py(o, occ, sun if r % 4 else None)
        same(f"road_rays {m} triangles {len(o)} points", None if got is None else [x.tolist() for x in got], [x.tolist() for x in want])
        P = np.round(g.uniform(-20, 20, (int(g.integers(6, 200)), 3)), 0 if r % 2 else 6)     # rounded: equal distances
        S = g.uniform(0, 1, len(P))
        q = np.round(g.uniform(-20, 20, (int(g.integers(1, 100)), 3)), 0 if r % 2 else 6)
        got = shade_at(q, P, S, 6)
        same(f"shade_at {len(P)} points {len(q)} queries", None if got is None else got.tolist(),
             fm1env._shade_at_py(q, P, S, 6).tolist())
        # the street's bake: heights by triangle (some outside the grid), the blur
        n = int(g.integers(1, 60))
        A = g.uniform(-10, 40, (n, 3)); B = A + g.uniform(-15, 15, (n, 3)); C = A + g.uniform(-15, 15, (n, 3))
        w_, h_ = int(g.integers(8, 80)), int(g.integers(8, 80))
        got = bake_heights(A, B, C, -2.0, -3.0, 0.5, w_, h_, np.full((h_, w_), -np.inf))
        same(f"bake_heights {n} triangles {w_}x{h_}", None if got is None else got.tolist(),
             fm1env._bake_heights_py(A, B, C, -2.0, -3.0, 0.5, w_, h_, np.full((h_, w_), -np.inf)).tolist())
        a = (g.uniform(0, 1, (h_, w_)) > 0.5) * g.uniform(0, 1, (h_, w_))
        k = np.exp(-0.5 * (np.arange(-4, 5) / 1.5) ** 2); k /= k.sum()
        got = bake_blur(a, k)
        same(f"bake_blur {w_}x{h_}", None if got is None else got.tolist(), fm1env._bake_blur_py(a, k).tolist())
        # the street under a roof: the triangle under each texel (some at equal heights), the depth under the roof
        if r % 3 == 0:
            B[:, 1] = A[:, 1]; C[:, 1] = A[:, 1]
        got = bake_ids(A, B, C, -2.0, -3.0, 0.5, w_, h_)
        same(f"bake_ids {n} triangles {w_}x{h_}", None if got is None else [x.tolist() for x in got],
             [x.tolist() for x in fm1env._bake_ids_py(A, B, C, -2.0, -3.0, 0.5, w_, h_)])
        sd = g.uniform(0, 1, (h_, w_)) > (0.3 if r % 2 else 0.97)
        want = (g.uniform(0, 1, (h_, w_)) > 0.4) & ~sd
        rad = int(g.integers(0, 30))
        yy = np.round(g.uniform(-3, 3, (h_, w_)), 1)       # (rounded: heights exactly dz apart)
        got = bake_reach(sd, want, yy, rad, 1.5)
        same(f"bake_reach {w_}x{h_} rad {rad}", None if got is None else got.tolist(),
             fm1env._bake_reach_py(sd, want, yy, rad, 1.5).tolist())
    print(f"track_native selftest: {rounds} rounds, {bad} differences; calls {dict(sorted(stats.items()))}")
    return 1 if bad else 0


if __name__ == "__main__":
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import track_native     # the module the others import (xds.use_native), not __main__: one set of counts
    sys.exit(track_native.selftest(int(sys.argv[2]) if len(sys.argv) > 2 else 300) if sys.argv[1:2] == ["selftest"] else 2)
