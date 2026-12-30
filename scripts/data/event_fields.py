#!/usr/bin/env python3
"""Wider career fields: DLC cars and our ports as AI opponents in multi-make career events.

    python event_fields.py install <user data root> [--allow-player-profile] [--force]
                    the rows from the cars installed in that profile's content store, as the package
                    4d530910480f0002 (FM4ever Setup runs this after every install that changes the cars:
                    hzbatch.py install and strings; up to date when the installed packages are the same)
    python event_fields.py uninstall <user data root> [--allow-player-profile]
    python event_fields.py build [--store <00000002 folder>] [--out data\\mods\\event_fields]
                    the package only (no --store: the dev tree's FM4 packs and built registry ports, as built it)
    python event_fields.py report [--store ...] [EventId ...]   the field of each event, before / after
    python event_fields.py compare [--store ...] [--ignore-theme] the C (fm4native) against the Python on real data
    python event_fields.py selftest [rounds] [--real]            the C against the Python on made-up sets (--real:
                                                                 and on the dev tree's data, where this PC has it)

Method and evidence.  Stdlib only.

What decides the AI field (default.xex 0.0.4.8, our own analysis):
sub_82490DE8 runs
    SELECT Data_Car.Id AS Ordinal,BucketId,... FROM EventParticipants INNER JOIN Data_Car ON
    EventParticipants.Ordinal=Data_Car.Id WHERE EventID=%u AND [Data_Car.Id <> <player car> AND]
    IsCarInstalled(Data_Car.Id) ORDER BY EventParticipants.Priority
and fills the race's AI slots (NumberOfDrivers of them, the player comes on top) from the rows in that
order, stepping the record set round to the first row while slots are left, so an event with fewer
rows than slots repeats its cars; a row is skipped only when its bucket's cap is reached (16 per
bucket in event 200).  Seen in game (fm4_debug_event_field, data\\user-test, World Tour
event 200, 7 drivers): its 8 rows gave the first 7 by Priority; cut to 3 rows by a test patch they
gave 7 cars, 3 + 2 + 2 of the same three.  Nothing else enters: no random fill, no class check.  FM4
shipped explicit rows only; its packs added rows for their own cars to base events (14 packs), the
Porsche Expansion added none, and our ports have none.  So the base port ships extra rows, chosen here:

- Events: every event with a grid (NumberOfDrivers > 0) whose rules admit cars of at least two makes
  (`multi-make`), excluding 1-on-1 challenges (CareerEventTypes.RaceModeId 8: one named rival),
  events whose restriction names models (specific cars), showroom challenges
  (EventShowroomChallenges) and the opening race (500).  One-make events (a make, a model family,
  a model) keep exactly their shipped rows.
- Cars: every car that is not in the disc database (the 16 downloaded packs, the Porsche Expansion
  among them, and every port), drivable, that passes the event's
  restriction (EventRestrictions.Value: fields ANDed within a row, rows ORed, sub_824829F8 /
  sub_8248AC60) and sits in the event's band: PerformanceIndex at most the event class's
  CarClasses.MaxPerformanceIndex (never above the player's class cap) and at least the lowest
  shipped participant of the event (FM4's own floor for that event).  A field FM4 built from one
  country or one region beyond its restriction (the regional series 220-249: open class, every
  opponent European, or Japanese, or American) takes new cars of that country / region only
  (theme_of; --ignore-theme drops this).  Left out (excluded_cars): the arcade cars (secret unlocks the
  game keeps hidden, fm4_app.cpp's arcade package), NUL_Car_00, and the cars no shipped file may name
  (newer_registry.held_back_media: the unreleased and the development-only ones) unless
  FM4EVER_UNRELEASED=1 / FM4EVER_DEV_CARS=1 (the developer's own profiles).
- Mix: N = NumberOfDrivers AI slots.  New cars take the slots the shipped list leaves to repeats
  (N - shipped rows), and at least half of the slots when the pool allows, so every event keeps at
  least half its own cars, in their priority order.  The rows are interleaved with the shipped ones
  (a new row's Priority lies between two shipped values): when a player lacks a pack or port, its
  rows are not written and the next rows move up, the shipped ones FM4 itself would have used.  No
  spare rows: the World Tour's event logic also reads every participant row (0x8200A430 with
  CarOrdinal, Manufacturer, `SELECT MakeID FROM Data_Car`), so the lists stay short.  Which new
  cars: the least used so far over all events, then a stable hash of (event, car), so the cars
  spread over the events and the list is reproducible.  Multiclass events (rows in buckets 0 and 1
  share one order): new bucket-0 rows only after every shipped row, so they take repeat slots and
  never push the second class out.
- Rows: EventParticipants (ID from 1,000,000, EventID, Priority (REAL between two shipped
  integers), Ordinal = car id, ColorSequence 0 as every shipped row, BucketId 0), each written only
  when its car's Data_Car row exists (sql_lines).

The picking has a C twin (setup\\native\\fm4fields.c in the fm4native library, bound here through ctypes; FM4ever
Setup's installer rule: its own steps in C): plan_c gives the same rows as plan_py, which stays the reference and
the fallback (FM4_FIELDS_PURE=1 skips the C).

From the player's own installed cars (FM4ever Setup): `install` reads the profile's content store - every
package's database patches (the main zips' and loose folders' media\\db\\patch, as the game mounts them at game:\\),
on top of the disc's gamedb.slt and the title update's patches - so the rows name exactly the cars installed on that
PC: ports, FM4's packs, the Porsche Expansion; a car not installed is simply not there.  FM4ever's own rule packages
(4d530910480f*, written by the game at start or by this tool) and the shared strings pack are left out of that
database, so the rows do not depend on whether the game has run.  The package records what it was built from
(STAMP_FILE beside its Media folder): `install` rebuilds only when the installed packages, the revision (REV) or the
FM4EVER_* switches changed.  No rows (no DLC car or port installed): the package is removed.

Shipping: a content package
4d530910480f0002 (offer 4002) whose loose Media\\DLCZips\\4002_pri_65\\media\\db\\patch\\
900000100_execute.sql holds one INSERT ... SELECT ... WHERE EXISTS per row, one statement per line
as in the title update's 950_execute.sql.  The number is above every patch the disc, the title
update, the packs, the ports (offer x 1000) and the unicorn unlock (900000000) use, so every
installed car's row exists when it runs.  The game builds its database from the disc and the
patches at every start, so `uninstall` (or a missing package) gives back the shipped fields at the
next start.  The career save keeps no field (its Career_* tables: results by event / race id,
AI history by driver id, garage, parts, affinity, track use), so nothing stale stays behind.
`build` and `install` run the SQL on the merged database and check it with the game's own query (check()).
"""
import argparse
import hashlib
import json
import os
import random
import re
import shutil
import sqlite3
import sys
import tempfile
from collections import Counter, OrderedDict, defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import hzcar      # noqa: E402  (content layout, .header, profile guard)
import hzcar_db   # noqa: E402  (merged_db: patches applied as the game does)
import store_packs  # noqa: E402  (which packages are FM4's and FM4ever's)

HERE = Path(__file__).resolve().parent
DATA = hzcar_db.DATA                   # FM4_DATA: FM4ever Setup's staging, laid out like data\
REGISTRY = HERE / "horizon_ports.json"
ARCADE_REGISTRY = HERE / "arcade_cars.json"
PACKAGE = "4d530910480f0002"
OFFER = 4002
PATCH_NUMBER = 900000100
FIRST_ID = 1000000
DISPLAY = "FM4ever: DLC and ported cars in career fields"
OPENING_RACE = 500                     # never in the Event List; its field is the first-run race
ONE_ON_ONE_MODE = 8                    # CareerEventTypes.RaceModeId of the 1on1Challenge types
# The revision of the rows' rule: raised in a commit that changes which rows a set of cars gives, so `install`
# rebuilds the package (1, the rows from the installed cars, the arcade cars and held-back cars left out).
REV = 1
STAMP_FILE = "fm4ever-fields.json"    # beside the package's Media folder: what it was built from
STRINGS_PACKAGE = "4d5309104800ffff"  # the shared strings pack (hzstrings.py): never read for cars
OWN_RULE_PACKAGES = "4d530910480f"    # FM4ever's rule packages (the game's built-in ones and this one)
NATIVE_VERSION = 1

# EventRestrictions.Value: hex text; 5 bytes = a 40-bit field mask
# (little-endian), then the present fields in bit order, big-endian.  Comparator fields: 0 equals,
# 1 not equals (sub_8248A028); a value without its comparator bit compares equal.
FIELDS = [(0, "Class", 1), (1, "Unknown1", 1), (2, "PIMin", 2), (3, "PIMax", 2), (4, "PowerMin", 4),
          (5, "PowerMax", 4), (6, "WeightMin", 4), (7, "WeightMax", 4), (8, "YearMin", 4), (9, "YearMax", 4),
          (10, "BodyFamilyCmp", 1), (11, "BodyFamily", 1), (12, "CarTypeCmp", 1), (13, "CarType", 1),
          (14, "RegionCmp", 1), (15, "Region", 1), (16, "CountryCmp", 1), (17, "Country", 1),
          (18, "MakeCmp", 1), (19, "Make", 2), (20, "ModelFamilyCmp", 1), (21, "ModelFamily", 2),
          (22, "ModelCmp", 1), (23, "Model", 2), (24, "DriveCmp", 1), (25, "Drive", 1),
          (26, "EngCfgCmp", 1), (27, "EngCfg", 1), (28, "PlacementCmp", 1), (29, "Placement", 1),
          (30, "CylCmp", 1), (31, "Cyl", 1), (32, "AspCmp", 1), (33, "Asp", 1), (34, "Async", 0),
          (35, "SpecialCmp", 1), (36, "Special", 1)]
# blob field -> Data_Car column (the SQL builder's `Garage.<Col>`); this order is fm4fields.c's
COLUMNS = {"Class": "ClassID", "BodyFamily": "FamilyBodyID", "CarType": "CarTypeID", "Region": "RegionID",
           "Country": "CountryID", "Make": "MakeID", "ModelFamily": "FamilyModelID", "Model": "ModelId",
           "Drive": "DriveTypeID", "EngCfg": "EngineConfigID", "Placement": "EnginePlacementID",
           "Cyl": "CylinderID", "Asp": "AspirationTypeId", "Special": "FamilySpecialID"}
UNHANDLED = {"Unknown1", "PIMin", "PIMax", "PowerMin", "PowerMax", "WeightMin", "WeightMax"}


def decode(value):
    b = bytes.fromhex(value)
    mask = int.from_bytes(b[:5], "little")
    pos, out = 5, {}
    for bit, name, size in FIELDS:
        if mask >> bit & 1:
            out[name] = int.from_bytes(b[pos:pos + size], "big") if size else True
            pos += size
    if pos != len(b):
        raise SystemExit(f"restriction {value}: {len(b)} bytes, fields end at {pos}")
    bad = UNHANDLED & set(out)
    if bad:
        raise SystemExit(f"restriction {value}: field(s) {sorted(bad)} not handled here")
    return out


def passes(car, rule):
    """One restriction row (fields ANDed)."""
    for name, col in COLUMNS.items():
        if name in rule:
            equal = car[col] == rule[name]
            if equal != (rule.get(name + "Cmp", 0) == 0):
                return False
    if "YearMin" in rule and car["Year"] < rule["YearMin"]:
        return False
    if "YearMax" in rule and car["Year"] > rule["YearMax"]:
        return False
    return True


def eligible(car, rules):
    """The event's rows ORed; no rows = every car (sub_8248AC60's `(1=1)`)."""
    return not rules or any(passes(car, r) for r in rules)


# ----------------------------------------------------------------------------------------------
# Sources: the dev tree (as built it)

def port_patches(registry):
    """(patch path, media) of every registry port that installs by default and has been built."""
    reg = json.loads(Path(registry).read_text(encoding="utf-8"))
    out, missing = [], []
    for c in reg["cars"]:
        if c.get("install") is False or not c.get("offer"):
            continue
        p = DATA / "mods" / "horizon" / c["media"] / "stage" / "media" / "db" / "patch" / f"{c['offer'] * 1000}_merge.slt"
        (out if p.is_file() else missing).append((p, c["media"]))
    if missing:
        print(f"warning: {len(missing)} registry port(s) not built, left out: "
              f"{', '.join(m for _, m in missing[:8])}{' ...' if len(missing) > 8 else ''}")
    return out


def pack_of_car(dlc_patches):
    """{car id: offer} for the downloaded packs' own cars (each pack's ContentOffers)."""
    out = {}
    for p in dlc_patches:
        if not p.name.lower().endswith("_merge.slt"):
            continue
        db = hzcar_db.connect_ro(p)
        tables = {r[0] for r in db.execute("SELECT name FROM sqlite_master WHERE type='table'")}
        if "Data_Car" in tables and "ContentOffers" in tables:
            offer = db.execute("SELECT PubOfferingID FROM ContentOffers LIMIT 1").fetchone()
            for (cid,) in db.execute("SELECT Id FROM Data_Car"):
                out[cid] = offer[0] if offer else None
        db.close()
    return out


def load_dev_tree(args):
    """(merged db, disc ids, {car: source label}) from the dev tree: the title update, the 16 extracted FM4 packs
    and the registry's built ports (the inputs)."""
    base = Path(args.fm4_db)
    fm4_patches = hzcar_db.default_fm4_patches()
    ports = port_patches(args.registry)
    disc_ids = disc_car_ids(base)
    db, applied = hzcar_db.merged_db(base, fm4_patches + [p for p, _ in ports])
    db.row_factory = sqlite3.Row
    source = {cid: f"dlc{offer}" for cid, offer in
              pack_of_car([p for p in fm4_patches if "fm4dlc" in str(p).lower()]).items()}
    for p, media in ports:
        pdb = hzcar_db.connect_ro(p)
        for (cid,) in pdb.execute("SELECT Id FROM Data_Car"):
            source[cid] = "port"
        pdb.close()
    return db, disc_ids, source, len(applied)


def disc_car_ids(base):
    disc = hzcar_db.connect_ro(base)
    ids = {r[0] for r in disc.execute("SELECT Id FROM Data_Car")}
    disc.close()
    return ids


# ----------------------------------------------------------------------------------------------
# Sources: a content store (the cars installed on this PC)

PATCH_PATH = re.compile(r"^media/db/patch/(\d+)_(merge|execute|insertignore|overwrite)\.[a-z0-9]+$", re.I)


def store_of(root):
    return hzcar.content_paths(root, PACKAGE)[0].parent


def read_packages(store, quiet=False):
    """The package folders of a content store whose patches build the cars' database: FM4's packs and FM4ever's, but
    FM4ever's rule packages and the shared strings pack (sorted, names as on disk). A package neither FM4 nor FM4ever
    made (a third-party pack) is left out: its cars join no career field, and its patches can't stop the build."""
    store = hzcar.long_path(store)
    if not store.is_dir():
        return []
    out = []
    for d in sorted(store.iterdir(), key=lambda d: d.name.lower()):
        if not d.is_dir() or d.name.lower().startswith(OWN_RULE_PACKAGES) or d.name.lower() == STRINGS_PACKAGE:
            continue
        if store_packs.kind(d.name) in ("fm4", "ours"):
            out.append(d)
        elif not quiet:
            print(f"pack {d.name}: not FM4's, left out of the career opponents")
    return out


def package_patches(pkg):
    """[(patch file name, bytes)] of one installed package: media\\db\\patch\\* in its DLCZips' zips and loose folders
    (each mounted at game:\\ as the game mounts a pack's main zip and loose folders)."""
    from fzip import FZip
    media = next((d for d in pkg.iterdir() if d.is_dir() and d.name.lower() == "media"), None)
    dz = next((d for d in media.iterdir() if d.is_dir() and d.name.lower() == "dlczips"), None) if media else None
    out = []
    if dz is None:
        return out
    for item in sorted(dz.iterdir(), key=lambda p: p.name.lower()):
        if item.is_file() and item.suffix.lower() == ".zip":
            fz = FZip(item)
            try:
                for info in fz.infos():
                    name = info.filename.replace("\\", "/")
                    if PATCH_PATH.match(name):
                        out.append((name.rsplit("/", 1)[1], fz.read(info)))
            finally:
                fz.close()
        elif item.is_dir():
            patch = item
            for part in ("media", "db", "patch"):
                patch = next((d for d in patch.iterdir() if d.is_dir() and d.name.lower() == part), None) \
                    if patch is not None else None
            if patch is None:
                continue
            for f in sorted(patch.iterdir(), key=lambda p: p.name.lower()):
                if f.is_file() and PATCH_PATH.match(f"media/db/patch/{f.name}"):
                    out.append((f.name, f.read_bytes()))
    return out


def default_jobs():
    import jobcount
    return jobcount.default_jobs()


# A table the title update's first database patch (900_execute.sql) creates: a game database that has it carries the
# update's patches already (a Rev 1 disc, US or Europe, or the Essentials Edition: the update built in, no update
# installed)
UPDATE_TABLE = "CarPIOverrides"


def update_built_in(fm4_db):
    """The game's own database already carries the title update's patches."""
    db = hzcar_db.connect_ro(fm4_db)
    try:
        return db.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name=?", (UPDATE_TABLE,)).fetchone() \
            is not None
    finally:
        db.close()


def title_update_patches(fm4_db, tu_media):
    """The title update's database patches (tu_media\\db\\patch, as hzcar_db.default_fm4_patches has them), sorted;
    none when the game's database carries them already (a Rev 1 disc); SystemExit when neither."""
    tu = sorted((Path(tu_media) / "db" / "patch").glob("*_*.*"))
    if tu or update_built_in(fm4_db):
        return tu
    # its PI corrections (23500_execute.sql) move cars between classes: rows without them would not be the game's
    raise SystemExit(f"the title update's database patches are not in {tu_media}")


class LeftOut(dict):
    """{package folder: why}: the packages left out of the career opponents, because a database patch of theirs can't be
    applied or holds a wrong value (edited cars unzipped into one of FM4's packs gave "datatype mismatch", SQLite's
    words for a text in a table's whole-number key, and nobody's opponents were updated)."""


def load_store(store, fm4_db, work, jobs=None, left_out=None):
    """(merged db, disc ids, {car: source label}, patches applied, package names) of a content store: the disc's database,
    the title update's patches (data\\research\\tu_media, as hzcar_db.default_fm4_patches has them) and every installed
    package's (read_packages), applied as the game applies them (ascending number). The packages are read side by side.
    With left_out (a LeftOut), a package whose patches can't be read or applied is added to it and the rest is loaded
    without it, and so are the packages already in it; without, the error is raised."""
    base = Path(fm4_db)
    pkgs = [p for p in read_packages(store) if left_out is None or p.name not in left_out]

    def patches_of(pkg):
        try:
            return package_patches(pkg)
        except Exception as e:                      # a damaged zip
            if left_out is None:
                raise
            return e
    with ThreadPoolExecutor(max(1, jobs or default_jobs())) as ex:
        found = list(ex.map(patches_of, pkgs))
    bad = {pkg.name: f"{type(e).__name__}: {e}" for pkg, e in zip(pkgs, found) if isinstance(e, Exception)}
    if bad:
        left_out.update(bad)
        found, pkgs = [f for f in found if not isinstance(f, Exception)], [p for p in pkgs if p.name not in bad]
    paths, owner = [], {}
    for k, (pkg, patches) in enumerate(zip(pkgs, found)):
        for name, data in patches:
            # short paths (a package's index): SQLite attaches them by URI, which a \\?\ path does not survive
            p = Path(work) / str(k) / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
            paths.append(p)
            owner[p] = pkg.name
    tu = title_update_patches(base, DATA / "research" / "tu_media")
    numbers = Counter(int(p.name.split("_", 1)[0]) for p in paths + tu)
    twice = sorted(n for n, k in numbers.items() if k > 1)
    if twice:
        # the game refuses both of a pair: not ours to settle; the merge would not be the game's
        print(f"warning: patch number(s) used twice in the content store: {twice[:8]}")
    try:
        db, applied = hzcar_db.merged_db(base, tu + paths)
    except (sqlite3.Error, ValueError) as e:
        p = getattr(e, "patch", None)
        if left_out is None or p not in owner:      # the disc's or the update's own: no package to leave out
            raise
        left_out[owner[p]] = f"{p.name}: {e}"
        return load_store(store, fm4_db, Path(work).with_name(f"without{len(left_out)}"), jobs, left_out)
    db.row_factory = sqlite3.Row
    disc_ids = disc_car_ids(base)
    source = {}
    for p in paths:
        if not p.name.lower().endswith(".slt"):
            continue
        pdb = hzcar_db.connect_ro(p)
        if pdb.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name='Data_Car'").fetchone():
            label = "port" if owner[p].lower().startswith("4d53091048") else f"pack {owner[p][:8]}"
            for (cid,) in pdb.execute("SELECT Id FROM Data_Car"):
                if cid not in disc_ids or label == "port":   # Disc 2's packs carry rows of the disc's own cars
                    source[cid] = label
        pdb.close()
    return db, disc_ids, source, len(applied), [p.name for p in pkgs]


PLAN_TABLES = ("Data_Car", "List_Country", "CarClasses", "CareerEventTypes", "EventShowroomChallenges", "Events",
               "EventRestrictions", "EventParticipants")      # what gather reads


def wrong_values(store, fm4_db, work, skip=()):
    """{package folder: why} of the packages whose rows in PLAN_TABLES hold a text where FM4's table has a number, or
    nothing where FM4's never has: such a row is applied without an error and stops the plan. Looked for only once the
    plan has failed."""
    out = {}
    base = hzcar_db.connect_ro(fm4_db)
    tables = {}
    for t in PLAN_TABLES:
        sql = base.execute("SELECT sql FROM sqlite_master WHERE type='table' AND name=?", (t,)).fetchone()
        if sql is None:
            continue
        numbers = [c[1] for c in base.execute(f"PRAGMA table_info([{t}])")
                   if re.search("INT|REAL|FLOA|DOUB", c[2] or "", re.I)]
        full = {c for c in numbers if base.execute(f"SELECT 1 FROM [{t}] WHERE [{c}] IS NULL LIMIT 1").fetchone() is None}
        tables[t] = (sql[0], numbers, full)
    base.close()
    for pkg in read_packages(store, quiet=True):
        if pkg.name in skip:
            continue
        for k, (name, data) in enumerate(package_patches(pkg)):
            if not name.lower().endswith(".slt"):
                continue
            p = Path(work) / f"{k}_{name}"
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
            mem = sqlite3.connect("file:wrong?mode=memory&cache=private", uri=True)
            try:
                mem.execute("ATTACH DATABASE ? AS filedb", (f"file:{p.as_posix()}?mode=ro&immutable=1",))
                for t, (sql, numbers, full) in tables.items():
                    if mem.execute("SELECT 1 FROM filedb.sqlite_master WHERE type='table' AND name=?",
                                   (t,)).fetchone() is None:
                        continue
                    mem.execute(sql)
                    mem.execute(f"INSERT OR REPLACE INTO main.[{t}] SELECT * FROM filedb.[{t}]")
                    for c in numbers:
                        if mem.execute(f"SELECT 1 FROM main.[{t}] WHERE typeof([{c}]) IN ('text', 'blob') LIMIT 1").fetchone():
                            out.setdefault(pkg.name, f"{name}: a text in {t}.{c}")
                        elif c in full and mem.execute(f"SELECT 1 FROM main.[{t}] WHERE [{c}] IS NULL LIMIT 1").fetchone():
                            out.setdefault(pkg.name, f"{name}: no value in {t}.{c}")
            except sqlite3.Error as e:
                out.setdefault(pkg.name, f"{name}: {e}")
            finally:
                mem.close()
    return out


def source_of(cid, disc_ids, source):
    if cid in source:
        return source[cid]
    return "disc" if cid in disc_ids else "?"


def excluded_cars(db):
    """Car ids never added as opponents: the arcade cars (hidden unlocks: the game's arcade package keeps them
    IsUnicorn=1), NUL_Car_00 (FM4's placeholder), and the cars no shipped file may name (the unreleased and the
    development-only cars, newer_registry.held_back_media) unless FM4EVER_UNRELEASED=1 / FM4EVER_DEV_CARS=1 say this
    build is for the developer's own profiles."""
    out = set()
    if ARCADE_REGISTRY.is_file():
        reg = json.loads(ARCADE_REGISTRY.read_text(encoding="utf-8"))
        out |= {c["car_id"] for c in reg.get("cars", []) if c.get("car_id")}
    held = set()
    try:
        import newer_registry
        if os.environ.get("FM4EVER_UNRELEASED") != "1":
            held |= newer_registry.unreleased_media()
        if os.environ.get(newer_registry.DEV_ENV) != "1":
            held |= newer_registry.dev_media()
    except ImportError:
        pass
    for r in db.execute("SELECT Id, MediaName FROM Data_Car"):
        media = (r[1] or "").lower()
        if media == "nul_car_00" or media in held:
            out.add(r[0])
    return out


# ----------------------------------------------------------------------------------------------
# Selection

def stable_hash(*parts):
    return int.from_bytes(hashlib.sha1(":".join(map(str, parts)).encode()).digest()[:8], "big")


THEME_MIN_ROWS = 3


def theme_of(shipped_cars):
    """A field FM4 built around one country or one region beyond what its restriction says: the
    regional series (CareerTypeId 36, 37 and 38, events 220-249: an open class restriction, every
    shipped opponent from one region or country).  (column, value) when all of at least
    THEME_MIN_ROWS shipped opponents share a country, else a region; None otherwise."""
    if len(shipped_cars) < THEME_MIN_ROWS:
        return None
    for col in ("CountryID", "RegionID"):
        values = {c[col] for c in shipped_cars}
        if len(values) == 1:
            return col, values.pop()
    return None


def gather(db, disc_ids, excluded=()):
    """What the plan reads from the merged database, in plain Python: the same for plan_py and plan_c."""
    return dict(
        cars={r["Id"]: dict(r) for r in db.execute("SELECT * FROM Data_Car")},
        countries={r[0] for r in db.execute("SELECT CountryID FROM List_Country")},
        cap={r[0]: r[1] for r in db.execute("SELECT Id, MaxPerformanceIndex FROM CarClasses")},
        modes={r[0]: r[1] for r in db.execute("SELECT id, RaceModeId FROM CareerEventTypes")},
        showroom={r[0] for r in db.execute("SELECT DISTINCT EventID FROM EventShowroomChallenges")},
        rules=rules_of(db),
        parts=parts_of(db),
        events=[dict(r) for r in db.execute("SELECT * FROM Events ORDER BY Id")],
        disc_ids=set(disc_ids), excluded=set(excluded))


def rules_of(db):
    rules = defaultdict(list)
    for r in db.execute("SELECT EventID, Value FROM EventRestrictions ORDER BY ID"):
        rules[r[0]].append({k: v for k, v in decode(r[1]).items() if k != "Async"})
    return rules


def parts_of(db):
    parts = defaultdict(list)
    for r in db.execute("SELECT * FROM EventParticipants ORDER BY Priority, ID"):
        parts[r["EventID"]].append(dict(r))
    return parts


def plan_py(inp, ignore_theme=False):
    """(new rows, per-event report): rows (ID, EventID, Priority, car).  Deterministic for the same inputs."""
    cars, countries, cap, modes = inp["cars"], inp["countries"], inp["cap"], inp["modes"]
    showroom, rules, parts, disc_ids, excluded = (inp["showroom"], inp["rules"], inp["parts"], inp["disc_ids"],
                                                  inp["excluded"])
    # candidates: every car that is not a disc car, drivable, with a country the AI driver pick knows
    # (sub_82490DE8 picks the driver by the car's region: AIPlayers joined with List_Country), not left out
    new_cars = [c for cid, c in sorted(cars.items())
                if cid not in disc_ids and c["IsDrivable"] and c["CountryID"] in countries and cid not in excluded]
    used = Counter()
    rows, report = [], []
    next_id = FIRST_ID
    for ev in inp["events"]:
        eid = ev["Id"]
        shipped = parts.get(eid, [])
        b0 = [p for p in shipped if p["BucketId"] == 0 and p["Ordinal"] in cars]
        info = OrderedDict(event=eid, drivers=ev["NumberOfDrivers"], target=ev["TargetClass"],
                           shipped=[p["Ordinal"] for p in b0], added=[], why="")
        report.append(info)
        rs = rules.get(eid, [])
        if not ev["NumberOfDrivers"] or not b0:
            info["why"] = "no grid"
            continue
        if eid == OPENING_RACE:
            info["why"] = "opening race"
            continue
        if modes.get(ev["CareerTypeId"]) == ONE_ON_ONE_MODE:
            info["why"] = "1-on-1"
            continue
        if eid in showroom:
            info["why"] = "showroom challenge"
            continue
        if any("Model" in r for r in rs):
            info["why"] = "specific cars (model restriction)"
            continue
        hi = cap[ev["TargetClass"]]
        lo = min(cars[p["Ordinal"]]["PerformanceIndex"] for p in b0)
        allowed = [c for c in cars.values() if c["IsDrivable"] and eligible(c, rs) and c["PerformanceIndex"] <= hi]
        makes = {c["MakeID"] for c in allowed}
        if len(makes) < 2:
            info["why"] = f"one make ({len(makes)})"
            continue
        have = {p["Ordinal"] for p in b0}
        pool = [c for c in new_cars if c["Id"] not in have and eligible(c, rs) and lo <= c["PerformanceIndex"] <= hi]
        theme = None if ignore_theme else theme_of([cars[p["Ordinal"]] for p in b0])
        if theme:
            pool = [c for c in pool if c[theme[0]] == theme[1]]
            info["theme"] = theme
        info["pool"] = len(pool)
        if not pool:
            info["why"] = "no DLC car or port in its band"
            continue
        # AI slots = NumberOfDrivers (r4 of sub_82490DE8 = 7 for the 7-driver event 200, run)
        slots = ev["NumberOfDrivers"]
        live = [p for p in shipped if p["Ordinal"] in cars]     # the join drops a dangling row
        multiclass = any(p["BucketId"] != 0 for p in live)
        pool.sort(key=lambda c: (used[c["Id"]], stable_hash(eid, c["Id"])))
        if multiclass:
            # Both classes' rows share one Priority order and the slot loop stops at `slots`: a new
            # bucket-0 row placed before a bucket-1 row could push that class out.  So new rows only
            # take the slots the shipped list leaves to repeats, after every shipped row.
            want = min(len(pool), max(slots - len(live), 0))
            if not want:
                info["why"] = "multiclass, no repeat slots"
                continue
            chosen = pool[:want]
            order = [("s", p) for p in live] + [("n", c) for c in chosen]
        else:
            want = min(len(pool), max(slots - len(b0), slots // 2))
            chosen = pool[:want]
            order = interleave(b0, chosen, keep=max(slots - want, 0), new=want)
        for c in chosen:
            used[c["Id"]] += 1
        new_rows = place(order, eid)
        for prio, cid in new_rows:
            rows.append((next_id, eid, prio, cid))
            next_id += 1
        info["added"] = [cid for _, cid in new_rows]
        info["slots"] = slots
        info["race"] = race_field(live, new_rows, slots)
        info["before"] = race_field(live, [], slots)
    return rows, report


def interleave(shipped, chosen, keep, new):
    """The wanted row order: entries ('s', row) or ('n', car).  The first keep + new entries hold
    `keep` shipped and `new` new ones evenly spread (Bresenham); then on at the same ratio until one
    list runs out, then the rest of the other."""
    s, n = list(shipped), list(chosen)
    span = keep + new
    out = []
    t = 0
    while s or n:
        take_new = (t + 1) * new // span > t * new // span if span else True
        if n and (take_new or not s):
            out.append(("n", n.pop(0)))
        else:
            out.append(("s", s.pop(0)))
        t += 1
    return out


def place(order, eid):
    """Priorities for the new entries: shipped rows keep theirs (integers, possibly tied); a new
    entry sits between the shipped values around it.  A new entry may only be placed where the
    shipped value increases, so new entries inside a tie move to the tie's end."""
    out = []
    prev = None                 # last shipped priority before the run of new entries
    pending = []
    for kind, item in order:
        if kind == "n":
            pending.append(item["Id"])
            continue
        p = item["Priority"]
        if pending:
            lo = prev if prev is not None else p - 1
            if p > lo:
                step = (p - lo) / (len(pending) + 1)
                out += [(round(lo + step * (i + 1), 4), cid) for i, cid in enumerate(pending)]
                pending = []
        prev = p if prev is None else max(prev, p)
    if pending:
        last = prev if prev is not None else 0
        out += [(last + i + 1, cid) for i, cid in enumerate(pending)]
    return out


def race_field(shipped, new_rows, slots):
    """The cars the first `slots` rows give in Priority order (everything installed), with the wrap
    of sub_82490DE8; shipped ties in ID order."""
    ids = sorted([(p["Priority"], 0, p["ID"], "s", p["Ordinal"]) for p in shipped] +
                 [(prio, 1, i, "n", cid) for i, (prio, cid) in enumerate(new_rows)])
    ids = [(kind, cid) for _, _, _, kind, cid in ids]
    return [ids[i % len(ids)] for i in range(slots)] if ids else []


# ----------------------------------------------------------------------------------------------
# The C twin (setup\native\fm4fields.c)

NULL = -(1 << 63)
_lib = None


def native():
    """The bound C library (fm4native's fm4fields), or None (not there, another interface, FM4_FIELDS_PURE=1)."""
    global _lib
    if _lib is None:
        _lib = False
        import fzip
        lib = None if os.environ.get("FM4_FIELDS_PURE") or os.environ.get("FM4_NATIVE_PURE") else fzip.load_native()
        if lib is not None:
            import ctypes as C
            try:
                lib.fm4fields_version.restype = C.c_int
                lib.fm4fields_version.argtypes = []
                if lib.fm4fields_version() == NATIVE_VERSION:
                    p64, pd, i64 = C.POINTER(C.c_int64), C.POINTER(C.c_double), C.c_int64
                    lib.fm4fields_plan.restype = i64
                    lib.fm4fields_plan.argtypes = [p64, pd, i64, p64, pd, i64, p64, i64, p64, pd, i64, i64, i64,
                                                   p64, pd, i64]
                    lib.fm4fields_hash.restype = C.c_uint64
                    lib.fm4fields_hash.argtypes = [i64, i64]
                    lib.fm4fields_round4.restype = C.c_double
                    lib.fm4fields_round4.argtypes = [C.c_double]
                    _lib = lib
            except AttributeError:
                pass
    return _lib or None


def _int(v):
    return NULL if v is None else int(v)


def _num(v):
    return float("nan") if v is None else float(v)


def native_arrays(inp):
    """The inputs as fm4fields.c's flat arrays (its layout comments): cars by Id, events in order, each event's
    restriction rows and participants in their order."""
    cars, disc_ids, countries, excluded = inp["cars"], inp["disc_ids"], inp["countries"], inp["excluded"]
    car_rows, car_pi = [], []
    for cid in sorted(cars):
        c = cars[cid]
        car_rows += [cid, 1 if c["IsDrivable"] else 0, 1 if cid in disc_ids else 0,
                     1 if c["CountryID"] in countries else 0, 1 if cid in excluded else 0, _int(c["Year"])]
        car_rows += [_int(c[col]) for col in COLUMNS.values()]
        car_pi.append(_num(c["PerformanceIndex"]))
    events, caps, rules, parts, prios = [], [], [], [], []
    index = {}
    for k, ev in enumerate(inp["events"]):
        index[ev["Id"]] = k
        known = ev["TargetClass"] in inp["cap"]
        events += [ev["Id"], int(ev["NumberOfDrivers"] or 0),
                   1 if inp["modes"].get(ev["CareerTypeId"]) == ONE_ON_ONE_MODE else 0,
                   1 if ev["Id"] in inp["showroom"] else 0, 1 if known else 0]
        caps.append(_num(inp["cap"][ev["TargetClass"]]) if known else 0.0)
    for eid, rs in inp["rules"].items():
        if eid not in index:
            continue
        for r in rs:
            rules.append(index[eid])
            for name in COLUMNS:
                rules += [1, int(r[name]), 1 if r.get(name + "Cmp", 0) == 0 else 0] if name in r else [0, 0, 0]
            rules += [1, int(r["YearMin"])] if "YearMin" in r else [0, 0]
            rules += [1, int(r["YearMax"])] if "YearMax" in r else [0, 0]
    for eid, ps in inp["parts"].items():
        if eid not in index:
            continue
        for p in ps:
            prio = p["Priority"]
            parts += [index[eid], int(p["ID"]), _int(p["Ordinal"]), _int(p["BucketId"]),
                      1 if isinstance(prio, int) and not isinstance(prio, bool) else 0]
            prios.append(_num(prio))
    capacity = sum(max(0, int(ev["NumberOfDrivers"] or 0)) for ev in inp["events"])
    return car_rows, car_pi, events, caps, rules, parts, prios, capacity


def plan_c(inp, ignore_theme=False):
    """plan_py's rows from the C, or None without the library."""
    lib = native()
    if lib is None:
        return None
    import ctypes as C
    car_rows, car_pi, events, caps, rules, parts, prios, capacity = native_arrays(inp)

    def a64(v):
        return (C.c_int64 * max(1, len(v)))(*v)

    def ad(v):
        return (C.c_double * max(1, len(v)))(*v)
    out_rows = (C.c_int64 * max(1, 4 * capacity))()
    out_prio = (C.c_double * max(1, capacity))()
    n = lib.fm4fields_plan(a64(car_rows), ad(car_pi), len(car_pi), a64(events), ad(caps), len(caps),
                           a64(rules), len(rules) // 47, a64(parts), ad(prios), len(prios),
                           1 if ignore_theme else 0, FIRST_ID, out_rows, out_prio, capacity)
    if n < 0:
        raise RuntimeError(f"fm4fields_plan refused its input ({n})")
    rows = []
    for i in range(n):
        rid, eid, cid, is_int = out_rows[4 * i:4 * i + 4]
        prio = out_prio[i]
        rows.append((rid, eid, int(prio) if is_int else prio, cid))
    return rows


def plan_rows(inp, ignore_theme=False):
    """The new rows: the C when the library is there, else the Python (the same rows)."""
    rows = plan_c(inp, ignore_theme)
    return plan_py(inp, ignore_theme)[0] if rows is None else rows


def same_rows(a, b):
    """Rows equal as the SQL writes them: values, and each Priority's type and text."""
    return [(r, e, type(p), repr(p), c) for r, e, p, c in a] == [(r, e, type(p), repr(p), c) for r, e, p, c in b]


# ----------------------------------------------------------------------------------------------
# The rows as SQL, checked

def sql_lines(rows):
    """One statement per line.  A row is only written when its car is in the database at patch time
    (its pack or port installed): the race query joins Data_Car, but the event's OPPONENTS reader
    (0x8200A430, `SELECT Ordinal, BucketId FROM EventParticipants WHERE EventId=%u`) does not, and FM4
    itself never ships a row whose car is absent (a pack's rows come with its cars)."""
    return [f"INSERT INTO EventParticipants (ID, EventID, Priority, Ordinal, ColorSequence, BucketId) "
            f"SELECT {rid},{eid},{prio},{cid},0,0 WHERE EXISTS (SELECT 1 FROM Data_Car WHERE Id={cid});"
            for rid, eid, prio, cid in rows]


GAME_QUERY = ("SELECT Data_Car.Id FROM EventParticipants INNER JOIN Data_Car ON EventParticipants.Ordinal="
              "Data_Car.Id WHERE EventID=? ORDER BY EventParticipants.Priority")   # 0x82021660, all installed


def check(db, rows, disc_ids):
    """Run the SQL on the merged database as the game would and check the result with the game's own
    query: every shipped row unchanged, events without new rows unchanged, and each touched event's
    first slots (with the wrap) the field the rows mean (race_field), never above the event's class.
    The database gets the rows."""
    before = db.execute("SELECT * FROM EventParticipants ORDER BY ID").fetchall()
    events = {r[0]: (r[1], r[2]) for r in db.execute("SELECT Id, NumberOfDrivers, TargetClass FROM Events")}
    fields = {eid: [r[0] for r in db.execute(GAME_QUERY, (eid,))] for eid in events}
    cars = {r[0]: r[1] for r in db.execute("SELECT Id, PerformanceIndex FROM Data_Car")}
    shipped = defaultdict(list)
    for r in db.execute("SELECT * FROM EventParticipants ORDER BY Priority, ID"):
        if r["Ordinal"] in cars:
            shipped[r["EventID"]].append(dict(r))
    new = defaultdict(list)
    for _, eid, prio, cid in rows:
        new[eid].append((prio, cid))
    db.executescript("\n".join(sql_lines(rows)))
    problems = []
    after = db.execute(f"SELECT * FROM EventParticipants WHERE ID < {FIRST_ID} ORDER BY ID").fetchall()
    if [tuple(r) for r in after] != [tuple(r) for r in before]:
        problems.append("shipped rows changed")
    if set(new) - set(events):
        problems.append(f"rows for events that do not exist: {sorted(set(new) - set(events))[:8]}")
    cap = {r[0]: r[1] for r in db.execute("SELECT Id, MaxPerformanceIndex FROM CarClasses")}
    for eid, (slots, target) in events.items():
        got = [r[0] for r in db.execute(GAME_QUERY, (eid,))]
        if eid not in new:
            if got != fields[eid]:
                problems.append(f"event {eid}: field changed without new rows")
            continue
        first = [got[i % len(got)] for i in range(slots)]
        want = race_field(shipped[eid], new[eid], slots)
        if Counter(first) != Counter(cid for _, cid in want):
            problems.append(f"event {eid}: the game's order gives {first}, the rows mean {want}")
        over = [cid for _, cid in new[eid] if cid not in cars or cars[cid] > cap[target]]
        if over:
            problems.append(f"event {eid}: cars above the class: {over}")
    # without any pack or port (only the disc's cars), no row may be written
    bare = sqlite3.connect(":memory:")
    bare.execute("CREATE TABLE Data_Car (Id INTEGER PRIMARY KEY)")
    bare.execute("CREATE TABLE EventParticipants (ID INTEGER PRIMARY KEY, EventID INT, Priority INT, Ordinal INT, "
                 "ColorSequence INT, BucketId INT)")
    bare.executemany("INSERT INTO Data_Car VALUES (?)", [(cid,) for cid in sorted(disc_ids)])
    bare.executescript("\n".join(sql_lines(rows)))
    n = bare.execute("SELECT COUNT(*) FROM EventParticipants").fetchone()[0]
    if n:
        problems.append(f"{n} rows written for absent cars")
    return problems


def write_package(rows, out, stamp=None):
    """The content package into `out` (<out>\\<package> and its .header); returns the package folder."""
    out = Path(out)
    pkg = out / PACKAGE
    if pkg.exists():
        shutil.rmtree(pkg)
    media = pkg / "Media"
    patch = media / "DLCZips" / f"{OFFER}_pri_65" / "media" / "db" / "patch"
    patch.mkdir(parents=True, exist_ok=True)
    (media / f"{OFFER}.puboffer").write_bytes(b"\x20\x0d\x0a")      # as the official packs' files
    (patch / f"{PATCH_NUMBER}_execute.sql").write_bytes(("\r\n".join(sql_lines(rows)) + "\r\n").encode("ascii"))
    if stamp is not None:
        (pkg / STAMP_FILE).write_text(json.dumps(stamp, sort_keys=True) + "\n", encoding="utf-8")
    (out / f"{PACKAGE}.header").write_bytes(hzcar.content_header(PACKAGE, DISPLAY, 1))
    return pkg


def summary(rows, report, disc_ids, source, n):
    by_source = Counter(source_of(cid, disc_ids, source) for _, _, _, cid in rows)
    racing = Counter()
    for info in report:
        for kind, cid in info.get("race", []):
            if kind == "n":
                racing[source_of(cid, disc_ids, source)] += 1
    why = Counter(info["why"].split(" (")[0] for info in report if info["why"])
    return OrderedDict(
        patches_applied=n, rows=len(rows), events=len({e for _, e, _, _ in rows}),
        rows_by_source=dict(sorted(by_source.items())),
        race_slots_by_source=dict(sorted(racing.items())),
        distinct_cars=len({cid for _, _, _, cid in rows}),
        skipped=dict(why))


# ----------------------------------------------------------------------------------------------
# install: from a profile's own content store (FM4ever Setup)

def stamp_of(pkg_names, left_out=()):
    """What a package built now is built from: the installed packages, the rule's revision, the switches; and the packages
    left out, so it is never "up to date" and their cars join once the pack is whole again."""
    stamp = {"rev": REV, "packages": hashlib.sha1("\n".join(n.lower() for n in pkg_names).encode()).hexdigest(),
             "unreleased": os.environ.get("FM4EVER_UNRELEASED") == "1",
             "dev_cars": os.environ.get("FM4EVER_DEV_CARS") == "1"}
    if left_out:
        stamp["left_out"] = sorted(n.lower() for n in left_out)
    return stamp


def installed_stamp(root):
    p = hzcar.content_paths(root, PACKAGE)[0] / STAMP_FILE
    try:
        return json.loads(p.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def refresh(root, out, allow_player_profile=False, force=False, fm4_db=None, jobs=None, log=print, left_out=None):
    """The career rows for the cars installed in `root`'s content store, installed there (or the package removed when
    no car adds a row); nothing when the installed package was built from the same packages. Returns the row count, or
    None when it was up to date. A package with a database patch that can't be used is left out, named in the log and in
    left_out (a LeftOut)."""
    left_out = LeftOut() if left_out is None else left_out
    hzcar.guard_profile(root, allow_player_profile)
    store = store_of(root)
    names = [d.name for d in read_packages(store, quiet=True)]
    stamp = stamp_of(names)
    dst, hdr = hzcar.content_paths(root, PACKAGE)
    if not force and installed_stamp(root) == stamp and \
            (dst / "Media" / "DLCZips" / f"{OFFER}_pri_65" / "media" / "db" / "patch" / f"{PATCH_NUMBER}_execute.sql").is_file():
        log("== career opponents: up to date (the same cars installed)")
        return None
    work = Path(out) / "_fields"
    work.mkdir(parents=True, exist_ok=True)
    # a patch file a virus scanner still holds must not fail the install (Setup removes its staging anyway)
    with tempfile.TemporaryDirectory(dir=work, ignore_cleanup_errors=True) as tmp:
        base = fm4_db or default_fm4_db()

        def planned(folder):
            db, disc_ids, _, _, _ = load_store(store, base, Path(tmp) / folder, jobs, left_out)
            try:
                rows = plan_rows(gather(db, disc_ids, excluded_cars(db)))
                return rows, check(db, rows, disc_ids)
            finally:
                db.close()
        try:
            rows, problems = planned("patches")
            failed = None
        except Exception as e:
            rows, problems, failed = [], [], e
        if failed is not None or problems:
            wrong = wrong_values(store, base, Path(tmp) / "wrong", left_out)
            if wrong:
                left_out.update(wrong)
                rows, problems = planned("again")
            elif failed is not None:
                raise failed
    for name, why in sorted(left_out.items()):
        shown = store_packs.header_name(store, name)
        log(f"pack {name}" + (f" ({shown})" if shown else "") + f": left out of the career opponents, its database can't be "
            f"used: {why}")
    if problems:
        raise SystemExit("career opponents: the check failed:\n  " + "\n  ".join(problems[:20]))
    if not rows:
        if dst.exists() or hdr.exists():
            hzcar.uninstall(argparse.Namespace(root=root, allow_player_profile=allow_player_profile, package=PACKAGE))
        log("== career opponents: no DLC car or port installed adds one; FM4's own fields")
        return 0
    pkg = write_package(rows, work / "pack", stamp_of(names, left_out))
    hzcar.install(argparse.Namespace(root=root, allow_player_profile=allow_player_profile, pack=str(pkg), license=None))
    log(f"== career opponents: {len(rows)} rows in {len({e for _, e, _, _ in rows})} career events, "
        f"{len({c for _, _, _, c in rows})} cars ({'C' if native() else 'Python'})")
    return len(rows)


def default_fm4_db():
    return DATA / "extracted" / "disc1" / "media" / "db" / "gamedb.slt"


# ----------------------------------------------------------------------------------------------
# Made-up sets (selftest): the C against the Python

def made_up(rng):
    """A random set shaped like FM4's: cars with a few makes / countries / classes, events with restriction rows of
    the handled fields, participants in one or two buckets with integer or REAL priorities (ties included)."""
    ncars = rng.randint(0, 80)
    ids = sorted(rng.sample(range(1, 400), ncars))
    cars = {}
    for cid in ids:
        c = {"Id": cid, "IsDrivable": rng.choice([1, 1, 1, 0]), "Year": rng.randint(1950, 2015),
             "PerformanceIndex": rng.choice([round(rng.random(), 6), rng.randint(0, 1), 0.5])}
        for col in COLUMNS.values():
            c[col] = rng.choice([None] + list(range(1, 5))) if rng.random() < 0.05 else rng.randint(1, 5)
        c["MediaName"] = f"car{cid}"
        cars[cid] = c
    disc = {cid for cid in ids if rng.random() < 0.5}
    excluded = {cid for cid in ids if rng.random() < 0.05}
    countries = set(range(1, 5))
    caps = {k: round(rng.random(), 3) if rng.random() < 0.8 else rng.randint(0, 1) for k in range(1, 7)}
    events, rules, parts = [], defaultdict(list), defaultdict(list)
    pid = 1
    for eid in sorted(set(rng.sample(range(1, 800), rng.randint(0, 25)) + ([OPENING_RACE] if rng.random() < 0.2 else []))):
        ev = {"Id": eid, "NumberOfDrivers": rng.choice([0, 1, 3, 5, 7, 11, 15]), "TargetClass": rng.randint(1, 6),
              "CareerTypeId": rng.randint(1, 4)}
        events.append(ev)
        for _ in range(rng.choice([0, 0, 1, 2, 3])):
            r = {}
            for name in rng.sample(list(COLUMNS), rng.randint(0, 3)):
                if name == "Model" and rng.random() < 0.7:
                    continue
                r[name] = rng.randint(1, 5)
                if rng.random() < 0.4:
                    r[name + "Cmp"] = rng.choice([0, 1])
            if rng.random() < 0.3:
                r["YearMin"] = rng.randint(1950, 2000)
            if rng.random() < 0.3:
                r["YearMax"] = rng.randint(1980, 2015)
            rules[eid].append(r)
        multi = rng.random() < 0.2
        rows = []
        for _ in range(rng.randint(0, 9)):
            prio = rng.choice([rng.randint(1, 6), rng.randint(1, 6), float(rng.randint(1, 6)), rng.randint(1, 6) + 0.5])
            rows.append({"ID": pid, "EventID": eid, "Priority": prio,
                         "Ordinal": rng.choice(ids + [999]) if ids else 999,
                         "BucketId": rng.choice([0, 1]) if multi else 0})
            pid += 1
        rows.sort(key=lambda p: (p["Priority"], p["ID"]))
        parts[eid] = rows
    events.sort(key=lambda e: e["Id"])
    return dict(cars=cars, countries=countries, cap=caps, modes={1: 1, 2: ONE_ON_ONE_MODE, 3: 3, 4: 4},
                showroom={e["Id"] for e in events if rng.random() < 0.05}, rules=rules, parts=parts, events=events,
                disc_ids=disc, excluded=excluded)


def selftest_update_patches():
    """title_update_patches on made-up databases: the update's patches staged (US, Japanese, European disc), none
    staged with the update built into the database (Rev 1: taken, no patches), none with a database without it
    (refused). Returns the number of failures."""
    bad = 0
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        dbs = {}
        for name, tables in (("original", ["Data_Car"]), ("rev1", ["Data_Car", UPDATE_TABLE, "VipDiscounts"])):
            p = tmp / f"{name}.slt"
            db = sqlite3.connect(p)
            for t in tables:
                db.execute(f"CREATE TABLE {t} (Id INTEGER PRIMARY KEY)")
            db.commit()
            db.close()
            dbs[name] = p
        staged = tmp / "staged"
        (staged / "db" / "patch").mkdir(parents=True)
        for n in ("900_execute.sql", "950_execute.sql", "23500_execute.sql"):
            (staged / "db" / "patch" / n).write_text("SELECT 1;\n", encoding="utf-8")
        none = tmp / "none"
        cases = (("the update staged", dbs["original"], staged, 3), ("Rev 1, the update built in", dbs["rev1"], none, 0),
                 ("no update and none built in", dbs["original"], none, None))
        for what, db, tu, want in cases:
            try:
                got = [p.name for p in title_update_patches(db, tu)]
                ok = want is not None and len(got) == want and got == sorted(got)
            except SystemExit:
                ok = want is None
            if not ok:
                bad += 1
                print(f"  the title update's patches, {what}: not as expected")
    print("selftest: the title update's patches on each edition: " + ("as expected" if not bad else f"{bad} failed"))
    return bad


def selftest_left_out():
    """load_store and wrong_values on a made-up database and store: one of FM4's packs with a text in a table's
    whole-number key in a loose folder (SQLite: "datatype mismatch"), one with a damaged zip, one with a text for a rating
    (applied without an error), one good: the good one's car alone is there, the bad ones named. Returns the number of
    failures."""
    global DATA
    kept, bad = DATA, 0
    names = sorted(store_packs.FM4_PACKAGES)[:4]
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)

        def database(path, rows, key="INTEGER PRIMARY KEY"):
            path.parent.mkdir(parents=True, exist_ok=True)
            db = sqlite3.connect(path)
            db.execute(f"CREATE TABLE Data_Car (Id {key}, MediaName TEXT, PerformanceIndex REAL)")
            db.executemany("INSERT INTO Data_Car VALUES (?, ?, ?)", rows)
            db.commit()
            db.close()
        base = tmp / "gamedb.slt"
        database(base, [(1, "disc", 0.5)])
        db = sqlite3.connect(base)
        db.execute(f"CREATE TABLE {UPDATE_TABLE} (Id INTEGER)")
        db.commit()
        db.close()
        store = tmp / "store"
        patch = Path("media") / "db" / "patch"

        def loose(name):
            return store / name / "Media" / "DLCZips" / "27_pri_65" / patch
        database(loose(names[0]) / "1000_merge.slt", [("two", "text key", 0.5)], key="TEXT")
        (store / names[1] / "Media" / "DLCZips").mkdir(parents=True)
        (store / names[1] / "Media" / "DLCZips" / "1_pri_65.zip").write_bytes(b"PK, but no zip")
        database(loose(names[2]) / "2000_merge.slt", [(3, "text rating", "fast")])
        database(loose(names[3]) / "3000_merge.slt", [(4, "good", 0.25)])
        try:
            DATA = tmp / "data"
            out = LeftOut()
            db, _, _, n, pkgs = load_store(store, base, tmp / "w" / "patches", 1, out)
            cars = {r[0] for r in db.execute("SELECT Id FROM Data_Car")}
            db.close()
            wrong = wrong_values(store, base, tmp / "w" / "wrong", out)
            want = (sorted(names[:2]), {1, 3, 4}, 2, [names[2]])
            got = (sorted(out), cars, n, sorted(wrong))
            if [x.lower() if isinstance(x, str) else x for x in got] != list(want) or \
                    "datatype mismatch" not in out[names[0]] or "Data_Car.PerformanceIndex" not in wrong[names[2]]:
                bad += 1
                print(f"  packs left out: {got} {dict(out)} {wrong}, expected {want}")
            try:
                load_store(store, base, tmp / "w" / "strict", 1)
                bad += 1
                print("  packs left out: no error without left_out")
            except Exception:
                pass
        finally:
            DATA = kept
    print("selftest: packs with a bad database left out: " + ("as expected" if not bad else f"{bad} failed"))
    return bad


def selftest(rounds, real=False):
    lib = native()
    if lib is None:
        print("selftest: the C library (fm4native with fm4fields) is not there: set FM4_NATIVE_LIB")
        return 1
    rng = random.Random(416)
    bad = 0
    # the two exact helpers on their own: SHA-1's head and round(x, 4) (ties, thirds, random)
    for i in range(20000):
        e, c = rng.randint(0, 10 ** rng.randint(1, 9)), rng.randint(0, 10 ** rng.randint(1, 9))
        if lib.fm4fields_hash(e, c) != stable_hash(e, c):
            bad += 1
            print(f"  hash {e}:{c} differs")
        x = rng.choice([rng.random() * 1000, rng.randint(0, 9999) / 10000 + rng.randint(0, 50),
                        (2 * rng.randint(0, 5000) + 1) / 32, rng.randint(0, 50) + rng.randint(1, 9) / rng.randint(2, 12),
                        rng.randint(0, 20) + (rng.randint(1, 30) - 0) / (rng.randint(1, 30) + 1)])
        if lib.fm4fields_round4(x) != round(x, 4):
            bad += 1
            print(f"  round({x!r}, 4): C {lib.fm4fields_round4(x)!r}, Python {round(x, 4)!r}")
    total = 0
    for k in range(rounds):
        inp = made_up(rng)
        for ignore in (False, True):
            want = plan_py(inp, ignore)[0]
            got = plan_c(inp, ignore)
            total += len(want)
            if not same_rows(want, got):
                bad += 1
                print(f"  round {k} (ignore_theme {ignore}): C {got[:4]} ... ({len(got)}), "
                      f"Python {want[:4]} ... ({len(want)})")
    print(f"selftest: {rounds} made-up sets x 2, {total} rows: {'C == Python' if not bad else f'{bad} differences'}; "
          f"helpers: 20000 hashes and roundings")
    bad += selftest_update_patches()
    bad += selftest_left_out()
    if real:
        # this PC's own data, where it is: the dev tree's FM4 packs and built ports (skipped where they aren't)
        if not (default_fm4_db().is_file() and (DATA / "research" / "tu_media" / "db" / "patch").is_dir()):
            print("selftest: no FM4 database here, the real data skipped")
        else:
            args = argparse.Namespace(store=None, fm4_db=str(default_fm4_db()), registry=str(REGISTRY), jobs=None,
                                      out=None)
            db, disc_ids, source, n, _ = load(args)
            inp = gather(db, disc_ids, excluded_cars(db))
            for ignore in (False, True):
                py, c = plan_py(inp, ignore)[0], plan_c(inp, ignore)
                same = same_rows(py, c)
                bad += not same
                print(f"selftest: this PC's data ({len(inp['cars'])} cars, {n} patches{', ignore theme' if ignore else ''}): "
                      f"{len(py)} rows, {'C == Python' if same else 'C != Python'}")
    return 1 if bad else 0


# ----------------------------------------------------------------------------------------------
# Commands

def load(args):
    """(db, disc ids, source labels, patches applied, packages) from --store, else the dev tree. The store's patches
    are read out into a work folder under --out, removed again."""
    if getattr(args, "store", None):
        work = Path(args.out)
        work.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=work, ignore_cleanup_errors=True) as tmp:
            return load_store(args.store, args.fm4_db, tmp, args.jobs)
    db, disc_ids, source, n = load_dev_tree(args)
    return db, disc_ids, source, n, None


def describe(cars, cid, disc_ids, source):
    return f"{cars[cid]['MediaName']} [{source_of(cid, disc_ids, source)}]"


def cmd_report(args):
    db, disc_ids, source, n, _ = load(args)
    inp = gather(db, disc_ids, excluded_cars(db))
    rows, report = plan_py(inp, args.ignore_theme)
    cars = inp["cars"]
    pick = set(args.events)
    for info in report:
        if pick and info["event"] not in pick:
            continue
        if not pick and not info["added"]:
            continue
        print(f"event {info['event']}: {info['drivers']} drivers, class {info['target']}, "
              f"{len(info['shipped'])} shipped rows, pool {info.get('pool', 0)}, "
              f"{len(info['added'])} rows added{' (' + info['why'] + ')' if info['why'] else ''}")
        if info["added"]:
            print("  before: " + ", ".join(describe(cars, c, disc_ids, source) for _, c in info["before"]))
            print("  after:  " + ", ".join(describe(cars, c, disc_ids, source) for _, c in info["race"]))
    return 0


def cmd_build(args):
    db, disc_ids, source, n, pkgs = load(args)
    inp = gather(db, disc_ids, excluded_cars(db))
    rows, report = plan_py(inp, args.ignore_theme)
    rows_c = plan_c(inp, args.ignore_theme)
    if rows_c is not None and not same_rows(rows, rows_c):
        raise SystemExit("the C's rows differ from the Python's (event_fields.py compare)")
    problems = check(db, rows, disc_ids)
    if problems:
        raise SystemExit("check failed:\n  " + "\n  ".join(problems[:20]))
    out = Path(args.out)
    pkg = write_package(rows, out, stamp_of(pkgs) if pkgs is not None else None)
    s = summary(rows, report, disc_ids, source, n)
    (out / "summary.json").write_text(json.dumps(s, indent=2) + "\n", encoding="utf-8")
    print(f"built {pkg}\n  {PATCH_NUMBER}_execute.sql: {len(rows)} rows in {s['events']} events")
    print(json.dumps(s, indent=2))
    return 0


def cmd_compare(args):
    """The C against the Python on real data (the dev tree, or a store), with and without the theme rule."""
    if native() is None:
        print("compare: the C library (fm4native with fm4fields) is not there: set FM4_NATIVE_LIB")
        return 1
    db, disc_ids, source, n, pkgs = load(args)
    inp = gather(db, disc_ids, excluded_cars(db))
    bad = 0
    for ignore in (False, True):
        py = plan_py(inp, ignore)[0]
        c = plan_c(inp, ignore)
        same = same_rows(py, c)
        bad += not same
        text = "\n".join(sql_lines(py))
        print(f"{'ignore theme' if ignore else 'theme rule  '}: Python {len(py)} rows, C {len(c)} rows: "
              f"{'identical' if same else 'DIFFERENT'}; SQL sha256 {hashlib.sha256(text.encode()).hexdigest()[:16]}")
    print(f"{len(inp['cars'])} cars, {len(inp['events'])} events, {n} patches"
          + (f", {len(pkgs)} packages" if pkgs is not None else ", the dev tree"))
    return 1 if bad else 0


def cmd_install(args):
    rc = refresh(args.root, args.out, args.allow_player_profile, args.force, args.fm4_db, args.jobs)
    return 0 if rc is None or rc >= 0 else 1


def cmd_uninstall(args):
    return hzcar.uninstall(argparse.Namespace(root=args.root, allow_player_profile=args.allow_player_profile,
                                              package=PACKAGE))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("build", "report", "compare"):
        p = sub.add_parser(name)
        p.add_argument("--out", default=str(DATA / "mods" / "event_fields"))
        p.add_argument("--registry", default=str(REGISTRY))
        p.add_argument("--store", help="a content store's 00000002 folder: the cars installed there")
        p.add_argument("--fm4-db", default=str(default_fm4_db()))
        p.add_argument("--jobs", type=int, help="packages read at once (default: the cores)")
        p.add_argument("--ignore-theme", action="store_true",
                       help="do not keep a one-country / one-region field to its country / region")
        if name == "report":
            p.add_argument("events", nargs="*", type=int)
    i = sub.add_parser("install")
    i.add_argument("root", help="user data root, e.g. data\\user-test")
    i.add_argument("--out", default=str(DATA / "mods" / "event_fields"), help="a work folder")
    i.add_argument("--allow-player-profile", action="store_true")
    i.add_argument("--force", action="store_true", help="build even when the installed package is up to date")
    i.add_argument("--fm4-db", default=str(default_fm4_db()))
    i.add_argument("--jobs", type=int)
    u = sub.add_parser("uninstall")
    u.add_argument("root", help="user data root, e.g. data\\user-test")
    u.add_argument("--allow-player-profile", action="store_true")
    s = sub.add_parser("selftest")
    s.add_argument("rounds", nargs="?", type=int, default=200)
    s.add_argument("--real", action="store_true", help="also the dev tree's real data, where this PC has it")
    args = ap.parse_args()
    if args.cmd == "selftest":
        return selftest(args.rounds, args.real)
    return {"build": cmd_build, "report": cmd_report, "compare": cmd_compare, "install": cmd_install,
            "uninstall": cmd_uninstall}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
