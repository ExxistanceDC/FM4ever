#!/usr/bin/env python3
"""Walk Forza Motorsport 3 car models (.carbin, model version 0xD) and compare with FM4.

    python fm3carbin.py info <file.carbin> [--parts]     walk an FM3 file to its trailer, statistics
    python fm3carbin.py walk <dir|zip> [...]              walk every .carbin (zips: Forza LZX zips)
    python fm3carbin.py pair <fm3 file> <fm4 file>        same car in both games: parts side by side
    python fm3carbin.py materials <dir|zip> [...] [--fm4 names.txt]
                                                         material names, and those FM4 never uses

The reader of the FM3 revision; fm3conv.py converts it to FM4's (field meanings and the mapping
are documented there, sections 3.4 and "Model converter"). Our own analysis of the files of
cars both games ship (AUD_R8V10_10 first); FM4's grammar is carbin.py's. The FM3 revision,
walked end to end on all 1,039 model files of the extracted cars (big-endian like FM4):

  file          u32 type, then a head: body files (<name>.carbin, _lod0, _cockpit) type 1 with a
                0x104-byte head (the type and four 0x40 slots; FM4: type 2, 0x154 bytes), brake
                files (_caliper*, _rotor*) type 1 with a 4-byte head (as FM4), wheel files type 2
                with a 0x18-byte head (FM4: type 3, 0x48). find_model() locates the model.
  model         u32 version 0xD (FM4 0x10), u32 0xB (FM4 0x10), u32 1, u32 n1, u32, n1 x 0x8C,
                a 0x1A8-byte block (FM4 0x340; FM4's first 0x100 bytes are FM3's), u32 k,
                2k u32-counted lists, u32, u32 part count, parts, 24-byte trailer (as FM4)
  part          u32 version 2 (FM4 5), 9 floats, 28 bytes, u32 n + n x 16, 4 bytes, u32 m + m x 2,
                8 bytes (FM4 12), u8-length name, LOD1-5 pool, u32 1, u32 count + subsections,
                LOD0 pool -- and nothing more (FM4 adds u32 1, u8 flag, two per-vertex pools)
  subsection    u32 2 (FM4 3), u8, u32 (FM4: 8 floats UV transform + 36 bytes), u32-length material,
                i32 LOD, u32 primitive, 24 bytes, 8 floats, index buffer (v3, as FM4), 4 bytes
  pool          u32 version 2, u32 count, u32 stride (as FM4). Strides: body 40, brake 16, wheel 44.
  vertex        position 4 x FLOAT16 (x, y, z: unit direction, w: length; local = xyz * w), UV0
                2 x FLOAT16, then on body files UV1 2 x FLOAT16; unit vectors packed 11:11:10
                (signed, x in the low bits): the normal at byte 12 (brakes, wheels) / 16 (bodies),
                the tangent at 36 (bodies); bodies: 20-27 the per-vertex SH (FM4's "unknown" field),
                28 the damage word (FM4's per-vertex pool), 32 unknown; wheels: 16-23 the SH, 24
                mostly 000003ff, then 0, 1.0f, 000003ff, 0

Stdlib only; uses carbin.py's reader classes. Never writes model files.
"""
import argparse
import struct
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import carbin  # noqa: E402
from carbin import CarbinError, Reader, IndexBuffer  # noqa: E402

FM3_MODEL_VERSION = 0xD
FM3_BLOCK = 0x1A8


class Pool:
    __slots__ = ("version", "count", "stride", "data", "offset")

    @classmethod
    def read(cls, r, what):
        p = cls()
        p.offset = r.p
        p.version = r.u32(what + " version")
        if p.version != 2:
            raise CarbinError(f"{what}: pool version {p.version} at {p.offset:#x}")
        p.count = r.u32(what + " count")
        p.stride = r.u32(what + " stride")
        if p.count * p.stride > 64 * 1024 * 1024:
            raise CarbinError(f"{what}: implausible pool {p.count} x {p.stride} at {p.offset:#x}")
        p.data = r.raw(p.count * p.stride, what + " data")
        return p


class Subsection:
    __slots__ = ("version", "flag", "x", "material", "lod", "prim", "raw24", "raw32", "ib", "tail4", "offset")

    @classmethod
    def read(cls, r, what):
        s = cls()
        s.offset = r.p
        s.version = r.u32(what + " version")
        if s.version != 2:
            raise CarbinError(f"{what}: subsection version {s.version} at {s.offset:#x}")
        s.flag = r.u8(what)
        s.x = r.u32(what)
        n = r.u32(what + " material length")
        if n > 256:
            raise CarbinError(f"{what}: material name length {n} at {r.p - 4:#x}")
        s.material = r.raw(n, what + " material").decode("ascii")
        s.lod = r.i32(what + " lod")
        s.prim = r.u32(what + " primitive")
        s.raw24 = r.raw(24, what)
        s.raw32 = r.raw(32, what)
        s.ib = IndexBuffer.read(r, what + " index buffer")
        s.tail4 = r.raw(4, what)
        return s


class Part:
    __slots__ = ("version", "xform", "raw28", "recs16", "raw4", "recs2", "raw8", "name", "pool_lod", "one",
                 "subs", "pool_lod0", "one2", "flag", "aux_lod", "aux_lod0", "offset")

    @classmethod
    def read(cls, r, index):
        p = cls()
        p.offset = r.p
        what = f"part {index} at {p.offset:#x}"
        p.version = r.u32(what)
        if p.version != 2:
            raise CarbinError(f"{what}: part version {p.version}, expected 2")
        p.xform = struct.unpack(">9f", r.raw(36, what))
        p.raw28 = r.raw(28, what)
        n16 = r.u32(what)
        if n16 > 100000:
            raise CarbinError(f"{what}: 16-byte record count {n16}")
        p.recs16 = r.raw(16 * n16, what)
        p.raw4 = r.raw(4, what)
        m2 = r.u32(what)
        if m2 > 1000000:
            raise CarbinError(f"{what}: 2-byte record count {m2}")
        p.recs2 = r.raw(2 * m2, what)
        p.raw8 = r.raw(8, what)
        n = r.u8(what + " name length")
        p.name = r.raw(n, what + " name").decode("ascii")
        what = f"part {p.name!r} at {p.offset:#x}"
        p.pool_lod = Pool.read(r, what + " LOD1-5 pool")
        p.one = r.u32(what)
        ns = r.u32(what + " subsection count")
        if ns > 10000:
            raise CarbinError(f"{what}: subsection count {ns}")
        p.subs = [Subsection.read(r, f"{what} subsection {i}") for i in range(ns)]
        p.pool_lod0 = Pool.read(r, what + " LOD0 pool")
        # FM4 continues with u32 1, u8 flag and two per-vertex pools; FM3 parts end here.
        p.one2 = p.flag = p.aux_lod = p.aux_lod0 = None
        return p


class Model:
    __slots__ = ("version", "a", "b", "n1", "c", "recs8c", "block", "lists", "d", "parts", "trailer", "offset")

    @classmethod
    def read(cls, r):
        m = cls()
        m.offset = r.p
        m.version = r.u32("model version")
        if m.version != FM3_MODEL_VERSION:
            raise CarbinError(f"model version {m.version:#x} at {m.offset:#x} (FM3 is 0xd)")
        m.a, m.b, m.n1, m.c = (r.u32("model") for _ in range(4))
        if m.n1 > 1000:
            raise CarbinError(f"model: {m.n1} 0x8C records")
        m.recs8c = r.raw(0x8C * m.n1, "model records")
        m.block = r.raw(FM3_BLOCK, "model block")
        k = r.u32("LOD list count")
        if k > 64:
            raise CarbinError(f"model: LOD list count {k} at {r.p - 4:#x}")
        m.lists = []
        for _ in range(2 * k):
            n = r.u32("LOD list length")
            if n > 100000:
                raise CarbinError(f"model: LOD list length {n} at {r.p - 4:#x}")
            m.lists.append(list(struct.unpack(f">{n}I", r.raw(4 * n, "LOD list"))))
        m.d = r.u32("model")
        nparts = r.u32("part count")
        if nparts > 10000:
            raise CarbinError(f"model: part count {nparts}")
        m.parts = [Part.read(r, i) for i in range(nparts)]
        m.trailer = r.raw(carbin.TRAILER, "trailer")
        return m


def find_model(data):
    """Offset of the model: the first dword 0xD followed by 0xB and 1 (4, 0x18 or 0x104 seen)."""
    for o in (4, 0x18, 0x104):
        if len(data) >= o + 12 and struct.unpack_from(">III", data, o) == (FM3_MODEL_VERSION, 0xB, 1):
            return o
    for o in range(4, min(len(data) - 12, 0x2000), 4):
        if struct.unpack_from(">III", data, o) == (FM3_MODEL_VERSION, 0xB, 1):
            return o
    raise CarbinError("no FM3 model header (0xD, 0xB, 1) in the first 8 KB")


class Fm3Carbin:
    @classmethod
    def parse(cls, data):
        c = cls()
        c.size = len(data)
        c.type = struct.unpack_from(">I", data, 0)[0]
        c.head_len = find_model(data)
        c.head = data[:c.head_len]
        r = Reader(data, c.head_len)
        c.model = Model.read(r)
        if r.p != len(data):
            raise CarbinError(f"{len(data) - r.p} bytes left after the trailer at {r.p:#x}")
        return c


def stats(m):
    st = Counter()
    for p in m.parts:
        st["parts"] += 1
        st["subsections"] += len(p.subs)
        st["vertices LOD1-5"] += p.pool_lod.count
        st["vertices LOD0"] += p.pool_lod0.count
        for pool in (p.pool_lod, p.pool_lod0):
            if pool.count:
                st[f"stride {pool.stride}"] += 1
        for s in p.subs:
            st[f"index size {s.ib.size}"] += 1
            st[f"prim {s.prim}"] += 1
            st[f"sub.x {s.x}"] += 1
    return st


def cmd_info(args):
    data = Path(args.file).read_bytes()
    c = Fm3Carbin.parse(data)
    m = c.model
    print(f"== {args.file}")
    print(f"  type {c.type}, head {c.head_len:#x} bytes, model at {c.head_len:#x}: version {m.version:#x}, "
          f"{m.a:#x}, {m.b}, n1 {m.n1}, {m.c}; k {len(m.lists) // 2} (lists {[len(x) for x in m.lists]}), "
          f"d {m.d}, parts {len(m.parts)}")
    st = stats(m)
    print("  " + ", ".join(f"{k} {v}" for k, v in sorted(st.items())))
    if args.parts:
        for p in m.parts:
            mats = ", ".join(f"L{s.lod}:{s.material}" for s in p.subs)
            print(f"    {p.name:24} v {p.pool_lod.count:6} v0 {p.pool_lod0.count:6} stride "
                  f"{p.pool_lod0.stride or p.pool_lod.stride:3}  {mats}")


def iter_carbins(paths):
    import fzip
    for p in map(Path, paths):
        if p.suffix.lower() == ".zip":
            z = fzip.FZip(p)
            for info in z.infos(["*.carbin"]):
                yield f"{p.name}:{info.filename}", z.read(info)
            z.close()
        elif p.is_dir():
            for f in sorted(p.rglob("*.carbin")):
                yield str(f), f.read_bytes()
        else:
            yield str(p), p.read_bytes()


def cmd_walk(args):
    ok = bad = 0
    heads = Counter()
    strides = Counter()
    for label, data in iter_carbins(args.paths):
        try:
            c = Fm3Carbin.parse(data)
            ok += 1
            heads[(c.type, c.head_len)] += 1
            for k, v in stats(c.model).items():
                if "stride" in k:
                    strides[k] += v
        except CarbinError as e:
            bad += 1
            print(f"FAIL {label}: {e}")
    print(f"{ok} walked to the trailer, {bad} failed; (type, head length): {dict(heads)}; {dict(strides)}")
    return 1 if bad else 0


def cmd_materials(args):
    """Material names of FM3 models; with --fm4 <names.txt> (one name per line, e.g. from
    carbin.py fm4names) also the ones FM4's models never use."""
    use = Counter()
    for label, data in iter_carbins(args.paths):
        for p in Fm3Carbin.parse(data).model.parts:
            for s in p.subs:
                use[s.material] += 1
    known = None
    if args.fm4:
        known = {ln.split()[0].lower() for ln in Path(args.fm4).read_text(encoding="utf-8").splitlines()
                 if ln.strip() and not ln.startswith("#")}
    for m, n in use.most_common():
        mark = "" if known is None or m.lower() in known else "   NOT IN FM4"
        print(f"{n:7}  {m}{mark}")
    if known is not None:
        unk = [m for m in use if m.lower() not in known]
        print(f"{len(use)} materials, {len(unk)} not used by FM4's models "
              f"({sum(use[m] for m in unk)} of {sum(use.values())} subsections)")


def cmd_pair(args):
    a = Fm3Carbin.parse(Path(args.fm3).read_bytes())
    b = carbin.Carbin.parse(Path(args.fm4).read_bytes())
    pa = {p.name.lower(): p for p in a.model.parts}
    pb = {p.name.lower(): p for p in b.model.parts}
    print(f"FM3 parts {len(pa)}, FM4 parts {len(pb)}, shared {len(set(pa) & set(pb))}")
    print(f"  FM3 only: {sorted(set(pa) - set(pb))}")
    print(f"  FM4 only: {sorted(set(pb) - set(pa))}")
    print(f"  {'part':24} {'FM3 v / v0 / subs':>20} {'FM4 v / v0 / subs':>20}  FM4 floats vs FM3")
    for n in sorted(set(pa) & set(pb)):
        x, y = pa[n], pb[n]
        fy = y.floats()
        same = all(abs(u - v) < 1e-4 for u, v in zip(x.xform, fy))
        print(f"  {n:24} {x.pool_lod.count:6} {x.pool_lod0.count:6} {len(x.subs):4}   "
              f"{y.pool_lod.count:6} {y.pool_lod0.count:6} {len(y.subs):4}  {'same' if same else 'differ'}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("info")
    p.add_argument("file")
    p.add_argument("--parts", action="store_true")
    p = sub.add_parser("walk")
    p.add_argument("paths", nargs="+")
    p = sub.add_parser("pair")
    p.add_argument("fm3")
    p.add_argument("fm4")
    p = sub.add_parser("materials")
    p.add_argument("paths", nargs="+")
    p.add_argument("--fm4", help="FM4 material names, one per line (first word)")
    args = ap.parse_args()
    try:
        return {"info": cmd_info, "walk": cmd_walk, "pair": cmd_pair, "materials": cmd_materials}[args.cmd](args) or 0
    except CarbinError as e:
        print(f"error: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
