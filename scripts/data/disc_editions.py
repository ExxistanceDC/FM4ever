#!/usr/bin/env python3
"""Another edition of a donor disc, staged so the converters read what they read from the edition they were
built from (FM4ever Setup converting on the player's PC).

    python disc_editions.py make <edition id> <tree> <edition image> [--member M] [--out disc_editions.json]
                                 [--manifest convert_manifest.json]
        (dev tree) compares every file of the convert manifest's <tree> (its car and track entries, e.g.
        "fm3/disc1": data\\fm3\\disc1, the original disc's files) with the edition's file at the same path, and
        writes what makes the edition's file read like the original's into disc_editions.json (only derived facts:
        sizes, SHA-1s, row keys and signatures, entry names, column numbers, float steps; no file contents or
        values), and the edition's sizes / SHA-1s into the manifest as accepted other versions of those files
    python disc_editions.py check <edition id> <tree> <edition image> [--member M] [--keep <folder>]
        (dev tree) applies the recipes to the edition's files and compares them with the originals: per database
        table the rows still different (and whether the row order is the original's), per zip the entries
    python disc_editions.py apply <file> <recipe json>      (one file in place: tests)

How a file is made to read like the original's (`apply`, called by convert_sources.py prepare for a staged file
that matched an accepted other version with a recipe):
- a SQLite database ("db"): tables the original lacks dropped; rows it lacks deleted (by key where the table's
  first column is a unique integer in both, else by row signature: the first 16 hex digits of the SHA-1 of the
  row's repr); rows the edition changed or moved rebuilt from the edition's own row: an empty text where the
  edition wrote 'NULL', the original's key (a moved row), a float a few steps (units in the last place) away;
  a row the edition lacks that holds only integers and names the convert manifest lists already (a dash
  scene's id and folder name) is written as it is ("insert").
  A row that can't be rebuilt either way is left out of the recipe, counted under "not_restored" (with its key):
  `make` prints them, and the converters' outputs show whether any is read.
- a Forza zip ("zip"): the entries the original lacks are left out (the others are copied as they are, still
  compressed), so a lookup that tries the disc first finds what it found on the original.

The FM3 Ultimate Collection's Disc 1 (inventory fm3.disc1.uc) is the disc
these were made for: a later build (0.0.0.8) holding the downloads' rows, strings and sound tuning, and a
re-exported database (List_Wheels' empty display names written 'NULL', the Pre-Order cars' dash rows gone,
torque-curve floats one step off).

Stdlib only.
"""
import argparse
import hashlib
import json
import math
import os
import sqlite3
import struct
import sys
import zipfile
from collections import Counter
from pathlib import Path, PurePosixPath

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DATA = ROOT / "data"
RECIPES = HERE / "disc_editions.json"
MANIFEST = HERE / "convert_manifest.json"
VERSION = 1
MAX_ULPS = 16   # a float further than this from the edition's is not "the same value, printed differently"


def sig(row):
    """A row's signature: no values are stored, only this digest."""
    return hashlib.sha1(repr(tuple(row)).encode("utf-8")).hexdigest()[:16]


def ulps(a, b):
    """Steps from float a to float b (signed), or None when they are not close."""
    if not (isinstance(a, float) and isinstance(b, float)) or math.isnan(a) or math.isnan(b):
        return None
    n, x = 0, a
    step = math.inf if b > a else -math.inf
    while x != b and abs(n) <= MAX_ULPS:
        x = math.nextafter(x, step)
        n += 1 if b > a else -1
    return n if x == b else None


def nudge(x, n):
    for _ in range(abs(n)):
        x = math.nextafter(x, math.inf if n > 0 else -math.inf)
    return x


def ranges(keys):
    """Sorted integers as [first, last] runs (short in the recipe)."""
    out = []
    for k in sorted(keys):
        if out and k == out[-1][1] + 1:
            out[-1][1] = k
        else:
            out.append([k, k])
    return out


def unranges(rs):
    for a, b in rs:
        yield from range(a, b + 1)


# ---------------------------------------------------------------------------------------------- databases

def ro(path):
    return sqlite3.connect(f"file:{Path(path).as_posix()}?mode=ro&immutable=1", uri=True)


def tables(db):
    return [r[0] for r in db.execute("SELECT name FROM sqlite_master WHERE type='table' ORDER BY name")]


def columns(db, t):
    return [r[1] for r in db.execute(f"PRAGMA table_info([{t}])")]


def unique_int_key(rows):
    keys = [r[0] for r in rows]
    return all(isinstance(k, int) for k in keys) and len(set(keys)) == len(keys)


def rebuild(want, have):
    """How the original's row `want` comes from the edition's row `have` ({"set": {col: value}, "ulp": {col: n}}),
    or None. Only values that carry nothing of the game's: an empty text for 'NULL', the key column (a row id),
    floats a few steps apart."""
    if len(want) != len(have):
        return None
    op = {"set": {}, "ulp": {}}
    for i, (w, h) in enumerate(zip(want, have)):
        if w == h and type(w) is type(h):
            continue
        if w == "" and h == "NULL":
            op["set"][str(i)] = ""
        elif i == 0 and isinstance(w, int) and isinstance(h, int):
            op["set"][str(i)] = w
        else:
            n = ulps(h, w)
            if n is None:
                return None
            op["ulp"][str(i)] = n
    return {k: v for k, v in op.items() if v}


def literal_ok(row, names):
    """A row made only of integers and of names `names` holds (file and folder names the convert manifest lists):
    nothing of the game's but ids and names, so it can be written into the recipe as it is."""
    return all(isinstance(v, int) or (isinstance(v, str) and v.lower() in names) for v in row)


def db_recipe(orig, ed, names=frozenset()):
    """What makes the edition's database read like the original's (see the module's docstring)."""
    a, b = ro(orig), ro(ed)
    try:
        return _db_recipe(a, b, ed, names)
    finally:
        a.close()
        b.close()


def _db_recipe(a, b, ed, names):
    ta, tb = set(tables(a)), set(tables(b))
    rec = {"drop_tables": sorted(tb - ta), "tables": {}}
    lost = sorted(ta - tb)
    if lost:
        raise SystemExit(f"{ed}: tables the original has and the edition lacks: {lost}")
    for t in sorted(ta & tb):
        if columns(a, t) != columns(b, t):
            raise SystemExit(f"{t}: the edition's columns differ ({columns(a, t)} / {columns(b, t)})")
        ra = a.execute(f"SELECT * FROM [{t}] ORDER BY rowid").fetchall()
        rb = b.execute(f"SELECT * FROM [{t}] ORDER BY rowid").fetchall()
        if ra == rb:
            continue
        ca, cb = Counter(ra), Counter(rb)
        extra, missing = cb - ca, ca - cb
        op = {}
        keyed = unique_int_key(ra) and unique_int_key(rb)
        if keyed:
            op["delete_keys"] = ranges({r[0] for r in extra})
        else:
            op["delete"] = sorted(sig(r) for r in extra.elements())
        # the original's rows the edition changed or moved: from the edition's row with the same first column,
        # else from one with the same values but the first
        by_first, by_rest = {}, {}
        for r in rb:
            by_first.setdefault(r[0], []).append(r)
            by_rest.setdefault(r[1:], []).append(r)
        restore, insert, not_restored = [], [], []
        for r in missing.elements():
            got = None
            for cand in by_first.get(r[0], []) + by_rest.get(r[1:], []):
                o = rebuild(r, cand)
                if o is not None:
                    got = dict(o, src=sig(cand))
                    break
            if got is not None:
                restore.append(got)
            elif literal_ok(r, names):
                insert.append(list(r))
            else:
                not_restored.append(r[0])
        if restore:
            op["restore"] = restore
        if insert:
            op["insert"] = insert
        if not_restored:
            op["not_restored"] = not_restored
        rec["tables"][t] = op
    return rec


def apply_db(path, rec):
    """The recipe applied to the database at `path`, in place."""
    mem = sqlite3.connect(":memory:")
    src = sqlite3.connect(f"file:{Path(path).as_posix()}?mode=ro", uri=True)
    src.backup(mem)
    src.close()
    for t in rec.get("drop_tables", []):
        mem.execute(f"DROP TABLE [{t}]")
    for t, op in rec.get("tables", {}).items():
        rows = mem.execute(f"SELECT rowid, * FROM [{t}] ORDER BY rowid").fetchall()
        by_sig = {}
        for r in rows:
            by_sig.setdefault(sig(r[1:]), r[1:])
        new = []
        for o in op.get("restore", []):
            base = by_sig.get(o["src"])
            if base is None:
                raise ValueError(f"{t}: a row to rebuild from is not in this file")
            row = list(base)
            for i, v in o.get("set", {}).items():
                row[int(i)] = v
            for i, n in o.get("ulp", {}).items():
                row[int(i)] = nudge(row[int(i)], n)
            new.append(row)
        new += [list(r) for r in op.get("insert", [])]
        gone = []
        if "delete_keys" in op:
            keys = set(unranges(op["delete_keys"]))
            gone = [r[0] for r in rows if r[1] in keys]
        if "delete" in op:
            want = Counter(op["delete"])
            for r in rows:
                s = sig(r[1:])
                if want[s] > 0:
                    want[s] -= 1
                    gone.append(r[0])
            if sum(want.values()):
                raise ValueError(f"{t}: {sum(want.values())} rows to delete are not in this file")
        mem.executemany(f"DELETE FROM [{t}] WHERE rowid = ?", [(g,) for g in gone])
        if new:
            marks = ",".join("?" * len(new[0]))
            mem.executemany(f"INSERT INTO [{t}] VALUES ({marks})", new)
    mem.commit()
    tmp = Path(str(path) + ".edition")
    if tmp.exists():
        tmp.unlink()
    out = sqlite3.connect(str(tmp))
    mem.backup(out)
    out.close()
    mem.close()
    os.replace(tmp, path)


# ---------------------------------------------------------------------------------------------- zips

def zip_names(path):
    with zipfile.ZipFile(path) as z:
        return [i.filename for i in z.infolist() if not i.is_dir()]


def zip_recipe(orig, ed):
    """The entries the original lacks (by name, any case), or None when the entry names are the same."""
    have = {n.lower() for n in zip_names(orig)}
    drop = sorted(n for n in zip_names(ed) if n.lower() not in have)
    gone = sorted(have - {n.lower() for n in zip_names(ed)})
    if gone:
        raise SystemExit(f"{ed}: entries the original has and the edition lacks: {gone[:5]}")
    return {"drop": drop} if drop else None


def apply_zip(path, rec):
    """The zip at `path` without the recipe's entries, in place: every other entry copied as it is (its local
    header and still-compressed data), in the same order, with a new central directory."""
    drop = {n.lower() for n in rec.get("drop", [])}
    path = Path(path)
    tmp = Path(str(path) + ".edition")
    with zipfile.ZipFile(path) as z, open(path, "rb") as f, open(tmp, "wb") as out:
        central = bytearray()
        n = 0
        for info in z.infolist():
            if info.filename.lower() in drop:
                continue
            f.seek(info.header_offset)
            head = f.read(30)
            if head[:4] != b"PK\x03\x04":
                raise ValueError(f"{info.filename}: bad local header")
            name_len, extra_len = struct.unpack_from("<HH", head, 26)
            local = head + f.read(name_len + extra_len)
            body = f.read(info.compress_size)
            offset = out.tell()
            out.write(local)
            out.write(body)
            # the central record as the edition's, with the new offset (and a Forza 0x1123 data offset moved too)
            extra = bytearray(info.extra)
            i = 0
            while i + 4 <= len(extra):
                tag, size = struct.unpack_from("<HH", extra, i)
                if tag == 0x1123 and size == 4:
                    struct.pack_into("<I", extra, i + 4, offset + len(local))
                i += 4 + size
            name = info.filename.encode("cp437" if not info.flag_bits & 0x800 else "utf-8")
            central += struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, info.create_version | info.create_system << 8,
                                   info.extract_version, info.flag_bits, info.compress_type,
                                   *dos_time(info.date_time), info.CRC, info.compress_size, info.file_size,
                                   len(name), len(extra), len(info.comment), 0, info.internal_attr,
                                   info.external_attr, offset)
            central += name + bytes(extra) + info.comment
            n += 1
        cd = out.tell()
        out.write(central)
        out.write(struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, n, n, len(central), cd, 0))
    os.replace(tmp, path)


def dos_time(dt):
    y, mo, d, h, mi, s = dt
    return (h << 11 | mi << 5 | s // 2), ((y - 1980) << 9 | mo << 5 | d)


# ---------------------------------------------------------------------------------------------- recipes

def apply(path, rec):
    """One staged file made to read like the original's (rec: a disc_editions.json file entry)."""
    if "db" in rec:
        apply_db(path, rec["db"])
    if "zip" in rec:
        apply_zip(path, rec["zip"])


_RECIPES = None


def recipe_for(tree, rel, size, sha1, path=None):
    """The recipe of a staged file of `tree` (an accepted other version, by its size and SHA-1), or None."""
    global _RECIPES
    if _RECIPES is None:
        p = Path(path) if path else RECIPES
        _RECIPES = json.loads(p.read_text(encoding="utf-8")) if p.is_file() else {}
    for ed in _RECIPES.get("editions", {}).values():
        if ed.get("tree") != tree:
            continue
        f = ed.get("files", {}).get(rel.lower())
        if f and f.get("size") == size and f.get("sha1") == sha1 and ("db" in f or "zip" in f):
            return f
    return None


def manifest_files(manifest, tree):
    """{lower-case path: [path, size, SHA-1, ...]} of a tree's car and track entries."""
    out = {}
    for t in manifest["trees"] + manifest.get("track_trees", []):
        if t["tree"] == tree:
            for f in t["files"]:
                out.setdefault(f[0].lower(), f)
    return out


def manifest_names(manifest):
    """Every file and folder name the convert manifest lists (lower case), without extensions too."""
    out = set()
    for t in manifest["trees"] + manifest.get("track_trees", []):
        for f in t["files"]:
            for part in PurePosixPath(f[0].lower()).parts:
                out.add(part)
                out.add(PurePosixPath(part).stem)
    return out


def edition_files(image, member, rels):
    """{lower-case path: bytes} of the edition image's files at those paths."""
    import xiso
    img = xiso.Image(image, member, progress=False)
    try:
        part, entries = xiso.read_tree(img)
        idx = {e[0].lower(): e for e in entries if not e[3] & xiso.ATTR_DIR}
        want = sorted((idx[r][1], r) for r in rels if r in idx)
        out = {}
        for sector, r in want:
            e = idx[r]
            out[r] = b"".join(img.iter_range(part["offset"] + sector * xiso.SECTOR, e[2]))
        return out
    finally:
        img.close()


def cmd_make(args):
    sys.path.insert(0, str(HERE))
    manifest = json.loads(Path(args.manifest).read_text(encoding="utf-8"))
    files = manifest_files(manifest, args.tree)
    root = DATA / PurePosixPath(args.tree)
    ed = edition_files(args.image, args.member, set(files))
    scratch = Path(args.out).with_suffix(".tmp")
    scratch.mkdir(exist_ok=True)
    entry = {"tree": args.tree, "about": args.about, "files": {}}
    alts = {}
    try:
        for rel, f in sorted(files.items()):
            data = ed.get(rel)
            if data is None:
                print(f"  {rel}: not on the edition")
                continue
            sha = hashlib.sha1(data).hexdigest()
            if (len(data), sha) == (f[1], f[2]):
                continue
            rec = {"size": len(data), "sha1": sha}
            orig = root / PurePosixPath(f[0])
            tmp = scratch / PurePosixPath(rel).name
            tmp.write_bytes(data)
            if rel.endswith(".slt"):
                rec["db"] = db_recipe(orig, tmp, manifest_names(manifest))
                t = rec["db"]["tables"]
                print(f"  {rel}: database, {len(rec['db']['drop_tables'])} tables dropped, {len(t)} tables changed, "
                      f"{sum(len(o.get('restore', [])) for o in t.values())} rows rebuilt, "
                      f"{sum(len(o.get('not_restored', [])) for o in t.values())} not")
                for name, o in t.items():
                    if o.get("not_restored"):
                        print(f"      {name}: not rebuilt: {o['not_restored'][:12]}{' ...' if len(o['not_restored']) > 12 else ''}")
            elif rel.endswith(".zip"):
                z = zip_recipe(orig, tmp)
                if z:
                    rec["zip"] = z
                print(f"  {rel}: zip, {len(z['drop']) if z else 0} entries the original lacks")
            entry["files"][rel] = rec
            alts[rel] = [len(data), sha, args.note]
    finally:
        for p in scratch.iterdir():
            p.unlink()
        scratch.rmdir()
    doc = json.loads(Path(args.out).read_text(encoding="utf-8")) if Path(args.out).is_file() else {}
    doc.setdefault("about", __doc__.splitlines()[0])
    doc["version"] = VERSION
    doc.setdefault("editions", {})[args.edition] = entry
    Path(args.out).write_text(json.dumps(doc, indent=0, sort_keys=False) + "\n", encoding="utf-8", newline="\n")
    print(f"{len(entry['files'])} files of {args.tree} differ on {args.edition}: recipes -> {args.out}")
    # the edition's files as accepted other versions in the manifest
    n = 0
    for t in manifest["trees"] + manifest.get("track_trees", []):
        if t["tree"] != args.tree:
            continue
        for f in t["files"]:
            alt = alts.get(f[0].lower())
            if alt is None:
                continue
            if len(f) < 4:
                f.append([])
            f[3] = [a for a in f[3] if a[:2] != alt[:2]] + [alt]
            n += 1
    import convert_sources
    convert_sources.write_manifest(args.manifest, manifest)
    print(f"{n} manifest entries carry the edition's version -> {args.manifest}")
    return 0


def cmd_check(args):
    sys.path.insert(0, str(HERE))
    manifest = json.loads(Path(args.manifest).read_text(encoding="utf-8"))
    files = manifest_files(manifest, args.tree)
    entry = json.loads(Path(args.recipes).read_text(encoding="utf-8"))["editions"][args.edition]
    ed = edition_files(args.image, args.member, set(entry["files"]))
    keep = Path(args.keep) if args.keep else None
    work = keep or Path(args.recipes).with_suffix(".check")
    work.mkdir(parents=True, exist_ok=True)
    root = DATA / PurePosixPath(args.tree)
    for rel, rec in sorted(entry["files"].items()):
        orig = root / PurePosixPath(files[rel][0])
        p = work / PurePosixPath(files[rel][0])
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(ed[rel])
        apply(p, rec)
        if "db" in rec:
            a, b = ro(orig), ro(p)
            bad = 0
            for t in sorted(set(tables(a)) | set(tables(b))):
                ra = a.execute(f"SELECT * FROM [{t}] ORDER BY rowid").fetchall() if t in tables(a) else None
                rb = b.execute(f"SELECT * FROM [{t}] ORDER BY rowid").fetchall() if t in tables(b) else None
                if ra == rb:
                    continue
                bad += 1
                if ra is None or rb is None:
                    print(f"  {rel}: {t}: only in {'the edition' if ra is None else 'the original'}")
                elif Counter(ra) == Counter(rb):
                    print(f"  {rel}: {t}: the same rows, another order")
                else:
                    d = Counter(ra) - Counter(rb)
                    print(f"  {rel}: {t}: {sum(d.values())} of the original's rows not rebuilt "
                          f"(first keys {sorted({r[0] for r in d}, key=repr)[:8]}), {sum((Counter(rb) - Counter(ra)).values())} other")
            a.close()
            b.close()
            print(f"  {rel}: database: {bad} tables differ from the original after the recipe")
        if "zip" in rec or rel.endswith(".zip"):
            import fzip
            za, zb = fzip.FZip(orig), fzip.FZip(p)
            ea = {i.filename.lower(): hashlib.sha1(za.read(i)).hexdigest() for i in za.infos()}
            eb = {i.filename.lower(): hashlib.sha1(zb.read(i)).hexdigest() for i in zb.infos()}
            za.close()
            zb.close()
            changed = sorted(k for k in ea if k in eb and ea[k] != eb[k])
            print(f"  {rel}: zip: {len(eb)} entries ({len(ea)} on the original), {len(changed)} with other contents"
                  f"{': ' + ', '.join(changed[:6]) if changed else ''}{' ...' if len(changed) > 6 else ''}"
                  f"{'; names differ' if set(ea) != set(eb) else ''}")
    if not keep:
        for p in sorted(work.rglob("*"), reverse=True):
            p.unlink() if p.is_file() else p.rmdir()
        work.rmdir()
    return 0


def cmd_apply(args):
    apply(args.file, json.loads(Path(args.recipe).read_text(encoding="utf-8")))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("make", "check"):
        p = sub.add_parser(name)
        p.add_argument("edition")
        p.add_argument("tree")
        p.add_argument("image")
        p.add_argument("--member")
        p.add_argument("--manifest", default=str(MANIFEST))
        if name == "make":
            p.add_argument("--out", default=str(RECIPES))
            p.add_argument("--about", default="")
            p.add_argument("--note", default="another edition's file (disc_editions.json)")
        else:
            p.add_argument("--recipes", default=str(RECIPES))
            p.add_argument("--keep", help="leave the made files in this folder")
    p = sub.add_parser("apply")
    p.add_argument("file")
    p.add_argument("recipe")
    args = ap.parse_args(argv)
    return {"make": cmd_make, "check": cmd_check, "apply": cmd_apply}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
