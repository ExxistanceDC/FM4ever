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
VERSION = 3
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
    kinds = {"p": C.c_void_p, "i": C.c_int64, "d": C.c_double, "v": None}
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
)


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
    carbin.widen_vertices, hzcar_db's PI fit arithmetic."""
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
        pairs = [(v, rnd.uniform(-1, 1)) for v in P[:30]]
        vg = kitfix._NativeValueGrid(L, pairs, 0.3)
        for q in qs:
            ref = sorted(cc for pp, cc in pairs if sum((q[k] - pp[k]) ** 2 for k in range(3)) < 0.3 ** 2
                         and all(abs(int(q[k] // 0.3) - int(pp[k] // 0.3)) <= 1 for k in range(3)))
            want = ref[len(ref) // 2] if ref else None
            bad += vg.median(q, 0.3 ** 2) != want
    print(f"car_native selftest: interface {VERSION}, {rounds} rounds, {bad} differences")
    return 1 if bad else 0


if __name__ == "__main__":
    if len(sys.argv) >= 2 and sys.argv[1] == "selftest":
        sys.path.insert(0, str(HERE))
        sys.exit(selftest(int(sys.argv[2]) if len(sys.argv) > 2 else 200))
    print(__doc__)
