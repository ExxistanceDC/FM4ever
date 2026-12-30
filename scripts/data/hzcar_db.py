#!/usr/bin/env python3
"""Database side of a Forza Horizon -> FM4 car port: the car's rows as an FM4 `<n>_merge.slt` patch.

    python hzcar_db.py build <MediaName> <out.slt> [options]   collect, convert, renumber, write
           [--car-id N] [--other-patches <slt> ...]            FM4 car id when Horizon's is taken; the
                                                               patches of the other ports (their ids count
                                                               as taken)
    python hzcar_db.py check <patch.slt> <MediaName> [options] apply the patch to FM4's merged DB
                                                               in memory and check the car end to end
    python hzcar_db.py pi <MediaName> [options]                the FM4 performance-index estimate
    python hzcar_db.py calib [options]                         evidence for the rating / Sim-column
                                                               calibration (Horizon's scale -> FM4's)
    python hzcar_db.py calib-physics [options]                 evidence for the physics conversions
                                                               (fm4_physics)
    --game fm3 (any command): Forza Motorsport 3 as the donor (data\\fm3, fm3_db); its rows get the FM4
    columns FM3 lacks from fm3_fill, steering x 1.2, and its own calibration columns (calib_columns)

Stdlib only (sqlite3).  Method and evidence

How the game applies a patch: files `game:\\media\\db\\patch\\<n>_merge.slt` are attached in
ascending <n> and each table is copied with `INSERT OR REPLACE INTO t SELECT * FROM
filedb.t`, so column order must be FM4's and a primary key that FM4 already uses replaces
FM4's row. This tool therefore (1) builds FM4's effective database (disc + title update +
every car-pack patch, in that order), (2) collects the car's rows from Horizon's effective
database by following its keys (car Id / Ordinal, car body, engines, drivetrains, physics,
torque curves, stock wheel), (3) keeps only FM4 tables and FM4 columns, in FM4's column
order, (4) drops rows FM4 already has identically, renumbers engines, wheels and physics rows
whose key FM4 uses for something else, and fails on any other clash, (5) brings the physics
data a donor game keeps on another scale to FM4's (fm4_physics: Horizon's body downforce and
ABS release points, FM3's centre-of-mass height and fuel tank; the GameDragScale, and for
some race liveries the GameTorqueScale, of an FM4 sibling with the same body where the
registry says so) and re-estimates the performance index and class for FM4, and (6) adds a
ContentOffers row (PubOfferingID = the pack's offer number, LicenseMask 0 = owned by everyone
who has the pack mounted) and ContentOffersMapping rows (car, ContentType 1).

Several ports: Horizon's car ids past ~1518 were allocated independently of
FM4's, so a port may need a new car id (`new_id`): every value derived from the car id (Ordinal /
CarId columns, CarBodyID = id * 1000, car-keyed upgrade and physics ids id * 1000 + n) moves with it,
and the car's string ids become IDS_DisplayName_<new> / IDS_ModelShort_<new>.  Make ids differ too
(Horizon 102 = Eagle, FM4 102 = Hennessey), so MakeID / MakeName and the stock parts' manufacturer
follow FM4's make of the same manufacturer.  `others` holds the rows of the ports built before this
one: an id they use counts as taken, but rows are only ever dropped as "already there" when FM4
itself has them, so every port's pack stays self-contained.
"""
import argparse
import hashlib
import json
import math
import re
import sqlite3
import os
import sys
from collections import Counter, OrderedDict, defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from strtable import key_hash                     # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
# FM4_DATA: another folder laid out like data\ (FM4ever Setup's staging on a player's PC);
# unset, data\ as always.
DATA = Path(os.environ["FM4_DATA"]) if os.environ.get("FM4_DATA") else ROOT / "data"

# Tables of Horizon that hold career / open-world use of a car; FM4 has none of their events.
SKIP_TABLES = {"EventParticipants", "EventRecommendedCars", "EventShowroomChallenges", "FirstTimeCareerDrivers",
               "FreeRoamDrivers", "E3Drivers", "ArcadeCarList", "Demo_CarList", "IECars", "KinectSplitscreenCars",
               "PrizeCarTombola", "Rewards_LoyaltyCars", "ContentOffersMapping", "ContentOffers",
               "CarPIOverrides", "HasCarExperience"}
# Global enumeration tables that only mention a car body/drivetrain id in passing.
GLOBAL_TABLES = {"Powertrains"}
CAR_KEYS = {"ordinal", "carid"}                      # columns holding the car Id
# Tables whose row id no other table refers to: a clash is solved by a new id.
LEAF_TABLES = {"Combo_Colors", "Combo_Colors_Exceptions", "CameraOverrides"}
NEW_ID_BASES = {"wheel": 11000}                      # + car id % 1000; see convert()


# ---- The same packs on every PC (FM4ever Setup converting on the player's machine) ----
# A port's rows depend in two places on donor files that should not matter: the fits over the cars both
# games ship (ratings, simulation figures, downforce: the pool grows with every pack a player has) and
# which ids the ports built before it took (missing when a donor game is absent).  frozen_figures.json
# (numbers only, no game data) holds the dev build's values per port, "<game>:<donor
# id>": "figures" {Data_Car column: value} and "ids" {question: answer}; a port uses them when they are
# there and computes the rest.  FM4_FREEZE_RECORD=<folder> instead records every answer it computes (a
# full build), for a development tool to merge.
FROZEN_FILE = Path(__file__).resolve().parent / "frozen_figures.json"
_FROZEN = None


def _frozen():
    global _FROZEN
    if _FROZEN is None:
        _FROZEN = ({} if os.environ.get("FM4_FREEZE_RECORD") or not FROZEN_FILE.is_file()
                   else json.loads(FROZEN_FILE.read_text(encoding="utf-8")))
    return _FROZEN


def frozen(port, kind, key, compute):
    """The frozen answer to `key` for `port` ("<game>:<donor id>"), else compute() (recorded with
    FM4_FREEZE_RECORD)."""
    entry = _frozen().get(port, {}).get(kind, {})
    if key in entry:
        return entry[key]
    value = compute()
    rec = os.environ.get("FM4_FREEZE_RECORD")
    if rec:
        with open(Path(rec) / f"frozen-{os.getpid()}.jsonl", "a", encoding="utf-8") as fh:
            fh.write(json.dumps({"port": port, "kind": kind, "key": key, "value": value}) + "\n")
    return value


def row_signature(row):
    """A short, stable digest of a row's values (a frozen question's key; no values are stored)."""
    return hashlib.sha1(repr(sorted((k, v) for k, v in row.items())).encode("utf-8")).hexdigest()[:16]


def connect_ro(path):
    return sqlite3.connect(f"file:{Path(path).as_posix()}?mode=ro&immutable=1", uri=True)


def merged_db(base, patches):
    """In-memory copy of `base` with the patches applied as the game does (ascending number)."""
    mem = sqlite3.connect("file:merged?mode=memory&cache=private", uri=True)
    src = connect_ro(base)
    src.backup(mem)
    src.close()

    def number(p):
        return int(Path(p).name.split("_", 1)[0])
    applied = []
    for p in sorted(patches, key=number):
        p = Path(p)
        mode = p.stem.split("_", 1)[1].lower()
        try:
            if mode == "execute":
                mem.executescript(p.read_text(encoding="utf-8", errors="replace"))
            elif mode in ("merge", "insertignore", "overwrite"):
                mem.execute("ATTACH DATABASE ? AS filedb", (f"file:{p.as_posix()}?mode=ro&immutable=1",))
                for name, sql in mem.execute("SELECT name, sql FROM filedb.sqlite_master WHERE type='table'").fetchall():
                    exists = mem.execute("SELECT 1 FROM main.sqlite_master WHERE type='table' AND name=?",
                                         (name,)).fetchone()
                    if mode == "overwrite" and exists:
                        mem.execute(f"DROP TABLE main.[{name}]")
                        exists = None
                    if not exists:
                        mem.execute(sql)
                    verb = "INSERT OR IGNORE" if mode == "insertignore" else "INSERT OR REPLACE"
                    mem.execute(f"{verb} INTO main.[{name}] SELECT * FROM filedb.[{name}]")
                mem.commit()
                mem.execute("DETACH DATABASE filedb")
            else:
                raise ValueError(f"unknown patch mode in {p.name}")
        except (sqlite3.Error, ValueError) as e:
            e.patch = p              # which one: the error alone ("datatype mismatch") doesn't say
            mem.close()
            raise
        applied.append(p.name)
    mem.commit()
    return mem, applied


def default_fm4_patches():
    pats = list((DATA / "research" / "tu_media" / "db" / "patch").glob("*_*.*"))
    pats += list((DATA / "horizon" / "fm4dlc").glob("*/main/media/db/patch/*_*.*"))
    return pats


HZ_TU_MEDIA = DATA / "horizon" / "tu" / "media"     # Horizon's title update 0.0.4.12, media.zip extracted


def default_hz_db():
    """Horizon's title update ships a whole new gamedb.slt (it replaces the disc's) plus a patch;
    without the extraction, the disc's."""
    tu = HZ_TU_MEDIA / "db" / "gamedb.slt"
    return tu if tu.is_file() else DATA / "horizon" / "disc" / "media" / "db" / "gamedb.slt"


def default_hz_patches():
    return (list((DATA / "horizon" / "dlc").glob("*/main/media/db/patch/*_*.*"))
            + list((HZ_TU_MEDIA / "db" / "patch").glob("*_*.*")))


def ports_db(patches):
    """In-memory database with the rows of other ports' patches (tables as the patches declare them,
    no keys): the ids they use count as taken when this port renumbers."""
    mem = sqlite3.connect("file:ports?mode=memory&cache=private", uri=True)
    for p in patches:
        ports_db_add(mem, p)
    return mem


def ports_db_add(mem, p):
    """One more port's patch into a ports_db() database (the batch grows one database a car instead of making it again
    from every earlier patch: the same tables and rows in the same order)."""
    mem.execute("ATTACH DATABASE ? AS filedb", (f"file:{Path(p).as_posix()}?mode=ro&immutable=1",))
    for name, sql in mem.execute("SELECT name, sql FROM filedb.sqlite_master WHERE type='table'").fetchall():
        if not mem.execute("SELECT 1 FROM main.sqlite_master WHERE type='table' AND name=?", (name,)).fetchone():
            mem.execute(sql)
        mem.execute(f"INSERT INTO main.[{name}] SELECT * FROM filedb.[{name}]")
    mem.commit()
    mem.execute("DETACH DATABASE filedb")


def string_id(name, table="Data_Car"):
    """The database form `_&<n>` of a string name: (table hash << 16) | key."""
    return f"_&{(key_hash(table) << 16) | key_hash(name)}"


def map_make(f, h, make_id):
    """(FM4 make id, reason) for a Horizon make id: the same id when both games give it the same
    manufacturer code, else FM4's make with that code (Horizon 105 VIP -> FM4 104 VIP), else FM4's
    make of the same name (Horizon 102 EAE "Eagle" -> FM4 87 EAG "Eagle")."""
    # FM3's List_CarMake has no IconPathBase (FM4 added it): then code and id only
    icon = "IconPathBase" if "IconPathBase" in columns(h, "List_CarMake") else "NULL"
    hz = h.execute(f"SELECT ManufacturerCode, {icon} FROM List_CarMake WHERE ID=?", (make_id,)).fetchone()
    if hz is None:
        raise SystemExit(f"make {make_id} not in Horizon's List_CarMake")
    same = f.execute("SELECT ManufacturerCode FROM List_CarMake WHERE ID=?", (make_id,)).fetchone()
    if same and same[0] == hz[0]:
        return make_id, "same id and manufacturer code in both games"
    r = f.execute("SELECT ID FROM List_CarMake WHERE ManufacturerCode=?", (hz[0],)).fetchone()
    if r:
        return r[0], f"FM4's make with Horizon's manufacturer code {hz[0]}"
    r = f.execute("SELECT ID FROM List_CarMake WHERE lower(IconPathBase)=lower(?)", (hz[1],)).fetchone()
    if r:
        return r[0], f"FM4's make named {hz[1]} (Horizon code {hz[0]} is not in FM4)"
    raise SystemExit(f"Horizon make {make_id} ({hz[0]} / {hz[1]}) has no FM4 equivalent")


def fm4_db(args):
    """FM4's effective database (disc + title update + its packs) plus the new makes of the registry
    (hzmakes.py), which the shared strings pack adds in game: a port may name one in `make`, and
    map_make finds one by its manufacturer code (Horizon's Bowler 100 BOW, Eagle 102 EAE).

    FM4_FM4DB_CACHE=<folder> (hzbatch.py build sets it for its car processes): the merged
    database is kept there, keyed by its inputs (the base and patch files' paths, sizes and times, the
    makes, this code), and later processes copy it in instead of merging again. An SQLite backup copies
    the pages as they are, so the copy answers every query as the merged database would."""
    import hzmakes
    patches = default_fm4_patches() if args.fm4_patches is None else args.fm4_patches
    makes = hzmakes.makes_of(hzmakes.load_registry(getattr(args, "registry", None) or hzmakes.REGISTRY))
    cache = os.environ.get("FM4_FM4DB_CACHE")
    path = None
    if cache:
        def stamp(p):
            st = os.stat(p)
            return [str(Path(p).resolve()), st.st_size, st.st_mtime_ns]
        code = [hashlib.sha1(Path(m.__file__).read_bytes()).hexdigest() for m in (sys.modules[__name__], hzmakes)]
        key = hashlib.sha1(json.dumps([stamp(args.fm4_db), [stamp(p) for p in patches], makes, code],
                                      sort_keys=True, default=str).encode("utf-8")).hexdigest()[:20]
        path = Path(cache) / f"fm4db-{key}.slt"
        if path.is_file() and path.with_suffix(".json").is_file():
            mem = sqlite3.connect("file:merged?mode=memory&cache=private", uri=True)
            src = connect_ro(path)
            src.backup(mem)
            src.close()
            return mem, json.loads(path.with_suffix(".json").read_text(encoding="utf-8"))
    db, applied = merged_db(Path(args.fm4_db), patches)
    if makes and hzmakes.apply(db, makes):
        applied.append(f"new makes {', '.join(str(m['id']) for m in makes)} (hzmakes.py)")
    if path is not None:
        # written under temporary names, then renamed: a process never reads half a file
        path.parent.mkdir(parents=True, exist_ok=True)
        tmp = path.with_name(f"{path.stem}-{os.getpid()}.tmp")
        disk = sqlite3.connect(str(tmp))
        db.backup(disk)
        disk.close()
        tmpj = tmp.with_suffix(".jtmp")
        tmpj.write_text(json.dumps(applied), encoding="utf-8")
        try:
            os.replace(tmpj, path.with_suffix(".json"))
            os.replace(tmp, path)
        except OSError:
            # another process has it open (it wrote the same database): this one's copy is not needed
            for t in (tmp, tmpj):
                if t.exists():
                    t.unlink()
    return db, applied


def hz_db(args):
    return merged_db(Path(args.hz_db), default_hz_patches() if args.hz_patches is None else args.hz_patches)


# Donor games (registry `game`): "fh1" = Forza Horizon (the default: its disc, title
# update and download packs, as above), "fh2" = Forza Horizon 2 for Xbox 360 (its disc alone: it had no
# downloads, and no title update was provided).  FH2-360 runs on FH1's engine and formats, so the same
# converter takes it with its own paths.  "fm3" = Forza Motorsport 3 (data\fm3: disc 1 and every
# package's database patch, as fm3_cars.merged_db applies them; its title update 4 changes no car row);
# its models go through fm3conv.py and its database rows through fm3_fill.
# "fh2ff" = Forza Horizon 2 Presents Fast & Furious (Xbox 360, title 4D530AB5): a standalone game on
# FH2-360's engine build with FH2-360's formats, read like FH2-360 from its own file tree alone (no title
# update, no downloads).
GAMES = ("fh1", "fh2", "fm3", "fh2ff")
GAME_NAMES = {"fh1": "Forza Horizon", "fh2": "Forza Horizon 2", "fm3": "Forza Motorsport 3",
              "fh2ff": "Forza Horizon 2 Presents Fast & Furious"}
FH2_ROOT = DATA / "fh2" / "disc"
FH2FF_ROOT = DATA / "fh2ff" / "disc"
FM3_ROOT = DATA / "fm3"
# Horizon-engine donor games read from one file tree alone (args.<game>_root, else the default)
TREE_ROOTS = {"fh2": FH2_ROOT, "fh2ff": FH2FF_ROOT}
# The donor games in Horizon's formats (hzcar.py's converter, Horizon's physics conversions)
HORIZON_GAMES = ("fh1", "fh2", "fh2ff")


def game_of(car):
    """The donor game of a registry entry."""
    g = car.get("game") or "fh1"
    if g not in GAMES:
        raise SystemExit(f"{car.get('media')}: unknown game {g!r} (one of {', '.join(GAMES)})")
    return g


def tree_root(args, game):
    """The file tree of a donor game in TREE_ROOTS (--fh2-root / --fh2ff-root, else data\\<game>\\disc)."""
    return Path(getattr(args, f"{game}_root", None) or TREE_ROOTS[game])


def tree_db_path(args, game):
    return tree_root(args, game) / "media" / "db" / "gamedb.slt"


def fh2_db_path(args=None):
    return tree_db_path(args, "fh2")


def fm3_db(args=None):
    """FM3's effective database: disc 1's gamedb.slt plus every package's media\\db\\patch, applied as
    the game does (fm3_cars.merged_db)."""
    import fm3_cars
    root = Path(getattr(args, "fm3_root", None) or FM3_ROOT)
    pats = fm3_cars.patch_files(sorted(p for p in (root / "packs").glob("*/[Mm]edia/[Dd][Bb]/[Pp]atch")))
    db = fm3_cars.merged_db(root / "disc1" / "Media" / "DB" / "gamedb.slt", pats, log=lambda s: None)
    db.row_factory = None
    return db, [p.name for _, _, p in pats]


def donor_present(args, game):
    """Whether a donor game's database is here (FM4ever Setup converts the games a player has)."""
    if game in TREE_ROOTS:
        return tree_db_path(args, game).is_file()
    if game == "fm3":
        return (Path(getattr(args, "fm3_root", None) or FM3_ROOT) / "disc1" / "Media" / "DB" / "gamedb.slt").is_file()
    return Path(getattr(args, "hz_db", None) or default_hz_db()).is_file()


def donor_db(args, game):
    """(merged database, patches applied) of a donor game."""
    if game in TREE_ROOTS:
        return merged_db(tree_db_path(args, game), [])
    if game == "fm3":
        return fm3_db(args)
    return hz_db(args)


def tables_of(db):
    return [r[0] for r in db.execute("SELECT name FROM sqlite_master WHERE type='table' ORDER BY name")]


def columns(db, t):
    return [r[1] for r in db.execute(f"PRAGMA table_info([{t}])")]


def col_types(db, t):
    return [(r[1], r[2]) for r in db.execute(f"PRAGMA table_info([{t}])")]


def pk_of(db, t):
    return [r[1] for r in db.execute(f"PRAGMA table_info([{t}])") if r[5]]


def rows_where(db, t, col, values):
    values = list(values)
    if not values:
        return []
    cols = columns(db, t)
    q = f"SELECT * FROM [{t}] WHERE [{col}] IN ({','.join('?' * len(values))})"
    return [OrderedDict(zip(cols, r)) for r in db.execute(q, values)]


def find_col(cols, *names):
    low = {c.lower(): c for c in cols}
    for n in names:
        if n.lower() in low:
            return low[n.lower()]
    return None


# ----------------------------------------------------------------------------------------------
# Collect the car's rows from Horizon

def fm4_levels(f):
    """{List_Upgrade* table: set of Level values FM4's own rows use}.  Horizon's rally upgrades (title
    update `Upgrades` 268/271/272: rally tyres level 5, rally springs and transmission level 4, plus a
    twelfth rear tyre width) have levels FM4's upgrade shop has no entry for."""
    out = {}
    for t in tables_of(f):
        if t.startswith("List_Upgrade") and "Level" in columns(f, t):
            out[t] = {r[0] for r in f.execute(f"SELECT DISTINCT Level FROM [{t}]")}
    return out


def collect(h, car_id, levels=None, dropped=None):
    """{table: [row dict]} of every Horizon row that belongs to the car, and the key sets used.
    levels: fm4_levels(); upgrade rows at other levels are left out (counted in `dropped`)."""
    out = defaultdict(list)
    seen = defaultdict(set)

    def add(t, rows):
        cols = columns(h, t)
        for r in rows:
            key = tuple(r.values())
            if key not in seen[t]:
                seen[t].add(key)
                out[t].append(r)

    dc = rows_where(h, "Data_Car", "Id", [car_id])
    if not dc:
        raise SystemExit(f"car {car_id} not in Horizon's Data_Car")
    add("Data_Car", dc)
    keys = {"car": {car_id}}
    keys["carbody"] = {r["CarBodyID"] for r in rows_where(h, "List_UpgradeCarBody", "Ordinal", [car_id])}
    keys["engine"] = {r["EngineID"] for r in rows_where(h, "List_UpgradeEngine", "Ordinal", [car_id])}
    keys["drivetrain"] = {r["DrivetrainID"] for r in rows_where(h, "List_UpgradeDrivetrain", "Ordinal", [car_id])}
    keys["wheel"] = {dc[0]["StockWheelID"]}
    tables = tables_of(h)
    for t in tables:
        if t in SKIP_TABLES or t in GLOBAL_TABLES or t.startswith("NewProfile_") or t == "Data_Car":
            continue
        cols = columns(h, t)
        c = next((x for x in cols if x.lower() in CAR_KEYS), None)
        if c:
            add(t, rows_where(h, t, c, keys["car"]))
            # a table keyed by car (List_UpgradeEngine, List_UpgradeDrivetrain, List_UpgradeCarBody,
            # Combo_Engines) also names engines / drivetrains / bodies other cars share: car key only
            continue
        c = find_col(cols, "CarBodyID")
        if c:
            add(t, rows_where(h, t, c, keys["carbody"]))
        c = find_col(cols, "EngineID")
        if c and t != "Combo_Engines":
            add(t, rows_where(h, t, c, keys["engine"]))
        c = find_col(cols, "DrivetrainID")
        if c:
            add(t, rows_where(h, t, c, keys["drivetrain"]))
    if levels:
        phys_cols = ("FrontSpringDamperPhysicsID", "RearSpringDamperPhysicsID", "AntiSwayPhysicsID", "AeroPhysicsID")
        gone, kept_refs = set(), set()
        for t in list(out):
            if t in levels and out[t] and "Level" in out[t][0]:
                keep = [r for r in out[t] if r["Level"] in levels[t]]
                for r in out[t]:
                    refs = {r[c] for c in phys_cols if r.get(c) is not None}
                    if r["Level"] in levels[t]:
                        kept_refs |= refs
                        continue
                    gone |= refs
                    if dropped is not None:
                        dropped[f"{t} level {r['Level']}"] = dropped.get(f"{t} level {r['Level']}", 0) + 1
                out[t] = keep
        # physics rows (keyed by the car's Ordinal) that only the left-out upgrades used
        for t, col in (("List_SpringDamperPhysics", "SpringDamperPhysicsID"), ("List_AntiSwayPhysics", "AntiSwayPhysicsID")):
            if t in out:
                before = len(out[t])
                out[t] = [r for r in out[t] if not (r[col] in gone and r[col] not in kept_refs)]
                if dropped is not None and len(out[t]) != before:
                    dropped[f"{t} (used only by those)"] = before - len(out[t])
    add("Data_CarBody", rows_where(h, "Data_CarBody", "Id", keys["carbody"]))
    add("Data_Engine", rows_where(h, "Data_Engine", "EngineID", keys["engine"]))
    add("Data_Drivetrain", rows_where(h, "Data_Drivetrain", "DrivetrainID", keys["drivetrain"]))
    add("List_Wheels", rows_where(h, "List_Wheels", "ID", keys["wheel"]))
    if "WheelExceptions" in tables:
        add("WheelExceptions", rows_where(h, "WheelExceptions", "WheelID", keys["wheel"]))
    if "CarTrackOffsets" in tables:
        # the car's wheel track offsets, keyed by `Id` = car id (not a CAR_KEYS column); FM3 has rows for 26
        # of its 84 ports, Horizon's databases for none
        add("CarTrackOffsets", rows_where(h, "CarTrackOffsets", "Id", keys["car"]))
    # physics blocks and torque curves referenced by the upgrade rows
    keys["aero"] = {r["AeroPhysicsID"] for t in ("List_UpgradeCarBodyFrontBumper", "List_UpgradeRearWing")
                    for r in out.get(t, []) if r.get("AeroPhysicsID") is not None}
    keys["antisway"] = {r["AntiSwayPhysicsID"] for t in ("List_UpgradeAntiSwayFront", "List_UpgradeAntiSwayRear")
                        for r in out.get(t, []) if r.get("AntiSwayPhysicsID") is not None}
    keys["springdamper"] = {r[c] for r in out.get("List_UpgradeSpringDamper", [])
                            for c in ("FrontSpringDamperPhysicsID", "RearSpringDamperPhysicsID") if r.get(c) is not None}
    keys["torque"] = {r["TorqueCurveFullThrottleID"] for r in out.get("List_UpgradeEngineCamshaft", [])
                      if r.get("TorqueCurveFullThrottleID") is not None}
    add("List_AeroPhysics", rows_where(h, "List_AeroPhysics", "AeroPhysicsID", keys["aero"]))
    add("List_AntiSwayPhysics", rows_where(h, "List_AntiSwayPhysics", "AntiSwayPhysicsID", keys["antisway"]))
    add("List_SpringDamperPhysics", rows_where(h, "List_SpringDamperPhysics", "SpringDamperPhysicsID",
                                               keys["springdamper"]))
    add("List_TorqueCurve", rows_where(h, "List_TorqueCurve", "TorqueCurveID", keys["torque"]))
    return out, keys


# ----------------------------------------------------------------------------------------------
# Convert to FM4

def same_row(fm4_row, hz_row, cols):
    for c in cols:
        a, b = fm4_row.get(c), hz_row.get(c)
        if isinstance(a, float) or isinstance(b, float):
            if a is None or b is None or abs(float(a) - float(b)) > 1e-6 * max(1.0, abs(float(a))):
                return False
        elif a != b:
            return False
    return True


def fm4_row_by_pk(f, t, pk, value):
    cols = columns(f, t)
    r = f.execute(f"SELECT * FROM [{t}] WHERE [{pk}]=?", (value,)).fetchone()
    return OrderedDict(zip(cols, r)) if r else None


def choose_free(f, used_check, start):
    v = start
    while used_check(v):
        v += 1
    return v


_PI_FIT = {}


def pi_fit(f, h, car_id, k=15):
    """Local linear fit of FM4 PerformanceIndex on Horizon's over the cars both games share
    (same Id and MediaName), using the k shared cars nearest in Horizon PI.  Returns
    (estimate, neighbours, leave-one-out median absolute error in display PI).  Kept per process for the same two
    databases unchanged (their connections and change counts): the batch asks it of each car twice."""
    key = (id(f), f.total_changes, id(h), h.total_changes, car_id, k)
    hit = _PI_FIT.get(key)
    if hit is not None and hit[0] is f and hit[1] is h:
        est, near, err, n = hit[2]
        return est, list(near), err, n
    res = _pi_fit(f, h, car_id, k)
    if len({(id(v[0]), id(v[1])) for v in _PI_FIT.values()} | {(id(f), id(h))}) > 8:
        _PI_FIT.clear()                            # the entries hold their databases: a few pairs of them kept
    _PI_FIT[key] = (f, h, (res[0], list(res[1]), res[2], res[3]))
    return res


def _pi_fit(f, h, car_id, k=15):
    fm = {r[0]: (r[1], r[2]) for r in f.execute("SELECT Id, MediaName, PerformanceIndex FROM Data_Car")}
    hz = {r[0]: (r[1], r[2]) for r in h.execute("SELECT Id, MediaName, PerformanceIndex FROM Data_Car")}
    pairs = [(hz[i][1], fm[i][1], i) for i in fm if i in hz and fm[i][0] == hz[i][0] and i != car_id
             and fm[i][1] and hz[i][1]]
    x0 = hz[car_id][1]
    import car_native
    L = car_native.lib()
    if L is not None and len(pairs) > 1 and all(type(p[0]) is float and type(p[1]) is float for p in pairs) \
            and type(x0) is float:
        # the fits in C (fm4cars): the same sums (CPython's compensated float sum), the same neighbours
        import array
        import ctypes
        a = lambda arr: ctypes.c_void_p(arr.buffer_info()[0])         # noqa: E731
        px, py = array.array("d", [p[0] for p in pairs]), array.array("d", [p[1] for p in pairs])
        est_c, near_c, loo = array.array("d", [0.0]), array.array("q", [0] * k), array.array("d", bytes(8 * len(pairs)))
        nn = L.fm4cars_pi_fit(a(px), a(py), len(pairs), x0, k, a(est_c), a(near_c), a(loo))
        if nn > 0:
            classes = class_table(f)
            errs = sorted(abs(display_pi(classes, loo[i]) - display_pi(classes, p[1])) for i, p in enumerate(pairs))
            return est_c[0], [pairs[i] for i in near_c[:nn]], errs[len(errs) // 2], len(pairs)

    def predict(x, pool):
        near = sorted(pool, key=lambda p: abs(p[0] - x))[:k]
        n = len(near)
        mx = sum(p[0] for p in near) / n
        my = sum(p[1] for p in near) / n
        sxx = sum((p[0] - mx) ** 2 for p in near)
        b = sum((p[0] - mx) * (p[1] - my) for p in near) / sxx if sxx else 0.0
        return my + b * (x - mx), near

    est, near = predict(x0, pairs)
    classes = class_table(f)
    errs = sorted(abs(display_pi(classes, predict(p[0], [q for q in pairs if q is not p])[0])
                      - display_pi(classes, p[1])) for p in pairs)
    return est, near, errs[len(errs) // 2], len(pairs)


# Data_Car columns whose scale differs between the games.  Evidence:
# `hzcar_db.py calib`, median leave-one-out error over the 150 cars both games share (same Id and
# MediaName) of identity / local linear fit (15 nearest) / ratio to a variant sibling (same make and
# model family, value within 5 %): HandlingRating 3.25 / 0.102 / 0.084, BrakingRating 3.15 / 0.103 /
# 0.086 (Horizon rates the 458 Italia 9.24 handling where FM4 says 6.05).  Each column uses the method
# with the smallest median (LaunchRating: identity 0.222 vs fit 0.235 is a tie, the fit's 90th
# percentile is better); a car gets the ratio only when its sibling is such a variant in both games.
CALIB_FIT = ("HandlingRating", "BrakingRating", "LaunchRating", "SimTimeTo60MPH", "SimTimeTo100MPH",
             "SimTimeQuarterMile", "SimSpeedQuarterMile", "SimLatGees60MPH", "SimLatGees120MPH",
             "SimBrakeDistance60MPH", "SimBrakeDistance100MPH")
CALIB_RATIO = ("HandlingRating", "BrakingRating", "LaunchRating", "SimTimeTo60MPH", "SimTimeTo100MPH",
               "SimTimeQuarterMile", "SimSpeedQuarterMile", "SimBrakeDistance60MPH", "SimBrakeDistance100MPH",
               "SimTopSpeed")
CALIB_KEEP = ("SpeedRating", "AccelerationRating", "SimTopSpeed", "SimPeakPower", "SimPeakTorque", "CurbWeight",
              "Time:0-60-sec", "Time:0-100-sec", "QuarterMileTime-sec", "QuarterMileSpeed-mph", "TopSpeed-mph")
RATINGS = ("HandlingRating", "BrakingRating", "LaunchRating", "SpeedRating", "AccelerationRating")
# FM3 -> FM4 (`hzcar_db.py calib --game fm3`, the 406 cars both games share, median leave-one-out error
# identity / fit / ratio): FM4 retuned every rating, SpeedRating and AccelerationRating too (0.49 / 0.10
# / 0.081 and 1.65 / 0.032 / 0.069), HandlingRating 0.28 / 0.084 / 0.064, LaunchRating 1.31 / 0.14 /
# 0.051, SimTopSpeed 0.21 / 0.61 / 0.155, SimSpeedQuarterMile 0.167 / 0.21 / 0.153; the power, torque,
# weight and spec columns are equal in every pair.  Each column takes the method with the smallest
# median: the fit where it beats identity, the ratio (a variant sibling) where it beats both.
CALIB_FIT_FM3 = ("HandlingRating", "BrakingRating", "LaunchRating", "SpeedRating", "AccelerationRating",
                 "SimTimeTo60MPH", "SimTimeTo100MPH", "SimTimeQuarterMile", "SimLatGees60MPH", "SimLatGees120MPH",
                 "SimBrakeDistance60MPH", "SimBrakeDistance100MPH")
CALIB_RATIO_FM3 = ("HandlingRating", "BrakingRating", "LaunchRating", "SpeedRating", "SimTimeTo60MPH",
                   "SimTimeTo100MPH", "SimTimeQuarterMile", "SimSpeedQuarterMile", "SimLatGees60MPH",
                   "SimLatGees120MPH", "SimBrakeDistance60MPH", "SimBrakeDistance100MPH", "SimTopSpeed")


def calib_columns(game):
    """(fit columns, ratio columns) of a donor game."""
    return (CALIB_FIT_FM3, CALIB_RATIO_FM3) if game == "fm3" else (CALIB_FIT, CALIB_RATIO)


def _linfit(pts, x):
    n = len(pts)
    mx = sum(p[0] for p in pts) / n
    my = sum(p[1] for p in pts) / n
    sxx = sum((p[0] - mx) ** 2 for p in pts)
    b = sum((p[0] - mx) * (p[1] - my) for p in pts) / sxx if sxx else 0.0
    return my + b * (x - mx)


def shared_pairs(f, h, col, exclude=None):
    """[(Horizon value, FM4 value)] of a Data_Car column over the cars both games share."""
    fm = {r[0]: (r[1], r[2]) for r in f.execute(f"SELECT Id, MediaName, [{col}] FROM Data_Car")}
    hz = {r[0]: (r[1], r[2]) for r in h.execute(f"SELECT Id, MediaName, [{col}] FROM Data_Car")}
    return [(hz[i][1], fm[i][1]) for i in fm if i in hz and i != exclude and fm[i][0] == hz[i][0]
            and fm[i][1] is not None and hz[i][1] is not None]


def variant_sibling(f, h, hz_id, sibling, force=False):
    """FM4 sibling's Id when it is the same model in both games (same MediaName and Id in both, same
    FamilyModelID as the port in Horizon, not the generic family 1; `force`: the registry says so),
    else None."""
    if not sibling:
        return None
    fs = f.execute("SELECT Id FROM Data_Car WHERE MediaName=?", (sibling,)).fetchone()
    hs = h.execute("SELECT Id, FamilyModelID FROM Data_Car WHERE MediaName=?", (sibling,)).fetchone()
    car = h.execute("SELECT FamilyModelID FROM Data_Car WHERE Id=?", (hz_id,)).fetchone()
    if fs and hs and fs[0] == hs[0] and car and (force or (car[0] == hs[1] and car[0] != 1)):
        return fs[0]
    return None


def card_rating(v):
    """A port's dealership rating as stored: a value within 0.05 of a clamp (3.0 / 10.0) becomes the
    clamp.  Why: the card prints one decimal unless the value is a
    whole number, so the clamp 10.0 reads "10" (Veyron Super Sport Speed) while the LaFerrari's computed
    Speed 9.997896 read "10.0".  FM4's own cars at the top are nearly all at the clamp (Speed 10.0 x10,
    one rating in [9.95, 10): Sesto Elemento Launch 9.990908), so the clamp is how FM4's cards read
    there.  The change is under 0.05 of a rating (invisible on the bar); the registry keeps the exact
    computed value, `hzbatch.py owned-pi` compares built cards against card_rating(computed)."""
    if v >= 9.95:
        return 10.0
    if v < 3.05:
        return 3.0
    return v


def calibrate_ratings(f, h, hz_id, dc, sibling, report, force_variant=False, game="fh1", measured=None):
    """Bring Horizon's rating and simulation columns of `dc` (an FM4-column Data_Car row) to FM4's
    scale: ratio to a variant sibling (FM4_sib * HZ_car / HZ_sib) for the CALIB_RATIO columns, else the
    local linear fit for the CALIB_FIT columns; the rest stay (same scale in both games).  FM3 has its
    own column sets (calib_columns).

    `measured` (registry `card_ratings`): the five ratings the game computes for the owned
    stock car (`fm4_debug_pi_log`, `hzbatch.py owned-pi --write`), the very values the garage shows.
    They are stored as they are, and the estimate above stays only for the columns not measured (the
    Sim* columns, which the game does not compute for an owned car: its figures object holds constants
    there) and for a new port that has not been measured yet."""
    calib_fit, calib_ratio = calib_columns(game)
    sib = variant_sibling(f, h, hz_id, sibling, force_variant)
    out = OrderedDict()
    for col, v in (measured or {}).items():
        if col in RATINGS and col in dc:
            card = card_rating(v)
            out[col] = f"{dc[col]:.4g} -> {v:.6g} (measured in game)" + \
                ("" if card == v else f" -> {card:g} (card_rating: reads as the clamp)")
            dc[col] = round(card, 6)
    for col in dict.fromkeys(calib_fit + calib_ratio):
        x = dc.get(col)
        if x is None or (measured and col in measured):
            continue
        fz = _frozen().get(f"{game}:{hz_id}", {}).get("figures", {})
        if col in fz:
            # the dev build's figure, also where this PC lacks what it came from (a sibling in an
            # FM4 pack not installed)
            dc[col] = round(fz[col], 6)
            out[col] = f"{x:.4g} -> {fz[col]:.4g} (the dev build's)"
            continue
        method = None
        if sib is not None and col in calib_ratio:
            hs = h.execute(f"SELECT [{col}] FROM Data_Car WHERE Id=?", (sib,)).fetchone()[0]
            fs = f.execute(f"SELECT [{col}] FROM Data_Car WHERE Id=?", (sib,)).fetchone()[0]
            if hs and fs:
                y, method = fs * x / hs, f"ratio to {sibling}"
        if method is None and col in calib_fit:
            if x == 0:
                continue                                   # 0 = not reached (e.g. 100 mph); FM4 keeps 0 too
            pts = [p for p in shared_pairs(f, h, col, exclude=hz_id) if p[0] and p[1]]
            near = sorted(pts, key=lambda p: abs(p[0] - x))[:15]
            y, method = _linfit(near, x), "fit"
        if method is None:
            continue
        if col in RATINGS:
            y = card_rating(max(3.0, min(10.0, y)))        # FM4's ratings run 3.0 .. 10.0
        elif y < 0:
            y = 0.0
        y = frozen(f"{game}:{hz_id}", "figures", col, lambda: round(y, 6))   # the same on every PC
        dc[col] = round(y, 6)
        out[col] = f"{x:.4g} -> {y:.4g} ({method})"
    report["ratings to FM4's scale"] = out
    return sib


def calib_table(f, h, game="fh1"):
    """Evidence for CALIB_*: per column the median leave-one-out error of identity, the local fit and
    the ratio to a variant sibling (same make and model family, value within 5 %) over shared cars."""
    rows = []
    fam = {r[0]: (r[1], r[2]) for r in f.execute("SELECT Id, MakeID, FamilyModelID FROM Data_Car")}
    calib_fit, calib_ratio = calib_columns(game)
    for col in dict.fromkeys(calib_fit + calib_ratio + CALIB_FIT + CALIB_RATIO + CALIB_KEEP + ("PerformanceIndex",)):
        fm = {r[0]: (r[1], r[2]) for r in f.execute(f"SELECT Id, MediaName, [{col}] FROM Data_Car")}
        hz = {r[0]: (r[1], r[2]) for r in h.execute(f"SELECT Id, MediaName, [{col}] FROM Data_Car")}
        pts = {i: (hz[i][1], fm[i][1]) for i in fm if i in hz and fm[i][0] == hz[i][0]
               and fm[i][1] is not None and hz[i][1] is not None}
        e_id, e_fit, e_rat = [], [], []
        for i, (x, y) in pts.items():
            pool = [p for k, p in pts.items() if k != i]
            e_id.append(abs(x - y))
            e_fit.append(abs(_linfit(sorted(pool, key=lambda p: abs(p[0] - x))[:15], x) - y))
            sibs = [k for k in pts if k != i and fam[k][0] == fam[i][0] and fam[k][1] == fam[i][1] != 1
                    and abs(pts[k][0] - x) <= 0.05 * abs(x) + 1e-9 and pts[k][0]]
            if sibs:
                s = min(sibs, key=lambda k: abs(pts[k][0] - x))
                e_rat.append(abs(pts[s][1] * x / pts[s][0] - y))

        def med(v):
            return sorted(v)[len(v) // 2] if v else float("nan")
        rows.append((col, len(pts), med(e_id), med(e_fit), len(e_rat), med(e_rat)))
    return rows


def class_table(f):
    return [(r[0], r[1], r[2]) for r in
            f.execute("SELECT Id, MaxPerformanceIndex, MaxDisplayPerformanceIndex FROM CarClasses ORDER BY Id")]


def display_pi(classes, pi):
    """Piecewise-linear map of the stored index (0-1) to the displayed PI over FM4's class limits."""
    prev_x, prev_y = 0.0, 100
    for _, x, y in classes:
        if pi <= x:
            if x == prev_x:
                return y
            return int(round(prev_y + (y - prev_y) * (pi - prev_x) / (x - prev_x)))
        prev_x, prev_y = x, y
    return classes[-1][2]


def class_of(classes, pi):
    for cid, x, _ in classes:
        if pi <= x:
            return cid
    return classes[-1][0]


def renumber_car(rows, keys, old, new, report):
    """Move every value derived from car id `old` to `new` in the collected Horizon rows: in columns
    named Ordinal or *Id, `old` -> `new` and `old * 1000 + n` -> `new * 1000 + n`
    (Data_Car.Id / ModelId, Ordinal / CarId, CarBodyID, car-keyed upgrade, colour,
    part-position and physics ids). Values left in other columns are reported."""
    touched = Counter()

    def m(v):
        if isinstance(v, int) and not isinstance(v, bool) and v >= 0:
            if v == old:
                return new
            if v // 1000 == old:
                return new * 1000 + v % 1000
        return v
    for t, rs in rows.items():
        for r in rs:
            for c in list(r.keys()):
                lc = c.lower()
                if lc == "ordinal" or lc.endswith("id"):
                    nv = m(r[c])
                    if nv != r[c]:
                        r[c] = nv
                        touched[f"{t}.{c}"] += 1
    # Data_Car.Thumbnail is a path naming the car id (game:\Media\UI\Textures\Thumbnails\Thumbnail_<id>.xds);
    # left as Horizon's, the car-select screens showed FM4's own car of that id, or nothing above 1637
    # (the Eagle Speedster as the Aston V8 Vantage, Thumbnail_1519).
    thumb = re.compile(rf"(?i)(thumbnail_){old}(\.xds)\b")
    for t, rs in rows.items():
        for r in rs:
            for c, v in r.items():
                if isinstance(v, str) and thumb.search(v):
                    r[c] = thumb.sub(rf"\g<1>{new}\g<2>", v)
                    touched[f"{t}.{c}"] += 1
    for k in keys:
        keys[k] = {m(v) for v in keys[k]}
    left = Counter(f"{t}.{c}" for t, rs in rows.items() for r in rs for c, v in r.items()
                   if isinstance(v, int) and not isinstance(v, bool) and v > 0 and (v == old or v // 1000 == old))
    texts = Counter(f"{t}.{c}" for t, rs in rows.items() for r in rs for c, v in r.items()
                    if isinstance(v, str) and re.search(rf"(?<!\d){old}(?!\d)", v))
    report["car id renumbered"] = f"{old} -> {new} ({sum(touched.values())} values in {len(touched)} columns)"
    if left:
        report["car id: values left as they are (not id columns)"] = dict(left)
    if texts:
        report["car id: text values still naming the old id"] = dict(texts)


def display_pi_exact(classes, pi):
    """display_pi() without the rounding."""
    prev_x, prev_y = 0.0, 100
    for _, x, y in classes:
        if pi <= x:
            return float(y) if x == prev_x else prev_y + (y - prev_y) * (pi - prev_x) / (x - prev_x)
        prev_x, prev_y = x, y
    return float(classes[-1][2])


def pi_from_display(classes, display):
    """The stored PerformanceIndex whose display_pi() is `display` (inverse of the class-table map)."""
    prev_x, prev_y = 0.0, 100
    for _, x, y in classes:
        if display <= y:
            return round(prev_x + (display - prev_y) * (x - prev_x) / (y - prev_y), 6)
        prev_x, prev_y = x, y
    return classes[-1][1]


# ----------------------------------------------------------------------------------------------
# Physics on FM4's scale
#
# Over the cars a donor game and FM4 both ship (same Id and MediaName), these physics columns are on
# another scale (0 % of the pairs equal; the doc's section 2 compares every column):
#   Horizon / FH2-360  Data_Car.BodyAeroForwardDownforceFront / Rear   (another scale)
#                      List_UpgradeBrakes.ReleasePointABSRearNoSteer / FullSteer   (a fixed map)
#   FM3                List_UpgradeCarBodyWeight.CMHeight   (FM3 measures it from another reference);
#                      Data_Engine.GasTankSize   (20 in every FM3 engine)
# The other columns are equal in most pairs, with single cars retuned in both directions; the ratings
# and Sim* figures are calibrated separately (calibrate_ratings).  Measured in game: only the downforce
# and FM3's CMHeight change the PI the game computes.
DF_COLS = ("BodyAeroForwardDownforceFront", "BodyAeroForwardDownforceRear")
# FM4 splits a car's body downforce at a fixed share: a lift (negative) total 55 % front, a downforce
# total 40 % front (465 and 208 of FM4's 679 cars; 6 are 0 / 0).  Horizon splits about 35 / 65 and
# floors the total at 0 (0 / -1): its 25 shared cars there have FM4 totals of -200 to -718.
DF_FRONT_SHARE_LIFT, DF_FRONT_SHARE_DOWN = 0.55, 0.40
DF_FIT_K = 15
# ReleasePointABSRear* donor value -> FM4's, every pair of the 420 (Horizon) / 532 (FH2) brake rows of
# the shared cars (FrontNoSteer 3.0, FrontFullSteer 0.5, ReleasePointABS 0.71, DurationABS 0.05 are
# equal in both games); a value outside the map stays.
ABS_REAR_TO_FM4 = {"ReleasePointABSRearNoSteer": {2.5: 2.0},
                   "ReleasePointABSRearFullSteer": {2.25: 1.0, 2.0: 0.75}}
# FM3 -> FM4 CMHeight (List_UpgradeCarBodyWeight): FM4 = FM3 + 1.193 x the stock springs' mean
# DefRideHeight - 0.018 m (406 pairs; median |residual| 1.1 cm, 90 % 2.9 cm; FM4 = FM3 + ride height
# alone: 1.3 / 4.1 cm).
FM3_CMH_RIDE, FM3_CMH_OFFSET = 1.193, -0.018
FM3_GAS_TANK = 20                  # FM3's GasTankSize in all of its 509 engines; FM4's differ per engine (25-999)
# Torque curves: FM4 normalises a curve to a peak of 1.0 and keeps the torque in TorqueScale (all but
# 23 of its 1,905 curves; those peak at up to 1.07, its two hybrids at 1.7)
TORQUE_PEAK_FM4_MAX = 1.07
# Data_Car.GameDragScale (it changes the PI the game
# computes): FM4 set it car by car (FM3's are mostly 1.0 for road cars and 0.925 for race cars; FM4
# changed 90 of the 406 shared cars', 56 of the 60 race cars), so there is no scale to convert by.  But
# FM4 gives one value per body: its cars with the same body data (Data_CarBody wheelbase and length,
# BodyAeroLongitudinalDrag) share GameDragScale in all 29 such groups.  A port whose FM4 sibling is the
# same body takes the sibling's when the registry's `drag_from_sibling` (the evidence) says so.
# Data_Car.GameTorqueScale scales the car's own engine torque (FM4 unified it per body too, in 28 of
# the 29 groups), so it stays the port's, unless the registry's `torque_from_sibling` (the evidence:
# a race livery of the sibling with the sibling's engine data) says the port takes the sibling's as
# well; FM4 balanced those cars with both scales together.
PHYSICS_CONVERSIONS = ("downforce", "abs", "torque", "cmh", "gas", "drag", "gametorque")
PHYSICS_REPORT_KEYS = ("downforce to FM4's scale", "ABS release points to FM4's",
                       "torque curves normalised to a peak of 1.0", "CMHeight to FM4's", "CMHeight",
                       "GasTankSize to FM4's", "GasTankSize", "GameDragScale from the sibling",
                       "GameTorqueScale from the sibling", "tyre compounds from an FM4 car")


def downforce_pairs(f, h):
    """[(donor total, FM4 total, Id)] of Data_Car body downforce (front + rear) over the cars both
    games ship (same Id and MediaName)."""
    q = f"SELECT Id, MediaName, [{DF_COLS[0]}] + [{DF_COLS[1]}] FROM Data_Car"
    fm = {r[0]: (r[1], r[2]) for r in f.execute(q)}
    hz = {r[0]: (r[1], r[2]) for r in h.execute(q)}
    return [(hz[i][1], fm[i][1], i) for i in fm if i in hz and fm[i][0] == hz[i][0]
            and fm[i][1] is not None and hz[i][1] is not None]


def fm4_downforce_total(f, h, hz_id, total, sibling=None, k=DF_FIT_K):
    """(FM4-scale total, method) for a donor body-downforce total (front + rear).  Above the donor's
    floor: the local linear fit of FM4's total on the donor's over the k shared cars nearest in the
    donor's total (leave-one-out median error 12 / 14, 90th percentile 63 / 53 for Horizon / FH2,
    against 209 / 204 unconverted).  At the floor (0 / -1, FM4's value is not recoverable; the shared
    cars there run -200 to -800): the FM4 sibling's total (the registry's sibling is the same kind of
    car) unless the donor game has the sibling above its floor, else the median FM4 total of the shared
    cars at the floor."""
    pairs = [p for p in downforce_pairs(f, h) if p[2] != hz_id]
    if total > 0:
        pool = [(a, b) for a, b, _ in pairs if a > 0]
        near = sorted(pool, key=lambda p: abs(p[0] - total))[:k]
        return _linfit(near, total), f"local fit, {len(near)} nearest of {len(pool)} shared cars"
    floor = sorted(b for a, b, _ in pairs if a <= 0)
    if sibling:
        fs = f.execute(f"SELECT [{DF_COLS[0]}] + [{DF_COLS[1]}] FROM Data_Car WHERE MediaName=?", (sibling,)).fetchone()
        hs = h.execute(f"SELECT [{DF_COLS[0]}] + [{DF_COLS[1]}] FROM Data_Car WHERE MediaName=?", (sibling,)).fetchone()
        if fs and fs[0] is not None and (hs is None or (hs[0] is not None and hs[0] <= 0)):
            where = "at the donor game's floor too" if hs else "not in the donor game"
            return fs[0], f"the FM4 sibling {sibling}'s ({where})"
    return floor[len(floor) // 2], f"median of the {len(floor)} shared cars at the donor's floor"


def fm4_downforce(f, h, hz_id, dc, sibling, report, game="fh1"):
    """Data_Car.BodyAeroForwardDownforceFront / Rear of `dc` (a donor row) on FM4's scale: the total
    by fm4_downforce_total, split as FM4 splits (DF_FRONT_SHARE_*)."""
    x = (dc[DF_COLS[0]] or 0.0) + (dc[DF_COLS[1]] or 0.0)
    y, method = fm4_downforce_total(f, h, hz_id, x, sibling)
    share = DF_FRONT_SHARE_LIFT if y < 0 else DF_FRONT_SHARE_DOWN
    front, rear = round(y * share, 4), round(y * (1 - share), 4)
    # the same on every PC: the fit's pool is the cars both games ship
    port = f"{game}:{hz_id}"
    front = frozen(port, "figures", DF_COLS[0], lambda: front)
    rear = frozen(port, "figures", DF_COLS[1], lambda: rear)
    report["downforce to FM4's scale"] = (f"{dc[DF_COLS[0]]:g} / {dc[DF_COLS[1]]:g} -> {front:g} / {rear:g} "
                                          f"(total {x:g} -> {y:.1f}: {method})")
    dc[DF_COLS[0]], dc[DF_COLS[1]] = front, rear


def fm4_abs(rows, report):
    """List_UpgradeBrakes.ReleasePointABSRear* through ABS_REAR_TO_FM4."""
    n = Counter()
    for r in rows.get("List_UpgradeBrakes", []):
        for col, m in ABS_REAR_TO_FM4.items():
            v = r.get(col)
            if v in m:
                n[f"{col} {v:g} -> {m[v]:g}"] += 1
                r[col] = m[v]
    if n:
        report["ABS release points to FM4's"] = dict(n)


def normalise_torque_curves(rows, report, limit=TORQUE_PEAK_FM4_MAX):
    """Torque curves peaking above FM4's own range: curve / peak, TorqueScale x peak (the same
    torque, FM4's form)."""
    done = []
    for tc in rows.get("List_TorqueCurve", []):
        n = int(tc.get("NumTorqueValues") or 0)
        vals = [tc[f"v{i}"] for i in range(n) if tc.get(f"v{i}") is not None]
        peak = max(vals) if vals else 0.0
        if peak <= limit:
            continue
        for i in range(n):
            if tc.get(f"v{i}") is not None:
                tc[f"v{i}"] = round(tc[f"v{i}"] / peak, 6)
        tc["TorqueScale"] = round(tc["TorqueScale"] * peak, 4)
        done.append(f"{tc['TorqueCurveID']} peak {peak:.4f}")
    if done:
        report["torque curves normalised to a peak of 1.0"] = done


def fm3_cm_height(rows, report):
    """FM3's List_UpgradeCarBodyWeight.CMHeight to FM4's (FM3_CMH_*), from the stock springs' ride
    height."""
    stock = next((r for r in rows.get("List_UpgradeSpringDamper", []) if r.get("IsStock")), None)
    phys = {r["SpringDamperPhysicsID"]: r for r in rows.get("List_SpringDamperPhysics", [])}
    hs = [phys[stock[c]]["DefRideHeight"] for c in ("FrontSpringDamperPhysicsID", "RearSpringDamperPhysicsID")
          if stock and stock.get(c) in phys] if stock else []
    if not hs:
        report["CMHeight"] = "left as FM3's (no stock spring rows)"
        return
    add = FM3_CMH_RIDE * sum(hs) / len(hs) + FM3_CMH_OFFSET
    ws = rows.get("List_UpgradeCarBodyWeight", [])
    for r in ws:
        if r.get("CMHeight") is not None:
            r["CMHeight"] = round(r["CMHeight"] + add, 4)
    report["CMHeight to FM4's"] = f"+{add:.4f} m on {len(ws)} rows (stock ride height {sum(hs) / len(hs):.4f} m)"


def fm3_gas_tank(f, rows, sibling, report):
    """FM3's placeholder Data_Engine.GasTankSize (20 everywhere) -> the FM4 sibling's stock engine's."""
    r = f.execute("SELECT e.GasTankSize FROM Data_Car c JOIN List_UpgradeEngine u ON u.Ordinal = c.Id AND u.IsStock = 1 "
                  "JOIN Data_Engine e ON e.EngineID = u.EngineID WHERE c.MediaName=?", (sibling,)).fetchone() if sibling else None
    if not r or r[0] is None:
        report["GasTankSize"] = "left as FM3's (no FM4 sibling engine)"
        return
    n = 0
    for e in rows.get("Data_Engine", []):
        if e.get("GasTankSize") == FM3_GAS_TANK:
            e["GasTankSize"] = r[0]
            n += 1
    if n:
        report["GasTankSize to FM4's"] = f"{FM3_GAS_TANK} -> {r[0]:g} (the sibling {sibling}'s) in {n} engine row(s)"


def scale_from_sibling(f, rows, sibling, col, key, why, report):
    """Data_Car.<col> = the FM4 sibling's (registry `key`, its evidence: `why`)."""
    r = f.execute(f"SELECT [{col}] FROM Data_Car WHERE MediaName=?", (sibling,)).fetchone() if sibling else None
    if not r or r[0] is None:
        raise SystemExit(f"{key}: no FM4 sibling {col} ({sibling!r})")
    dc = rows["Data_Car"][0]
    report[f"{col} from the sibling"] = f"{dc[col]:g} -> {r[0]:g} ({sibling}: {why})"
    dc[col] = r[0]


def same_body_drag(f, rows, sibling, why, report):
    """Data_Car.GameDragScale = the FM4 sibling's, for a port the registry says is the same body
    (`drag_from_sibling`, its evidence: `why`)."""
    scale_from_sibling(f, rows, sibling, "GameDragScale", "drag_from_sibling", why, report)


def same_car_torque(f, rows, sibling, why, report):
    """Data_Car.GameTorqueScale = the FM4 sibling's, for a race livery of the sibling with its engine
    data (`torque_from_sibling`, its evidence: `why`)."""
    scale_from_sibling(f, rows, sibling, "GameTorqueScale", "torque_from_sibling", why, report)


# List_UpgradeTireCompound from an FM4 car (registry `tire_compounds_from`, with `tire_compounds_why`). Forza
# Horizon 2's compound ids name FM4's compounds (1_Touring .. 9_DragTire), but FH2 gives its road cars ones 1-3
# grades above FM4's for their siblings (its LP 610-4 on 8_RacingSlick, FM4's LP570-4 Superleggera on 7, its R8
# V10 on 6), and a single stock row with no upgrade. The port then takes the named FM4 car's rows as they are:
# its stock compound and its upgrades, at that car's levels and prices. Kit rows on part maker 1 (registry
# `kit_maker_rule`, with `kit_maker_rule_why`; b). FM4's List_PartManufacturer 1 is "Stock" with logo decal364,
# FM4's HPD picture, and FM4 never puts it on a kit row: its race kits and race hoods are 492 "Forza Motorsport
# 4" (538 of 543 race bumpers, 528 of 534 race wings, 112 of 112 race hoods), its street / sport kits a tuner
# or the car's own make (fm4-car-porting-rules.md, Makers on kit rows, fm4upgrades.kit_maker). Some donor kit
# rows name 1 (FH2's Type 2 and Corvette Stingray '14, FH2 F&F's Supra), so the shop titled them "Stock" over
# the HPD logo. Opt-in per car: every released port is frozen. FM4's side-skirt table is
# List_UpgradeCarBodySideSkirt (singular; fm4upgrades.SLOTS): spelt "SideSkirts" earlier, which hid the
# Stingray '14's street skirt (level 1, maker 1) from both steps below (GitHub issue 107).
KIT_MAKER_TABLES = ("List_UpgradeCarBodyFrontBumper", "List_UpgradeCarBodyRearBumper", "List_UpgradeRearWing",
                    "List_UpgradeCarBodySideSkirt", "List_UpgradeCarBodyHood")
KIT_STOCK_MAKER = 1
KIT_FORZA_MAKER = 492
KIT_RACE_HOODS = (132, 133)          # List_PartsStrings hoodPSrace / hoodCIrace


def kit_maker_rule(rows, report):
    """Kit rows on maker 1 take FM4's maker: Forza on race kits (level 3) and race hoods, else the car's own part
    maker, the commonest maker on the port's own upgrade rows other than 0 / 1 / 492."""
    def col(r, name):
        return next((c for c in r if c.lower() == name), None)
    count = Counter()
    for t, rs in rows.items():
        if not t.startswith("List_Upgrade"):
            continue
        for r in rs:
            c = col(r, "manufacturerid")
            if c is not None and r[c] not in (None, 0, KIT_STOCK_MAKER, KIT_FORZA_MAKER):
                count[r[c]] += 1
    own = count.most_common(1)[0][0] if count else None
    changed = []
    for t in KIT_MAKER_TABLES:
        for r in rows.get(t, []):
            c, lv, ps, st = col(r, "manufacturerid"), col(r, "level"), col(r, "partsstringid"), col(r, "isstock")
            if c is None or r[c] != KIT_STOCK_MAKER or (st is not None and r[st] == 1):
                continue
            race = (lv is not None and r[lv] == 3) or (ps is not None and int(r[ps]) in KIT_RACE_HOODS)
            new = KIT_FORZA_MAKER if race or own is None else own
            r[c] = new
            changed.append(f"{t[12:]} level {r[lv] if lv else '?'} part {r[ps] if ps else '?'} -> {new}")
    if not changed:
        raise SystemExit("kit_maker_rule: the port has no kit row on part maker 1")
    report["kit maker rule"] = f"the car's own part maker {own}; " + "; ".join(changed)


def apply_kit_makers(rows, makers, report):
    """The registry's kit_makers {upgrade table: {level: part maker}}: those kit rows (not the stock row) take that
    maker (the upgrade shop's name and logo: List_PartManufacturer), after kit_maker_rule. A table or level with no such
    row stops the build."""
    def col(r, name):
        return next((c for c in r if c.lower() == name), None)
    changed = []
    for t, levels in sorted(makers.items()):
        if t not in KIT_MAKER_TABLES:
            raise SystemExit(f"kit_makers: {t} is not a kit table ({', '.join(KIT_MAKER_TABLES)})")
        for lv, maker in sorted(levels.items()):
            hit = 0
            for r in rows.get(t, []):
                c, lc, st = col(r, "manufacturerid"), col(r, "level"), col(r, "isstock")
                if c is None or lc is None or r[lc] != int(lv) or (st is not None and r[st] == 1):
                    continue
                changed.append(f"{t[12:]} level {lv}: {r[c]} -> {int(maker)}")
                r[c] = int(maker)
                hit += 1
            if not hit:
                raise SystemExit(f"kit_makers: the port has no {t} row of level {lv}")
    report["kit makers (registry)"] = "; ".join(changed)


KIT_PART_TABLES = ("List_UpgradeCarBodyFrontBumper", "List_UpgradeCarBodyRearBumper")


def apply_kit_parts(rows, parts, report):
    """The registry's kit_parts {upgrade table: {level: List_PartsStrings id}}: those kit rows (not the stock row) name
    that part. FM4 draws the part a fitted row names and hides the slot's others; a Horizon "remove bumper" row with
    part string 0 (no such string in FM4) names nothing, so a part that should draw only with it (the bumper strip
    without its shade, kitfix bumper_strip) needs FM4's own removal strings, BumperFz 26 / BumperRz 53. A table or
    level with no such row stops the build."""
    def col(r, name):
        return next((c for c in r if c.lower() == name), None)
    changed = []
    for t, levels in sorted(parts.items()):
        if t not in KIT_PART_TABLES:
            raise SystemExit(f"kit_parts: {t} is not a bumper table ({', '.join(KIT_PART_TABLES)})")
        for lv, ps in sorted(levels.items()):
            hit = 0
            for r in rows.get(t, []):
                c, lc, st = col(r, "partsstringid"), col(r, "level"), col(r, "isstock")
                if c is None or lc is None or r[lc] != int(lv) or (st is not None and r[st] == 1):
                    continue
                changed.append(f"{t[12:]} level {lv}: part string {r[c]} -> {int(ps)}")
                r[c] = type(r[c])(int(ps)) if r[c] is not None else int(ps)
                hit += 1
            if not hit:
                raise SystemExit(f"kit_parts: the port has no {t} row of level {lv}")
    report["kit parts (registry)"] = "; ".join(changed)


def tire_compounds_from_car(f, rows, media, report):
    t = "List_UpgradeTireCompound"
    src = f.execute("SELECT Id FROM Data_Car WHERE MediaName=?", (media,)).fetchone()
    if not src:
        raise SystemExit(f"tire_compounds_from: no FM4 car {media!r}")
    old = rows.get(t, [])
    if not old:
        raise SystemExit("tire_compounds_from: the port has no tyre-compound rows")
    car, cols = old[0]["Ordinal"], columns(f, t)
    new = []
    for r in f.execute(f"SELECT * FROM [{t}] WHERE Ordinal=? ORDER BY Level", (src[0],)):
        d = dict(zip(cols, r))
        d = {k: d[k] for k in old[0]}
        d["Id"], d["Ordinal"] = car * 1000 + d["Id"] % 1000, car
        if f.execute(f"SELECT 1 FROM [{t}] WHERE Id=?", (d["Id"],)).fetchone():
            raise SystemExit(f"tire_compounds_from: FM4 has {t} Id {d['Id']}")
        new.append(d)
    if not any(d["IsStock"] for d in new):
        raise SystemExit(f"tire_compounds_from: {media} has no stock tyre compound")
    report["tyre compounds from an FM4 car"] = (
        " ".join(f"L{r['Level']} {r['TireCompoundID']}{'s' if r['IsStock'] else ''}" for r in old) + " -> "
        + " ".join(f"L{r['Level']} {r['TireCompoundID']}{'s' if r['IsStock'] else ''}" for r in new) + f" ({media}'s)")
    rows[t] = new


def physics_calib(f, h, game):
    """Evidence for the physics conversions over the cars the donor game and FM4 both ship: lines."""
    out = []
    if game in HORIZON_GAMES:
        pairs = downforce_pairs(f, h)
        pool = [(a, b, i) for a, b, i in pairs if a > 0]
        e_fit, e_id = [], []
        for x, y, i in pool:
            e_fit.append(abs(fm4_downforce_total(f, h, i, x)[0] - y))
            e_id.append(abs(x - y))

        def q(v, p):
            v = sorted(v)
            return v[min(len(v) - 1, int(len(v) * p))]
        out.append(f"downforce total, {len(pool)} shared cars above the donor's floor: |error| median / 90th percentile "
                   f"identity {q(e_id, .5):.1f} / {q(e_id, .9):.1f}, local fit {q(e_fit, .5):.1f} / {q(e_fit, .9):.1f}")
        floor = sorted(b for a, b, _ in pairs if a <= 0)
        out.append(f"at the donor's floor: {len(floor)} shared cars, FM4 totals {floor[0]:g} .. {floor[-1]:g}, "
                   f"median {floor[len(floor) // 2]:g}")
        shares = Counter(round(r[0] / (r[0] + r[1]), 3) if (r[0] + r[1]) else None for r in
                         f.execute(f"SELECT [{DF_COLS[0]}], [{DF_COLS[1]}] FROM Data_Car"))
        out.append(f"FM4 front share of the body downforce: {dict(shares.most_common(4))}")
        fm = {r[0]: r[1] for r in f.execute("SELECT Id, MediaName FROM Data_Car")}
        hz = {r[0]: r[1] for r in h.execute("SELECT Id, MediaName FROM Data_Car")}
        ab = Counter()
        cols = list(ABS_REAR_TO_FM4)
        for i in (i for i in fm if i in hz and fm[i] == hz[i]):
            fr = {r[0]: r[1:] for r in f.execute(f"SELECT Level, {', '.join(cols)} FROM List_UpgradeBrakes WHERE Ordinal=?", (i,))}
            for r in h.execute(f"SELECT Level, {', '.join(cols)} FROM List_UpgradeBrakes WHERE Ordinal=?", (i,)):
                if r[0] in fr:
                    for k, c in enumerate(cols):
                        ab[(c, r[k + 1], fr[r[0]][k])] += 1
        out.append("ABS release points (donor -> FM4, rows): " + ", ".join(
            f"{c.replace('ReleasePointABS', '')} {d:g} -> {v:g} x{n}" for (c, d, v), n in sorted(ab.items())))
    if game == "fm3":
        fm = {r[0]: r[1] for r in f.execute("SELECT Id, MediaName FROM Data_Car")}
        hz = {r[0]: r[1] for r in h.execute("SELECT Id, MediaName FROM Data_Car")}
        res, res0 = [], []
        for i in (i for i in fm if i in hz and fm[i] == hz[i]):
            fb = f.execute("SELECT CarBodyID FROM List_UpgradeCarBody WHERE Ordinal=? AND IsStock=1", (i,)).fetchone()
            hb = h.execute("SELECT CarBodyID FROM List_UpgradeCarBody WHERE Ordinal=? AND IsStock=1", (i,)).fetchone()
            sd = h.execute("SELECT FrontSpringDamperPhysicsID, RearSpringDamperPhysicsID FROM List_UpgradeSpringDamper "
                           "WHERE Ordinal=? AND IsStock=1", (i,)).fetchone()
            if not (fb and hb and sd):
                continue
            a = f.execute("SELECT CMHeight FROM List_UpgradeCarBodyWeight WHERE CarBodyId=? AND IsStock=1", fb).fetchone()
            b = h.execute("SELECT CMHeight FROM List_UpgradeCarBodyWeight WHERE CarBodyId=? AND IsStock=1", hb).fetchone()
            rh = [h.execute("SELECT DefRideHeight FROM List_SpringDamperPhysics WHERE SpringDamperPhysicsID=?", (x,)).fetchone()
                  for x in sd]
            if a and b and all(rh):
                ride = sum(r[0] for r in rh) / 2
                res.append(abs(a[0] - (b[0] + FM3_CMH_RIDE * ride + FM3_CMH_OFFSET)))
                res0.append(abs(a[0] - b[0]))
        res.sort()
        res0.sort()
        out.append(f"CMHeight, {len(res)} shared cars: |error| median / 90th percentile FM3's {res0[len(res0) // 2]:.3f} / "
                   f"{res0[int(len(res0) * .9)]:.3f} m, converted {res[len(res) // 2]:.4f} / {res[int(len(res) * .9)]:.4f} m")
        out.append(f"GasTankSize: FM3 {dict(Counter(r[0] for r in h.execute('SELECT GasTankSize FROM Data_Engine')))}, "
                   f"FM4 {f.execute('SELECT COUNT(DISTINCT GasTankSize) FROM Data_Engine').fetchone()[0]} distinct values")
    return out


# Chassis / drivetrain rows from the FM4 sibling.
# Horizon's Corvette Grand Sport Convertible has the automatic's gearing and clutch times and re-tuned
# springs; FM4's PI (a lap simulation over these rows) rated it above the heavier-and-draggier coupe's.  The
# registry's `rows_from_sibling` [group, ...] (its evidence in `rows_from_sibling_why`; hzbatch.sibling_rows_of hands it
# over as {group: evidence}) makes a port take those rows from its FM4 sibling.
# Each group: (table, how the sibling's rows are found, columns copied; the id / Level columns never).
# (the player's route B): FM4 rebalanced the prototypes FM3 also has (Turn 10's FM3 -> FM4 changes on
# the same rows: body and wing downforce, brake friction and ABS, dampers, anti-roll bars, gearing, CMHeight), so a port
# of one of them that rates above R1 takes FM4's own values for the same car.  Two groups for that: "downforce" (the
# body's BodyAeroForwardDownforceFront / Rear and the Downforce0 / 1 of the wing and front-bumper aero rows, by
# level; their drag stays the port's) and "brakes" (List_UpgradeBrakes GameFrictionScaleBraking and the ABS release
# points, by level).
SIBLING_ROW_GROUPS = ("gearing", "clutch", "cmh", "springs", "aero", "downforce", "brakes")
SIB_AERO_COLS = ("Downforce0", "Downforce1")
SIB_BRAKE_COLS = ("GameFrictionScaleBraking", "ReleasePointABS", "DurationABS", "ReleasePointABSFrontNoSteer",
                  "ReleasePointABSFrontFullSteer", "ReleasePointABSRearNoSteer", "ReleasePointABSRearFullSteer")
_SIB_SKIP = {"id", "ordinal", "level", "isstock"}


def _copy_cols(dst, src):
    n = 0
    for k in dst:
        kl = k.lower()
        if kl in _SIB_SKIP or kl.endswith("id") or k not in src.keys():
            continue
        if dst[k] != src[k]:
            dst[k] = src[k]
            n += 1
    return n


def rows_from_sibling(f, rows, sibling, groups, report):
    """Take the physics rows of `groups` {name: evidence} from the FM4 sibling (by upgrade level)."""
    sib = f.execute("SELECT Id FROM Data_Car WHERE MediaName=?", (sibling,)).fetchone() if sibling else None
    if not sib:
        raise SystemExit(f"rows_from_sibling: no FM4 sibling {sibling!r}")
    old_factory, f.row_factory = f.row_factory, sqlite3.Row
    sid, dc = sib[0], rows["Data_Car"][0]

    def by_level(table, key, val):
        return {r["Level"]: r for r in f.execute(f'SELECT * FROM "{table}" WHERE {key}=?', (val,))}

    def train():
        r = f.execute("SELECT DrivetrainID FROM List_UpgradeDrivetrain WHERE Ordinal=?", (sid,)).fetchone()
        return r[0]

    for g, why in groups.items():
        if g not in SIBLING_ROW_GROUPS:
            raise SystemExit(f"rows_from_sibling: unknown group {g!r}")
        n = 0
        if g in ("gearing", "clutch"):
            t = "List_UpgradeDrivetrainTransmission" if g == "gearing" else "List_UpgradeDrivetrainClutch"
            sr = by_level(t, "DrivetrainID", train())
            for r in rows.get(t, []):
                if r["Level"] in sr:
                    n += _copy_cols(r, sr[r["Level"]])
        elif g == "cmh":
            sr = {r["Level"]: r for r in f.execute(
                "SELECT w.* FROM List_UpgradeCarBody b JOIN List_UpgradeCarBodyWeight w ON w.CarBodyId = b.CarBodyID "
                "WHERE b.Ordinal=?", (sid,))}
            for r in rows.get("List_UpgradeCarBodyWeight", []):
                if r["Level"] in sr and r.get("CMHeight") is not None and r["CMHeight"] != sr[r["Level"]]["CMHeight"]:
                    r["CMHeight"] = sr[r["Level"]]["CMHeight"]
                    n += 1
        elif g == "springs":
            pairs = []
            for up, cols, tab, key in (("List_UpgradeSpringDamper", ("FrontSpringDamperPhysicsID", "RearSpringDamperPhysicsID"),
                                        "List_SpringDamperPhysics", "SpringDamperPhysicsID"),
                                       ("List_UpgradeAntiSwayFront", ("AntiSwayPhysicsID",), "List_AntiSwayPhysics", "AntiSwayPhysicsID"),
                                       ("List_UpgradeAntiSwayRear", ("AntiSwayPhysicsID",), "List_AntiSwayPhysics", "AntiSwayPhysicsID")):
                sr = by_level(up, "Ordinal", sid)
                for r in rows.get(up, []):
                    s = sr.get(r["Level"])
                    for c in cols:
                        if s is not None:
                            pairs.append((tab, key, r[c], s[c]))
            for tab, key, pid, sidp in pairs:
                src = f.execute(f'SELECT * FROM "{tab}" WHERE {key}=?', (sidp,)).fetchone()
                for r in rows.get(tab, []):
                    if r[key] == pid and src is not None:
                        n += _copy_cols(r, src)
        elif g == "aero":
            r = f.execute("SELECT BodyAeroWIForceScale FROM Data_Car WHERE Id=?", (sid,)).fetchone()
            if r and dc["BodyAeroWIForceScale"] != r[0]:
                dc["BodyAeroWIForceScale"] = r[0]
                n += 1
        elif g == "downforce":
            r = f.execute(f"SELECT [{DF_COLS[0]}], [{DF_COLS[1]}] FROM Data_Car WHERE Id=?", (sid,)).fetchone()
            for c, v in zip(DF_COLS, r):
                if dc[c] != v:
                    dc[c] = v
                    n += 1
            sbody = f.execute("SELECT CarBodyID FROM List_UpgradeCarBody WHERE Ordinal=? AND IsStock=1", (sid,)).fetchone()
            pbody = next((r["CarBodyID"] for r in rows.get("List_UpgradeCarBody", []) if r.get("IsStock")), None)
            aero = {r["AeroPhysicsID"]: r for r in rows.get("List_AeroPhysics", [])}
            for up, key, sval, pval in (("List_UpgradeRearWing", "Ordinal", sid, dc["Id"]),
                                        ("List_UpgradeCarBodyFrontBumper", "CarBodyID", sbody[0] if sbody else None, pbody)):
                sr = {(s["Level"], s["Sequence"]): s for s in f.execute(f'SELECT * FROM "{up}" WHERE {key}=?', (sval,))}
                for r in rows.get(up, []):
                    s = sr.get((r["Level"], r["Sequence"]))
                    if s is None or r.get(key) != pval or r["AeroPhysicsID"] not in aero:
                        continue
                    src = f.execute("SELECT * FROM List_AeroPhysics WHERE AeroPhysicsID=?", (s["AeroPhysicsID"],)).fetchone()
                    for c in SIB_AERO_COLS:
                        if src is not None and aero[r["AeroPhysicsID"]][c] != src[c]:
                            aero[r["AeroPhysicsID"]][c] = src[c]
                            n += 1
        elif g == "brakes":
            sr = by_level("List_UpgradeBrakes", "Ordinal", sid)
            for r in rows.get("List_UpgradeBrakes", []):
                s = sr.get(r["Level"])
                for c in SIB_BRAKE_COLS:
                    if s is not None and c in r and r[c] != s[c]:
                        r[c] = s[c]
                        n += 1
        report[f"{g} rows from the sibling"] = f"{n} value(s) set from {sibling}: {why}"
    f.row_factory = None

def fm4_physics(f, h, hz_id, rows, sibling, report, game, which=PHYSICS_CONVERSIONS, drag_from_sibling=None,
                torque_from_sibling=None):
    """The donor's physics rows (collected, in FM4 columns) on FM4's scale; `which` names the
    conversions (PHYSICS_CONVERSIONS; each applies only to the donor games it is measured on, `drag`
    only to a port with the registry's drag_from_sibling, `gametorque` with its torque_from_sibling)."""
    which = set(which)
    if "drag" in which and drag_from_sibling and rows.get("Data_Car"):
        same_body_drag(f, rows, sibling, drag_from_sibling, report)
    if "gametorque" in which and torque_from_sibling and rows.get("Data_Car"):
        same_car_torque(f, rows, sibling, torque_from_sibling, report)
    if game in HORIZON_GAMES:
        if "downforce" in which and rows.get("Data_Car"):
            fm4_downforce(f, h, hz_id, rows["Data_Car"][0], sibling, report, game=game)
        if "abs" in which:
            fm4_abs(rows, report)
    if game == "fm3":
        if "cmh" in which:
            fm3_cm_height(rows, report)
        if "gas" in which:
            fm3_gas_tank(f, rows, sibling, report)
    if "torque" in which:
        normalise_torque_curves(rows, report)


FM3_STEER_SCALE = 1.2             # SteerMaxAngle 35 / 30 / 25 -> 42 / 36 / 30 (404 of 406 pairs)
FM3_STEER_ANGVEL = 105.0           # SteerMaxAngVelTurning 70, Straighten and AngVelCountersteer 140 -> 105 (406 of 406)
# Classification lists FM4 renumbered (406 pairs). FamilyModelID: FM3's 24 is its
# 911 family; FM4 gave 24 to the Miata / MX-5 and moved every 911 to 39 (12 of 12 pairs); every other
# FM3 family keeps its id in every pair. FamilyBodyID: FM4 re-sorted the body classes (6 of 406 pairs
# keep FM3's id): FM3's race classes 11-21 moved up one (11 -> 12 8 of 8, 12 -> 13 3 of 3, 16 -> 17
# 12 of 13, 20 -> 21 9 of 12, 21 -> 22 4 of 4), its road classes were split and re-sorted (majority).
FM3_FAMILY_MODEL = {24: 39}
FM3_BODY_RACE = range(11, 22)
FM3_BODY_ROAD = {2: 3, 3: 4, 4: 7, 5: 10, 6: 9, 7: 6, 8: 11, 9: 8, 10: 7}


def fm3_classify(f, dc, sib, sibling, classify, report):
    """Data_Car CarTypeID / FamilyModelID / FamilyBodyID in FM4's numbering.  classify: the registry's
    explicit values {column: value} (car_type, family_model, family_body), which win.
      CarTypeID      FM3's (FM3 files its stock cars and DTM cars as road cars, 1; FM4's own copies of
                     them are race cars, 3: the registry's car_type says so per car)
      FamilyModelID  FM3's, 24 -> 39; FM4's families 30-38 (CTS, M5, AMG, ...) are new, FM3 files those
                     cars under 1 "None": the registry's family_model names them
      FamilyBodyID   the sibling's when it is the same kind of car (race or road); else FM3's race class
                     + 1, or the pairs' majority for FM3's road class"""
    cls = {k: v for k, v in (classify or {}).items() if v is not None}
    notes = []
    if "CarTypeID" in cls and cls["CarTypeID"] != dc["CarTypeID"]:
        notes.append(f"CarTypeID {dc['CarTypeID']} -> {cls['CarTypeID']} (registry car_type)")
        dc["CarTypeID"] = cls["CarTypeID"]
    fm = dc["FamilyModelID"]
    new, why = (cls["FamilyModelID"], "registry family_model") if "FamilyModelID" in cls else \
        (FM3_FAMILY_MODEL.get(fm, fm), "FM3's 911 family 24 is FM4's 39")
    if new != fm:
        notes.append(f"FamilyModelID {fm} -> {new} ({why})")
        dc["FamilyModelID"] = new
    fb, race = dc["FamilyBodyID"], dc["CarTypeID"] == 3
    if "FamilyBodyID" in cls:
        new, why = cls["FamilyBodyID"], "registry family_body"
    elif sib is not None and (sib["CarTypeID"] == 3) == race:
        new, why = sib["FamilyBodyID"], f"the sibling {sibling}'s, the same kind of car"
    elif fb in FM3_BODY_RACE:
        new, why = fb + 1, "FM3's race class + 1"
    elif fb in FM3_BODY_ROAD:
        new, why = FM3_BODY_ROAD[fb], "the paired cars' majority for FM3's road class"
    else:
        new, why = (sib["FamilyBodyID"], f"the sibling {sibling}'s") if sib is not None else (fb, "FM3's")
    notes.append(f"FamilyBodyID {fb} -> {new} ({why})" if new != fb else f"FamilyBodyID {fb} kept ({why})")
    dc["FamilyBodyID"] = new
    report["classification"] = "; ".join(notes)


def fm3_fill(f, h, rows, hz_id, sibling, report, classify=None):
    """Forza Motorsport 3 rows -> the FM4 columns FM3 lacks,
    and FM3's classification in FM4's numbering (fm3_classify; classify: the registry's explicit values).
    Rules from the 406 cars both games ship with the same Id and MediaName:
      Data_Car  Front/RearStockRideHeight = DefRideHeight of the stock springs' front / rear physics row
                (399 of 406); IsDrivable 1; HasCarExperience / IsCarExperienceUnlocked 0; HasRaceLivery 0
                for road cars (CarTypeID 1; 329 of 330), else 1 (76 of 76); AutoSteerOverrideID the
                sibling's, else 2 (272 of 406; FM3's per-car STM slip limits are 1.5 / 3.0 in every car and
                FM4's three override rows are identical); MakeIcon 'BOING', GaugeID -1 (every FM4 car);
                ContentId 0 and IsPurchased 1 (every pair); IsArcade the sibling's, else 0; steering
                SteerMaxAngle x 1.2 and the three angular velocities 105
      List_TorqueCurve       v151..v185 0 (FM4's unused slots are 0; FM3's curves stop at 151 values),
                             ZeroThrottleTorqueScale = the TorqueScale of FM3's zero-throttle curve of the
                             same camshaft row (FM4 folded that curve into the full-throttle row)
      List_UpgradeCarBodyChassisStiffness  Front/Rear Lat and Long friction = FM3's Front/Rear friction
                             (FM4 split the column; 293 of 913 paired rows keep the value, the rest were
                             retuned by up to 2 %)
      List_UpgradeDrivetrainTransmission   CVTShiftTime -1 (2,055 of 2,058 FM4 rows; 1 = CVT)
      List_SpringDamperPhysics             MaxStretchDeltaFromRideHeight 0.5 (every FM4 row)
      CameraOverrides                      the seven split-screen / cockpit-wheel offsets 0 (676-679 of 679);
                                           FM3's own CamCockpitOffset X/Y/Z stay
      CarPartPositions / Combo_Colors      ID = car id * 1000 + PartId / Sequence (FM4's numbering); a PartId 9
                                           (the cockpit eye, which FM3 lacks) = PartId 4, so the eye is FM3's
                                           (see the code)
      Combo_Colors_Exceptions              ID = car id * 1000 + 900 + n (FM4's are a running number;
                                           a clash is renumbered like any leaf row)"""
    filled = Counter()
    sib = None
    if sibling:
        r = f.execute("SELECT * FROM Data_Car WHERE MediaName=?", (sibling,)).fetchone()
        sib = OrderedDict(zip(columns(f, "Data_Car"), r)) if r else None
    dc = rows["Data_Car"][0]
    fm3_classify(f, dc, sib, sibling, classify, report)
    stock = next((r for r in rows.get("List_UpgradeSpringDamper", []) if r.get("IsStock")), None)
    phys = {r["SpringDamperPhysicsID"]: r for r in rows.get("List_SpringDamperPhysics", [])}
    for side in ("Front", "Rear"):
        p = phys.get(stock[f"{side}SpringDamperPhysicsID"]) if stock else None
        if p is not None:
            dc[f"{side}StockRideHeight"] = p["DefRideHeight"]
        elif sib is not None:
            dc[f"{side}StockRideHeight"] = sib[f"{side}StockRideHeight"]
            filled[f"Data_Car.{side}StockRideHeight from the sibling (no stock spring row)"] += 1
    dc.update({"IsDrivable": 1, "HasCarExperience": 0, "IsCarExperienceUnlocked": 0,
               "HasRaceLivery": 0 if dc.get("CarTypeID") == 1 else 1,
               "AutoSteerOverrideID": sib["AutoSteerOverrideID"] if sib else 2,
               "MakeIcon": "BOING", "GaugeID": -1, "ContentId": 0, "IsPurchased": 1,
               "IsArcade": sib["IsArcade"] if sib else 0})
    steer = {"SteerMaxAngle": round(dc["SteerMaxAngle"] * FM3_STEER_SCALE, 6)}
    for col in ("SteerMaxAngVelTurning", "SteerMaxAngVelStraighten", "SteerAngVelCountersteer"):
        steer[col] = FM3_STEER_ANGVEL
    report["steering"] = ", ".join(f"{k} {dc[k]:g} -> {v:g}" for k, v in steer.items())
    dc.update(steer)
    zero, zero_ids = {}, set()
    for cam in rows.get("List_UpgradeEngineCamshaft", []):
        z = cam.get("TorqueCurveZeroThrottleID")
        r = h.execute("SELECT TorqueScale FROM List_TorqueCurve WHERE TorqueCurveID=?", (z,)).fetchone() if z else None
        if r:
            zero[cam["TorqueCurveFullThrottleID"]] = r[0]
            zero_ids.add(z)
    if "List_TorqueCurve" in rows:
        # FM3's zero-throttle curves (collected with the engine's curves) have no FM4 row of their own
        n = len(rows["List_TorqueCurve"])
        rows["List_TorqueCurve"] = [tc for tc in rows["List_TorqueCurve"] if tc["TorqueCurveID"] not in zero_ids]
        if n != len(rows["List_TorqueCurve"]):
            filled["FM3 zero-throttle curves folded into ZeroThrottleTorqueScale"] += n - len(rows["List_TorqueCurve"])
    for tc in rows.get("List_TorqueCurve", []):
        for k in range(151, 186):
            tc.setdefault(f"v{k}", 0.0)
        tc["ZeroThrottleTorqueScale"] = zero.get(tc["TorqueCurveID"])
        if tc["ZeroThrottleTorqueScale"] is None:
            # no camshaft row names it: FM4's median ratio of zero-throttle to full-throttle scale [I]
            tc["ZeroThrottleTorqueScale"] = round(tc["TorqueScale"] * 0.45, 3)
            filled["List_TorqueCurve.ZeroThrottleTorqueScale estimated (no zero-throttle curve)"] += 1
    for r in rows.get("List_UpgradeCarBodyChassisStiffness", []):
        for side in ("Front", "Rear"):
            r[f"{side}LatFrictionScale"] = r[f"{side}LongFrictionScale"] = r.get(f"{side}FrictionScale")
    for r in rows.get("List_UpgradeDrivetrainTransmission", []):
        r["CVTShiftTime"] = -1.0
    for r in rows.get("List_SpringDamperPhysics", []):
        r["MaxStretchDeltaFromRideHeight"] = 0.5
    for r in rows.get("CameraOverrides", []):
        for c in ("SplitscreenCamCockpitOffsetX", "SplitscreenCamCockpitOffsetY", "SplitscreenCamCockpitOffsetZ",
                  "CockpitWheelPositionOffsetX", "CockpitWheelPositionOffsetY", "CockpitWheelPositionOffsetZ",
                  "CockpitWheelRotationOffset"):
            r[c] = 0.0
    # The cockpit eye. FM4 places the cockpit camera at CarPartPositions
    # PartId 9 + CameraOverrides CamCockpitOffset, all three components
    # added (model z = -(P9z + Oz)). FM3 has no PartId 9: its eye is PartId
    # 4 + the same offsets. That convention matches FM4's eye within 6 cm on
    # 179 of the 406 shared cars (median 6.9 cm); FM4 re-authored the rest.
    # FM3's cockpit models were built around FM3's eye, so PartId 9 = PartId
    # 4 and FM3's own cockpit offsets stay; the result is FM3's eye exactly.
    #   - without PartId 9 the camera sat low between the seat backs;
    #   - the sibling's eye placement put the #11 550 Maranello's camera 44 cm too far forward,
    #     with no steering wheel in view; cockpitview renders show the wheel from FM3's eye.
    # The GranTurismo moves 3.5 cm.
    parts = rows.get("CarPartPositions", [])
    seat = next((r for r in parts if r["PartId"] == 4), None)
    if seat is not None and not any(r["PartId"] == 9 for r in parts):
        eye = OrderedDict((k, seat[k]) for k in seat)
        eye["PartId"] = 9
        parts.append(eye)
        o = next(iter(rows.get("CameraOverrides", [])), None)
        report["cockpit eye"] = ("PartId 9 = PartId 4 (FM3's seat), FM3's own cockpit offsets "
                                 + (f"({o['CamCockpitOffsetX']:g}, {o['CamCockpitOffsetY']:g}, "
                                    f"{o['CamCockpitOffsetZ']:g})" if o else "(none: 0)"))
    for r in rows.get("CarPartPositions", []):
        r["ID"] = r["Ordinal"] * 1000 + r["PartId"]
    for r in rows.get("Combo_Colors", []):
        r["ID"] = r["Ordinal"] * 1000 + r["Sequence"]
    for n, r in enumerate(rows.get("Combo_Colors_Exceptions", [])):
        r["ID"] = hz_id * 1000 + 900 + n
    if filled:
        report["FM3 fills"] = dict(filled)
    return rows


# The cockpit anchor of a Horizon port. FM4 uses CarPartPositions PartId 9 (`handsAnchor`, the
# steering-wheel anchor) twice: the race cockpit eye is PartId 9 + CameraOverrides
# CamCockpitOffsetX/Y/Z, and the 3-2-1 countdown's in-car cut is PartId 9 + a fixed (0.0079, 0.1628,
# -0.6645) for every car, ignoring the car's offset (media\Camera\321Cams.xml, the one IsInCockpit="1"
# cut, FOV 29.8; model3car.COUNTDOWN_EYE_OFFSET). FM4 keeps PartId 9 at the wheel (313 disc cars: 5.7
# cm above the steering_wheel part's centre, median; 0.6 cm in front) and the eye 10-28 cm above it:
# its 477 set CamCockpitOffset rows (disc + title update + car packs; 202 more are all 0) lie in X
# -0.03..0.10, Y 0.10..0.28, Z -0.64..-0.26, median (0, 0.21, -0.45). Two donors break that:
#   - FH2's 2013 McLaren P1 alone (of 213 FH2 cars) puts PartId 9 at eye height, 21.7 cm above its wheel
#     and 14 cm behind it, with offset (0.07, 0, -0.33): the race eye is right (0.840 m, the MP4-12C's
#     0.843), but the countdown cut adds its 16.3 cm to the anchor and sat at the roof, 48 % of its frame
#     cut away by the near plane (eye 1.09 m over the ground, the
#     bounding box's top 1.09 m; cockpitview render of the P1's cockpit file from that eye);
#   - Forza Horizon 2 Presents Fast & Furious gives its nine film cars one PartId 9 (0.381, 0.613, 0.463),
#     on the passenger side, and moves each eye back across with offset X -0.71..-0.78: the countdown cut
#     looked from the passenger seat.
# No other donor row is outside FM4's range (FH1: 0 of 241 rows; FH2: the P1 of 213; FH2 F&F: those nine
# and its copy of the P1 of 46).  A set row outside it (1 cm tolerance) is the donor's
# own convention: PartId 9 moves to the eye less FM4's median offset and the offset becomes that median,
# so the race eye stays exactly the donor's and the countdown cut sits where FM4 puts it on its own cars
# (4.7 cm below and 21.5 cm behind the race eye; the P1's anchor lands 0.7 cm above and 2.3 cm behind its
# wheel's centre).  The hands do not move: FM4 aims them with carattribs DriverHandsOffset, not the anchor
# (the NSX).  An all-zero row (the ini default eye) is left as it is, as FM4 has it on 202 cars.
# The chase cameras' framing.  FM4's chase near / far
# cameras (CCamFollowLow / CCamFollowHigh, Init sub_8268D4D8) take CameraOverrides' three CamFollowLow* /
# CamFollowHigh* columns in place of the global CameraSettings.ini tuple whenever one of the three is
# non-zero (slot 29, sub_82682B40 / sub_82682C20), and the global tuple only when all three are 0 (slot 28,
# sub_82682AA8).  671 of FM4's 679 cars (disc + TU + 15 packs) leave all six at 0; Horizon's rows are written
# against Horizon's own globals and put the camera about 1.9 m higher than FM4's default (36 of 85 ports).
# The registry's chase_camera, per port (every port framed like FM4's own cars):
#   "fm4" (the default, key unset)  the six set to 0, so FM4's global framing applies; hood, bumper,
#                                   cockpit and wheel columns stay
#   "sibling"                       the six of the FM4 sibling's own row (FM4's 8 cars with a row are tall
#                                   vans / SUVs and a few others; HUM_H1AlphaOpenTop_06 takes HUM_H1Alpha_06's)
#   "donor"                         the donor game's row as it is (the opt-out)
# Applied to the final rows, after every frozen id question, so no answer of frozen_figures.json changes; a
# value already equal keeps its bytes, so a port whose donor row is all 0 stays byte-identical.
CHASE_CAMERA_COLUMNS = ("CamFollowLowHeightOffset", "CamFollowLowRadiusOffset", "CamFollowLowTargetYOffset",
                        "CamFollowHighHeightOffset", "CamFollowHighRadiusOffset", "CamFollowHighTargetYOffset")
CHASE_CAMERA_CHOICES = ("fm4", "sibling", "donor")
CHASE_CAMERA_DEFAULT = "fm4"


def fm4_chase_camera(out, report, f=None, sibling=None):
    """The six chase columns of the port's CameraOverrides row: 0 (FM4's default framing), or with
    `sibling` (an FM4 MediaName) that FM4 car's own values (0 where it has no row)."""
    want = dict.fromkeys(CHASE_CAMERA_COLUMNS, 0.0)
    if sibling is not None:
        sid = f.execute("SELECT Id FROM Data_Car WHERE MediaName=?", (sibling,)).fetchone()
        if sid is None:
            raise SystemExit(f"chase_camera sibling: {sibling} is not in FM4's database")
        r = f.execute("SELECT " + ", ".join(CHASE_CAMERA_COLUMNS) + " FROM CameraOverrides WHERE CarId=?",
                      (sid[0],)).fetchone()
        if r:
            want.update(zip(CHASE_CAMERA_COLUMNS, r))
    changed = []
    for r in out.get("CameraOverrides", []):
        missing = [c for c in CHASE_CAMERA_COLUMNS if c not in r]
        if missing:
            raise SystemExit(f"CameraOverrides has no column {', '.join(missing)}")
        for c in CHASE_CAMERA_COLUMNS:
            if (r.get(c) or 0.0) != want[c]:     # a value already equal is left as it is (same bytes)
                changed.append(f"{c} {r[c] or 0:g} -> {want[c]:g}")
                r[c] = want[c]
    what = f"the FM4 sibling's ({sibling}) framing" if sibling is not None else "FM4's default framing"
    report["chase camera"] = what + ": " + (", ".join(changed) if changed else "the donor's chase columns already match")


FM4_COCKPIT_OFFSET_RANGE = {"X": (-0.03, 0.10), "Y": (0.10, 0.28), "Z": (-0.64, -0.26)}
FM4_COCKPIT_OFFSET_MEDIAN = {"X": 0.0, "Y": 0.21, "Z": -0.45}
COCKPIT_OFFSET_TOLERANCE = 0.01


def horizon_cockpit_anchor(rows, report):
    """PartId 9 and CamCockpitOffset of a Horizon donor in FM4's convention (see above)."""
    o = next(iter(rows.get("CameraOverrides", [])), None)
    p9 = next((r for r in rows.get("CarPartPositions", []) if r["PartId"] == 9), None)
    if o is None or p9 is None:
        return
    off = {a: o[f"CamCockpitOffset{a}"] or 0.0 for a in "XYZ"}
    if not any(abs(v) > 1e-9 for v in off.values()):
        return
    out = [a for a in "XYZ" if not (FM4_COCKPIT_OFFSET_RANGE[a][0] - COCKPIT_OFFSET_TOLERANCE <= off[a]
                                   <= FM4_COCKPIT_OFFSET_RANGE[a][1] + COCKPIT_OFFSET_TOLERANCE)]
    if not out:
        return
    old_p = tuple(p9[f"PartPos{a}"] for a in "XYZ")
    for a in "XYZ":
        p9[f"PartPos{a}"] = round(p9[f"PartPos{a}"] + off[a] - FM4_COCKPIT_OFFSET_MEDIAN[a], 6)
        o[f"CamCockpitOffset{a}"] = FM4_COCKPIT_OFFSET_MEDIAN[a]
    report["cockpit eye"] = (
        "PartId 9 moved to the eye less FM4's median offset (the donor's offset "
        + ", ".join(f"{a} {off[a]:g}" for a in "XYZ") + f" is outside FM4's range in {'/'.join(out)}): "
        + "(" + ", ".join(f"{v:g}" for v in old_p) + ") -> ("
        + ", ".join(f"{p9[f'PartPos{a}']:g}" for a in "XYZ") + "), offset ("
        + ", ".join(f"{FM4_COCKPIT_OFFSET_MEDIAN[a]:g}" for a in "XYZ") + "); race eye unchanged")


# The countdown's in-car camera (GitHub issue 37). The 3-2-1 cut of 321Cams.xml sits at PartId 9 +
# COUNTDOWN_OFFSET whatever the car's CamCockpitOffset, and FM4 keeps PartId 9 at the midpoint of the
# cockpit model's outer grips (driver controls 6 / 7, z negated) on all 313 of its disc cars; from
# there its cars see the steering wheel's top a median 4.1 degrees below level. fm3_fill's PartId 9
# (FM3's PartId 4), horizon_cockpit_anchor's (the P1 and the Fast & Furious cars, superseded for them
# by the decision) and FH1's Jeep Grand Cherokee SRT8 '12's own put it 3-38 cm off, nearly always
# below the grips: the countdown looked through the top of the wheel (the FM3 NSX, +4.5 degrees). The
# registry's countdown_anchor, per port (unset: nothing changes), chosen offline so the wheel's top
# is framed nearest FM4's median with no cockpit geometry within 15 cm of the camera:
#   "grips"     PartId 9 = the grips' midpoint (FM4's own rule)
#   "grips_xy"  the grips' x and height, PartId 9's fore-aft place as it was
#   "eye"       the grips' x and height, fore-aft so the camera sits FM4's median 0.1945 m behind the race eye
# (the camera is 0.66 m behind PartId 9: on cramped race cabins the grips' own z puts it behind the seat, and a z far
# forward leaves it looking steeply down).  CamCockpitOffset becomes the race eye less the new PartId 9, so the race
# cockpit view stays where it was; the hands follow carattribs DriverHandsOffset, not PartId 9.
COUNTDOWN_ANCHORS = ("grips", "grips_xy", "eye")
COUNTDOWN_OFFSET = (0.007902, 0.162776, -0.664501)        # 321Cams.xml's in-car cut, from PartId 9 (physics z)
COUNTDOWN_BEHIND_EYE = 0.1945                             # FM4's 679 cars: the 3-2-1 camera behind the race eye, median


def donor_cockpit_grips(media, game, hz_root=None):
    """The donor cockpit model's outer grips' midpoint (model block vec4s 6 / 7: the hands' outer grips on the rim),
    in physics space (z negated), from the donor's own files: FM3's car (fm3conv.fm3_source) or the Horizon game's
    media\\cars\\<media>.zip under hz_root.  The converters keep these vec4s as they are (fm3conv.convert_model,
    carbin.convert_bytes), so they are the built cockpit's too (hzcar.py verify checks it)."""
    import struct
    if game == "fm3":
        import fm3carbin
        import fm3conv
        src = fm3conv.fm3_source(media)
        if src is None:
            raise SystemExit(f"countdown_anchor: no FM3 files of {media}")
        files = [d for n, d in fm3conv.read_files(src, "*_cockpit.carbin").items()
                 if not n.split("/")[-1].lower().startswith("stripped_")]
        if not files:
            raise SystemExit(f"countdown_anchor: {media} has no cockpit model")
        block = fm3carbin.Fm3Carbin.parse(files[0]).model.block
    else:
        import carbin
        from fzip import FZip
        z = FZip(Path(hz_root) / "media" / "cars" / f"{media}.zip")
        try:
            info = next((i for i in z.infos(["*_cockpit.carbin"])
                         if not i.filename.split("/")[-1].lower().startswith("stripped_")), None)
            if info is None:
                raise SystemExit(f"countdown_anchor: {media} has no cockpit model")
            block = carbin.Carbin.parse(z.read(info)).model.block
        finally:
            z.close()
    g6, g7 = (struct.unpack_from(">3f", block, 16 * i) for i in (6, 7))
    if not any(g6) or not any(g7):
        raise SystemExit(f"countdown_anchor: {media}'s cockpit model has no grips (driver controls 6 / 7)")
    return ((g6[0] + g7[0]) / 2, (g6[1] + g7[1]) / 2, -(g6[2] + g7[2]) / 2)


def apply_countdown_anchor(out, rule, grips, report):
    """PartId 9 moved by the registry's countdown_anchor `rule` (see above) from the donor cockpit's grips' midpoint
    `grips` (physics space), CamCockpitOffset re-taken so the race eye stays."""
    if rule not in COUNTDOWN_ANCHORS:
        raise SystemExit(f"countdown_anchor {rule!r}: one of {', '.join(COUNTDOWN_ANCHORS)} or unset")
    o = next(iter(out.get("CameraOverrides", [])), None)
    p9 = next((r for r in out.get("CarPartPositions", []) if r["PartId"] == 9), None)
    if o is None or p9 is None:
        raise SystemExit("countdown_anchor: the car has no CameraOverrides row or no CarPartPositions PartId 9")
    old = tuple(p9[f"PartPos{a}"] for a in "XYZ")
    off = tuple(o[f"CamCockpitOffset{a}"] or 0.0 for a in "XYZ")
    if not any(off):
        raise SystemExit("countdown_anchor: CamCockpitOffset is all 0 (FM4's ini default eye): not handled")
    eye = tuple(old[i] + off[i] for i in range(3))
    z = {"grips": grips[2], "grips_xy": old[2], "eye": eye[2] - COUNTDOWN_BEHIND_EYE - COUNTDOWN_OFFSET[2]}[rule]
    new = (round(grips[0], 6), round(grips[1], 6), round(z, 6))
    for i, a in enumerate("XYZ"):
        p9[f"PartPos{a}"] = new[i]
        o[f"CamCockpitOffset{a}"] = round(eye[i] - new[i], 6)
    report["countdown camera"] = (
        f"{rule}: PartId 9 (" + ", ".join(f"{v:g}" for v in old) + ") -> (" + ", ".join(f"{v:g}" for v in new)
        + "), CamCockpitOffset (" + ", ".join(f"{v:g}" for v in off) + ") -> ("
        + ", ".join(f"{o[f'CamCockpitOffset{a}']:g}" for a in "XYZ") + "); race eye unchanged")


def apply_countdown_forward(out, metres, report):
    """PartId 9 moved `metres` forward (physics +z) after the countdown anchor, CamCockpitOffsetZ less the same so the
    race eye stays (registry countdown_forward_m, GitHub issue 144). The 3-2-1 camera sits
    0.66 m behind PartId 9 (COUNTDOWN_OFFSET); in a cramped FM3 race cabin that is behind
    the driver's seat, and the shot showed only the seat's back (the camera 6 cm behind the
    seat's back panel; FM4's own Monte Carlo SS '11 and Viper GTS-R keep it 0.5-2 cm in
    front of theirs). Chosen per car offline to put the camera 5 cm in front of that panel."""
    o = next(iter(out.get("CameraOverrides", [])), None)
    p9 = next((r for r in out.get("CarPartPositions", []) if r["PartId"] == 9), None)
    if o is None or p9 is None:
        raise SystemExit("countdown_forward_m: the car has no CameraOverrides row or no CarPartPositions PartId 9")
    if not 0 < metres < 0.5:
        raise SystemExit(f"countdown_forward_m {metres!r}: a move forward of 0-0.5 m")
    old_z, old_off = p9["PartPosZ"], o["CamCockpitOffsetZ"] or 0.0
    eye_z = old_z + old_off
    p9["PartPosZ"] = round(old_z + metres, 6)
    o["CamCockpitOffsetZ"] = round(eye_z - p9["PartPosZ"], 6)
    report["countdown camera forward"] = (f"PartId 9 z {old_z:g} -> {p9['PartPosZ']:g}, CamCockpitOffsetZ {old_off:g} -> "
                                          f"{o['CamCockpitOffsetZ']:g} ({metres:g} m forward; race eye unchanged)")


def apply_eye_raise(out, meters, report):
    """The race cockpit eye `meters` up, or down when negative (registry eye_raise_m on an FM3 or Horizon port): CamCockpitOffsetY
    only, so PartId 9 and with it the countdown's in-car camera stay; the hands follow DriverHandsOffset.  The driver
    view's row holds distances from this eye: takes the move back (up=) and writes the
    table again."""
    o = next(iter(out.get("CameraOverrides", [])), None)
    if o is None or not any(o[f"CamCockpitOffset{a}"] for a in "XYZ"):
        raise SystemExit("eye_raise_m: the car has no CameraOverrides row, or its CamCockpitOffset is all 0 (FM4's default eye)")
    if not 0 < abs(meters) <= 0.15:
        raise SystemExit(f"eye_raise_m {meters!r}: a move of at most 0.15 m")
    old = o["CamCockpitOffsetY"] or 0.0
    o["CamCockpitOffsetY"] = round(old + meters, 6)
    report["cockpit eye moved"] = f"CamCockpitOffsetY {old:g} -> {o['CamCockpitOffsetY']:g} ({meters:+g} m; PartId 9 kept)"


# Data_Car's spec columns that Forza Horizon 2 Presents Fast & Furious leaves at -1 on all 49 of its cars
# (FH1, FH2-360 and FM4 fill them on every car), and how the others derive them:
# EngineConfigID / CylinderID / AspirationTypeId = the stock engine's Data_Engine ConfigID / CylinderID /
# AspirationID_Stock and Displacement = its stock List_UpgradeEngineDisplacement.Disp (cc): equal on
# 191 of 191 FH1, 216 of 216 FH2-360 and 499 of 502 FM4 cars (FM4's three hybrids: config 9);
# DriveTypeID from PowertrainID (FH1, FH2-360 and FM4 alike: 0 -> FWD 1, 1-3 -> RWD 2, 4-6 -> AWD 3);
# RegionID / CountryID: FM4's cars of the same make (one value per make in FM4).
POWERTRAIN_DRIVETYPE = {0: 1, 1: 2, 2: 2, 3: 2, 4: 3, 5: 3, 6: 3}
BLANK_SPECS = ("EngineConfigID", "CylinderID", "AspirationTypeId", "Displacement", "DriveTypeID", "RegionID",
               "CountryID")


def fill_blank_specs(f, h, hz_id, dc0, report):
    """Data_Car spec columns at -1 (BLANK_SPECS) filled the way the other games fill them."""
    blank = [c for c in BLANK_SPECS if dc0.get(c) == -1]
    if not blank:
        return
    got = {}
    eng = h.execute("SELECT e.EngineID, e.ConfigID, e.CylinderID, e.AspirationID_Stock FROM List_UpgradeEngine u "
                    "JOIN Data_Engine e ON e.EngineID=u.EngineID WHERE u.Ordinal=? AND u.IsStock=1", (hz_id,)).fetchone()
    if eng:
        got.update(EngineConfigID=eng[1], CylinderID=eng[2], AspirationTypeId=eng[3])
        d = h.execute("SELECT Disp FROM List_UpgradeEngineDisplacement WHERE EngineID=? AND IsStock=1",
                      (eng[0],)).fetchone()
        if d and d[0] is not None:
            got["Displacement"] = d[0]
    if dc0.get("PowertrainID") in POWERTRAIN_DRIVETYPE:
        got["DriveTypeID"] = POWERTRAIN_DRIVETYPE[dc0["PowertrainID"]]
    reg = Counter(f.execute("SELECT RegionID, CountryID FROM Data_Car WHERE MakeID=? AND RegionID>0 AND CountryID>0",
                            (dc0["MakeID"],)).fetchall()).most_common(1)
    if reg:
        got["RegionID"], got["CountryID"] = reg[0][0]
    done = []
    for c in blank:
        if got.get(c) is not None and got[c] != -1:
            dc0[c] = got[c]
            done.append(f"{c} {got[c]}")
    report["spec columns the donor leaves at -1"] = (
        ", ".join(done) + " (stock engine, PowertrainID, FM4's cars of the make)"
        + (f"; still -1: {', '.join(c for c in blank if dc0.get(c) == -1)}" if any(dc0.get(c) == -1 for c in blank) else ""))


def convert(f, h, car_id, offer, offer_id64, mapping_ids, report, new_id=None, others=None, names=None,
            pi_display=None, sibling=None, pi_offset=None, sibling_variant=False, make=None, game="fh1",
            classify=None, stripe_tints=None, physics=PHYSICS_CONVERSIONS, pi_index=None, drag_from_sibling=None,
            torque_from_sibling=None, card_ratings=None, chase_camera=None, tire_compounds_from=None,
            countdown_anchor=None, kit_maker_fix=False, kit_makers=None, kit_parts=None, countdown_forward=None,
            rows_from_sibling_groups=None, eye_raise=None):
    """The car's FM4 rows {table: [row]}.  car_id: Horizon's id; new_id: the FM4 id when it differs;
    others: ports_db() of the ports built before this one (their ids count as taken); names: the
    string names (DisplayName, ModelShort) the shared strings pack gives the car, default
    IDS_DisplayName_<id> / IDS_ModelShort_<id> (another name when that key is taken in FM4's table);
    pi_display: the PI FM4 itself shows for the owned car (measured in game), used instead of the fit;
    pi_index: the PerformanceIndex the game computes for it (measured), stored exactly (wins over
    pi_display, which it must match);
    card_ratings: the five ratings the game computes for the owned car (measured, registry card_ratings),
    stored as they are instead of the fitted estimate;
    sibling: the FM4 sibling's MediaName (rating calibration by ratio when it is a variant in both games);
    pi_offset: display PI added to the fit when nothing was measured (FM4 computes an owned port's PI
    from Horizon's physics rows about 17 higher than the fit's FM4-equivalent);
    sibling_variant: treat the sibling as the same model (ratings by ratio) although the family ids
    differ (Horizon's LCE editions, spiders of FM4 coupes); make: FM4 make id to use when FM4 has no
    make of the car's manufacturer (BOW_NemesisEXR_12); classify: FM3 only, the registry's explicit
    {CarTypeID, FamilyModelID, FamilyBodyID} (fm3_classify); stripe_tints: the registry's {body
    texture: "RRGGBB"}, a StripeColors row for each factory colour on one of them;
    physics: the conversions to FM4's physics scale to apply (fm4_physics; default all);
    drag_from_sibling: the registry's evidence that the FM4 sibling is the same body (the port then takes
    the sibling's GameDragScale, same_body_drag); torque_from_sibling: the evidence that the
    port is a race livery of the sibling with its engine data (it takes the sibling's GameTorqueScale
    too, same_car_torque); chase_camera: the registry's chase_camera (fm4_chase_camera):
    "fm4" (None: the default) = the chase columns of CameraOverrides at 0, "sibling" = the FM4 sibling's,
    "donor" = the donor's row as it is; tire_compounds_from: an FM4 car whose tyre-compound rows the port takes
    (tire_compounds_from_car); countdown_anchor: (the registry's countdown_anchor, the donor cockpit's grips'
    midpoint from donor_cockpit_grips) or None; kit_maker_fix: the registry's kit_maker_rule, kit rows on part
    maker 1 take FM4's maker (kit_maker_rule); kit_makers: the registry's kit_makers, a chosen part maker on
    named kit rows (apply_kit_makers); kit_parts: the registry's kit_parts, a chosen part string on named bumper rows
    (apply_kit_parts); countdown_forward: the registry's countdown_forward_m or None (apply_countdown_forward);
    eye_raise: the registry's eye_raise_m or None (apply_eye_raise);
    rows_from_sibling_groups: {group: evidence} from the registry's rows_from_sibling and rows_from_sibling_why
    (hzbatch.sibling_rows_of), physics rows of the FM4 sibling (rows_from_sibling)."""
    chase_camera = chase_camera or CHASE_CAMERA_DEFAULT
    if chase_camera not in CHASE_CAMERA_CHOICES:
        raise SystemExit(f"chase_camera {chase_camera!r}: one of {', '.join(CHASE_CAMERA_CHOICES)} or unset")
    if chase_camera == "sibling" and not sibling:
        raise SystemExit("chase_camera sibling: the port has no FM4 sibling")
    hz_id = car_id
    dropped_levels = {}
    rows, keys = collect(h, hz_id, fm4_levels(f), dropped_levels)
    if dropped_levels:
        report["upgrade rows at levels FM4 has no upgrade for (Horizon rally parts), left out"] = dropped_levels
    if game == "fm3":
        fm3_fill(f, h, rows, hz_id, sibling, report, classify)
    else:
        horizon_cockpit_anchor(rows, report)
    report["horizon rows"] = sum(len(v) for v in rows.values())
    report["horizon tables"] = len(rows)
    fm4_tables = set(tables_of(f))
    out = OrderedDict()
    dropped_tables = sorted(t for t in rows if t not in fm4_tables)
    report["dropped (no such FM4 table)"] = dropped_tables
    if new_id and new_id != hz_id:
        if f.execute("SELECT 1 FROM Data_Car WHERE Id=?", (new_id,)).fetchone():
            raise SystemExit(f"car id {new_id} is already an FM4 car")
        renumber_car(rows, keys, hz_id, new_id, report)
        car_id = new_id
    dc0 = rows["Data_Car"][0]

    def row_of(t, col, v):
        return next((r for r in rows.get(t, []) if r.get(col) == v), None)

    def other_rows(t, col, v):
        if others is None or not others.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name=?",
                                                (t,)).fetchone():
            return []
        cols = columns(others, t)
        if col not in cols:
            return []
        return [OrderedDict(zip(cols, r)) for r in others.execute(f"SELECT * FROM [{t}] WHERE [{col}]=?", (v,))]

    # Which ids are taken depends on FM4's packs and the ports built before this one: frozen, so a
    # port gets the same ids when some of them are missing on a player's PC.
    port = f"{game}:{hz_id}"

    def taken(t, col, v):
        return frozen(port, "ids", f"taken|{t}|{col}|{v}", lambda: (
            f.execute(f"SELECT 1 FROM [{t}] WHERE [{col}]=?", (v,)).fetchone() is not None or bool(other_rows(t, col, v))))

    def other_differs(t, col, v, row):
        """True when an earlier port uses key v of table t for a different row."""
        return frozen(port, "ids", f"differs|{t}|{col}|{v}|{row_signature(row)}",
                      lambda: any(not same_row(o, row, columns(f, t)) for o in other_rows(t, col, v)))

    def other_in_range(t, col, lo, hi):
        def ask():
            if others is None or not others.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name=?",
                                                    (t,)).fetchone() or col not in columns(others, t):
                return False
            return others.execute(f"SELECT 1 FROM [{t}] WHERE [{col}] BETWEEN ? AND ?", (lo, hi)).fetchone() is not None
        return frozen(port, "ids", f"range|{t}|{col}|{lo}|{hi}", ask)

    # What FM4 with every pack has under a key, frozen the same way: FM4's packs add rows (a pack
    # car's engine 1023, ...), so on a PC without them a port would keep ids those packs use and clash
    # once they are installed.  Booleans and numbers only; no FM4 row is stored.
    def fm4_has(t, col, v):
        return frozen(port, "ids", f"fm4has|{t}|{col}|{v}", lambda: fm4_row_by_pk(f, t, col, v) is not None)

    def fm4_same(t, col, v, row, cols):
        def ask():
            fr = fm4_row_by_pk(f, t, col, v)
            return fr is not None and same_row(fr, row, cols)
        return frozen(port, "ids", f"fm4same|{t}|{col}|{v}|{row_signature(row)}", ask)

    def shared(t, col, v):
        """The port uses FM4's own row of key v instead of shipping it: that row must be here."""
        if fm4_row_by_pk(f, t, col, v) is None:
            raise SystemExit(f"needs an FM4 pack that is not installed: it shares FM4's {t} {col}={v}")

    def fm4_max(t, col):
        return frozen(port, "ids", f"fm4max|{t}|{col}",
                      lambda: f.execute(f"SELECT MAX([{col}]) FROM [{t}]").fetchone()[0])

    def fm4_in_range(t, col, lo, hi):
        return frozen(port, "ids", f"fm4range|{t}|{col}|{lo}|{hi}", lambda: f.execute(
            f"SELECT 1 FROM [{t}] WHERE [{col}] BETWEEN ? AND ?", (lo, hi)).fetchone() is not None)

    # ---- make: FM4's make of the same manufacturer (ids differ past 99) ----
    hz_make = dc0["MakeID"]
    if make:
        if not f.execute("SELECT 1 FROM List_CarMake WHERE ID=?", (int(make),)).fetchone():
            raise SystemExit(f"make {make} is not an FM4 make")
        fm_make, why = int(make), "the registry's choice (FM4 has no make of this manufacturer)"
    else:
        fm_make, why = map_make(f, h, hz_make)
    make_name = f.execute("SELECT DisplayName FROM List_CarMake WHERE ID=?", (fm_make,)).fetchone()[0]
    if fm_make != hz_make or dc0.get("MakeName") != make_name:
        n = 0
        for rs in rows.values():
            for r in rs:
                for c in r:
                    if c.lower() == "manufacturerid" and r[c] == hz_make:
                        r[c] = fm_make
                        n += 1
        dc0["MakeID"] = fm_make
        dc0["MakeName"] = make_name
        report["make"] = f"Horizon {hz_make} -> FM4 {fm_make} ({why}); MakeName {make_name}; " \
                         f"stock-part ManufacturerID {hz_make} -> {fm_make} in {n} rows"
    if kit_maker_fix:
        kit_maker_rule(rows, report)
    if kit_makers:
        apply_kit_makers(rows, kit_makers, report)
    if kit_parts:
        apply_kit_parts(rows, kit_parts, report)
    # ---- family ids FM4 does not list: FH2-360's new cars name FamilyBodyID 24-38 and FamilyModelID 47 /
    # 51, which FH2's own List_FamilyBody / List_FamilyModel lack too.  FamilyBody is
    # a body class (2 city cars ... 10 classic and GT, 11 supercars, 17-22 race classes): the FM4
    # sibling's; FamilyModel a model line (6 Corvette, 18 Mustang, ...): 1 = "None", as 425 FM4 cars ----
    for col, table in (("FamilyBodyID", "List_FamilyBody"), ("FamilyModelID", "List_FamilyModel")):
        v = dc0.get(col)
        if v is None or col not in columns(f, "Data_Car") or \
                f.execute(f"SELECT 1 FROM [{table}] WHERE Id=?", (v,)).fetchone():
            continue
        sib_v = f.execute(f"SELECT [{col}] FROM Data_Car WHERE MediaName=?", (sibling,)).fetchone() if sibling else None
        if col == "FamilyBodyID" and sib_v and sib_v[0] is not None:
            new, why = sib_v[0], f"the FM4 sibling {sibling}'s"
        else:
            new, why = 1, "1 = None"
        dc0[col] = new
        report.setdefault("family ids FM4 does not list", []).append(f"{col} {v} -> {new} ({why})")
    fill_blank_specs(f, h, hz_id, dc0, report)
    names = names or (f"IDS_DisplayName_{car_id}", f"IDS_ModelShort_{car_id}")
    for col, name in zip(("DisplayName", "ModelShort"), names):
        if dc0[col] != string_id(name):
            old_sid = dc0[col]
            dc0[col] = string_id(name)
            report.setdefault("strings", []).append(f"{col} {old_sid} -> {dc0[col]} ({name}; text from "
                                                    f"Horizon's {old_sid} in the shared strings pack)")

    # ---- decide renumbering for engines / drivetrains / wheels / physics / torque curves ----
    ren = {"engine": {}, "drivetrain": {}, "wheel": {}, "aero": {}, "antisway": {}, "springdamper": {}, "torque": {}}
    identical_skip = defaultdict(set)          # table -> pk values FM4 already has identically

    def engine_free(v):
        return (taken("Data_Engine", "EngineID", v)
                or fm4_in_range("List_TorqueCurve", "TorqueCurveID", v * 1000, v * 1000 + 999)
                or other_in_range("List_TorqueCurve", "TorqueCurveID", v * 1000, v * 1000 + 999))
    for e in sorted(keys["engine"]):
        hz_row = row_of("Data_Engine", "EngineID", e)
        if not fm4_has("Data_Engine", "EngineID", e):
            if not other_differs("Data_Engine", "EngineID", e, hz_row):
                continue                               # free, or the same engine in an earlier port
        elif fm4_same("Data_Engine", "EngineID", e, hz_row, [c for c in columns(f, "Data_Engine")]):
            shared("Data_Engine", "EngineID", e)
            identical_skip["Data_Engine"].add(e)       # shared engine (e.g. an engine-swap option)
            continue
        # the car's own Id as engine id (FM4's engines end below 1100, car ids of ports are 1500+),
        # so two ported cars do not pick the same number
        new = choose_free(f, engine_free, car_id if not ren["engine"] else max(ren["engine"].values()) + 1)
        ren["engine"][e] = new
    # Drivetrains (gear ratios, clutch, differential, driveline rows keyed DrivetrainID * 1000 + n):
    # shared only when FM4 has every one of those rows identically; otherwise a port's own copy.
    drv_tables = [t for t in rows if t in fm4_tables and t != "List_UpgradeDrivetrain"
                  and find_col(list(rows[t][0].keys()), "DrivetrainID")]
    for d in sorted(keys["drivetrain"]):
        hz_row = row_of("Data_Drivetrain", "DrivetrainID", d)
        if not fm4_has("Data_Drivetrain", "DrivetrainID", d):
            if not other_differs("Data_Drivetrain", "DrivetrainID", d, hz_row):
                continue
        else:
            same = True
            for t in drv_tables:
                pk = pk_of(f, t)
                dcol = find_col(list(rows[t][0].keys()), "DrivetrainID")
                for r in (r for r in rows[t] if r[dcol] == d):
                    if not pk or not fm4_same(t, pk[0], r[pk[0]], r, columns(f, t)):
                        same = False
            if same:
                shared("Data_Drivetrain", "DrivetrainID", d)
                identical_skip["Data_Drivetrain"].add(d)
                continue
        new = choose_free(f, lambda v: taken("Data_Drivetrain", "DrivetrainID", v),
                          car_id if not ren["drivetrain"] else max(ren["drivetrain"].values()) + 1)
        ren["drivetrain"][d] = new
    for w in sorted(keys["wheel"]):
        hz_row = row_of("List_Wheels", "ID", w)
        if not fm4_has("List_Wheels", "ID", w):
            if not other_differs("List_Wheels", "ID", w, hz_row):
                continue
        elif fm4_same("List_Wheels", "ID", w, hz_row, columns(f, "List_Wheels")):
            shared("List_Wheels", "ID", w)
            identical_skip["List_Wheels"].add(w)
            continue
        # 11000 + car id: above FM4's wheels (they end near 11200) and different for each port
        ren["wheel"][w] = choose_free(f, lambda v: taken("List_Wheels", "ID", v),
                                      NEW_ID_BASES["wheel"] + car_id % 1000)
    for kind, table, col in (("aero", "List_AeroPhysics", "AeroPhysicsID"),
                             ("antisway", "List_AntiSwayPhysics", "AntiSwayPhysicsID"),
                             ("springdamper", "List_SpringDamperPhysics", "SpringDamperPhysicsID")):
        top = max(fm4_max(table, col) or 0, car_id * 1000 - 1)
        for v in sorted(keys[kind]):
            hz_row = row_of(table, col, v)
            if hz_row is None:
                continue
            if not fm4_has(table, col, v):
                if not other_differs(table, col, v, hz_row):
                    continue
            elif fm4_same(table, col, v, hz_row, columns(f, table)):
                shared(table, col, v)
                identical_skip[table].add(v)
                continue
            top += 1
            while taken(table, col, top):
                top += 1
            ren[kind][v] = top
    for e, new in ren["engine"].items():
        for tc in keys["torque"]:
            if tc // 1000 == e:
                ren["torque"][tc] = new * 1000 + tc % 1000
    # FM3 does not always number an engine's torque curves <engine> * 1000 + n as FM4 does (its 2008
    # Calsonic GT-R's engine 531 runs curves 2003 / 2004, FM4's Peugeot 206 range): a curve belongs to
    # the engine whose camshaft rows name it, and one outside that engine's range whose id FM4 or an
    # earlier port uses for another curve moves into the engine's range (the others keep FM3's id)
    curve_engine = {}
    if game == "fm3":
        curve_rows = {r["TorqueCurveID"]: r for r in rows.get("List_TorqueCurve", [])}
        for r in rows.get("List_UpgradeEngineCamshaft", []):
            if r.get("TorqueCurveFullThrottleID") is not None:
                curve_engine.setdefault(r["TorqueCurveFullThrottleID"], r["EngineID"])
        for tc, e in sorted(curve_engine.items()):
            if tc // 1000 == e or e in identical_skip["Data_Engine"] or tc in ren["torque"]:
                continue
            row = curve_rows.get(tc)
            if not ((fm4_has("List_TorqueCurve", "TorqueCurveID", tc)
                     and (row is None or not fm4_same("List_TorqueCurve", "TorqueCurveID", tc, row,
                                                      columns(f, "List_TorqueCurve"))))
                    or (row is not None and other_differs("List_TorqueCurve", "TorqueCurveID", tc, row))):
                continue
            final = ren["engine"].get(e, e)
            used = set(ren["torque"].values()) | {x for x in keys["torque"] if x // 1000 == final}
            new = final * 1000 + tc % 1000
            while new in used or taken("List_TorqueCurve", "TorqueCurveID", new):
                new += 1
            ren["torque"][tc] = new
            report.setdefault("torque curves moved into their engine's range", []).append(f"{tc} -> {new} (engine {e})")
    report["renumbered"] = {k: v for k, v in ren.items() if v}

    def engine_upgrade_id(old_id, engine_old):
        new_engine = ren["engine"].get(engine_old)
        if new_engine is None:
            return old_id
        if old_id // 1000 == engine_old:
            return new_engine * 1000 + old_id % 1000
        return old_id

    def drivetrain_upgrade_id(old_id, drv_old):
        new_drv = ren["drivetrain"].get(drv_old)
        if new_drv is not None and old_id // 1000 == drv_old:
            return new_drv * 1000 + old_id % 1000
        return old_id

    # Engines FM4 already has with an identical Data_Engine row (e.g. an engine-swap option shared
    # with an FM4 car): FM4's own rows for them stay; none of Horizon's (retuned) rows are shipped.
    # The same for a drivetrain FM4 has with all its rows identical.
    shared_engines = identical_skip["Data_Engine"]
    if shared_engines:
        report["shared engines kept as FM4 has them"] = sorted(shared_engines)
    shared_drivetrains = identical_skip["Data_Drivetrain"]
    if shared_drivetrains:
        report["shared drivetrains kept as FM4 has them"] = sorted(shared_drivetrains)

    # ---- map every row into FM4's columns ----
    for t, rs in rows.items():
        if t not in fm4_tables:
            continue
        if shared_engines and t != "List_UpgradeEngine":
            ec = find_col(list(rs[0].keys()), "EngineID")
            before = len(rs)
            if ec:
                rs = [r for r in rs if r[ec] not in shared_engines]
            if t == "List_TorqueCurve":
                rs = [r for r in rs if curve_engine.get(r["TorqueCurveID"], r["TorqueCurveID"] // 1000)
                      not in shared_engines]
            if len(rs) != before:
                report.setdefault("rows of shared engines left to FM4", Counter())[t] += before - len(rs)
            if not rs:
                continue
        if shared_drivetrains and t != "List_UpgradeDrivetrain":
            dcol = find_col(list(rs[0].keys()), "DrivetrainID")
            before = len(rs)
            if dcol:
                rs = [r for r in rs if r[dcol] not in shared_drivetrains]
            if len(rs) != before:
                report.setdefault("rows of shared drivetrains left to FM4", Counter())[t] += before - len(rs)
            if not rs:
                continue
        fcols = columns(f, t)
        hcols = set(rs[0].keys())
        missing = [c for c in fcols if c not in hcols]
        if missing:
            report.setdefault("FM4 columns Horizon lacks (written NULL)", {})[t] = missing
        extra = [c for c in rs[0].keys() if c not in fcols]
        if extra:
            report.setdefault("Horizon-only columns dropped", {})[t] = extra
        pk = pk_of(f, t)
        conv = []
        for r in rs:
            r = OrderedDict((c, r.get(c)) for c in fcols)
            # renumbering
            eng_col = find_col(fcols, "EngineID")
            if eng_col and r[eng_col] in ren["engine"]:
                old = r[eng_col]
                if t != "List_UpgradeEngine" and pk and pk[0].lower() == "id":
                    r[pk[0]] = engine_upgrade_id(r[pk[0]], old)
                r[eng_col] = ren["engine"][old]
            drv_col = find_col(fcols, "DrivetrainID")
            if drv_col and r[drv_col] in ren["drivetrain"]:
                old = r[drv_col]
                if t != "List_UpgradeDrivetrain" and pk and pk[0].lower() == "id":
                    r[pk[0]] = drivetrain_upgrade_id(r[pk[0]], old)
                r[drv_col] = ren["drivetrain"][old]
            if t == "List_TorqueCurve" and r["TorqueCurveID"] in ren["torque"]:
                r["TorqueCurveID"] = ren["torque"][r["TorqueCurveID"]]
            if t == "List_UpgradeEngineCamshaft" and r.get("TorqueCurveFullThrottleID") in ren["torque"]:
                r["TorqueCurveFullThrottleID"] = ren["torque"][r["TorqueCurveFullThrottleID"]]
            if t == "Data_Car" and r["StockWheelID"] in ren["wheel"]:
                r["StockWheelID"] = ren["wheel"][r["StockWheelID"]]
            if t in ("List_Wheels",) and r["ID"] in ren["wheel"]:
                r["ID"] = ren["wheel"][r["ID"]]
            if t == "WheelExceptions" and r["WheelID"] in ren["wheel"]:
                r["WheelID"] = ren["wheel"][r["WheelID"]]
            for kind, col in (("aero", "AeroPhysicsID"), ("antisway", "AntiSwayPhysicsID"),
                              ("springdamper", "SpringDamperPhysicsID"),
                              ("springdamper", "FrontSpringDamperPhysicsID"),
                              ("springdamper", "RearSpringDamperPhysicsID")):
                if col in r and r[col] in ren[kind]:
                    r[col] = ren[kind][r[col]]
            conv.append(r)
        # rows FM4 already has: identical -> drop, different -> renumber a leaf row or fail.  A key an
        # earlier port uses for a different row is a clash too; for the same row both packs ship it.
        kept = []
        for r in conv:
            if pk:
                has = fm4_has(t, pk[0], r[pk[0]])
                if has and fm4_same(t, pk[0], r[pk[0]], r, fcols):
                    shared(t, pk[0], r[pk[0]])
                    report.setdefault("rows FM4 already has identically (dropped)", Counter())[t] += 1
                    continue
                carcol = next((c for c in fcols if c.lower() in CAR_KEYS), None)
                fr_car = (frozen(port, "ids", f"fm4val|{t}|{pk[0]}|{r[pk[0]]}|{carcol}",
                                 lambda: (fm4_row_by_pk(f, t, pk[0], r[pk[0]]) or {}).get(carcol))
                          if has and carcol else None)
                if has and carcol and fr_car == car_id and not other_differs(t, pk[0], r[pk[0]], r):
                    # FM4 still carries rows of cars it dropped under their own ids (Combo_Engines of FM3's
                    # 533, 543, 552): no FM4 car uses the row, the port's row of the same car replaces it
                    report.setdefault("FM4's leftover rows of this car id replaced", Counter())[t] += 1
                    kept.append(r)
                    continue
                if has or other_differs(t, pk[0], r[pk[0]], r):
                    where = "FM4" if has else "an earlier port"
                    if t in LEAF_TABLES or t.startswith("List_Upgrade"):
                        # a row id nothing else in the database refers to
                        top = max(fm4_max(t, pk[0]) or 0,
                                  max((x[pk[0]] for x in kept), default=0), car_id * 1000 + 900)
                        new = top + 1
                        while taken(t, pk[0], new):
                            new += 1
                        report.setdefault("leaf rows renumbered", []).append(f"{t} {r[pk[0]]} -> {new} ({where})")
                        r[pk[0]] = new
                    else:
                        raise SystemExit(f"clash: {t} {pk[0]}={r[pk[0]]} is a different row in {where} "
                                         f"and no renumbering rule covers it")
            else:
                # no primary key: rows are appended; refuse exact duplicates of FM4 rows
                cond = " AND ".join(f"[{c}] IS ?" for c in fcols)
                here = f.execute(f"SELECT 1 FROM [{t}] WHERE {cond}", list(r.values())).fetchone() is not None
                if frozen(port, "ids", f"fm4row|{t}|{row_signature(r)}", lambda: here):
                    if not here:
                        raise SystemExit(f"needs an FM4 pack that is not installed: it shares a {t} row of FM4's")
                    report.setdefault("rows FM4 already has identically (dropped)", Counter())[t] += 1
                    continue
            kept.append(r)
        if kept:
            out[t] = kept

    # ---- physics on FM4's scale: on the final rows, so no conversion changes which rows
    # are FM4's own (shared engines, identical rows); every port's patch carries the rows they touch ----
    fm4_physics(f, h, hz_id, out, sibling, report, game, physics, drag_from_sibling, torque_from_sibling)
    if tire_compounds_from:
        tire_compounds_from_car(f, out, tire_compounds_from, report)
    if rows_from_sibling_groups:
        rows_from_sibling(f, out, sibling, rows_from_sibling_groups, report)

    # ---- Data_Car: performance index and class for FM4 ----
    dc = out["Data_Car"][0]
    est, near, mae, npairs = pi_fit(f, h, hz_id)
    classes = class_table(f)
    fit_raw = est
    if est < 0:
        # below the shared cars' range the line extrapolates under FM4's floor: FM4's slowest cars
        # (VW_Beetle_66, FOR_Pinto_71, ...) have PerformanceIndex 0.0 = display 100
        est = 0.0
    report["PI"] = {"horizon": dc["PerformanceIndex"], "fm4 estimate": round(est, 6),
                    "display": display_pi(classes, est), "class": class_of(classes, est),
                    "horizon class": dc["ClassID"], "fit": f"local linear, {len(near)} of {npairs} shared cars, "
                    f"leave-one-out median error {mae} display PI"}
    if fit_raw != est:
        report["PI"]["floor"] = f"fit {fit_raw:.6f} below FM4's floor: 0.0 (display 100)"
    if pi_index is not None:
        # the PerformanceIndex the game computes for the owned stock car, stored as it is: as FM4's own
        # cars, whose stored PI is the computed one.  A display value alone cannot tell two
        # classes that share it apart (R1 ends at 998 = 0.938, U runs 998-999: the Peugeot 908 computes
        # 0.9646, U 998, and display 998 read back gives R1)
        est = round(pi_index, 6)
        report["PI"]["measured in game"] = f"PerformanceIndex {est} (display {display_pi(classes, est)})"
        if pi_display and display_pi(classes, est) != pi_display:
            raise SystemExit(f"pi_index {pi_index} is display {display_pi(classes, est)}, not pi_display {pi_display}")
        # FM4 stores none of its cars above R1 (its fastest, the Peugeot 908s, at 0.937948 = R1 998; class 10, X 999,
        # is for upgraded owned cars only).  The card is the game's own rating, always: a capped card read R1 998 at
        # the dealer and X 999 once bought (GitHub issue 22).  A port that rates above every FM4 card is trimmed
        # into R1 as Turn 10 did with its prototypes (route B), so the build stops here.
        top = fm4_max("Data_Car", "ClassID")
        if class_of(classes, est) > top:
            raise SystemExit(f"pi_index {est} is class {class_of(classes, est)}, above every FM4 card (class {top} ends at "
                             f"{next(x for cid, x, _ in classes if cid == top)}): the game rates the owned car there, so "
                             f"the card cannot say less; trim the port's physics into class {top} instead")
        report["PI"]["display"] = display_pi(classes, est)
        report["PI"]["class"] = class_of(classes, est)
    elif pi_display:
        # FM4 computes an owned car's PI from its physics and shows it in car select; the stored value
        # is only the dealership card's.  A measured value replaces the fit.
        est = pi_from_display(classes, pi_display)
        report["PI"]["measured in game"] = f"display {pi_display} -> PerformanceIndex {est}"
        report["PI"]["display"] = display_pi(classes, est)
        report["PI"]["class"] = class_of(classes, est)
    elif pi_offset:
        # the dealership value should be what the game computes for the owned car (event class
        # filters then agree with how the car drives on Horizon's physics rows)
        target = display_pi_exact(classes, est) + pi_offset
        est = max(0.0, pi_from_display(classes, target))
        report["PI"]["offset"] = f"{pi_offset:+.1f} display (owned-car PI the game computes, measured on other ports)"
        report["PI"]["display"] = display_pi(classes, est)
        report["PI"]["class"] = class_of(classes, est)
    dc["PerformanceIndex"] = round(est, 6)
    dc["ClassID"] = class_of(classes, est)
    calibrate_ratings(f, h, hz_id, dc, sibling, report, force_variant=sibling_variant, game=game,
                      measured=card_ratings)
    if dc.get("IsUnicorn"):
        # Horizon's unicorns (promotional cars it never sells) would stay out of FM4's dealership
        dc["IsUnicorn"] = 0
        report["IsUnicorn"] = "1 -> 0 (a Horizon unicorn; a port is a dealership car)"

    # ---- ContentOffers / ContentOffersMapping ----
    co_cols = columns(f, "ContentOffers")
    co = OrderedDict((c, None) for c in co_cols)
    co.update({"ID": f"{offer_id64:016X}", "OfferId": offer_id64,
               "DisplayName": dc["DisplayName"], "Description": dc["DisplayName"],
               "PubOfferingID": offer, "LicenseLevel": 2, "LicenseMask": 0, "IsDLC": 1,
               "ImagePath": "", "ThumbPath": "", "IsInstalled": 0, "IsPurchased": 0, "IsVIP": 0,
               "Hidden": 0, "IsALaCarte": 0, "SeasonPassOffer": 0})
    if taken("ContentOffers", "OfferId", offer_id64):
        raise SystemExit(f"offer id {offer_id64:016X} already used in FM4 or an earlier port")
    if f.execute("SELECT 1 FROM ContentOffers WHERE PubOfferingID=?", (offer,)).fetchone() or \
            other_rows("ContentOffers", "PubOfferingID", offer):
        raise SystemExit(f"offer number {offer} already used in FM4 or an earlier port")
    out["ContentOffers"] = [co]
    com = []
    for mid, ctype in zip(mapping_ids, (1,)):
        if taken("ContentOffersMapping", "Id", mid):
            raise SystemExit(f"ContentOffersMapping Id {mid} already used in FM4 or an earlier port")
        com.append(OrderedDict(zip(columns(f, "ContentOffersMapping"), (mid, offer_id64, car_id, ctype))))
    out["ContentOffersMapping"] = com
    # ---- a new make (hzmakes.py): the car pack carries the make's List_CarMake row too,
    # as FM4's own SRT Viper pack carries make 104: a car pack installed without the shared
    # strings pack then still has its make (every car screen looks the make up and reads it
    # without a null check); the row is the shared pack's own, so the two never differ ----
    import hzmakes
    if dc["MakeID"] in {m["id"] for m in hzmakes.load_registry().get("makes", [])}:
        cols = columns(f, "List_CarMake")
        out["List_CarMake"] = [OrderedDict(zip(cols, f.execute("SELECT * FROM List_CarMake WHERE ID=?",
                                                                (dc["MakeID"],)).fetchone()))]
        report["make row"] = f"List_CarMake {dc['MakeID']} (a new make; the shared strings pack has the same row)"
    # ---- stripe tints: the paint shop's livery tints the region a set of
    # body texture variants recolours, so a factory colour's stripes show live while browsing ----
    if stripe_tints:
        tints = {k.lower(): v for k, v in stripe_tints.items()}
        sc = [OrderedDict([("Ordinal", r["Ordinal"]), ("Sequence", r["Sequence"]),
                           ("ColorStripe", int(tints[Path(r["BaseTexture"]).stem.lower()], 16)),
                           ("MetallicAmount", 0.0)])
              for r in out.get("Combo_Colors", []) if Path(r["BaseTexture"]).stem.lower() in tints]
        if sc:
            out["StripeColors"] = sc
            report["stripe tints"] = f"{len(sc)} StripeColors rows (" + ", ".join(
                f"{k} #{v}" for k, v in sorted(tints.items())) + ")"
    if chase_camera != "donor":
        fm4_chase_camera(out, report, f, sibling if chase_camera == "sibling" else None)
    if countdown_anchor is not None:
        apply_countdown_anchor(out, countdown_anchor[0], countdown_anchor[1], report)
    if countdown_forward is not None:
        apply_countdown_forward(out, countdown_forward, report)
    if eye_raise is not None:
        apply_eye_raise(out, eye_raise, report)
    report["fm4 rows"] = sum(len(v) for v in out.values())
    report["fm4 tables"] = len(out)
    return out


def write_patch(f, out, path):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists():
        path.unlink()
    db = sqlite3.connect(str(path))
    db.execute("PRAGMA page_size=1024")
    db.execute("PRAGMA encoding='UTF-8'")
    for t, rs in out.items():
        cols = col_types(f, t)
        # FM4's patches declare the columns without a primary key
        db.execute(f"CREATE TABLE [{t}] (" + ",".join(f"[{c}] {ty}".rstrip() for c, ty in cols) + ")")
        db.executemany(f"INSERT INTO [{t}] VALUES ({','.join('?' * len(cols))})", [list(r.values()) for r in rs])
    db.commit()
    db.execute("VACUUM")
    db.close()


# ----------------------------------------------------------------------------------------------
# Offline end-to-end check

def apply_patch(f, patch):
    f.execute("ATTACH DATABASE ? AS filedb", (f"file:{Path(patch).as_posix()}?mode=ro&immutable=1",))
    names = [r[0] for r in f.execute("SELECT name FROM filedb.sqlite_master WHERE type='table'")]
    for t in names:
        fc = columns(f, t)
        pc = [r[1] for r in f.execute(f"PRAGMA filedb.table_info([{t}])")]
        if fc != pc:
            raise SystemExit(f"{t}: patch columns differ from FM4's ({len(pc)} vs {len(fc)})")
        f.execute(f"INSERT OR REPLACE INTO main.[{t}] SELECT * FROM filedb.[{t}]")
    f.commit()
    f.execute("DETACH DATABASE filedb")
    return names


# The game's optimize / Quick Upgrade search: part enum -> its upgrade
# table (the table at 0x82D8A2B8 of default.xex 0.0.4.8); a part's rows are keyed by the car
# (enums 0-11), the installed engine (12-29), drivetrain (30-33), car body (34-41) or motor (42).
OPTIMIZE_PART_TABLES = (
    "Engine", "Drivetrain", "CarBody", "Motor", "Brakes", "SpringDamper", "AntiSwayFront", "AntiSwayRear",
    "TireCompound", "RearWing", "RimSizeFront", "RimSizeRear", "EngineCamshaft", "EngineValves",
    "EngineDisplacement", "EnginePistonsCompression", "EngineFuelSystem", "EngineIgnition", "EngineExhaust",
    "EngineIntake", "EngineFlywheel", "EngineManifold", "EngineRestrictorPlate", "EngineOilCooling",
    "EngineTurboSingle", "EngineTurboTwin", "EngineTurboQuad", "EngineCSC", "EngineDSC", "EngineIntercooler",
    "DrivetrainClutch", "DrivetrainTransmission", "DrivetrainDriveline", "DrivetrainDifferential",
    "CarBodyFrontBumper", "CarBodyRearBumper", "CarBodyHood", "CarBodySideSkirt", "CarBodyTireWidthFront",
    "CarBodyTireWidthRear", "CarBodyWeight", "CarBodyChassisStiffness", "MotorParts")


def optimize_candidates(f, car_id):
    """The (part name, level) rows of UpgradeWizardParts, in SortBalanced order, that the game's parts
    search tries on the stock car: the part's rows, keyed as the game keys them (the stock engine,
    drivetrain, car body or motor row's id, else the car id), reach that level and the stock part is
    below it (sub_828B0C98 for the levels, sub_82472328 for the rest)."""
    parent = {}
    for enum, t, col in ((0, "Engine", "EngineID"), (1, "Drivetrain", "DrivetrainID"), (2, "CarBody", "CarBodyID"),
                         (3, "Motor", "MotorID")):
        r = f.execute(f"SELECT [{col}] FROM [List_Upgrade{t}] WHERE Ordinal=? AND IsStock=1", (car_id,)).fetchone()
        parent[enum] = r[0] if r else None
    out = []
    for part, level in f.execute("SELECT PartEnum, PartLevel FROM UpgradeWizardParts ORDER BY SortBalanced"):
        col, key = (("Ordinal", car_id) if part <= 11 else ("EngineID", parent[0]) if part <= 29 else
                    ("DrivetrainID", parent[1]) if part <= 33 else ("CarBodyID", parent[2]) if part <= 41 else
                    ("MotorID", parent[3]))
        if key is None:
            continue
        t = f"List_Upgrade{OPTIMIZE_PART_TABLES[part]}"
        top, stock = f.execute(f"SELECT MAX(Level), MAX(CASE WHEN IsStock=1 THEN Level END) FROM [{t}] "
                               f"WHERE [{col}]=?", (key,)).fetchone()
        if part == 8 and top is not None:
            top = min(top, 3)                      # tyre compound: levels 0-3 only
        if top is None or top < 1 or level > top or level <= (-1 if stock is None else stock):
            continue
        if f.execute(f"SELECT 1 FROM [{t}] WHERE [{col}]=? AND Level=?", (key, level)).fetchone():
            out.append((OPTIMIZE_PART_TABLES[part], level))
    return out


def check_car(f, patch, car_id, sibling_id=None):
    """Apply the patch and check what the game's queries and joins need.  Returns (problems, notes)."""
    problems, notes = [], []
    before = {t: f.execute(f"SELECT COUNT(*) FROM [{t}]").fetchone()[0] for t in tables_of(f)}
    names = apply_patch(f, patch)
    notes.append(f"patch tables: {len(names)}; rows added: "
                 f"{sum(f.execute(f'SELECT COUNT(*) FROM [{t}]').fetchone()[0] - before[t] for t in names)}")
    car = f.execute("SELECT * FROM Data_Car WHERE Id=?", (car_id,)).fetchone()
    if not car:
        return ["Data_Car row missing after the merge"], notes
    dc = OrderedDict(zip(columns(f, "Data_Car"), car))
    # the make's name column must be the make's string (Horizon and FM4 number makes differently)
    mk = f.execute("SELECT DisplayName FROM List_CarMake WHERE ID=?", (dc["MakeID"],)).fetchone()
    if "MakeName" in dc and mk and dc["MakeName"] != mk[0]:
        problems.append(f"Data_Car.MakeName {dc['MakeName']} is not the name of make {dc['MakeID']} ({mk[0]})")
    # the car's names are strings of the Data_Car table (the shared strings pack holds them; hzbatch.py
    # verify checks each one against the pack)
    for col in ("DisplayName", "ModelShort"):
        v = dc[col]
        if not (isinstance(v, str) and v.startswith("_&") and int(v[2:]) >> 16 == key_hash("Data_Car")):
            problems.append(f"Data_Car.{col} {v!r} is not a Data_Car string id")
    # the car-list query of the game, minus the run-time functions
    q = ("SELECT Id FROM Data_Car WHERE (IsDrivable = 1) AND MakeID = ? AND IsUnicorn = 0 AND Id = ?")
    if not f.execute(q, (dc["MakeID"], car_id)).fetchone():
        problems.append("not listed by the dealer query (IsDrivable / IsUnicorn / MakeID)")
    for col, table, key in (("MakeID", "List_CarMake", "ID"), ("StockWheelID", "List_Wheels", "ID"),
                            ("FamilyModelID", "List_FamilyModel", "Id"), ("ClassID", "CarClasses", "Id"),
                            ("CarTypeID", "List_CarType", "Id"), ("DriveTypeID", "List_DriveType", "ID"),
                            ("EnginePlacementID", "List_EnginePlacement", "ID"), ("RegionID", "List_Region", "Id"),
                            ("FamilyBodyID", "List_FamilyBody", "Id"), ("AutoSteerOverrideID", "AutoSteerOverrides", "Id"),
                            ("PowertrainID", "Powertrains", "Id")):
        if table in tables_of(f) and not f.execute(f"SELECT 1 FROM [{table}] WHERE [{key}]=?", (dc[col],)).fetchone():
            problems.append(f"Data_Car.{col}={dc[col]} not in {table}")
    # every other id-like column: the value must be one some FM4 car already uses (MakeID is checked
    # against List_CarMake above: a new make of hzmakes.py is used by no FM4 car)
    for col in columns(f, "Data_Car"):
        if col.lower().endswith("id") and col not in ("Id", "ModelId", "StockWheelID", "ContentId", "AIPlayerID",
                                                      "MakeID"):
            # with every FM4 pack, frozen: a value only a pack's cars use is fine without the pack
            if not frozen("fm4", "used", f"Data_Car|{col}|{dc[col]}", lambda: f.execute(
                    f"SELECT 1 FROM Data_Car WHERE [{col}]=? AND Id<>?", (dc[col], car_id)).fetchone() is not None):
                problems.append(f"Data_Car.{col}={dc[col]} is used by no FM4 car")
    # upgrade tables: every category the sibling has, the car has too; references resolve
    upg = [t for t in tables_of(f) if t.startswith("List_Upgrade")]
    body = [r[0] for r in f.execute("SELECT CarBodyID FROM List_UpgradeCarBody WHERE Ordinal=?", (car_id,))]
    eng = [r[0] for r in f.execute("SELECT EngineID FROM List_UpgradeEngine WHERE Ordinal=?", (car_id,))]
    drv = [r[0] for r in f.execute("SELECT DrivetrainID FROM List_UpgradeDrivetrain WHERE Ordinal=?", (car_id,))]
    stock_engine = f.execute("SELECT EngineID FROM List_UpgradeEngine WHERE Ordinal=? AND IsStock=1", (car_id,)).fetchone()
    if not body or not stock_engine or not drv:
        problems.append("car body / stock engine / drivetrain missing")
    for e in eng:
        if not f.execute("SELECT 1 FROM Data_Engine WHERE EngineID=?", (e,)).fetchone():
            problems.append(f"engine {e} has no Data_Engine row")
    for b in body:
        if not f.execute("SELECT 1 FROM Data_CarBody WHERE Id=?", (b,)).fetchone():
            problems.append(f"car body {b} has no Data_CarBody row")
    for d in drv:
        if not f.execute("SELECT 1 FROM Data_Drivetrain WHERE DrivetrainID=?", (d,)).fetchone():
            problems.append(f"drivetrain {d} has no Data_Drivetrain row")

    def count_for(t, cid, bodies, engines, drives):
        cols = [c.lower() for c in columns(f, t)]
        for name, vals in (("ordinal", [cid]), ("carbodyid", bodies), ("engineid", engines), ("drivetrainid", drives)):
            if name in cols and vals:
                col = columns(f, t)[cols.index(name)]
                return f.execute(f"SELECT COUNT(*) FROM [{t}] WHERE [{col}] IN ({','.join('?' * len(vals))})",
                                 vals).fetchone()[0]
        return None
    if sibling_id:
        sb = [r[0] for r in f.execute("SELECT CarBodyID FROM List_UpgradeCarBody WHERE Ordinal=?", (sibling_id,))]
        se = [r[0] for r in f.execute("SELECT EngineID FROM List_UpgradeEngine WHERE Ordinal=? AND IsStock=1", (sibling_id,))]
        sd = [r[0] for r in f.execute("SELECT DrivetrainID FROM List_UpgradeDrivetrain WHERE Ordinal=?", (sibling_id,))]
        se_car = [stock_engine[0]] if stock_engine else []
        rows_cmp = []
        for t in upg:
            a = count_for(t, car_id, body, se_car, drv)
            b = count_for(t, sibling_id, sb, se, sd)
            if a is None:
                continue
            rows_cmp.append((t, a, b))
            if b and not a:
                problems.append(f"{t}: the sibling has {b} rows, the port none")
        notes.append("upgrade rows (port / sibling): " + ", ".join(f"{t[12:]} {a}/{b}" for t, a, b in rows_cmp))
        # what the game's optimize search can try: a port that offers it far
        # fewer parts than its sibling cannot be optimized like it
        pc, sc = optimize_candidates(f, car_id), optimize_candidates(f, sibling_id)
        only_sib = sorted(set(sc) - set(pc))
        notes.append(f"optimize search candidates (port / sibling): {len(pc)} / {len(sc)}"
                     + (f"; the sibling's only: {', '.join(f'{p} {lv}' for p, lv in only_sib)}" if only_sib else ""))
    for t, col, ref, refcol in (("List_UpgradeCarBodyFrontBumper", "AeroPhysicsID", "List_AeroPhysics", "AeroPhysicsID"),
                                ("List_UpgradeRearWing", "AeroPhysicsID", "List_AeroPhysics", "AeroPhysicsID"),
                                ("List_UpgradeAntiSwayFront", "AntiSwayPhysicsID", "List_AntiSwayPhysics", "AntiSwayPhysicsID"),
                                ("List_UpgradeAntiSwayRear", "AntiSwayPhysicsID", "List_AntiSwayPhysics", "AntiSwayPhysicsID"),
                                ("List_UpgradeSpringDamper", "FrontSpringDamperPhysicsID", "List_SpringDamperPhysics", "SpringDamperPhysicsID"),
                                ("List_UpgradeSpringDamper", "RearSpringDamperPhysicsID", "List_SpringDamperPhysics", "SpringDamperPhysicsID")):
        keycol = "CarBodyID" if "CarBody" in t else "Ordinal"
        vals = body if keycol == "CarBodyID" else [car_id]
        for (v,) in f.execute(f"SELECT [{col}] FROM [{t}] WHERE [{keycol}] IN ({','.join('?' * len(vals))})", vals).fetchall():
            if v is not None and v >= 0 and not f.execute(f"SELECT 1 FROM [{ref}] WHERE [{refcol}]=?", (v,)).fetchone():
                problems.append(f"{t}.{col}={v} not in {ref}")
    for e in eng:
        for (tc,) in f.execute("SELECT TorqueCurveFullThrottleID FROM List_UpgradeEngineCamshaft WHERE EngineID=?", (e,)):
            if tc is not None and not f.execute("SELECT 1 FROM List_TorqueCurve WHERE TorqueCurveID=?", (tc,)).fetchone():
                problems.append(f"torque curve {tc} of engine {e} missing")
    # ownership: the content-table query of the game
    row = f.execute("SELECT COM.ContentId, CO.PubOfferingID, CO.LicenseMask, CO.IsDLC, CO.Hidden FROM ContentOffersMapping COM, "
                    "ContentOffers CO WHERE COM.OfferId=CO.OfferId AND COM.ContentId=? AND COM.ContentType=1",
                    (car_id,)).fetchone()
    if not row:
        problems.append("no ContentOffersMapping row (type 1) joined to a ContentOffers row")
    else:
        notes.append(f"offer: PubOfferingID {row[1]}, LicenseMask {row[2]} (purchased for any package mask), "
                     f"IsDLC {row[3]}, Hidden {row[4]}")
    notes.append(f"Data_Car: PI {dc['PerformanceIndex']}, class {dc['ClassID']}, StockWheelID {dc['StockWheelID']}, "
                 f"MakeID {dc['MakeID']}, IsDrivable {dc['IsDrivable']}, IsUnicorn {dc['IsUnicorn']}")
    return problems, notes


# ----------------------------------------------------------------------------------------------

def add_common(p):
    p.add_argument("--fm4-db", default=str(DATA / "extracted" / "disc1" / "media" / "db" / "gamedb.slt"))
    p.add_argument("--hz-db", default=str(default_hz_db()),
                   help="Horizon's base database (default: the title update's, else the disc's)")
    p.add_argument("--fm4-patches", nargs="*", default=None,
                   help="FM4 patch files (default: title update + every car pack in data\\horizon\\fm4dlc)")
    p.add_argument("--hz-patches", nargs="*", default=None,
                   help="Horizon patch files (default: data\\horizon\\dlc\\*\\main\\media\\db\\patch and the "
                        "title update's media\\db\\patch)")
    p.add_argument("--game", choices=GAMES, default="fh1",
                   help="donor game: fh1 Forza Horizon (default), fh2 Forza Horizon 2, fm3 Forza Motorsport 3, "
                        "fh2ff Forza Horizon 2 Presents Fast & Furious")
    p.add_argument("--fh2ff-root", default=str(FH2FF_ROOT), help="Forza Horizon 2 Presents Fast & Furious file tree")
    p.add_argument("--fm3-root", default=str(FM3_ROOT), help="Forza Motorsport 3 extraction (disc1, packs)")


def car_id_of(h, media):
    """The car's Id.  Horizon's rally variants (1626-1635, IsSelectable 0) reuse disc cars' MediaNames
    (1627 = AUS_MiniCooperS_65, 1630 = LAN_DeltaS4_86): the selectable car, then the lowest id."""
    sel = "IsSelectable DESC, " if "IsSelectable" in columns(h, "Data_Car") else ""
    r = h.execute(f"SELECT Id FROM Data_Car WHERE MediaName=? ORDER BY {sel}Id", (media,)).fetchone()
    if not r:
        raise SystemExit(f"{media} not in Horizon's Data_Car")
    return r[0]


def print_report(rep):
    for k, v in rep.items():
        if isinstance(v, dict) and v and all(isinstance(x, (list, dict, Counter, int)) for x in v.values()):
            print(f"  {k}:")
            for kk, vv in v.items():
                print(f"      {kk}: {vv}")
        else:
            print(f"  {k}: {v}")


def parse_card_ratings(text):
    """"HandlingRating=5.5,SpeedRating=8.3,..." -> {column: value}; only the five rating columns."""
    out = {}
    for pair in text.split(","):
        k, v = pair.split("=")
        if k not in RATINGS:
            raise argparse.ArgumentTypeError(f"{k} is not a rating column")
        out[k] = float(v)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build")
    b.add_argument("media")
    b.add_argument("out")
    b.add_argument("--offer", type=int, default=40, help="PubOfferingID = the pack's <n>.puboffer (default 40)")
    b.add_argument("--offer-id", default="4D53091048000614", help="64-bit marketplace offer id (hex)")
    b.add_argument("--mapping-id", type=int, default=15560, help="ContentOffersMapping Id for the car row")
    b.add_argument("--car-id", type=int, help="FM4 car id when Horizon's is taken (default: Horizon's)")
    b.add_argument("--other-patches", nargs="*", default=None,
                   help="patches of other ports (their ids count as taken)")
    b.add_argument("--string-names", nargs=2, metavar=("DISPLAYNAME", "MODELSHORT"),
                   help="string names of the car (default IDS_DisplayName_<id> / IDS_ModelShort_<id>)")
    b.add_argument("--pi-display", type=int, help="the PI FM4 shows for the owned car (replaces the estimate)")
    b.add_argument("--pi-index", type=float, help="the PerformanceIndex the game computes for the owned car (stored as it is)")
    b.add_argument("--card-ratings", metavar="COL=V,...", type=parse_card_ratings,
                   help="the five ratings the game computes for the owned car (registry card_ratings)")
    b.add_argument("--sibling", help="FM4 sibling (ratings by ratio when it is the same model in both games)")
    b.add_argument("--pi-offset", type=float, help="display PI added to the estimate (owned-car calibration)")
    b.add_argument("--sibling-variant", action="store_true", help="the sibling is the same model (ratings by ratio)")
    b.add_argument("--make", type=int, help="FM4 make id when FM4 has no make of the car's manufacturer")
    b.add_argument("--drag-from-sibling", metavar="EVIDENCE",
                   help="the sibling is the same body: take its GameDragScale (registry drag_from_sibling)")
    b.add_argument("--torque-from-sibling", metavar="EVIDENCE",
                   help="a race livery of the sibling: take its GameTorqueScale (registry torque_from_sibling)")
    b.add_argument("--chase-camera", choices=CHASE_CAMERA_CHOICES,
                   help="fm4 (default): CameraOverrides' chase columns at 0, FM4's default framing; sibling: the "
                        "FM4 sibling's; donor: the donor's row (registry chase_camera)")
    add_common(b)
    add_common(sub.add_parser("calib"))
    add_common(sub.add_parser("calib-physics"))
    c = sub.add_parser("check")
    c.add_argument("patch")
    c.add_argument("media")
    c.add_argument("--sibling", help="FM4 MediaName to compare upgrade coverage with (e.g. FER_F142_10)")
    add_common(c)
    p = sub.add_parser("pi")
    p.add_argument("media")
    add_common(p)
    args = ap.parse_args()

    f, fp = fm4_db(args)
    h, hp = donor_db(args, args.game)
    if args.cmd == "calib":
        calib_fit, calib_ratio = calib_columns(args.game)
        print(f"{'column':24} {'cars':>4}  median |error|: identity    local fit  | variant pairs  ratio")
        for col, n, e_id, e_fit, n_rat, e_rat in calib_table(f, h, args.game):
            use = ("ratio (variant sibling) / " if col in calib_ratio else "") + \
                  ("fit" if col in calib_fit else "identity" if col in CALIB_KEEP else
                   "pi_fit" if col == "PerformanceIndex" else "identity")
            print(f"{col:24} {n:4}  {e_id:10.4g}  {e_fit:10.4g}  | {n_rat:4}  {e_rat:10.4g}   -> {use}")
        return 0
    if args.cmd == "calib-physics":
        for line in physics_calib(f, h, args.game):
            print(line)
        return 0
    car = car_id_of(h, args.media)
    if args.cmd == "pi":
        est, near, mae, n = pi_fit(f, h, car)
        cl = class_table(f)
        hzpi = h.execute("SELECT PerformanceIndex FROM Data_Car WHERE Id=?", (car,)).fetchone()[0]
        print(f"{args.media} ({car}): Horizon PI {hzpi} -> FM4 estimate {est:.6f} = display {display_pi(cl, est)}, "
              f"class {class_of(cl, est)}; {len(near)} nearest of {n} shared cars, LOO median error {mae}")
        for x, y, i in near:
            print(f"    {i:5}  hz {x:.4f}  fm4 {y:.4f}")
        return 0
    if args.cmd == "build":
        rep = OrderedDict()
        rep["FM4 patches applied"] = len(fp)
        rep["Horizon patches applied"] = len(hp)
        others = ports_db(args.other_patches) if args.other_patches else None
        out = convert(f, h, car, args.offer, int(args.offer_id, 16), [args.mapping_id], rep,
                      new_id=args.car_id, others=others, names=args.string_names, pi_display=args.pi_display,
                      pi_index=args.pi_index, sibling=args.sibling, pi_offset=args.pi_offset, sibling_variant=args.sibling_variant,
                      make=args.make, game=args.game, drag_from_sibling=args.drag_from_sibling,
                      torque_from_sibling=args.torque_from_sibling, card_ratings=args.card_ratings,
                      chase_camera=args.chase_camera)
        write_patch(f, out, args.out)
        print(f"{args.media} (Id {car}) -> {args.out}")
        print_report(rep)
        print("  tables: " + ", ".join(f"{t} {len(r)}" for t, r in out.items()))
        return 0
    sib = None
    if args.sibling:
        r = f.execute("SELECT Id FROM Data_Car WHERE MediaName=?", (args.sibling,)).fetchone()
        sib = r[0] if r else None
    pdb = connect_ro(args.patch)
    car = pdb.execute("SELECT Id FROM Data_Car").fetchone()[0]        # the FM4 id (renumbered ports)
    pdb.close()
    problems, notes = check_car(f, args.patch, car, sib)
    for n in notes:
        print("  " + n)
    for pr in problems:
        print("  PROBLEM " + pr)
    print("OK: the car's rows merge into FM4's database and resolve" if not problems else f"{len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
