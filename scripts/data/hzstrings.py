#!/usr/bin/env python3
"""Shared strings pack for the Forza Horizon ports: FM4's newest string tables plus the names of every
ported car, in one content package whose string priority is above every other pack's.

    python hzstrings.py build  [--registry <json>] [--out data\\mods\\horizon]
    python hzstrings.py verify [--registry <json>] [--out data\\mods\\horizon]
    python hzstrings.py names  [--registry <json>]          the names it writes, per car (EN)

Why one pack: FM4's string tables are whole-table
replacements.  Every `<tag>_pri_<n>` zip mounted at game:\\Media\\StringTables\\ (named in its pack's
zipmount.xml) shadows the same file of every lower priority, so for each `<LANG>\\Data_Car.str` the
pack of highest string priority decides which car names exist.  Car packs built with
`hzcar.py build --no-strings` carry no string tables at all; this pack carries all 160 tables of
FM4's newest string zip (car pack 39, priority 25039, the highest of FM4's packs) with every port's
IDS_DisplayName_<id> / IDS_ModelShort_<id> added to Data_Car.str in all 16 languages, at priority
25999.  Its other tables are FM4's bytes unchanged, so the pack hides nothing FM4 would show.

The names come from scripts\\data\\horizon_ports.json (the registry; one entry per port, FM4 car id
`car_id`, string names `string_names`, normally IDS_DisplayName_<id> / IDS_ModelShort_<id>; optional
`text` {"DisplayName" / "ModelShort": text for every language}) and otherwise the text from the donor
game's own tables (registry `game`: fh1 Forza Horizon, fh2 Forza Horizon 2 for Xbox 360, fh2ff Forza
Horizon 2 Presents Fast & Furious (its file tree, as fh2), fm3 Forza Motorsport 3: disc 1's <LANG>.zip
and its packages' StringTables_pri_<n>.zip): the string of
the car's Data_Car.DisplayName / ModelShort there (by key), in the same language, from the game's
highest-priority string zip that has it (its DLC packs, then the disc); a language the game has no
table for (FH2-360: cz, HU, KO, nl) takes its EN text, as FM4's own car names in those languages.  Keys are the 16-bit hash of the name (strtable.key_hash) and must be free in FM4's
table: IDS_DisplayName_1488 hashes like FM4's IDS_DisplayName_1089, so `hzbatch.py allocate` gave that
car IDS_DisplayName_1488_FH; strtable refuses a key held by another name.

The arcade cars (model3car.py, scripts\\data\\arcade_cars.json) are added after the ports:
their names are the arcade registry's `text`, the same in every language.

The same pack carries the new car manufacturers of the registry's "makes" (hzmakes.py): their
names, profiles, affinity badge texts and livery decal names are added to every language's
List_CarMake.str, List_BadgeAndTitleUnlocks.str and Livery_Decals.str (FM4's entries
unchanged), and a main zip <offer>_pri_65.zip, mounted at game:\\ like a car pack's, holds
their database patch media\\db\\patch\\<offer * 1000>_merge.slt (List_CarMake,
List_BadgeAndTitleUnlocks, Livery_Decals, Livery_DecalsSortOrder), the six
L_MAN_<base>_Logo.xds per make, each make's livery decal media\\Livery\\decals\\decal<n>.carbin
and the badge rule file media\\GameTunableSettings\\BadgesAndTitles\\<offer>.xml.

The same pack carries the names of the mod's homespaces (homespace.py,
scripts\\data\\homespaces.json): each language's newest Environments.str and
Tracks.str (the Launch Track Pack's zip, else the disc's <LANG>.zip) with every room's
names and description added, both tables listed in the pack's stringtables.xml.

The same pack carries the thumbnail cameras: cameras_pri_<priority>.zip = FM4's newest
ThumbnailCamSettings.xml (car pack 39's cameras_pri_25039.zip; the game reads one whole file, from the
highest-priority zip mounted at game:\\Media\\cars\\shared\\cameras\\) unchanged, plus, for every port
with a registry `thumb_cam_from` (an FM4 car id), that car's <Thumb> lines under the port's id, so the
game frames the port's garage / purchase render as FM4 frames that car.

The same pack carries the make logos FM4 draws on a white card (Mitsubishi, Porsche, Wiesmann), made from this PC's
own files like the other makes' (makelogos.py): makelogos.ZIP_NAME, mounted at game:\\ above the title update. The
logos are part of every install, so FM4ever Setup builds the pack for an install with none of the ported content too
(after the game files): FM4's own tables unchanged, the new makes (the dealership lists a make only with cars) and the
logos.

On a player's PC (FM4ever Setup): --fm4-store adds the installed FM4 packs' zips (Disc 2's too);
with no download pack the base is Disc 2's newest string zip and the disc's tables and cameras.
--names-cache keeps every port's text between builds, so a build without a donor game's files keeps
its cars' names and the pack can be rebuilt on a newer FM4 base without any (hzbatch.py strings).

Pack layout (installed form, as hzcar.py writes car packs): <out>\\_strings\\pack\\<package>\\Media\\
<offer>.puboffer, Media\\DLCZips\\StringTables_pri_<priority>.zip, cameras_pri_<priority>.zip,
stringtables.xml (pack 39's), zipmount.xml (mounts the camera zip at game:\\Media\\cars\\shared\\cameras\\
and the string zip at game:\\Media\\StringTables\\, as FM4's packs do), an empty loose <offer>_pri_65\\
folder (the run log then shows the package, 11.5a), and <package>.header.  Stdlib only.
"""
import argparse
import json
import re
import shutil
import struct
import os
import sys
import xml.etree.ElementTree as ET
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fm3track                                   # noqa: E402
import homespace                                  # noqa: E402
import hzcar_db                                   # noqa: E402
import hzmakes                                    # noqa: E402
import makelogos                                  # noqa: E402
import store_packs                                # noqa: E402
import strtable                                   # noqa: E402
from fzip import FZip, write_zip, check_layout    # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
# FM4_DATA: another folder laid out like data\ (FM4ever Setup's staging on a player's PC);
# unset, data\ as always.
DATA = Path(os.environ["FM4_DATA"]) if os.environ.get("FM4_DATA") else ROOT / "data"
REGISTRY = Path(__file__).resolve().parent / "horizon_ports.json"
TITLE_ID = 0x4D530910
MAKE_TABLES = ("list_carmake.str", "list_badgeandtitleunlocks.str",    # the new makes' strings (hzmakes.py)
               "livery_decals.str")


def load_registry(path=REGISTRY):
    return json.loads(Path(path).read_text(encoding="utf-8"))


def content_header(package, display, license_mask):
    """XCONTENT_AGGREGATE_DATA + license mask, as hzcar.content_header (kept here so this tool does
    not import the car builder)."""
    b = bytearray(0x148)
    struct.pack_into(">II", b, 0, 1, 2)
    disp = display.encode("utf-16-be")[:254]
    b[8:8 + len(disp)] = disp
    b[0x108:0x108 + len(package)] = package.encode("ascii")
    struct.pack_into(">Q", b, 0x138, 0)
    struct.pack_into(">I", b, 0x140, TITLE_ID)
    return bytes(b) + (struct.pack("<I", license_mask) if license_mask else b"")


SKIP_LANGS = ("DEV", "LOC")     # FM4's tool languages (Disc 2's string zips carry them; the download packs don't)
DISC_STRINGS = DATA / "extracted" / "disc1" / "media" / "StringTables"
DISC_CAMERAS = DATA / "extracted" / "disc1" / "media" / "ThumbnailCamSettings.xml"


def fm4_pack_zips(kind, fm4dlc, store=None):
    """[(priority, path)] of FM4's `kind` zips (StringTables / cameras), highest first: the extracted
    download packs under fm4dlc and, with `store` (a content store's 00000002 folder: FM4ever Setup),
    every FM4 pack installed there, Disc 2's too; ours never, nor a package FM4 didn't ship (a third-party
    pack there is never the base and never stops the build; build() logs it). One zip per priority."""
    found = list(Path(fm4dlc).glob(f"*/Media/DLCZips/{kind}_pri_*.zip"))
    if store:
        found += [z for z in sorted(Path(store).glob(f"*/Media/DLCZips/{kind}_pri_*.zip"))
                  if store_packs.is_fm4(z.parents[2].name)]
    out = {}
    for z in found:
        out.setdefault(int(z.stem.rsplit("_", 1)[1]), z)
    return sorted(out.items(), reverse=True)


def fm4_string_zips(fm4dlc, store=None):
    """[(priority, path)] of FM4's pack string zips, highest first (fm4_pack_zips)."""
    return fm4_pack_zips("StringTables", fm4dlc, store)


class HorizonText:
    """Horizon's Data_Car.str per language: its DLC packs' string zips (highest priority first), then
    the disc's <LANG>.zip; the first table with the key wins, as in Horizon.  hz_dlc None: a game without
    download packs (FH2-360).  A language the game has no table for takes the `fallback` language's text:
    FH2-360 ships 12 of FM4's 16 languages (no cz, HU, KO, nl), and FM4's own car names in those four are
    its EN ones."""

    def __init__(self, hz_root, hz_dlc, extra=(), fallback="EN"):
        self.disc = Path(hz_root) / "media" / "stringtables"
        dlc = list(Path(hz_dlc).glob("*/Media/DLCZips/StringTables_pri_*.zip")) if hz_dlc else []
        self.zips = sorted(((int(z.stem.rsplit("_", 1)[1]), z) for z in dlc + [Path(p) for p in extra]),
                           reverse=True)
        self.fallback = fallback
        self.cache = {}

    def tables(self, lang):
        if lang in self.cache:
            return self.cache[lang]
        out = []
        for pri, z in self.zips:
            fz = FZip(z)
            info = next((i for i in fz.infos() if i.filename.lower() == f"{lang.lower()}/data_car.str"), None)
            if info is not None:
                out.append((f"{z.parent.parent.parent.name}:{z.name}", strtable.StrTable(fz.read(info))))
            fz.close()
        disc = next((p for p in self.disc.glob("*.zip") if p.stem.lower() == lang.lower()), None)
        if disc:
            fz = FZip(disc)
            info = next((i for i in fz.infos() if i.filename.lower().endswith("data_car.str")), None)
            if info is not None:
                out.append((f"disc {disc.name}", strtable.StrTable(fz.read(info))))
            fz.close()
        self.cache[lang] = out
        return out

    def text(self, lang, sid):
        key = int(sid[2:]) & 0xFFFF
        tables = self.tables(lang)
        for where, t in tables:
            s = t.text.get(key)
            if s:
                return s, where, t.names.get(key, "")
        if not tables and self.fallback and lang.lower() != self.fallback.lower():
            s, where, name = self.text(self.fallback, sid)
            if s:
                return s, f"{where}; no {lang} table in this game", name
        if tables and self.fallback and lang.lower() != self.fallback.lower():
            # the language has tables, but none with this key: FM3's late packages
            # (Ultimate Collection Car Packs 1-3) ship no GB tables, so their cars'
            # GB text is their EN text; every key found before stays as it was
            s, where, name = self.text(self.fallback, sid)
            if s:
                return s, f"{where}; the key is in no {lang} table in this game", name
        return None, None, None


def donor_dbs(reg, args):
    """{game: merged database} of the donor games the registry uses (hzcar_db.donor_db); none with
    cars_from_cache (the names from the names cache only: hzbatch.py strings --cars-from-cache)."""
    if getattr(args, "cars_from_cache", False):
        return {}
    return {g: hzcar_db.donor_db(args, g)[0] for g in dict.fromkeys(hzcar_db.game_of(c) for c in reg["cars"])
            if hzcar_db.donor_present(args, g)}   # a game whose files are not here: none of its cars


def donor_texts(reg, args):
    """{game: HorizonText} of the donor games the registry uses (none with cars_from_cache, as donor_dbs)."""
    out = {}
    if getattr(args, "cars_from_cache", False):
        return out
    for g in dict.fromkeys(hzcar_db.game_of(c) for c in reg["cars"]):
        if not hzcar_db.donor_present(args, g):
            continue
        if g in hzcar_db.TREE_ROOTS:
            out[g] = HorizonText(hzcar_db.tree_root(args, g), None)
        elif g == "fm3":
            # Forza Motorsport 3: disc 1's <LANG>.zip and its packages' StringTables_pri_<n>.zip
            root = Path(getattr(args, "fm3_root", None) or hzcar_db.FM3_ROOT)
            out[g] = HorizonText(root / "disc1", None, sorted(root.glob("packs/*/_package/Media/DLCZips/StringTables_pri_*.zip")))
        else:
            out[g] = HorizonText(args.hz_root, args.hz_dlc, args.hz_strings or ())
    return out


def car_names(reg, dbs, args, texts=None, log=None):
    """[(car entry, [(FM4 name, Horizon sid)])] for every allocated registry car; dbs: donor_dbs().
    With `texts` (donor_texts()), a car whose donor row is here but whose text isn't is left out too.

    A car whose row or text is not in its donor game's files here is left out (FM4ever Setup on a
    player's PC with that game's disc but not the pack or download the car comes from; a donor
    game with all of its files has every car's row and text); `log` gets one line naming them."""
    out, left = [], []
    for car in reg["cars"]:
        if not car.get("car_id") or hzcar_db.game_of(car) not in dbs:
            continue
        game = hzcar_db.game_of(car)
        h = dbs[game]
        hz_id = car.get("horizon_id") or hzcar_db.car_id_of(h, car["media"])
        r = h.execute("SELECT DisplayName, ModelShort FROM Data_Car WHERE Id=? AND MediaName=?",
                      (hz_id, car["media"])).fetchone()
        if r is None or (texts is not None and not all(car.get("text", {}).get(col) or texts[game].text("EN", sid)[0]
                                                       for col, sid in zip(("DisplayName", "ModelShort"), r))):
            left.append(car["media"])
            continue
        names = car.get("string_names") or [f"IDS_DisplayName_{car['car_id']}", f"IDS_ModelShort_{car['car_id']}"]
        out.append((car, [(names[0], r[0]), (names[1], r[1])]))
    if left and log:
        log(f"{len(left)} ports not in their donor game's files here (their pack isn't here), their names from the "
            f"names cache if it has them: {', '.join(left)}")
    return out


CAMERA_MOUNT = "game:\\Media\\cars\\shared\\cameras\\"
CAMERA_FILE = "ThumbnailCamSettings.xml"


def homespace_tables(rooms):
    """{table: [(name, text)]} of every room (homespace.room_strings), per string table."""
    out = {}
    for room in rooms:
        for tab, items in homespace.room_strings(room).items():
            out.setdefault(tab, []).extend(items)
    return out


def pack_track_names(pack_zip, names):
    """{(table, name): {LANG: text}} of the track port names `names` ({(table, name)}) that an installed shared
    strings pack (its StringTables zip) has text for: what an earlier build gave them."""
    out = {}
    if not pack_zip or not Path(pack_zip).is_file():
        return out
    z = FZip(Path(pack_zip))
    for info in z.infos():
        lang, _, table = info.filename.partition("/")
        tab = table.rsplit(".", 1)[0]
        if tab not in ("Environments", "Tracks") or not table.lower().endswith(".str"):
            continue
        text = strtable.StrTable(z.read(info)).text
        for t, n in names:
            if t == tab and text.get(strtable.key_hash(n)):
                out.setdefault((t, n), {})[lang.upper()] = text[strtable.key_hash(n)]
    z.close()
    return out


def extra_tables(rooms, cache=None, new_cache=None, installed=None, pack_zip=None):
    """{table: [(name, {LANG: text})]} added to FM4's newest Environments.str / Tracks.str: the
    homespaces' names (the same text in every language, key "*") and the FM3 track ports' layout
    names (fm3track.shared_strings: FM3's own text per language; without FM3's files here, the names
    cache's, if it has them).  With `installed` (the content store's package folders, FM4ever Setup)
    only the track ports installed there (fm3track.only_installed); the names cache keeps them all.
    A port whose FM3 content pack isn't here this time keeps the names an earlier build gave it: the
    names cache's, else those of the installed pack `pack_zip` (Setup's car step had FM3's disc
    but not Sidewinder's pack, and Sidewinder lost its names)."""
    out = {}
    for tab, items in (homespace_tables(rooms) if rooms else {}).items():
        out.setdefault(tab, []).extend((n, {"*": s}) for n, s in items)
    fm3 = fm3track.shared_strings()
    # (without FM4's July pack shared_strings reads FM4's disc tables instead: the names are the same)
    if not (fm3track.FM3_DISC / "DB" / "gamedb.slt").is_file():
        # the names cache's, only the names a track port gives now: a cache from before Le Mans Bugatti's
        # environment id moved off 14 holds four names of FM4's Test Track (Benchmark), which with no port
        # owning them only_installed would keep. Then the names that need nothing of FM3 (fm3track.given_strings:
        # Tokyo Circuit, with no FM3 disc on the PC), which is all shared_strings gives here.
        owners = fm3track.track_name_packages()
        given = fm3
        given_names = {(tab, n) for tab, items in given.items() for n, _ in items}
        fm3 = {tab: [(n, t) for n, t in items if (tab, n) in owners and (tab, n) not in given_names]
               for tab, items in (cache or {}).get("extra", {}).items()}
        for tab, items in given.items():
            fm3.setdefault(tab, []).extend(items)
        # a name the cache lacks (a cache from before it kept them) from the installed pack, at the end
        have = {(tab, n) for tab, items in fm3.items() for n, _ in items}
        for (tab, n), t in sorted(pack_track_names(pack_zip, {k for k, pk in owners.items() if pk and k not in have}).items()):
            fm3.setdefault(tab, []).append((n, t))
    else:
        # FM3's disc is here, but a port's own FM3 pack may not be: its names from the names cache, else
        # from the installed pack, only the names of the ports shared_strings left out
        left_out = fm3track.ports_without_fm3_pack()
        owners = fm3track.track_name_packages()
        have = {(tab, n) for tab, items in fm3.items() for n, _ in items}
        want = {k for k, pk in owners.items() if pk and pk <= left_out and k not in have}
        if want:
            # the cache's in the place the cache has them (after the name before them there: the pack as that
            # build made it), the installed pack's at the end
            for tab, items in (cache or {}).get("extra", {}).items():
                cur = fm3.setdefault(tab, [])
                for i, (n, t) in enumerate(items):
                    if (tab, n) not in want:
                        continue
                    want.discard((tab, n))
                    before = {m for m, _ in items[:i]}
                    at = max((j + 1 for j, (m, _) in enumerate(cur) if m in before), default=0)
                    cur.insert(at, (n, t))
            for (tab, n), t in sorted(pack_track_names(pack_zip, want).items()):
                fm3.setdefault(tab, []).append((n, t))
    if new_cache is not None:
        new_cache["extra"] = fm3
    if installed is not None:
        fm3 = fm3track.only_installed(fm3, installed)
    for tab, items in fm3.items():
        out.setdefault(tab, []).extend(items)
    return out


def load_names_cache(args):
    """The names cache (--names-cache, FM4ever Setup): the text this pack gave every port and the
    FM3 track names, from earlier builds, so a build without a donor game's files keeps its cars'
    names, and the pack can be rebuilt on a newer FM4 base with no donor files at all."""
    p = getattr(args, "names_cache", None)
    if p and Path(p).is_file():
        return json.loads(Path(p).read_text(encoding="utf-8"))
    return {}


ARCADE_REGISTRY = Path(__file__).resolve().parent / "arcade_cars.json"
# the cars from the newer Forza games (fm23car.py): named the same way as the arcade cars
NEWER_REGISTRY = Path(__file__).resolve().parent / "newer_cars.json"






def arcade_cars():
    """The arcade cars (model3car.py) and the newer games' cars (fm23car.py):
    registry entries with an allocated id; their names are the registry's `text`, the same in every
    language."""
    import newer_registry
    out = []
    registries = (ARCADE_REGISTRY, NEWER_REGISTRY)




    for reg in registries:
        if reg.is_file():
            cars = (newer_registry.load() if reg == NEWER_REGISTRY else json.loads(reg.read_text(encoding="utf-8")))
            out += [c for c in cars.get("cars", []) if c.get("car_id") and c.get("string_names")]
    return out


def port_names(reg, args, cache, texts=None, log=None):
    """[(car, [(FM4 name, donor sid or None)], cached texts or None)] in registry order: the cars of the
    donor games here (car_names), else the names cache's; then the arcade cars (arcade_cars)."""
    live = {car["media"]: names for car, names in car_names(reg, donor_dbs(reg, args), args, texts, log)}
    out = []
    for car in reg["cars"]:
        if car["media"] in live:
            out.append((car, live[car["media"]], None))
        elif car.get("car_id") and car["media"] in cache.get("cars", {}):
            c = cache["cars"][car["media"]]
            out.append((car, [(n, None) for n in c["names"]], c))
    for car in arcade_cars():
        out.append((dict(car, game="arcade"), [(n, None) for n in car["string_names"]], None))
    return out


def text_in(texts, lang):
    """The text of one extra_tables entry in a language: its own, else every language's, else EN."""
    return texts.get(lang.upper()) or texts.get("*") or texts["EN"]


def newest_fm4_table(zips, lang, table):
    """(source, bytes) of FM4's newest <lang>/<table>.str: the highest-priority car / track pack zip
    that has it (names compared without case: the Launch Track Pack writes tracks.str), else the
    disc's <LANG>.zip (tables at its root)."""
    want = f"{lang}/{table}.str".lower()
    for pri, path in zips:
        z = FZip(path)
        for info in z.infos():
            if info.filename.lower() == want:
                return f"{path.name} ({pri})", z.read(info)
    disc = DATA / "extracted" / "disc1" / "media" / "StringTables"
    for f in disc.glob("*.zip"):
        if f.stem.lower() == lang.lower():
            z = FZip(f)
            for info in z.infos():
                if info.filename.lower() == f"{table}.str".lower():
                    return f"disc {f.name}", z.read(info)
    return None, None


def fm4_camera_zips(fm4dlc, store=None):
    """FM4's car-pack camera zips, highest priority first (each holds a whole ThumbnailCamSettings.xml);
    [] when no download pack is here (fm4_pack_zips)."""
    return fm4_pack_zips("cameras", fm4dlc, store)


def camera_file(zip_path):
    """The ThumbnailCamSettings.xml of a camera zip."""
    z = FZip(zip_path)
    data = z.read(next(i for i in z.infos() if i.filename.lower() == CAMERA_FILE.lower()))
    z.close()
    return data


def camera_xml(reg, base, base_name, strict=True, log=print):
    """FM4's newest ThumbnailCamSettings.xml (`base`, its bytes) plus, for every port with
    `thumb_cam_from` (an FM4 car id), that car's <Thumb> lines under the port's id;
    `thumb_cam_side_from` takes the side view's line from another FM4 car, or -1 for the default side camera.
    Not strict (the disc's file, no download pack here): a port whose FM4 car has no entry in it keeps
    the default camera until the pack is rebuilt on a newer base.  Returns (bytes, [(port, from, lines)])."""
    text = base.decode("latin-1")
    nl = "\r\n" if "\r\n" in text else "\n"
    lines = text.split(nl)
    end = next(i for i in range(len(lines) - 1, -1, -1) if lines[i].strip().lower() == "</thumbnails>")
    added, done = [], []
    have = {int(m) for ln in lines for m in re.findall(r'ordinal="(-?\d+)"', ln)}
    for car in reg["cars"]:
        src = car.get("thumb_cam_from")
        if not src:
            continue
        if car["car_id"] in have:
            raise SystemExit(f"{car['media']}: FM4's camera file already has ordinal {car['car_id']}")
        mine = [ln.replace(f'ordinal="{src}"', f'ordinal="{car["car_id"]}"') for ln in lines
                if f'ordinal="{src}"' in ln]
        side = car.get("thumb_cam_side_from")
        if side is not None:
            # the side view (the 288 x 160 line; each line is its own {ordinal, width, height} key, so the
            # two views can come from different cars): another FM4 car's, or -1 = FM4's default side camera
            mine = [ln for ln in mine if not ('width="288"' in ln and 'height="160"' in ln)]
            if side != -1:
                mine += [ln.replace(f'ordinal="{side}"', f'ordinal="{car["car_id"]}"') for ln in lines
                         if f'ordinal="{side}"' in ln and 'width="288"' in ln and 'height="160"' in ln]
        if not mine:
            if strict:
                raise SystemExit(f"{car['media']}: thumb_cam_from {src} has no entry in {base_name}")
            log(f"  {car['media']}: thumb_cam_from {src} has no entry in {base_name}: the default camera")
            continue
        added += mine
        done.append((car, src, len(mine)))
    lines[end:end] = added
    return nl.join(lines).encode("latin-1"), done


def paths(reg, out):
    sp = reg["strings_pack"]
    root = Path(out) / "_strings"
    pkg = root / "pack" / sp["package"]
    return root, pkg, root / "pack" / f"{sp['package']}.header"


def build(args):
    reg = load_registry(args.registry)
    sp = reg["strings_pack"]
    root, pkg, hdr = paths(reg, args.out)
    if pkg.exists():
        shutil.rmtree(pkg)
    rep = []

    def log(s):
        rep.append(s)
        print(s)
    store = getattr(args, "fm4_store", None)
    zips = fm4_string_zips(args.fm4_dlc, store)
    # FM4's newest string zip (car pack 39's with every download pack); with none of them, Disc 2's
    # pack 4 (154), whose zip holds Data_Car only: the other tables this pack changes then come from the
    # disc (newest_fm4_table)
    base_pri, base = zips[0] if zips else (0, None)
    if sp["priority"] <= base_pri:
        raise SystemExit(f"priority {sp['priority']} does not beat FM4's newest string zip ({base_pri})")
    log(f"== shared strings pack {sp['package']} ({sp['offer']}.puboffer), StringTables_pri_{sp['priority']}.zip")
    log(f"base: {base} (priority {base_pri}, FM4's highest)" if base else "base: FM4's disc string tables")
    for entry in store_packs.foreign(store) if store else ():
        # a package neither FM4 nor FM4ever made: its zips are not built on; one above this pack's priority hides
        # this pack's tables in the game (FM4ever Setup says so)
        log(f"pack {store_packs.describe(entry)}: not FM4's, left out of the names and cameras")
    cache = load_names_cache(args)
    new_cache = {"cars": {}}
    texts = donor_texts(reg, args)
    cars = port_names(reg, args, cache, texts, log)
    makes = hzmakes.makes_of(reg)
    rooms = homespace.released_rooms()   # the released rooms; all with FM4EVER_UNRELEASED=1
    fallbacks = Counter()
    entries = []
    langs = []
    # strings track ports add to tables FM4's zips carry (fm3track.port_table_strings: a country of a port's own)
    port_tabs = fm3track.port_table_strings(installed_packages(store))
    port_strs = {f"{tab}.str".lower(): items for tab, items in port_tabs.items()}

    def table_entry(lang, table, data):
        if table.lower() in port_strs:
            t = strtable.StrTable(data)
            for name, ptexts in port_strs[table.lower()]:
                s = text_in(ptexts, lang)
                try:
                    t.add(name, s)
                except ValueError as e:
                    raise SystemExit(f"{lang}/{table}: {e}")
                if lang.upper() == "EN":
                    log(f"  {table:30} {name:30} 0x{strtable.key_hash(name):04X} = {s[:60]!r} (a track port's)")
            data = t.to_bytes()
        if makes and table.lower() in MAKE_TABLES:
            # the new makes' names, profiles and affinity badge texts (hzmakes.py)
            t = strtable.StrTable(data)
            try:
                added = hzmakes.add_strings(lang, table, t, makes)
            except ValueError as e:
                raise SystemExit(f"{lang}/{table}: {e}")
            if lang.upper() == "EN":
                for name, s in added:
                    log(f"  {table:30} {name:30} 0x{strtable.key_hash(name):04X} = {s[:60]!r}")
            data = t.to_bytes()
        if table.lower() == "data_car.str":
            t = strtable.StrTable(data)
            for car, names, cached in cars:
                for col, (name, sid) in zip(("DisplayName", "ModelShort"), names):
                    # The registry's "text" replaces Horizon's in every language (a proper name),
                    # e.g. the Eagle Speedster filed under Jaguar keeps "Eagle" in its model name.
                    override = car.get("text", {}).get(col)
                    if override:
                        s, where, hz_name = override, "registry text", ""
                    elif cached is not None:
                        # the donor game's files are not here: the text an earlier build gave it
                        s, where, hz_name = cached[col].get(lang) or cached[col].get("EN"), "names cache", ""
                    else:
                        s, where, hz_name = texts[hzcar_db.game_of(car)].text(lang, sid)
                    if not s:
                        raise SystemExit(f"{lang}: {car['media']} {sid} has no text in Horizon's tables")
                    try:
                        t.add(name, s)
                    except ValueError as e:
                        raise SystemExit(f"{lang}: {e}")
                    rec = new_cache["cars"].setdefault(car["media"], {"names": [n for n, _ in names]})
                    rec.setdefault(col, {})[lang] = s
                    if where and where.endswith("table in this game"):
                        fallbacks[lang] += 1
                    if lang.upper() == "EN":
                        donor = ("arcade" if car.get("game") == "arcade" else
                                 {"fh1": "Horizon", "fh2": "Horizon 2", "fm3": "FM3",
                                  "fh2ff": "Horizon 2 Fast & Furious"}[hzcar_db.game_of(car)])
                        log(f"  {car['media']:26} {name:22} 0x{strtable.key_hash(name):04X} = {s!r} "
                            f"({donor} {hz_name or sid}, {where})")
            data = t.to_bytes()
            langs.append(lang)
        return data

    have = set()
    base_langs = []
    if base is not None:
        z = FZip(base)
        for info in z.infos():
            lang, _, table = info.filename.partition("/")
            if lang.upper() in SKIP_LANGS:
                continue
            if lang not in base_langs:
                base_langs.append(lang)
            entries.append((info.filename, table_entry(lang, table, z.read(info))))
            have.add(info.filename.lower())
        z.close()
    if not base_langs:
        base_langs = sorted(f.stem for f in DISC_STRINGS.glob("*.zip") if f.stem.upper() not in SKIP_LANGS)
    # the tables this pack changes that the base zip lacks (Disc 2's zips carry Data_Car only; car
    # pack 39's carries all): FM4's newest copy of each
    for lang in base_langs:
        for tab in (("Data_Car",) + (("List_BadgeAndTitleUnlocks", "List_CarMake", "Livery_Decals") if makes else ())
                    + tuple(t for t in sorted(port_tabs) if t != "Data_Car")):
            path = f"{lang}/{tab}.str"
            if path.lower() in have:
                continue
            src, data = newest_fm4_table(zips, lang, tab)
            if data is None:
                raise SystemExit(f"{path}: in no FM4 string zip")
            entries.append((path, table_entry(lang, f"{tab}.str", data)))
            have.add(path.lower())
    installed = installed_packages(store)
    old_pack = (Path(store) / sp["package"] / "Media" / "DLCZips" / f"StringTables_pri_{sp['priority']}.zip"
                if store else None)
    extra = extra_tables(rooms, cache, new_cache, installed, old_pack)
    # Every name of every track port (installed ones in a content store) must have text in the built tables, its own or
    # FM4's (a name with none shows blank, and Free Play's lists, sorted by the text, put it first). Checked on
    # what is built, so a track added later is covered by its registry entry alone.
    owners = fm3track.track_name_packages()
    test_only = {cfg["package"] for cfg in fm3track.TRACKS.values() if cfg.get("test_only")}
    expected = {k for k, pk in owners.items() if (pk & installed if installed is not None else pk - test_only)}
    if extra:
        # The mod's homespaces (homespace.py, scripts\data\homespaces.json): their names and
        # descriptions in Environments.str and Tracks.str, the same text in every language; and the
        # FM3 track ports' layout names (fm3track.py), FM3's text per language. Those two
        # tables are not in pack 39's zip: each language's newest copy comes from the highest-
        # priority FM4 zip that has it (the Launch Track Pack's, 25037), else the disc's <LANG>.zip.
        have = {e[0].lower() for e in entries}
        # a track port's name never replaces one of FM4's (an environment id FM4 uses), except
        # the Amalfi rename's, which are meant to
        track_port_names = set(fm3track.track_name_packages()) - set(fm3track.RENAMES) \
            - {(tab, n) for tab, n, _ in fm3track.RENAME_TEXT}
        for lang in sorted({e[0].split("/")[0] for e in entries}):
            for tab, items in extra.items():
                src, data = newest_fm4_table(zips, lang, tab)
                if data is None:
                    raise SystemExit(f"{lang}/{tab}.str: in no FM4 string zip")
                t = strtable.StrTable(data)
                for name, texts in items:
                    if (tab, name) in track_port_names and strtable.key_hash(name) in t.entries:
                        raise SystemExit(f"{lang}/{tab}.str: {name} is FM4's own ({src}); a track port's id "
                                         f"collides with FM4's (fm3track.ENV_PORTS / TRACKS)")
                    s = text_in(texts, lang)
                    try:
                        t.add(name, s)
                    except ValueError as e:
                        raise SystemExit(f"{lang}/{tab}.str: {e}")
                    if lang.upper() == "EN":
                        log(f"  {tab + '.str':30} {name:30} 0x{strtable.key_hash(name):04X} = {s[:60]!r} ({src})")
                if lang.upper() == "EN":
                    expected -= {(tb, n) for tb, n in expected if tb == tab and t.text.get(strtable.key_hash(n))}
                path = f"{lang}/{tab}.str"
                if path.lower() in have:
                    raise SystemExit(f"{path} is in pack 39's zip already")
                entries.append((path, t.to_bytes()))
    for tab in sorted({tb for tb, _ in expected} - set(extra)):
        # a table this pack doesn't carry: FM4's own text must have them
        _src, data = newest_fm4_table(zips, "EN", tab)
        text = strtable.StrTable(data).text if data is not None else {}
        expected -= {(tb, n) for tb, n in expected if tb == tab and text.get(strtable.key_hash(n))}
    if expected:
        ports = sorted({k for k, p in fm3track.ENV_PORTS.items() for key in expected if p["package"] in owners[key]}
                       | {k for k, c in fm3track.TRACKS.items() for key in expected if c["package"] in owners[key]})
        what = (f"{len(expected)} track port name(s) without text in this pack ({', '.join(ports)}): "
                + ", ".join(f"{tb}.{n}" for tb, n in sorted(expected)[:12]) + (" ..." if len(expected) > 12 else ""))
        if installed is None:
            # the dev tree has every source: a name missing here is a registry or converter fault, found before release
            raise SystemExit(what)
        log(f"WARNING: {what}; their FM3 pack isn't here and no earlier build gave them")
    dz = pkg / "Media" / "DLCZips"
    dz.mkdir(parents=True, exist_ok=True)
    (pkg / "Media" / f"{sp['offer']}.puboffer").write_bytes(b" \r\n")
    out_zip = dz / f"StringTables_pri_{sp['priority']}.zip"
    write_zip(out_zip, entries)
    n = check_layout(out_zip)
    if base is not None and (base.parent / "stringtables.xml").is_file():
        tables_xml = (base.parent / "stringtables.xml").read_bytes()
    else:
        # Disc 2's packs have none: the tables this zip carries, in FM4's own format
        names = list(dict.fromkeys(p.split("/", 1)[1].rsplit(".", 1)[0] for p, _ in entries))
        tables_xml = ('<?xml version="1.0" ?> \r\n<stringtables> \r\n'
                      + "".join(f'   <table Name="{n}" /> \r\n' for n in names)
                      + '</stringtables> \r\n').encode("ascii")
    if extra or port_tabs:
        # the tables a pack brings are listed here: the homespaces' two as well, and a track port's (List_Country)
        listed = "".join(f'   <table Name="{tab}" /> \r\n' for tab in list(extra) + [t for t in port_tabs if t not in extra]
                         if f'Name="{tab}"'.encode() not in tables_xml)
        tables_xml = tables_xml.replace(b"</stringtables>", listed.encode("ascii") + b"</stringtables>")
    (dz / "stringtables.xml").write_bytes(tables_xml)
    cam_zips = fm4_camera_zips(args.fm4_dlc, store)
    if cam_zips:
        cam_pri, cam_base = cam_zips[0]
        cam_name, cam_text = cam_base.name, camera_file(cam_base)
    else:
        # no FM4 download pack: the disc's file (the game reads it when no pack mounts one)
        cam_pri, cam_name, cam_text = 0, "FM4's disc", DISC_CAMERAS.read_bytes()
    if sp["priority"] <= cam_pri:
        raise SystemExit(f"priority {sp['priority']} does not beat FM4's newest camera zip ({cam_pri})")
    cam_xml, cams = camera_xml(reg, cam_text, cam_name, strict=bool(cam_zips), log=log)
    cam_zip = dz / f"cameras_pri_{sp['priority']}.zip"
    write_zip(cam_zip, [(CAMERA_FILE, cam_xml)])
    check_layout(cam_zip)
    log(f"{cam_zip.name}: {cam_name}'s {CAMERA_FILE} (priority {cam_pri}, FM4's highest) + "
        f"{sum(k for _, _, k in cams)} port entries")
    for car, src, k in cams:
        log(f"  {car['car_id']} {car['media']}: FM4 {src}'s {k} <Thumb> entr{'y' if k == 1 else 'ies'}")
    (dz / "zipmount.xml").write_text(
        '<?xml version="1.0" ?>\r\n<zipmount>\r\n'
        f'   <zip Name="{cam_zip.name}" Mount="{CAMERA_MOUNT}" AltRootPath="{CAMERA_MOUNT}" ShouldCache="0" />\r\n'
        f'   <zip Name="{out_zip.name}" Mount="game:\\Media\\StringTables\\"  />\r\n'
        '</zipmount>\r\n', encoding="ascii", newline="")
    (dz / f"{sp['offer']}_pri_65").mkdir(exist_ok=True)
    if makes:
        # the makes' database patch, logos and badge rules: the main zip, mounted at game:\ (not named in
        # zipmount.xml), as FM4's pack 36 ships its make 104
        log(f"{sp['offer']}_pri_65.zip: {len(makes)} new make(s)")
        f, _ = hzcar_db.merged_db(Path(args.fm4_db), hzcar_db.default_fm4_patches()
                                  if args.fm4_patches is None else args.fm4_patches)
        files = hzmakes.pack_files(f, makes, sp["offer"], log)
        mz = dz / f"{sp['offer']}_pri_65.zip"
        write_zip(mz, files)
        check_layout(mz)
        log(f"  {len(files)} files: database patch, {len(files) - 2} logos, badge rules")
    # The make logos FM4 draws on a white card (Mitsubishi, Porsche, Wiesmann), made from this PC's own files like the
    # other makes' (makelogos.py): their own zip, mounted at game:\ (not named in zipmount.xml) above the title update
    logos = makelogos.build_entries(makelogos.Sources(store=store, fm4dlc=args.fm4_dlc), log=log)
    if logos:
        makelogos.write(dz / makelogos.ZIP_NAME, logos)
        log(f"{makelogos.ZIP_NAME}: {len(logos)} maker logos (make logos without their white card, part maker logos)")
    hdr.write_bytes(content_header(sp["package"], sp["display"], 1))
    log(f"{out_zip.name}: {n} tables; {2 * len(cars)} names ({len(cars)} cars) in Data_Car.str of "
        f"{len(langs)} languages ({', '.join(langs)})")
    if fallbacks:
        log("names taken from the donor's EN table (the donor game has no table of that language): "
            + ", ".join(f"{k} {v}" for k, v in sorted(fallbacks.items())))
    (root / "report.txt").write_text("\n".join(rep) + "\n", encoding="utf-8")
    if getattr(args, "names_cache", None):
        # what this pack holds, for the next build (load_names_cache); and the FM4 zips it is built on
        new_cache["fm4_base"] = fm4_base_stamp(args.fm4_dlc, store)
        new_cache["track_packs"] = track_packs_stamp(store)
        new_cache["track_names_rev"] = TRACK_NAMES_REV
        new_cache["strings_rev"] = STRINGS_REV
        p = Path(args.names_cache)
        p.parent.mkdir(parents=True, exist_ok=True)
        tmp = p.with_name(p.name + ".tmp")
        tmp.write_text(json.dumps(new_cache, indent=1, sort_keys=True, ensure_ascii=False) + "\n", encoding="utf-8")
        os.replace(tmp, p)
        print(f"names cache: {p}")
    print(f"pack: {pkg}")
    return 0


def installed_packages(store):
    """The package folders of a content store's 00000002 folder (lower case), or None without one (the
    dev tree: every track port's names, as before)."""
    if not store or not Path(store).is_dir():
        return None
    return {d.name.lower() for d in Path(store).iterdir() if d.is_dir()}


# The revision of the text the track ports give their layouts: raised in the commit that changes any (Sidewinder's
# snake names, started it at 1; a cache without it counts as 0), so FM4ever Setup's hzbatch.py strings
# --if-changed rebuilds a pack built with the old text.
TRACK_NAMES_REV = 1

# The revision of what every build of the pack holds, beyond the names of what is installed: raised in a
# commit that changes it (1: the make logos without their white card, makelogos.py; 2: the upgrade shop's Edo
# Competition and Hennessey logos from the donor games' own, makelogos.PART_LOGOS; 3: the career races' extra
# AI opponents, not in this pack, but built by the same step, hzbatch.py strings --install), with
# content\inventory.json's "strings_pack" rev (takes it from here). Each build writes it into the names cache;
# when an installed pack's is lower (fm4setup ContentState::strings_behind) FM4ever Setup makes it again with
# no question (after an update's game code, or with any install: hzbatch.py strings --if-changed rebuilds it).
STRINGS_REV = 3


def track_packs_stamp(store):
    """The FM3 track ports and the mod's own homespaces (homespace.own_packages: The Photo Studio) installed in
    the store (sorted), or None: when it changes FM4ever Setup rebuilds the pack (hzbatch.py strings --if-changed),
    and a cache from before this stamp (a pack that may hold names of tracks not installed) differs from any value.
    With no homespace installed the stamp is what it was before the homespaces joined it."""
    installed = installed_packages(store)
    return None if installed is None else sorted(installed & (fm3track.track_packages() | homespace.own_packages()))


def fm4_base_stamp(fm4dlc, store=None):
    """The FM4 string and camera zips a pack built now sits on (names, highest first): when the
    installed FM4 packs change this changes, and FM4ever Setup rebuilds the pack (hzbatch.py strings
    --if-changed), so a pack installed later keeps its own car names and cameras."""
    return [z.name for _, z in fm4_string_zips(fm4dlc, store)] + [z.name for _, z in fm4_camera_zips(fm4dlc, store)]


def verify(args):
    reg = load_registry(args.registry)
    sp = reg["strings_pack"]
    root, pkg, hdr = paths(reg, args.out)
    problems = []
    print(f"== verify {pkg}")
    dz = pkg / "Media" / "DLCZips"
    pub = list((pkg / "Media").glob("*.puboffer"))
    if [p.name for p in pub] != [f"{sp['offer']}.puboffer"] or pub[0].read_bytes() != b" \r\n":
        problems.append("Media\\<offer>.puboffer missing or wrong")
    mounts = [(e.get("Name"), e.get("Mount")) for e in ET.parse(dz / "zipmount.xml").getroot()]
    ET.parse(dz / "stringtables.xml")
    zname = f"StringTables_pri_{sp['priority']}.zip"
    cname = f"cameras_pri_{sp['priority']}.zip"
    if mounts != [(cname, CAMERA_MOUNT), (zname, "game:\\Media\\StringTables\\")]:
        problems.append(f"zipmount.xml: {mounts}")
    cam_pri, cam_base = fm4_camera_zips(args.fm4_dlc)[0]
    if sp["priority"] <= cam_pri:
        problems.append(f"camera priority {sp['priority']} does not beat {cam_base}")
    want, cams = camera_xml(reg, camera_file(cam_base), cam_base.name)
    cz = FZip(dz / cname)
    got = cz.read(next(i for i in cz.infos() if i.filename == CAMERA_FILE))
    cz.close()
    if got != want:
        problems.append(f"{cname}: {CAMERA_FILE} is not {cam_base.name}'s plus the registry's entries")
    pairs = ", ".join(f"{c['car_id']} <- {s}" for c, s, _ in cams) or "none"
    print(f"  {cname}: {cam_base.name}'s {CAMERA_FILE} + {sum(k for _, _, k in cams)} port entries ({pairs})")
    # priority above every other string zip (FM4's packs, disc 2, any per-car zip of an older build)
    others = [(p, z) for p, z in fm4_string_zips(args.fm4_dlc)]
    others += [(int(z.stem.rsplit("_", 1)[1]), z) for z in Path(args.out).glob("*/pack/*/Media/DLCZips/StringTables_pri_*.zip")
               if root not in z.parents]
    top = max(others, key=lambda pz: pz[0])
    print(f"  priority {sp['priority']}; highest other string zip: {top[0]} ({top[1]})")
    if sp["priority"] <= top[0]:
        problems.append(f"priority {sp['priority']} does not beat {top[1]}")
    stale = [z for p, z in others if Path(args.out) in z.parents]
    for z in stale:
        print(f"  note: per-car string zip of an older build still on disk: {z}")
    n = check_layout(dz / zname)
    base = fm4_string_zips(args.fm4_dlc)[0][1]
    bz, sz = FZip(base), FZip(dz / zname)
    bnames = sorted(i.filename for i in bz.infos())
    snames = sorted(i.filename for i in sz.infos())
    # the homespaces' two tables in every language (homespace.py): FM4's newest copy plus exactly
    # the rooms' entries
    rooms = homespace.released_rooms()   # the released rooms; all with FM4EVER_UNRELEASED=1
    room_tables = extra_tables(rooms)
    extra = [n for n in snames if n not in bnames]
    for name in extra:
        lang, _, file = name.partition("/")
        tab = file[:-4] if file.lower().endswith(".str") else file
        if tab not in room_tables:
            continue
        _, data = newest_fm4_table(fm4_string_zips(args.fm4_dlc), lang, tab)
        want = strtable.StrTable(data)
        for n_, texts in room_tables[tab]:
            want.add(n_, text_in(texts, lang))
        if want.to_bytes() != sz.read(name):
            problems.append(f"{name}: not FM4's newest table plus the homespaces' and track ports' entries "
                            f"(rebuild the pack)")
    snames = [n for n in snames if n in bnames or n.partition("/")[2][:-4] not in room_tables]
    if room_tables:
        print(f"  homespaces: {len(rooms)} room(s) in {len(extra)} Environments / Tracks tables")
        for tab, items in fm3track.shared_strings().items():
            for n_, texts in items:
                print(f"  FM3 track port: {tab}.str {n_} = {texts['EN']!r} ({len(texts)} languages from FM3)")
        listed = {e.get("Name") for e in ET.parse(dz / "stringtables.xml").getroot()}
        missing = sorted(set(room_tables) - listed)
        if missing:
            problems.append(f"stringtables.xml does not list {', '.join(missing)}")
    # the tables track ports add strings to (fm3track.port_table_strings: a country of a port's own, a layout's
    # loading-screen label): FM4's newest table plus exactly the ports' entries, as build makes them
    port_strs = {f"{tab}.str".lower(): items for tab, items in fm3track.port_table_strings().items()
                 if f"{tab}.str".lower() not in MAKE_TABLES and tab.lower() != "data_car"}
    ported = set()
    for name in snames:
        lang, _, file = name.partition("/")
        if file.lower() not in port_strs:
            continue
        data = bz.read(name) if name in bnames else newest_fm4_table(fm4_string_zips(args.fm4_dlc), lang, file[:-4])[1]
        want = strtable.StrTable(data)
        for n_, texts in port_strs[file.lower()]:
            want.add(n_, text_in(texts, lang))
        if want.to_bytes() != sz.read(name):
            problems.append(f"{name}: not FM4's newest table plus the track ports' entries (rebuild the pack)")
        ported.add(name)
    if port_strs:
        print(f"  track ports' table strings: {len(ported)} tables ("
              + ", ".join(f"{tab} {len(items)}" for tab, items in sorted(port_strs.items())) + ")")
        listed = {e.get("Name") for e in ET.parse(dz / "stringtables.xml").getroot()}
        missing = sorted({f[:-4] for f in port_strs} - {n.lower() for n in listed})
        if missing:
            problems.append(f"stringtables.xml does not list {', '.join(missing)}")
    bnames = [n for n in bnames if n not in ported]
    snames = [n for n in snames if n not in ported]
    if bnames != snames:
        problems.append(f"table set differs from {base.name}: {len(snames)} vs {len(bnames)}")
    cars = car_names(reg, donor_dbs(reg, args), args)
    makes = hzmakes.makes_of(reg)
    same = changed = make_tables = 0
    for name in bnames:
        a, b = bz.read(name), sz.read(name)
        if makes and name.partition("/")[2].lower() in MAKE_TABLES:
            # FM4's entries unchanged, plus exactly the makes' entries (rebuilt the same way)
            want = strtable.StrTable(a)
            hzmakes.add_strings(name.partition("/")[0], name.partition("/")[2], want, makes)
            if want.to_bytes() != b:
                problems.append(f"{name}: not FM4's table plus the registry makes' entries (rebuild the pack)")
            make_tables += 1
            continue
        if not name.lower().endswith("/data_car.str"):
            if a == b:
                same += 1
            else:
                problems.append(f"{name} differs from FM4's")
            continue
        changed += 1
        ta, tb = strtable.StrTable(a), strtable.StrTable(b)
        lost = [k for k, s in ta.text.items() if tb.text.get(k) != s]
        if lost:
            problems.append(f"{name}: {len(lost)} of FM4's entries changed or missing")
        for car, names in cars:
            for nm, _sid in names:
                k = strtable.key_hash(nm)
                if not tb.text.get(k) or tb.names.get(k, "").lower() != nm.lower():
                    problems.append(f"{name}: {nm} missing")
        for k, e in tb.entries.items():
            if e.name and strtable.key_hash(e.name) != k:
                problems.append(f"{name}: key 0x{k:04X} is not the hash of {e.name}")
    print(f"  {zname}: {n} tables, {same} identical to FM4's, {changed} Data_Car.str with every port's names "
          f"({len(cars)} cars), {make_tables} make tables with {len(makes)} new make(s)")
    mz = dz / f"{sp['offer']}_pri_65.zip"
    if makes:
        # the main zip: the same patch rows, logos and rule file a build makes now
        f, _ = hzcar_db.merged_db(Path(args.fm4_db), hzcar_db.default_fm4_patches()
                                  if args.fm4_patches is None else args.fm4_patches)
        want = dict(hzmakes.pack_files(f, makes, sp["offer"], log=lambda s: None))
        if not mz.is_file():
            problems.append(f"{mz.name} missing (the new makes' patch, logos and badge rules)")
        else:
            got = FZip(mz)
            have = {i.filename: i for i in got.infos()}
            for p, data in want.items():
                if p not in have:
                    problems.append(f"{mz.name}: {p} missing")
                elif p.endswith(".slt"):
                    import sqlite3
                    tmp = Path(args.out) / "_strings" / "tmp" / Path(p).name
                    tmp.parent.mkdir(parents=True, exist_ok=True)
                    tmp.write_bytes(got.read(have[p]))
                    db = sqlite3.connect(f"file:{tmp.as_posix()}?mode=ro", uri=True)
                    rows = {t: sorted(db.execute(f"SELECT * FROM [{t}]").fetchall())
                            for (t,) in db.execute("SELECT name FROM sqlite_master WHERE type='table'")}
                    db.close()
                    exp = {t: sorted(tuple(r.values()) for r in rs) for t, rs in hzmakes.rows(f, makes).items()}
                    if rows != exp:
                        problems.append(f"{mz.name}: {p} rows differ from the registry's makes")
                elif got.read(have[p]) != data:
                    problems.append(f"{mz.name}: {p} differs from a build now (art changed? rebuild the pack)")
            extra = sorted(set(have) - set(want))
            if extra:
                problems.append(f"{mz.name}: unexpected files {extra[:4]}")
            got.close()
            print(f"  {mz.name}: {len(want)} files for makes "
                  + ", ".join(f"{m['id']} {m['name']}" for m in makes))
    elif mz.is_file():
        problems.append(f"{mz.name} exists but the registry has no makes")
    en = strtable.StrTable(sz.read(next(nm for nm in snames if nm.lower() == "en/data_car.str")))
    for car, names in cars:
        print(f"    {car['car_id']:5} {car['media']:26} {en.text.get(strtable.key_hash(names[0][0]))!r} / "
              f"{en.text.get(strtable.key_hash(names[1][0]))!r}")
    bz.close()
    sz.close()
    # the make logos' zip: exactly the logos a build makes now from this PC's files
    lz = dz / makelogos.ZIP_NAME
    want = dict(makelogos.build_entries(makelogos.Sources(store=getattr(args, "fm4_store", None), fm4dlc=args.fm4_dlc),
                                        log=lambda s: None))
    have = {}
    if lz.is_file():
        z = FZip(lz)
        have = {i.filename: z.read(i) for i in z.infos()}
        z.close()
    if have != want:
        problems.append(f"{lz.name}: not the {len(want)} make logos a build makes now (rebuild the pack)")
    print(f"  {lz.name}: {len(have)} maker logos" if have else f"  {lz.name}: none")
    if not (dz / f"{sp['offer']}_pri_65").is_dir():
        problems.append("loose folder missing")
    hb = hdr.read_bytes() if hdr.is_file() else b""
    if len(hb) not in (0x148, 0x14C) or hb[0x108:0x108 + len(sp["package"])].decode("ascii", "replace") != sp["package"]:
        problems.append(f"{hdr} missing or not this package's")
    for p in problems:
        print("  PROBLEM " + p)
    print("OK" if not problems else f"{len(problems)} problem(s)")
    return 1 if problems else 0


def names(args):
    reg = load_registry(args.registry)
    texts = donor_texts(reg, args)
    for car, nm in car_names(reg, donor_dbs(reg, args), args):
        parts = [f"{n} = {texts[hzcar_db.game_of(car)].text('EN', sid)[0]!r}" for n, sid in nm]
        print(f"{car['car_id']:5} {car['media']:26} " + "; ".join(parts))
    return 0


def add_args(p):
    p.add_argument("--registry", default=str(REGISTRY))
    p.add_argument("--out", default=str(DATA / "mods" / "horizon"))
    p.add_argument("--fm4-dlc", default=str(DATA / "horizon" / "fm4dlc"))
    p.add_argument("--hz-root", default=str(DATA / "horizon" / "disc"))
    p.add_argument("--hz-dlc", default=str(DATA / "horizon" / "dlc"),
                   help="Horizon's DLC packs, each with Media\\DLCZips\\StringTables_pri_*.zip")
    p.add_argument("--hz-strings", nargs="*", help="more Horizon string zips (<n> in _pri_<n> = priority)")
    p.add_argument("--fh2-root", default=str(hzcar_db.FH2_ROOT),
                   help="Forza Horizon 2 (Xbox 360) disc extraction, for registry cars with game fh2")
    p.add_argument("--fm4-store", help="a content store's 00000002 folder: its installed FM4 packs' string and "
                                       "camera zips count too (FM4ever Setup)")
    p.add_argument("--names-cache", help="the names cache (FM4ever Setup): read, then written after a build")
    hzcar_db.add_common(p)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("build", "verify", "names"):
        add_args(sub.add_parser(name))
    args = ap.parse_args()
    return {"build": build, "verify": verify, "names": names}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
