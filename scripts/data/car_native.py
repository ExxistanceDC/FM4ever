"""The Forza Horizon / FH2 and FM3 car converters' C: the fm4native library's car loops (setup\\native\\
fm4cars.c) and the texture tiling it shares with the track importers (fm4track.c, through track_native / xds), bound with
ctypes for hzcar.py, kitfix.py and fm3conv.py.

The library is the one fzip.py loads: FM4_NATIVE_LIB, else fm4native beside the scripts (FM4ever
Setup's converter folder). When either names a library, the converters require it: one that is
missing, will not load or is another interface version stops the build with the reason, never a quiet
fall back to the Python (the C is the converters' path). FM4_NATIVE_PURE=1 (or FM4_CARS_PURE=1) runs
the Python on purpose: the reference the C is proven against, byte for byte, on every port.

    python car_native.py selftest [rounds]     random inputs through every function, the C against the Python
"""
import os
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
VERSION = 4
_lib = None
_why = None
_ready = False


def pure():
    return bool(os.environ.get("FM4_NATIVE_PURE") or os.environ.get("FM4_CARS_PURE"))


def wanted():
    """The library path the converters must use, or None (none named and none beside the scripts, or pure())."""
    if pure():
        return None
    import fzip
    p = os.environ.get("FM4_NATIVE_LIB") or os.environ.get("FM4_LZX_LIB")
    if p:
        return p
    beside = HERE / fzip.NATIVE_NAME
    return str(beside) if beside.is_file() else None


def lib():
    """The bound car functions of fm4native, or None (no library wanted). Raises RuntimeError when a library is wanted
    but missing, unloadable or another interface version."""
    global _lib, _why
    if _lib is None:
        _lib = False
        path = wanted()
        if path is None:
            _why = "pure Python (FM4_NATIVE_PURE)" if pure() else "no fm4native library named or beside the scripts"
            return None
        import fzip
        native = fzip.load_native()
        if native is None:
            raise RuntimeError(f"the car converters need the C library {path}, which is missing or would not load: "
                               "build it from setup\\native (cmake --build out\\fm4 --target fm4native)")
        import ctypes as C
        try:
            native.fm4cars_version.restype = C.c_int
            native.fm4cars_version.argtypes = []
            v = native.fm4cars_version()
        except AttributeError:
            raise RuntimeError(f"{path} has no car functions (fm4cars_version): rebuild it from setup\\native")
        if v != VERSION:
            raise RuntimeError(f"{path} is car interface {v}, these scripts need {VERSION}: rebuild it from setup\\native")
        _bind(native, C)
        _lib = native
    return _lib or None


def _bind(L, C):
    """argtypes / restypes of every car function (fm4cars.c)."""
    kinds = {"p": C.c_void_p, "i": C.c_int64, "d": C.c_double, "v": None, "s": C.c_char_p}
    for name, spec in BINDINGS:
        ret, _, args = spec.partition(":")
        f = getattr(L, name)
        f.restype = kinds[ret]
        f.argtypes = [kinds[a] for a in args]


# name, "<return>:<arguments>" in kinds p pointer, i int64, d double, v nothing; an int64 result < 0 means declined
# (the caller runs its Python)
BINDINGS = (
    ("fm4cars_fm3_decode", "i:piiippppppp"),
    ("fm4cars_uv_tangents", "i:ppipppppipp"),
    ("fm4cars_fm3_encode", "i:ipppppppiippdddp"),
    ("fm4cars_body_points", "i:piipppppipddp"),
    ("fm4cars_body_extents", "i:pidp"),
    ("fm4cars_wall_profile", "i:pipippp"),
    ("fm4cars_grid_new", "i:pid"),
    ("fm4cars_grid_free", "v:i"),
    ("fm4cars_grid_nearest", "d:idddd"),
    ("fm4cars_widen_vertices", "i:pipp"),
    ("fm4cars_pi_fit", "i:ppidippp"),
    ("fm4cars_vgrid_new", "i:ppid"),
    ("fm4cars_vgrid_median", "d:iddddp"),
    ("fm4cars_dent_synth", "i:piipdpip"),
    ("fm4cars_dent_copy", "i:piipdpiipdpp"),
    ("fm4cars_dent_box", "i:piipdp"),
    ("fm4cars_dark_block", "i:piiip"),
    ("fm4carfiles_sibling_models", "i:sssssspppipi"),
    ("fm4carfiles_free", "v:p"),
)


def sibling_models(media, disc_zip, index, disc2, downloads, store):
    """dentsynth.sibling_models_py through fm4native when the library is in use (the lookup, the package and zip
    reading, all in C), else the Python: (status, [three model bytes] or None, where, why)."""
    L = lib()
    import dentsynth
    if L is None:
        return dentsynth.sibling_models_py(media, disc_zip, index, disc2, downloads, store)
    import ctypes as C
    outs = (C.c_void_p * 3)()
    lens = (C.c_int64 * 3)()
    where = C.create_string_buffer(512)
    err = C.create_string_buffer(1024)
    enc = [str(x or "").encode("utf-8") for x in (media, disc_zip, index, disc2, downloads, store)]
    vp = C.c_void_p
    st = L.fm4carfiles_sibling_models(*enc, C.cast(outs, vp), C.cast(lens, vp), C.cast(where, vp), 512, C.cast(err, vp),
                                      1024)
    models = [C.string_at(outs[k], lens[k]) for k in range(3)] if st > 0 else None
    for k in range(3):
        if outs[k]:
            L.fm4carfiles_free(outs[k])
    return int(st), models, where.value.decode("utf-8", "replace"), err.value.decode("utf-8", "replace")


def dark_block(px, w, h, dark, py_fn):
    """(x, y) of hzcar's dark clear 4 x 4 block through fm4native when the library is in use, else py_fn(); None when
    there is none."""
    L = lib()
    if L is None:
        return py_fn()
    import ctypes as C
    xy = (C.c_int64 * 2)()
    return (xy[0], xy[1]) if L.fm4cars_dark_block(ro(px), w, h, dark, xy) else None


def dent_box(data, stride, count, off, hm, box):
    """dentsynth.pool_box through fm4native when the library is in use, else the Python."""
    L = lib()
    import dentsynth
    if L is None:
        return dentsynth.pool_box(data, stride, count, off, hm, box)
    import ctypes as C
    b = (C.c_double * 6)(*box)
    if count:
        L.fm4cars_dent_box(ro(data), stride, count, (C.c_double * 3)(*off), hm, b)
    box[:] = list(b)
    return count


def dent_words(data, stride, count, off, hm, frame, seed):
    """dentsynth.pool_words through fm4native when the library is in use, else the Python."""
    L = lib()
    import dentsynth
    if L is None:
        return dentsynth.pool_words(data, stride, count, off, hm, frame, seed)
    import ctypes as C
    out = bytearray(4 * count)
    if count:
        o = (C.c_double * 3)(*off)
        f = (C.c_double * 7)(*frame)
        if L.fm4cars_dent_synth(ro(data), stride, count, o, hm, f, seed, rw(out)) != count:
            raise RuntimeError("fm4cars_dent_synth failed")
    return bytes(out)


def copy_words(data, stride, count, off, hm, ref, words):
    """dentsynth.copy_words through fm4native when the library is in use, else the Python."""
    L = lib()
    import dentsynth
    if L is None:
        return dentsynth.copy_words(data, stride, count, off, hm, ref, words)
    import ctypes as C
    rdata, rstride, rcount, roff, rhm, rwords = ref
    out = bytearray(words)
    n = L.fm4cars_dent_copy(ro(data), stride, count, (C.c_double * 3)(*off), hm, ro(rdata), rstride, rcount,
                            (C.c_double * 3)(*roff), rhm, ro(rwords), rw(out)) if count else 0
    if n < 0:
        raise RuntimeError("fm4cars_dent_copy: out of memory")
    return bytes(out), n


def setup():
    """At a converter's start: the library checked (lib() raises when a wanted one fails) and the C texture tiling of
    xds switched on with it. Returns the bound library or None."""
    global _ready
    L = lib()
    if not _ready:
        _ready = True
        if L is not None:
            import xds
            import track_native
            if xds.use_native(True) is None:
                raise RuntimeError("the car converters need fm4native's texture tiling: "
                                   + (track_native._why or "track functions missing"))
    return L


def ro(b):
    """A read-only buffer argument without a copy (bytes as they are, a bytearray / memoryview by its buffer)."""
    import ctypes
    if isinstance(b, bytes):
        return b
    if isinstance(b, bytearray):
        return (ctypes.c_char * len(b)).from_buffer(b) if len(b) else b""
    return bytes(b)


def rw(b):
    import ctypes
    return (ctypes.c_char * len(b)).from_buffer(b)


def selftest(rounds=200):
    """Random inputs through the C and the Python of the functions that take plain values (the model loops are proven
    on every port's bytes instead): kitfix's distance grid and local median, hzcar's extents and wall profile,
    carbin.widen_vertices, hzcar_db's PI fit arithmetic, dentsynth's words on random pools."""
    global _lib
    import random
    L = lib()
    if L is None:
        raise SystemExit(f"car_native selftest: no library ({_why}): set FM4_NATIVE_LIB")
    import carbin
    import hzcar
    import kitfix
    rnd = random.Random(408)
    bad = 0

    def both(fn):
        global _lib
        c = fn()
        _lib = False
        try:
            p = fn()
        finally:
            _lib = L
        return c, p
    for r in range(rounds):
        n = rnd.randint(1, 400)
        P = [(round(rnd.uniform(-2, 2), rnd.randint(1, 6)), round(rnd.uniform(-0.5, 1.5), rnd.randint(1, 6)),
              round(rnd.uniform(-2.5, 2.5), rnd.randint(1, 6))) for _ in range(n)]
        P += P[:rnd.randint(0, 5)]                      # repeated points (the hull's set)
        cell = rnd.choice((0.05, 0.1, 0.3))
        qs = [(rnd.uniform(-2, 2), rnd.uniform(-0.5, 1.5), rnd.uniform(-2.5, 2.5)) for _ in range(20)]
        c, p = both(lambda: [kitfix._nearest(kitfix._grid(P, cell), cell, q, 2 * cell) for q in qs])
        bad += c != p
        c, p = both(lambda: (hzcar.body_extents(P), hzcar.wall_profile(P)))
        bad += c != p
        data = bytes(rnd.getrandbits(8) for _ in range(28 * 8))
        c, p = both(lambda: carbin.widen_vertices(data, 8))
        bad += c != p
        nv = rnd.randint(1, 300)
        pool = bytes(rnd.getrandbits(8) for _ in range(32 * nv))
        off = (rnd.uniform(-1, 1), rnd.uniform(-0.2, 1.2), rnd.uniform(-2, 2))
        hm = rnd.uniform(0.05, 3.0)
        fr = (rnd.uniform(-0.1, 0.1), rnd.uniform(0.3, 0.8), rnd.uniform(-0.2, 0.2), rnd.uniform(0.8, 1.1),
              rnd.uniform(0.5, 0.9), rnd.uniform(1.8, 2.8), rnd.uniform(-0.1, 0.2))
        seed = rnd.getrandbits(32)
        c, p = both(lambda: dent_words(pool, 32, nv, off, hm, fr, seed))
        bad += c != p
        rn = rnd.randint(1, 200)                        # a reference pool sharing some of the vertices, some twice
        rpool = b"".join(pool[32 * rnd.randrange(nv):][:32] if rnd.random() < 0.6 else
                         bytes(rnd.getrandbits(8) for _ in range(32)) for _ in range(rn))
        ref = (rpool, 32, rn, off, hm, bytes(rnd.getrandbits(8) for _ in range(4 * rn)))
        made = p
        c, p = both(lambda: copy_words(pool, 32, nv, off, hm, ref, made))
        bad += c != p
        start = [rnd.uniform(-1, 0), rnd.uniform(-1, 0), rnd.uniform(-1, 0), rnd.uniform(0, 1), rnd.uniform(0, 1),
                 rnd.uniform(0, 1)]

        def box_of():
            b = list(start)
            dent_box(pool, 32, nv, off, hm, b)
            return b
        c, p = both(box_of)
        bad += c != p
        iw, ih = rnd.choice((8, 16, 32)), rnd.choice((8, 16, 32))
        img = bytes(0 if rnd.random() < 0.97 else rnd.choice((10, 30, 200)) for _ in range(4 * iw * ih))
        c, p = both(lambda: dark_block(img, iw, ih, 24, lambda: hzcar.dark_block_py(img, iw, ih, 24)))
        bad += c != p
        pairs = [(v, rnd.uniform(-1, 1)) for v in P[:30]]
        vg = kitfix._NativeValueGrid(L, pairs, 0.3)
        for q in qs:
            ref = sorted(cc for pp, cc in pairs if sum((q[k] - pp[k]) ** 2 for k in range(3)) < 0.3 ** 2
                         and all(abs(int(q[k] // 0.3) - int(pp[k] // 0.3)) <= 1 for k in range(3)))
            want = ref[len(ref) // 2] if ref else None
            bad += vg.median(q, 0.3 ** 2) != want
    bad += _selftest_sibling_files(rnd, both)
    print(f"car_native selftest: interface {VERSION}, {rounds} rounds, {bad} differences")
    return 1 if bad else 0


def _selftest_sibling_files(rnd, both):
    """sibling_models on made-up FM4 files in a temporary folder: a disc zip, a store zip the index names, an index that
    names nothing, a broken index, a zip lacking a model and one with a deflated entry (the real packages and the
    disc are proven on the ports); the C against the Python, status and bytes."""
    import json
    import tempfile
    import zipfile
    bad = 0
    with tempfile.TemporaryDirectory() as td:
        t = Path(td)
        media, low = "TST_Car_01", "tst_car_01"
        names = [f"{low}_lod0.carbin", f"{low}.carbin", f"{low}_cockpit.carbin"]
        blobs = [bytes(rnd.getrandbits(8) for _ in range(rnd.randint(1, 5000))) for _ in names]

        def make(path, prefix, which, method=zipfile.ZIP_STORED, extra=()):
            path.parent.mkdir(parents=True, exist_ok=True)
            with zipfile.ZipFile(path, "w", method) as z:
                for n, b in extra:
                    z.writestr(n, b)
                for k in which:
                    z.writestr(prefix + names[k].upper() if k == 1 else prefix + names[k], blobs[k])
        make(t / "disc" / f"{media}.zip", "", (0, 1, 2), extra=[("other.xds", b"x"), (names[0], b"dup")])
        make(t / "store" / "PKG" / "Media" / "DLCZips" / "c_pri_65.zip", f"media/cars/{low}/", (0, 1, 2))
        make(t / "store" / "PKG2" / "a.zip", f"media/cars/{low}/", (0, 2))
        make(t / "store" / "PKG3" / "a.zip", f"media/cars/{low}/", (0, 1, 2), zipfile.ZIP_DEFLATED)
        idx = {"cars": {low: {"package": "PKG", "zip": "Media/DLCZips/c_pri_65.zip", "display": "Test Pack"}}}
        variants = [("PKG", "Media/DLCZips/c_pri_65.zip"), ("PKG2", "a.zip"), ("PKG3", "a.zip"), ("NONE", "a.zip")]
        cases = [(str(t / "disc" / f"{media}.zip"), json.dumps(idx))]
        for pkg, zp in variants:
            cases.append((str(t / "nodisc.zip"), json.dumps({"cars": {low: {"package": pkg, "zip": zp}}})))
        cases += [(str(t / "nodisc.zip"), "{\"cars\": {}}"), (str(t / "nodisc.zip"), "{broken")]
        for k, (disc, text) in enumerate(cases):
            ip = t / f"index{k}.json"
            ip.write_text(text, encoding="utf-8")
            c, p = both(lambda: sibling_models(media, disc, str(ip), str(t / "d2"), str(t / "dl"), str(t / "store")))
            bad += (c[0], c[1]) != (p[0], p[1])
    return bad


if __name__ == "__main__":
    if len(sys.argv) >= 2 and sys.argv[1] == "selftest":
        sys.path.insert(0, str(HERE))
        sys.exit(selftest(int(sys.argv[2]) if len(sys.argv) > 2 else 200))
    print(__doc__)
