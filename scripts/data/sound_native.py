"""FM2023's engine sounds' C (setup\\native\\fm4sound.c, in the fm4native library): ctypes bindings for
fm23sound.py.

decode(): FMOD's Vorbis to 16-bit PCM (libvorbis 1.3.7 in the library). It has no Python twin, so the FM2023 sounds
need the library: FM4_NATIVE_LIB, else beside fzip.py (FM4ever Setup), else the dev tree's setup build
(out\\fm4\\setup). FM4_NATIVE_PURE does not turn it off.

fadpcm(): FMOD's FADPCM (an FM7 `media` folder's car banks) to 16-bit PCM; fm23sound.py's _py_fadpcm is its
Python twin (the same bytes), so it behaves like the loops below.

The generator's loops (render, biquad, add_scaled, seamless, sumsq, limit, to16, pcm): each returns None when the
library is not there, FM4_NATIVE_PURE / FM4_SOUND_PURE is set, or it declines the input; fm23sound.py then runs its
own Python, which stays the reference: the C gives the same bytes. FM4_SOUND_CHECK=1 runs both and raises on any
difference (fm23sound.py).

    python sound_native.py selftest [rounds]    random inputs through every loop, the C against fm23sound.py's Python
"""
import array
import ctypes as C
import os
import sys
from pathlib import Path

VERSION = 1
HERE = Path(__file__).resolve().parent
PURE = bool(os.environ.get("FM4_NATIVE_PURE") or os.environ.get("FM4_SOUND_PURE"))
_lib = None
why = ""


def _path():
    import fzip
    for p in (os.environ.get("FM4_NATIVE_LIB"), HERE / fzip.NATIVE_NAME,
              HERE.parents[1] / "out" / "fm4" / "setup" / fzip.NATIVE_NAME):
        if p and Path(p).is_file():
            return str(p)
    return None


def lib():
    """The bound library (decoder and loops), or None (`why` says why)."""
    global _lib, why
    if _lib is None:
        _lib = False
        path = _path()
        if path is None:
            why = "setup's C library (fm4native) is not there"
            return None
        try:
            L = C.CDLL(path)
            L.fm4sound_version.restype = C.c_int
            L.fm4sound_version.argtypes = []
        except (OSError, AttributeError):
            why = f"{path}: no FM2023 sound decoder in it"
            return None
        if L.fm4sound_version() != VERSION:
            why = f"{path}: another version of the sound decoder"
            return None
        p, sz, i, i64, d = C.c_void_p, C.c_size_t, C.c_int, C.c_int64, C.c_double
        for name, res, args in (("fm4sound_selftest", i, [p]),
                                ("fm4sound_vorbis_decode", i64, [p, sz, p, sz, i, i, i64, p]),
                                ("fm4sound_pcm", i, [p, i64, i, p]),
                                ("fm4sound_sumsq", d, [p, i64, i64]),
                                ("fm4sound_render", i, [p, i64, d, i64, d, p]),
                                ("fm4sound_biquad", i, [p, i64, p, p]),
                                ("fm4sound_add_scaled", i, [p, p, i64, d]),
                                ("fm4sound_seamless", i, [p, i64, i64, p, p, p]),
                                ("fm4sound_limit", i, [p, i64, d, d, i, i, p, p]),
                                ("fm4sound_to16", i, [p, i64, d, i, p])):
            f = getattr(L, name)
            f.restype, f.argtypes = res, args
        # FADPCM (an FM7 `media` folder's banks): libraries built before it lack the symbol; fadpcm() then gives
        # None and fm23sound.py runs its Python twin
        try:
            L.fm4sound_fadpcm_decode.restype = i64
            L.fm4sound_fadpcm_decode.argtypes = [p, sz, i, i64, p]
        except AttributeError:
            pass
        h = C.c_uint64()
        if L.fm4sound_selftest(C.byref(h)) != 0:
            why = f"the decoder's tables differ on this computer (hash {h.value:016x})"
            return None
        _lib = L
    return _lib or None


def loops():
    """The library for the generator's loops, or None (Python)."""
    return None if PURE else lib()


def _ptr(a):
    """The address of an array's buffer (an empty one: a valid dummy)."""
    return a.buffer_info()[0] if len(a) else C.addressof(_DUMMY)


_DUMMY = C.c_double(0.0)


def doubles(x):
    return x if isinstance(x, array.array) and x.typecode == "d" else array.array("d", x)


def decode(data, setup, channels, rate, frames):
    """FMOD Vorbis packets (one FSB5 sample's data) -> array('h') of frames x channels, interleaved; raises
    RuntimeError."""
    L = lib()
    if L is None:
        raise RuntimeError(why)
    out = array.array("h", bytes(2 * frames * channels))
    got = L.fm4sound_vorbis_decode(data, len(data), setup, len(setup), channels, rate, frames,
                                   out.buffer_info()[0] if frames else None)
    if got < 0:
        raise RuntimeError({-1: "bad arguments", -2: "a Vorbis header was refused", -3: "the tables' self-test failed",
                            -4: "out of memory", -5: "a Vorbis floor type the decoder does not take"}.get(got, str(got)))
    if got < frames:
        raise RuntimeError(f"decoded {got} of {frames} frames")
    return out


def fadpcm(data, channels, frames):
    """FMOD FADPCM (one FSB5 sample's data) -> array('h') of frames x channels, interleaved, or None (no library, a
    library without it, FM4_NATIVE_PURE / FM4_SOUND_PURE, or data it declines: fm23sound.py's Python then decodes)."""
    L = loops()
    if L is None or not hasattr(L, "fm4sound_fadpcm_decode") or L.fm4sound_fadpcm_decode.argtypes is None:
        return None
    out = array.array("h", bytes(2 * frames * channels))
    got = L.fm4sound_fadpcm_decode(bytes(data), len(data), channels, frames, out.buffer_info()[0] if frames else None)
    return out if got == frames else None


def pcm(a, channels):
    L = loops()
    if L is None:
        return None
    frames = len(a) // channels
    out = array.array("d", bytes(8 * frames))
    if L.fm4sound_pcm(a.buffer_info()[0] if len(a) else None, frames, channels, _ptr(out)):
        return None
    return out


def sumsq(x, step):
    """sum(s * s for s in x[::step]) as CPython sums floats, or None."""
    L = loops()
    if L is None:
        return None
    x = doubles(x)
    return L.fm4sound_sumsq(_ptr(x), len(x), step)


def render(p, ratio, n, start):
    L = loops()
    if L is None or not len(p):
        return None
    p = doubles(p)
    out = array.array("d", bytes(8 * n))
    if L.fm4sound_render(_ptr(p), len(p), float(ratio), n, float(start), _ptr(out)):
        return None
    return out


def biquad(x, c):
    L = loops()
    if L is None:
        return None
    x, c = doubles(x), array.array("d", c)
    out = array.array("d", bytes(8 * len(x)))
    if L.fm4sound_biquad(_ptr(x), len(x), _ptr(c), _ptr(out)):
        return None
    return out


def add_scaled(acc, x, g):
    """acc[i] += g * x[i] in place (acc: array('d')); False when not done."""
    L = loops()
    if L is None or not isinstance(acc, array.array) or len(acc) != len(x):
        return False
    x = doubles(x)
    return L.fm4sound_add_scaled(_ptr(acc), _ptr(x), len(acc), float(g)) == 0


def seamless(x, length, sinw, cosw):
    L = loops()
    if L is None:
        return None
    x, sinw, cosw = doubles(x), doubles(sinw), doubles(cosw)
    out = array.array("d", bytes(8 * length))
    if L.fm4sound_seamless(_ptr(x), length, len(sinw), _ptr(sinw), _ptr(cosw), _ptr(out)):
        return None
    return out


def limit(x, scale, ceiling, lookahead, release):
    """(y, worst gain, samples under 0.944, limited at all) of limit_loop over x * scale, or None."""
    L = loops()
    if L is None or not len(x):
        return None
    x = doubles(x)
    y = array.array("d", bytes(8 * len(x)))
    st = array.array("d", bytes(24))
    if L.fm4sound_limit(_ptr(x), len(x), float(scale), float(ceiling), lookahead, release, _ptr(y), _ptr(st)):
        return None
    return y, st[0], int(st[1]), bool(st[2])


def to16(x, scale, truncate):
    L = loops()
    if L is None:
        return None
    x = doubles(x)
    out = array.array("h", bytes(2 * len(x)))
    if L.fm4sound_to16(_ptr(x), len(x), float(scale), 1 if truncate else 0, out.buffer_info()[0] if len(x) else None):
        return None
    return out


# ----------------------------------------------------------------------------------------------
# selftest: random inputs, the C against fm23sound.py's Python

def selftest(rounds=20):
    import random
    os.environ["FM4_SOUND_CHECK"] = "1"
    import fm23sound as S
    if loops() is None:
        print(f"selftest: no library ({why or 'FM4_NATIVE_PURE / FM4_SOUND_PURE set'})")
        return 1
    rng = random.Random(233)
    bad = 0
    for r in range(rounds):
        n = rng.randrange(1, 5000)
        x = [rng.uniform(-1.5, 1.5) * (rng.random() < 0.95) for _ in range(n)]
        a = array.array("h", [rng.randrange(-32768, 32768) for _ in range(2 * n)])
        ch = rng.choice((1, 2))
        try:
            S._check("pcm", pcm(a[:len(a) // ch * ch], ch), S._py_pcm(a[:len(a) // ch * ch], ch))
            S._check("sumsq", sumsq(x, 4), sum(s * s for s in x[::4]))
            ratio, start = rng.uniform(0.2, 3.0), rng.randrange(0, n)
            S._check("render", render(x, ratio, 3 * n, start), S._py_render_voice(x, ratio, 3 * n, start))
            c = S._biquad(rng.choice(("lowpass", "highpass", "peak")), rng.uniform(30, 20000), rng.uniform(0.3, 3),
                          rng.uniform(-12, 12))
            S._check("biquad", biquad(x, c), S._py_filter(x, c))
            acc, g = array.array("d", x), rng.uniform(-2, 2)
            ref = [s + g * t for s, t in zip(x, x[::-1])]
            add_scaled(acc, array.array("d", x[::-1]), g)
            S._check("add_scaled", acc, ref)
            xf = rng.randrange(0, n // 2 + 1)
            S._check("seamless", S.seamless(x + x[:xf], n, xf), S._py_seamless(x + x[:xf], n, xf))
            S._check("limit", S.limit_loop([s * 3 for s in x]), S._py_limit_loop([s * 3 for s in x]))
            S._check("to16", to16(x, 1.3, False), S._py_to16(x, 1.3))
            S._check("to16t", to16(x, 1.0, True), S._py_to16_trunc(x))
            # FADPCM: random frames (every coefficient index and shift nibble), a length short of the last frame
            blocks = rng.randrange(1, 5)
            frames = rng.randrange((blocks - 1) * 256 + 1, blocks * 256 + 1)
            data = bytes(rng.randrange(256) for _ in range(blocks * ch * 0x8C + rng.randrange(0, 32)))
            got = fadpcm(data, ch, frames)
            if got is None:
                raise AssertionError("sound_native fadpcm: the library has no FADPCM decoder")
            S._check("fadpcm", got, S._py_fadpcm(data, ch, frames))
        except AssertionError as e:
            bad += 1
            print(f"round {r}: {e}")
    # a pitch ratio a bank could give that the C can't keep inside the sample: declined (the Python decides)
    x = [0.1 * k for k in range(8)]
    for ratio in (8.0, 1e9, -0.5, float("nan"), float("inf")):
        if render(x, ratio, 64, 0) is not None:
            bad += 1
            print(f"render: the ratio {ratio} was not declined")
    print(f"selftest: {rounds} rounds, {bad} differ" + ("" if bad else " (the C gives the Python's bits)"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.path.insert(0, str(HERE))
    if len(sys.argv) >= 2 and sys.argv[1] == "selftest":
        sys.exit(selftest(int(sys.argv[2]) if len(sys.argv) > 2 else 20))
    print(__doc__)
    sys.exit(2)
