#!/usr/bin/env python3
"""FM4-style dent words made for a ported car whose source gives it little or none.

FM4 moves a damaged vertex by its per-vertex damage word (fm4-car-porting-rules.md "Damage": FMT_10_11_11, a unit
direction with y >= 0 and a signed half-length; the full offset once the lattice value reaches 1/6). FM4's own cars
point the offset toward the car's centre (median cosine 0.62 over 79 disc cars), touch about three quarters of the
outside vertices, and run deeper toward the ends (about 2.5 cm mid-car, 6-10 cm at the bumpers; the roof mostly not at
all; medians p50 2.3 cm, p90 5.9 cm). Forza Horizon's words on our ports are near zero and point anywhere (median
coverage 29 %, p50 0.6 cm), so their bodies barely dent (GitHub issue 28).

The word made here is a function of the vertex's position only (and the car's frame and seed), so a point shared by
two parts, two LODs or the cockpit file's copy of a panel gets the same offset: no cracks, no spikes. Rule:

    rz = |z - cz| / ez                    fore-aft, 0 at the middle, 1 at the frame's ends
    ry = (y - lo_y) / (2 ey)              height, 0 at the bottom
    end   = smooth(0.45, 1.0, rz)
    base  = 0.016 + 0.048 end             metres
    roof  = smooth(0.55, 0.80, ry) (1 - 0.8 end) 0.85
    n     = 0.7 noise(P, 0.34 m) + 0.3 noise(P, 0.34 / 2.1 m, seed ^ 0x5BD1E995)   value noise, 0..1
    depth = min(base (1 - roof) smooth(0.40, 0.58, n) (0.5 + n), 0.15)
    offset = depth x (centre - P) / |centre - P|

smooth is the cubic smoothstep; the noise is trilinear value noise with smoothstep weights over an integer hash of the
cell corner (hash3). The frame is the box of the `body` part's LOD0 vertices in the car's _lod0 file (frame()), the
same for all of the car's model files; seed = crc32 of the lower-case MediaName.

This is the Python reference: fm4native's fm4cars_dent_synth (setup\\native\\fm4cars.c) does the same arithmetic in the
same order and is proven byte for byte against it (car_native.py selftest; every port through).
Python floats are IEEE doubles; only + - * /, sqrt, floor and round-half-even are used. Stdlib only.

    python dentsynth.py stats <file.carbin> [<file.carbin> ...] --media <MediaName> [--frame-from <_lod0.carbin>]
"""
import math
import re
import struct
import sys
import zlib
from pathlib import Path

NO_DAMAGE = 0x000003FF          # FM4's word of a vertex that does not move (fm3conv.NO_DAMAGE)
CELL = 0.34
CELL2 = 0.34 / 2.1
SEED2 = 0x5BD1E995
CAP = 0.15
M32 = 0xFFFFFFFF


def smooth(a, b, x):
    t = (x - a) / (b - a)
    if t < 0.0:
        t = 0.0
    elif t > 1.0:
        t = 1.0
    return t * t * (3.0 - 2.0 * t)


def hash3(ix, iy, iz, seed):
    """0..1 (24 bits) of a lattice corner: the ints taken mod 2^32."""
    h = ((ix * 0x8DA6B343) & M32) ^ ((iy * 0xD8163841) & M32) ^ ((iz * 0xCB1AB31F) & M32) ^ seed
    h ^= h >> 15
    h = (h * 0x2C1B3C6D) & M32
    h ^= h >> 12
    h = (h * 0x297A2D39) & M32
    h ^= h >> 15
    return (h >> 8) / 16777216.0


def noise(x, y, z, cell, seed):
    qx, qy, qz = x / cell, y / cell, z / cell
    fx, fy, fz = math.floor(qx), math.floor(qy), math.floor(qz)
    tx, ty, tz = qx - fx, qy - fy, qz - fz
    wx = tx * tx * (3.0 - 2.0 * tx)
    wy = ty * ty * (3.0 - 2.0 * ty)
    wz = tz * tz * (3.0 - 2.0 * tz)
    ix, iy, iz = int(fx), int(fy), int(fz)
    out = 0.0
    for dx in (0, 1):
        ax = wx if dx else 1.0 - wx
        for dy in (0, 1):
            ay = wy if dy else 1.0 - wy
            for dz in (0, 1):
                az = wz if dz else 1.0 - wz
                out = out + hash3(ix + dx, iy + dy, iz + dz, seed) * ax * ay * az
    return out


def word(x, y, z, frame, seed):
    """The damage word (int) of a vertex at model-space (x, y, z). frame: (cx, cy, cz, ex, ey, ez, lo_y)."""
    cx, cy, cz, ex, ey, ez, lo_y = frame
    rz = abs(z - cz) / ez
    ry = (y - lo_y) / (2.0 * ey)
    end = smooth(0.45, 1.0, rz)
    base = 0.016 + 0.048 * end
    roof = smooth(0.55, 0.80, ry) * (1.0 - 0.8 * end) * 0.85
    n = 0.7 * noise(x, y, z, CELL, seed) + 0.3 * noise(x, y, z, CELL2, seed ^ SEED2)
    depth = base * (1.0 - roof) * smooth(0.40, 0.58, n) * (0.5 + n)
    if depth > CAP:
        depth = CAP
    dx, dy, dz = cx - x, cy - y, cz - z
    L = math.sqrt(dx * dx + dy * dy + dz * dz)
    if not L > 1e-6:
        return NO_DAMAGE
    f1 = int(round(depth / 2.0 * 1023.0))
    if f1 <= 0:
        return NO_DAMAGE
    ux, uy, uz = dx / L, dy / L, dz / L
    if uy < 0.0:                    # the shader rebuilds a y >= 0 direction: the sign goes into the length
        ux, uz, f1 = -ux, -uz, -f1
    f0 = max(-1023, min(1023, int(round(ux * 1023.0))))
    f2 = max(-511, min(511, int(round(uz * 511.0))))
    return (f0 & 0x7FF) | ((f1 & 0x7FF) << 11) | ((f2 & 0x3FF) << 22)


def pool_words(data, stride, count, off, hm, frame, seed):
    """The big-endian words (bytes, 4 a vertex) for a vertex pool: positions as hzmodelfix.read_pos decodes them."""
    out = bytearray(4 * count)
    for i in range(count):
        q = struct.unpack_from(">4h", data, i * stride)
        s = q[3] / 32767 * hm / 32767
        struct.pack_into(">I", out, 4 * i,
                         word(off[0] + q[0] * s, off[1] + q[1] * s, off[2] + q[2] * s, frame, seed))
    return bytes(out)


def seed_of(media):
    return zlib.crc32(media.lower().encode("ascii")) & M32


def pool_box(data, stride, count, off, hm, box):
    """box (lo x, y, z, hi x, y, z; a list, in place) widened by every vertex of the pool. Returns count."""
    for i in range(count):
        q = struct.unpack_from(">4h", data, i * stride)
        s = q[3] / 32767 * hm / 32767
        v = (off[0] + q[0] * s, off[1] + q[1] * s, off[2] + q[2] * s)
        for k in range(3):
            if v[k] < box[k]:
                box[k] = v[k]
            if v[k] > box[3 + k]:
                box[3 + k] = v[k]
    return count


def frame(lod0, box_fn=None):
    """(cx, cy, cz, ex, ey, ez, lo_y) of a parsed _lod0 Carbin: the box of its `body` part's LOD0 vertices (every
    flag-1 part's when it has no `body`). box_fn: pool_box or fm4native's."""
    fn = box_fn or pool_box
    parts = [p for p in lod0.model.parts if p.name == "body" and p.pool_lod0.count]
    if not parts:
        parts = [p for p in lod0.model.parts if p.flag and p.pool_lod0.count]
    if not parts:
        raise ValueError("no body part and no flag-1 part with LOD0 vertices to take the car's frame from")
    box = [math.inf] * 3 + [-math.inf] * 3
    for p in parts:
        fl = p.floats()
        off, hm = fl[0:3], math.sqrt(sum(v * v for v in fl[6:9]))
        fn(p.pool_lod0.data, p.pool_lod0.stride, p.pool_lod0.count, off, hm, box)
    lo, hi = box[0:3], box[3:6]
    c = [(lo[k] + hi[k]) / 2.0 for k in range(3)]
    e = [(hi[k] - lo[k]) / 2.0 for k in range(3)]
    if min(e) <= 0.0:
        raise ValueError("the car's frame is flat")
    return (c[0], c[1], c[2], e[0], e[1], e[2], lo[1])


def _pair_ok(pool, aux):
    return aux.count == pool.count and (pool.count == 0 or aux.stride == 4)


def dented_parts(c):
    """The parts of a parsed Carbin whose words are written: flag 1, each 4-byte pool as long as its vertex pool (an
    empty pool has stride 0)."""
    return [p for p in c.model.parts
            if p.flag and _pair_ok(p.pool_lod, p.aux_lod) and _pair_ok(p.pool_lod0, p.aux_lod0)
            and p.pool_lod.count + p.pool_lod0.count]


def _new_pool(like_version, count):
    import carbin
    p = object.__new__(carbin.Pool)
    p.version, p.count, p.stride = like_version, count, (4 if count else 0)
    p.flag = p.value = None
    p.data, p.offset = b"", 0
    return p


def add_pools(c):
    """Outside parts the source left without words (flag 0: FH2's Giulia TZ2 body and front bumper) given them, as
    FM4's own cars carry them on every body, hood, trunk, bumper, skirt, wing, exhaust, lamp and floor part: flag 1 and
    a 4-byte pool per vertex pool (filled by apply). Returns the names."""
    out = []
    for p in c.model.parts:
        if p.flag or not EXTERIOR.match(p.name) or NOT_ADDED.match(p.name) or not (p.pool_lod.count + p.pool_lod0.count):
            continue
        if p.aux_lod.count or p.aux_lod0.count:
            continue
        p.flag = 1
        p.aux_lod = _new_pool(p.pool_lod.version, p.pool_lod.count)
        p.aux_lod0 = _new_pool(p.pool_lod0.version, p.pool_lod0.count)
        out.append(p.name)
    return out


def apply(c, fr, seed, words_fn=None):
    """Every dented part's LOD0 and LOD1-5 words of a parsed Carbin replaced by the made ones (in place). words_fn:
    pool_words or fm4native's. Returns the number of vertices written."""
    fn = words_fn or pool_words
    n = 0
    for p in dented_parts(c):
        fl = p.floats()
        off, hm = fl[0:3], math.sqrt(sum(v * v for v in fl[6:9]))
        for pool, aux in ((p.pool_lod, p.aux_lod), (p.pool_lod0, p.aux_lod0)):
            if pool.count:
                aux.data = fn(pool.data, pool.stride, pool.count, off, hm, fr, seed)
                n += pool.count
    return n


def _keys(data, stride, count, off, hm):
    """Each vertex's position on a 1 mm grid (ints), decoded as pool_words does."""
    out = []
    for i in range(count):
        q = struct.unpack_from(">4h", data, i * stride)
        s = q[3] / 32767 * hm / 32767
        out.append((int(round((off[0] + q[0] * s) * 1000.0)), int(round((off[1] + q[1] * s) * 1000.0)),
                    int(round((off[2] + q[2] * s) * 1000.0))))
    return out


def copy_words(data, stride, count, off, hm, ref, words):
    """(words, n): `words` (bytes, 4 a vertex) with each vertex that sits on a vertex of the reference pool (the same
    1 mm grid point; the first such reference vertex) given that one's word. ref = (data, stride, count, off, hm,
    words) of the FM4 car's part at the same level."""
    rdata, rstride, rcount, roff, rhm, rwords = ref
    table = {}
    for j, k in enumerate(_keys(rdata, rstride, rcount, roff, rhm)):
        if k not in table:
            table[k] = j
    out = bytearray(words)
    n = 0
    for i, k in enumerate(_keys(data, stride, count, off, hm)):
        j = table.get(k)
        if j is not None:
            out[4 * i:4 * i + 4] = rwords[4 * j:4 * j + 4]
            n += 1
    return bytes(out), n


def ref_pools(c):
    """{(part name, level 0 | 1): (data, stride, count, off, hm, words)} of a parsed FM4 Carbin's worded pools."""
    out = {}
    for p in dented_parts(c):
        fl = p.floats()
        off, hm = fl[0:3], math.sqrt(sum(v * v for v in fl[6:9]))
        for level, pool, aux in ((1, p.pool_lod, p.aux_lod), (0, p.pool_lod0, p.aux_lod0)):
            if pool.count and (p.name, level) not in out:
                out[(p.name, level)] = (pool.data, pool.stride, pool.count, off, hm, aux.data)
    return out


def take_words(c, refs, fn=None):
    """FM4's own words (ref_pools of the sibling's model of the same role) on every dented part's vertices that sit on
    one of the same part and level (in place, after apply). Returns the number taken."""
    fn = fn or copy_words
    n = 0
    for p in dented_parts(c):
        fl = p.floats()
        off, hm = fl[0:3], math.sqrt(sum(v * v for v in fl[6:9]))
        for level, pool, aux in ((1, p.pool_lod, p.aux_lod), (0, p.pool_lod0, p.aux_lod0)):
            ref = refs.get((p.name, level))
            if pool.count and ref is not None:
                aux.data, k = fn(pool.data, pool.stride, pool.count, off, hm, ref, aux.data)
                n += k
    return n


def sibling_models_py(media, disc_zip, index, disc2, downloads, store):
    """The Python reference of fm4native's fm4carfiles_sibling_models: (status, [lod0, lower-LOD, cockpit
    model bytes] or None, where, why). FM4 car `media`'s three body models from FM4's disc zip, else from the package
    the FM4 package index (fm4packs.json) names: the STFS file <disc2>/<package> or <downloads>/<package> read in place,
    else Setup's content store <store>/<package>/<zip>. Status 1 disc, 2 an STFS package, 3 the store; 0 not among the
    player's files; -1 there but unreadable or lacking a model. Each model is the first entry of that name in the zip's
    directory (media/cars/<car>/ in a package's zip; '\\' read as '/', case ignored), stored or LZX only, its size and
    CRC-32 checked (fzip.FZip.read)."""
    import json
    import stfs
    from fzip import FZip, METHOD_LZX
    low = media.lower()
    want = [f"{low}_lod0.carbin", f"{low}.carbin", f"{low}_cockpit.carbin"]

    def read(z, prefix):
        got = [None, None, None]
        for info in z.zip.infolist():
            name = info.filename.replace("\\", "/").lower()
            if name.endswith("/") or not name.startswith(prefix):
                continue
            rest = name[len(prefix):]
            if rest not in want or got[want.index(rest)] is not None:
                continue
            if info.compress_type not in (0, METHOD_LZX):
                raise ValueError(f"an entry neither stored nor LZX: {name}")
            got[want.index(rest)] = z.read(info)
        if any(g is None for g in got):
            raise ValueError("a body model is missing")
        return got

    if Path(disc_zip).is_file():
        try:
            z = FZip(disc_zip)
            try:
                return 1, read(z, ""), "FM4's disc", ""
            finally:
                z.close()
        except Exception as e:                       # noqa: BLE001 - every failure is "unreadable"
            return -1, None, "FM4's disc", str(e)
    try:
        p = Path(index)
        doc = json.loads(p.read_text(encoding="utf-8")) if p.is_file() else {}
        rec = doc.get("cars", {}).get(low)
        if rec is None:
            return 0, None, "", ""
        package, zp = rec["package"], rec["zip"]
        if not isinstance(package, str) or not isinstance(zp, str):
            raise ValueError("a bad index record")
        where = rec.get("display", package)
        where = where if isinstance(where, str) else package
    except Exception as e:                           # noqa: BLE001
        return -1, None, "", f"the FM4 package index does not read: {e}"
    pk = Path(disc2) / package
    if not pk.is_file():
        pk = Path(downloads) / package
    try:
        if pk.is_file():
            s = stfs.Stfs(pk)
            try:
                i = next((i for i, e in enumerate(s.entries) if not e["dir"] and s.path_of(i) == zp), None)
                if i is None:
                    raise ValueError(f"the package lacks its zip {zp}")
                z = FZip(s.open_entry(i))
                return 2, read(z, f"media/cars/{low}/"), where, ""
            finally:
                s.f.close()
        if store:
            sz = Path(store) / package / Path(*zp.split("/"))
            if not sz.is_file():
                return 0, None, where, ""
            z = FZip(sz)
            try:
                return 3, read(z, f"media/cars/{low}/"), where, ""
            finally:
                z.close()
        return 0, None, where, ""
    except Exception as e:                           # noqa: BLE001
        return -1, None, where, str(e)


def decode(w):
    """(dx, dy, dz) of a word, as fm23car.decode_damage_word."""
    def sn(v, bits):
        v = v - (1 << bits) if v & (1 << (bits - 1)) else v
        return max(-1.0, v / ((1 << (bits - 1)) - 1))
    f0, f1, f2 = sn(w & 0x7FF, 11), sn((w >> 11) & 0x7FF, 11), sn((w >> 22) & 0x3FF, 10)
    y = math.sqrt(abs(1.0 - f0 * f0 - f2 * f2))
    return (2 * f1 * f0, 2 * f1 * y, 2 * f1 * f2)


EXTERIOR = re.compile(r"^(body|hood|trunk|bumper|skirt|wing(?!a_)|exhaust|headlight|taillight|"
                      r"glass[lr](tl|hl)|lexan[lr](tl|hl)|undercarriage)", re.I)
NOT_ADDED = re.compile(r"wingmirror|trunkliner", re.I)      # names the pattern takes that are not panels (FH2 F&F)


def stats(c):
    """coverage, p50, p90, max (metres) over the exterior flag-1 parts' LOD0 words."""
    m = []
    for p in dented_parts(c):
        if not EXTERIOR.match(p.name):
            continue
        for i in range(p.aux_lod0.count if p.aux_lod0.stride == 4 else 0):
            d = decode(struct.unpack_from(">I", p.aux_lod0.data, 4 * i)[0])
            m.append(math.sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]))
    dent = sorted(v for v in m if v > 1e-4)
    if not dent:
        return 0.0, 0.0, 0.0, 0.0
    return len(dent) / len(m), dent[len(dent) // 2], dent[int(0.9 * (len(dent) - 1))], dent[-1]


def main():
    import argparse
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import carbin
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("stats", help="the files' words today and as made here")
    s.add_argument("files", nargs="+")
    s.add_argument("--media", required=True)
    s.add_argument("--frame-from", help="the car's _lod0.carbin (default: the first file)")
    a = ap.parse_args()
    fr = frame(carbin.Carbin.parse(Path(a.frame_from or a.files[0]).read_bytes()))
    for f in a.files:
        c = carbin.Carbin.parse(Path(f).read_bytes())
        before = stats(c)
        apply(c, fr, seed_of(a.media))
        after = stats(c)
        print(f"{Path(f).name}: today " + " ".join(f"{v:.3f}" for v in before) + "; made " +
              " ".join(f"{v:.3f}" for v in after) + "  (coverage, p50, p90, max m)")


if __name__ == "__main__":
    main()
