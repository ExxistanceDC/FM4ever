#!/usr/bin/env python3
"""The newer Forza games' car scene file (`<MediaName>.carbin` in a car zip: Forza Motorsport 7, Forza Horizon 5,
Forza Motorsport (2023)) read to its last byte: every part file, its upgrade slot and tiers, and which files a visual
upgrade (kit) draws in place of or over the stock ones.

    python carscene.py report <car zip | .carbin>              the stock / add-on / replacement report of one car
    python carscene.py parts <car zip | .carbin>               every part file: slot, tier, ids, draw groups, flags
    python carscene.py check <folder of car zips> [--jobs N]   every car zip of a folder read; versions, failures

    import carscene
    scene = carscene.from_zip(path)            # or carscene.parse(bytes)
    rows = carscene.classify(scene)            # one row per part file (base name), stock / add-on / replacement
    text = carscene.report_text(scene)

Stdlib only.  Written from our own walks of the files (knowledge base forza\\newer-forza-carbin-and-codes.md; the field
order was first read in ForzaTech Studio's documentation, a read-only reference: nothing copied), checked to the last
byte on 904 FH5, 434 FM7 and every FM2023 car zip.  Little-endian; strings are u32 length + bytes:

  scene        u16 version (FM7 5, FH5 6, FM2023 10); (>= 3) 16-byte GUID; (>= 5) u8; u32 ordinal; media name; skeleton
               path; (>= 2) u16 LOD flags; u32 n + n standard parts; u32 m + m upgradable parts; Horizon (>= 6): one u8
  standard     (scene >= 4) u8 slot type; u16 version; u32 type; u32 n + n models; (>= 2) bounding box (8 floats)
  upgradable   u16 version; u32 slot type; u32 n + n upgrades; (>= 3) u32 k + k x (u32 c, c x i32 upgrade id, model):
               each part file once, with the upgrade ids it is drawn for
  upgrade      u16 version; u8 level (0 stock, 1-3 tiers); u8 is-stock; i32 id; i32 car-body id; u8 parent-is-stock;
               (< 3) u32 n + n models; (>= 2) bounding box
  model        u16 version (FM7 17, FH5 18, FM2023 21); game path; 4x4 matrix; (>= 5) u16 LOD flags (else u32); bone;
               i16 bone id; u8 snap; i32 draw groups; (< 9) AO path; (>= 2) u32 n + n (name, u32 n + blob) material
               overrides; (>= 3) u32 n + n (name, u32; u64 from 21) material indices; (>= 6) u8 droppable [+ f32, i32];
               (>= 8) f32 break amount; (>= 9) u32 n + n AO-map records; (>= 10) u8; (>= 11) u8 impact, u8 splatter,
               u32 damage, dirt, oil, rubber; (>= 12) assembly name; (>= 13) GUID; (>= 14) GUID + u32; then the series'
               own fields (Horizon: >= 15 i32, >= 16 u32 n + n GUIDs, >= 17 u8, >= 18 u32, >= 21 u32 + string;
               Motorsport: >= 15 u32 n + n GUIDs, >= 16 u32 rain, >= 17 u8 proxy LOD, >= 18 / 19 strings, >= 20 u8,
               u32, u32, u8, u8)

Reading the kit table (an upgradable slot): a file listed under the stock id and a kit's id is drawn with that kit too;
a stock file the kit's id does not list is taken off by it.  So a kit file whose stock namesake (same name before the
last `_`: wing_race / wing_a) stays listed is an add-on over it, one whose namesake is taken off a replacement, one with
no namesake a new part [V: FM2023's NSX: body_a stock only, body_wide kit only (a whole shell, our renders); fenders_a
under both ids, fenders_wide kit only (front flares over it, our renders); the same reading on FM7's and FH5's NSX].
"""
import argparse
import os
import struct
import sys
from collections import OrderedDict, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

# Slot types: the ones verified on cars (FM7 / FH5 / FM2023 use the same numbers for these)
SLOTS = {2: "car body", 4: "brakes", 9: "rear wing", 34: "front bumper", 35: "rear bumper", 36: "hood",
         37: "side skirts", 40: "weight reduction", 41: "roll cage (chassis stiffness)", 44: "wheels"}
# Draw-group bits [V on the FH5 and FM2023 NSX: glass / lamps 0x5, body 0x27, fenders 0x2f, plate 0x1]
DRAW_GROUPS = ((0x1, "exterior"), (0x2, "cockpit"), (0x4, "shadow"), (0x8, "hood camera"),
               (0x10, "windshield reflection"), (0x20, "driverless cockpit"),
               (0x40, "windshield reflection (driverless)"), (0x80, "proxy LOD"))
SHOWROOM = "__slod"                     # a part file's showroom copy: <base>__slod.modelbin


class SceneError(Exception):
    pass


class _R:
    __slots__ = ("b", "p")

    def __init__(self, b):
        self.b, self.p = b, 0

    def take(self, fmt):
        v = struct.unpack_from(fmt, self.b, self.p)
        self.p += struct.calcsize(fmt)
        return v if len(v) > 1 else v[0]

    def raw(self, n):
        if self.p + n > len(self.b):
            raise SceneError(f"truncated at {self.p} (+{n})")
        v = self.b[self.p:self.p + n]
        self.p += n
        return v

    def s(self):
        n = self.take("<I")
        if n > 4096:
            raise SceneError(f"string of {n} bytes at {self.p - 4}")
        return self.raw(n).decode("latin1")


def _model(r, sc):
    v = r.take("<H")
    if sc["series"] is None:
        sc["series"] = "H" if v in (15, 16, 18) else "M"
    horizon = sc["series"] == "H"
    m = {"version": v, "path": r.s(), "matrix": r.take("<16f")}
    m["lod_flags"] = r.take("<H") if v >= 5 else r.take("<I")
    m["bone"], m["bone_id"], m["snap"], m["draw"] = r.s(), r.take("<h"), r.take("<B"), r.take("<i")
    if v < 9:
        m["ao"] = r.s()
    if v >= 2:
        for _ in range(r.take("<I")):
            r.s()
            r.raw(r.take("<I"))
    if v >= 3:
        m["materials"] = [(r.s(), r.take("<Q" if v >= 21 else "<I")) for _ in range(r.take("<I"))]
    m["droppable"] = 0
    if v >= 6:
        m["droppable"] = r.take("<B")
        if m["droppable"]:
            m["drop_value"], m["drop_part"] = r.take("<f"), r.take("<i")
    if v >= 8:
        m["break"] = r.take("<f")
    if v >= 9:
        m["ao_maps"] = []
        for _ in range(r.take("<I")):
            av = r.take("<H")
            ao = {"path": r.s(), "part_type": r.take("<I"), "part_id": r.take("<i")}
            r.raw(16 if av >= 2 else 3)
            ao["default"] = r.take("<B")
            if av >= 3:
                r.raw(2)
            m["ao_maps"].append(ao)
    if v >= 10:
        m["interior_windshield"] = r.take("<B")
    if v >= 11:
        (m["impact"], m["splatter"], m["damage"], m["dirt"], m["oil"],
         m["rubber"]) = r.take("<BB4I")
    if v >= 12:
        m["assembly"] = r.s()
    if v >= 13:
        r.raw(16)
    if v >= 14:
        r.raw(20)
    if horizon:
        if v >= 15:
            r.raw(4)
        if v >= 16:
            m["damage_guids"] = r.take("<I")
            r.raw(16 * m["damage_guids"])
        if v >= 17:
            r.raw(1)
        if v >= 18:
            r.raw(4)
        if v >= 21:
            r.raw(4)
            r.s()
    else:
        if v >= 15:
            m["damage_guids"] = r.take("<I")
            r.raw(16 * m["damage_guids"])
        if v >= 16:
            m["rain"] = r.take("<I")
        if v >= 17:
            m["proxy_lod"] = r.take("<B")
        if v >= 18:
            m["string18"] = r.s()
        if v >= 19:
            m["string19"] = r.s()
        if v >= 20:
            m["interior"] = r.take("<B")
            r.raw(10)
    return m


def parse(data):
    """The scene as a dict: version, series ("M" Motorsport / "H" Horizon), media, skeleton, lod_flags, standard
    [{slot, type, models}], upgradable [{slot, upgrades [{level, stock, id, body, parent_stock}], shared [(ids, model)]}].
    Raises SceneError unless every byte is read."""
    r = _R(data)
    try:
        ver = r.take("<H")
        sc = {"version": ver, "series": "H" if ver == 7 else ("M" if ver in (10, 11) else None)}
        if ver >= 3:
            r.raw(16)
        if ver >= 5:
            r.raw(1)
        sc["ordinal"], sc["media"], sc["skeleton"] = r.take("<I"), r.s(), r.s()
        sc["lod_flags"] = r.take("<H") if ver >= 2 else None
        sc["standard"] = []
        for _ in range(r.take("<I")):
            slot = r.take("<B") if ver >= 4 else None
            pv, ptype = r.take("<HI")
            models = [_model(r, sc) for _ in range(r.take("<I"))]
            if pv >= 2:
                r.raw(32)
            sc["standard"].append({"slot": ptype if slot is None else slot, "type": ptype, "models": models})
        sc["upgradable"] = []
        for _ in range(r.take("<I")):
            pv, slot = r.take("<HI")
            ups = []
            for _ in range(r.take("<I")):
                uv = r.take("<H")
                u = dict(zip(("level", "stock", "id", "body", "parent_stock"), r.take("<BBiiB")))
                u["models"] = [_model(r, sc) for _ in range(r.take("<I"))] if uv < 3 else []
                if uv >= 2:
                    r.raw(32)
                ups.append(u)
            shared = []
            if pv >= 3:
                for _ in range(r.take("<I")):
                    n = r.take("<I")
                    ids = list(struct.unpack_from(f"<{n}i", r.raw(4 * n)))
                    shared.append((ids, _model(r, sc)))
            sc["upgradable"].append({"slot": slot, "upgrades": ups, "shared": shared})
        if sc["series"] == "H" and ver >= 6:
            r.raw(1)
    except struct.error as e:
        raise SceneError(f"truncated at {r.p} ({e})")
    if r.p != len(data):
        raise SceneError(f"{len(data) - r.p} bytes after the scene (read {r.p} of {len(data)})")
    return sc


def scene_entry(names):
    """The car zip's scene file among its entry names: the .carbin at the zip's root."""
    got = [n for n in names if n.lower().endswith(".carbin") and "/" not in n.replace("\\", "/")]
    return got[0] if len(got) == 1 else None


def from_zip(path):
    """parse() of a car zip's scene file (or of a loose .carbin)."""
    p = Path(path)
    if p.suffix.lower() == ".carbin":
        return parse(p.read_bytes())
    from fzip import FZip
    z = FZip(p)
    try:
        name = scene_entry([i.filename for i in z.infos()])
        if name is None:
            raise SceneError(f"{p.name}: no single .carbin at the zip's root")
        return parse(z.read(z.find(name)))
    finally:
        z.close()


# ---------------------------------------------------------------------------------------------- the kit table

def file_base(path):
    """(base name in lower case, showroom copy?) of a model's game path: ...\\wing_race__slod.modelbin -> wing_race."""
    name = path.replace("\\", "/").rsplit("/", 1)[-1].lower()
    if name.endswith(".modelbin"):
        name = name[:-9]
    slod = name.endswith(SHOWROOM)
    return (name[:-len(SHOWROOM)] if slod else name), slod


def namesake(base):
    """The name a file shares with its stock or kit counterpart: the part before the last `_` (wing_race -> wing)."""
    return base.rsplit("_", 1)[0] if "_" in base else base


def slot_name(t):
    return SLOTS.get(t, f"slot {t}")


def draw_names(bits):
    return ", ".join(n for b, n in DRAW_GROUPS if bits & b) or "none"


def _flags(m):
    f = []
    if m.get("droppable"):
        f.append("droppable")
    if m.get("break", -1) >= 0:
        f.append(f"breaks {m['break']:g}")
    if m.get("damage"):
        f.append("damage")
    if m.get("impact"):
        f.append("impact")
    if m.get("damage_guids"):
        f.append(f"{m['damage_guids']} damage links")
    return f


def upgrades(sc):
    """[upgrade dict + {slot, kind, label, ref, files}] of every upgradable slot, the slot's stock first.  kind:
    "stock" (the stock car's: is-stock and parent-is-stock), "body default" (is-stock on another car body: the files the
    slot draws when that body kit is fitted), "kit" (a visual upgrade on the stock body), "body kit" (a car-body slot
    upgrade), "kit on body" (an upgrade for a fitted body kit).  ref: the upgrade it is told against (the stock of its
    body, else the stock car's); files: {base: model}.  label: "<slot> L<level> <kind> (id ...)"."""
    out = []
    body_slot = next((p for p in sc["upgradable"] if p["slot"] == 2), None)
    body_kits = sorted((u for u in body_slot["upgrades"] if not u["stock"]), key=lambda u: (u["level"], u["id"])) \
        if body_slot else []
    for p in sc["upgradable"]:
        files = defaultdict(OrderedDict)
        for ids, m in p["shared"]:
            for i in ids:
                files[i].setdefault(file_base(m["path"])[0], m)
        for u in p["upgrades"]:                  # an old scene's upgrade holds its models itself (upgrade version < 3)
            for m in u["models"]:
                files[u["id"]].setdefault(file_base(m["path"])[0], m)
        stock = next((u for u in p["upgrades"] if u["stock"] and u["parent_stock"]), None)
        base_body = stock["body"] if stock else -1
        rows = []
        for u in p["upgrades"]:
            if u["stock"] and u["parent_stock"]:
                kind = "stock"
            elif u["stock"]:
                kind = "body default"
            elif p["slot"] == 2:
                kind = "body kit"
            else:
                kind = "kit" if u["parent_stock"] else "kit on body"
            ref = None
            if kind != "stock":
                same = [s for s in p["upgrades"] if s["stock"] and s is not u and s["body"] == u["body"]]
                ref = same[0] if kind.startswith("kit") and same else stock
            label = f"{slot_name(p['slot'])} L{u['level']} {kind}"
            if kind in ("body default", "kit on body") and base_body >= 0:
                k = u["body"] - base_body
                bk = body_kits[k - 1] if 0 < k <= len(body_kits) else None
                label += f" of body kit {k}" + (f" (car body L{bk['level']} id {bk['id']})" if bk else "")
            rows.append(dict(u, slot=p["slot"], kind=kind, label=f"{label} (id {u['id']})", ref=ref,
                             files=files.get(u["id"], OrderedDict())))
        order = {"stock": 0, "body default": 1, "body kit": 2, "kit": 2, "kit on body": 3}
        rows.sort(key=lambda r: (order[r["kind"]], r["level"], r["id"]))
        for r in rows:
            r["ref"] = next((x for x in rows if r["ref"] is not None and x["id"] == r["ref"]["id"]), None)
        out += rows
    return out


def diff(u):
    """[(file, role, with)] of an upgrade against its ref: each file of its own ("add-on" over a namesake its ref
    draws and it keeps, "replacement" of one it takes off, "new part"), then each of the ref's it takes off
    ("taken off")."""
    if u["ref"] is None:
        return []
    mine, ref = u["files"], u["ref"]["files"]
    kept = [b for b in ref if b in mine]
    off = [b for b in ref if b not in mine]
    got = []
    for b in mine:
        if b in ref:
            continue
        over = [k for k in kept if namesake(k) == namesake(b)]
        repl = [k for k in off if namesake(k) == namesake(b)]
        if repl:
            got.append((b, "replacement", ", ".join(repl)))
        elif over:
            got.append((b, "add-on", ", ".join(over)))
        else:
            got.append((b, "new part", ""))
    return got + [(b, "taken off", "") for b in off]


def classify(sc):
    """One row per part file (showroom copies folded in), in the scene's order: {file, showroom, slot, slot_name,
    standard, stock, levels, ids, draw, assembly, flags, role}.  role: "always" (a standard part: wheels, brakes),
    "stock" with what the kits do to it ("kept by every kit", "taken off by <upgrades>"), or for a file only upgrades
    draw, its role in each ("add-on over x in <upgrade>", "replacement of x in ...", "new part in ...")."""
    rows = OrderedDict()

    def row(slot, m, slod_only=False):
        base, slod = file_base(m["path"])
        r = rows.get((slot, base))
        if r is None:
            r = rows[(slot, base)] = {"file": base, "showroom": False, "slot": slot, "slot_name": slot_name(slot),
                                      "draw": m["draw"], "assembly": m.get("assembly", ""), "flags": _flags(m),
                                      "ids": [], "levels": [], "stock": False, "standard": False, "role": ""}
        r["showroom"] = r["showroom"] or slod
        return r

    for p in sc["standard"]:
        for m in p["models"]:
            r = row(p["slot"], m)
            r["standard"], r["stock"], r["role"] = True, True, "always"
    for p in sc["upgradable"]:
        for ids, m in p["shared"]:
            row(p["slot"], m)
        for u in p["upgrades"]:
            for m in u["models"]:
                row(p["slot"], m)
    ups = upgrades(sc)
    roles = defaultdict(list)
    for u in ups:
        for b in u["files"]:
            r = rows[(u["slot"], b)]
            r["ids"].append(u["id"])
            r["levels"] = sorted(set(r["levels"]) | {u["level"]})
            r["stock"] = r["stock"] or u["kind"] == "stock"
        for b, role, w in diff(u):
            short = u["label"].split(" (id ")[0].replace(slot_name(u["slot"]) + " ", "", 1)
            roles[(u["slot"], b)].append(f"{role}{(' of ' if role == 'replacement' else ' over ') + w if w else ''}"
                                         f" in {short}")
    for key, r in rows.items():
        if r["standard"]:
            continue
        if r["stock"]:
            off = [x for x in roles[key] if x.startswith("taken off")]
            r["role"] = "stock" + ("; " + "; ".join(off) if off else (
                ", kept by every upgrade" if any(u["slot"] == r["slot"] and u["kind"] != "stock" for u in ups) else ""))
        else:
            r["role"] = "; ".join(x for x in roles[key] if not x.startswith("taken off")) or "upgrade only"
    return list(rows.values())


def report_text(sc, title=None):
    """The stock / add-on / replacement report: per upgrade what it adds, replaces and takes off, then every part
    file."""
    rows = classify(sc)
    series = {"M": "Motorsport", "H": "Horizon"}.get(sc["series"], "?")
    ups = upgrades(sc)
    lines = [f"== {title or sc['media']}: car scene version {sc['version']} ({series}), "
             f"{len(rows)} part files, {len(ups)} upgrades in {len(sc['upgradable'])} upgradable slots",
             "",
             "Upgrades: each told against the stock of its slot (a body kit's own defaults against the stock car's)"]
    if not any(u["kind"] != "stock" for u in ups):
        lines.append("  none: no upgradable slot has a visual upgrade")
    for u in ups:
        if u["kind"] == "stock":
            continue
        lines.append(f"  {u['label']}:")
        got = diff(u)
        for f, role, w in got:
            lines.append(f"    {f:32} {role}" + (f" ({'over' if role == 'add-on' else 'of'} {w})" if w else ""))
        if not got:
            lines.append("    (the same files as " + (u["ref"]["label"] if u["ref"] else "the stock") + ")")
    lines += ["", "Part files: slot | tiers | stock | upgrade ids | draw groups | assembly | flags | role"]
    for r in rows:
        lines.append("  " + " | ".join((
            r["file"] + (" (+showroom)" if r["showroom"] else ""), r["slot_name"],
            "always" if r["standard"] else ",".join(f"L{x}" for x in r["levels"]),
            "stock" if r["stock"] else "upgrade", ",".join(str(i) for i in r["ids"]) or "-",
            f"0x{r['draw'] & 0xFFFFFFFF:x} ({draw_names(r['draw'])})", r["assembly"] or "-",
            ", ".join(r["flags"]) or "-", r["role"])))
    return "\n".join(lines) + "\n"


def report_file(zip_path, title=None):
    """(text, None) of a car zip's report, or (None, why) when its scene does not read."""
    try:
        return report_text(from_zip(zip_path), title), None
    except (SceneError, KeyError, ValueError, OSError) as e:
        return None, f"{type(e).__name__}: {e}"


# ---------------------------------------------------------------------------------------------- check

def _check_one(path):
    """(name, None | error, scene version, series, model versions, slots) of one car zip."""
    name = os.path.basename(path)
    try:
        sc = from_zip(path)
    except Exception as e:                       # noqa: BLE001 - one car's fault is reported, the others go on
        return name, f"{type(e).__name__}: {e}", None, None, (), ()
    mv = {m["version"] for p in sc["standard"] for m in p["models"]}
    mv |= {m["version"] for p in sc["upgradable"] for _, m in p["shared"]}
    return name, None, sc["version"], sc["series"], tuple(sorted(mv)), tuple(sorted({p["slot"] for p in sc["upgradable"]}))


def cmd_check(args):
    import concurrent.futures
    from collections import Counter
    import jobcount
    files = sorted(str(p) for p in Path(args.folder).glob("*.zip"))
    if not files:
        raise SystemExit(f"{args.folder}: no zips")
    n = args.jobs if args.jobs > 0 else jobcount.default_jobs(per_job=200 << 20, limit=len(files))
    with concurrent.futures.ProcessPoolExecutor(max_workers=n) as pool:
        res = list(pool.map(_check_one, files, chunksize=4))    # in the files' order, as a serial run
    bad = [r for r in res if r[1]]
    ok = [r for r in res if not r[1]]
    print(f"{args.folder}: {len(files)} zips, {len(ok)} read to the last byte, {len(bad)} not ({n} at a time)")
    for r in bad:
        print(f"  {r[0]}: {r[1]}")
    print("  scene versions:", dict(sorted(Counter((r[2], r[3]) for r in ok).items())))
    print("  model versions:", dict(sorted(Counter(r[4] for r in ok).items())))
    slots = Counter(s for r in ok for s in r[5])
    print("  upgradable slots (cars):", ", ".join(f"{slot_name(k)} {v}" for k, v in sorted(slots.items())))
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("report", "parts"):
        p = sub.add_parser(name)
        p.add_argument("path")
    p = sub.add_parser("check")
    p.add_argument("folder")
    p.add_argument("--jobs", type=int, default=0)
    args = ap.parse_args()
    if args.cmd == "check":
        return cmd_check(args)
    sc = from_zip(args.path)
    text = report_text(sc, Path(args.path).stem)
    if args.cmd == "parts":
        text = text[text.index("Part files:"):]
    sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
