#!/usr/bin/env python3
"""Extract the Forza Motorsport 3 files the FM4 recomp needs, without unpacking whole discs.

    python fm3_extract.py <fm3_dir> <out_dir> --group G [--group G ...] [--scratch DIR]
                          [--min-free-gb N] [--cars FILE]

<fm3_dir> holds the player's FM3 files as downloaded: '... [DVD1].zip' / '... [DVD2].zip' (a zip
of a Redump-style ISO each; plain .iso files work too) and '... (Addon).zip' marketplace packages
(one STFS package each, under 4D53084D/00000002/). Sources are only read.

Groups (G):
  tracks    the environments FM4 cut and
            their AI / audio files, plus the Benchmark track (paired sample, FM4 has it)
  db        the database, string tables, and every package's DB patches and ownership SQL
  cars      the car, wheel and audio files of the cars listed in --cars (JSON list of MediaNames,
            default <out_dir>/cars_selected.json, written by fm3_cars.py)
  compare   cars both FM3 and FM4 have, for the format survey
  dashes    the digital-dash scenes and their textures: disc 1's Media/DigitalGauges and
            Media/UI/Textures.zip, every package's media/DigitalGauges and UI4 dashboard textures
  all       every group, in that order

Output (<out_dir>, normally data/fm3/), layout as data/extracted/:
  disc1/, disc2/        files of the discs at their disc paths (a subset)
  packs/<Pack>/         what one STFS package (a disc-2 install pack or a DLC pack) adds to the
                        game's game:\\ tree when mounted: the main '<tag>_pri_<n>.zip' and loose
                        '<tag>_pri_<n>/' directories at game:\\, the zips zipmount.xml mounts at
                        their mount points (entries decompressed, CRC-32 checked), except a track's
                        'Media\\Tracks\\<env>\\bin\\' zip, which is copied whole as
                        'Media/Tracks/<env>/bin.zip' so the folder looks like a disc track folder
  packs/<Pack>/_package/  the package's own files (zipmount.xml, stringtables.xml,
                        LicenseMasks/*.sql, string-table and thumbnail zips) as shipped
  extracted.json        the manifest: sources (sizes, hashes), every group with its items, files,
                        bytes and status; rewritten after every group
  *.listing.json        directory caches of the disc images (xiso.py --listing)

Temporary copies (STFS packages, their raw files) go to --scratch, by default a directory next to
the system temp; delete it afterwards. Stdlib only; uses xiso.py, stfs.py and fzip.py.
"""
import argparse
import datetime
import fnmatch
import hashlib
import json
import os
import re
import shutil
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path, PurePosixPath

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fzip  # noqa: E402
import stfs  # noqa: E402
import xiso  # noqa: E402

DISC2_PACKS = {  # package file name on FM3 disc 2 -> short name (display names from the packages)
    "4D53084D0CCF0013": "AsianCarPack",
    "4D53084D0CCF0014": "EuropeanCarPack",
    "4D53084D0CCF0015": "AmericanCarPack",
    "4D53084D0CCF0060": "RoadRacingTrackPack",
}
DISC2_CONTENT = "Content/0000000000000000/4D53084D/00000002"

# The tracks group. (item name, source, game-path patterns). Source 'disc1' or a pack short name.
# Evidence for each environment
TRACKS = [
    ("Amalfi (Rally di Positano, full 7.5-mile circuit and stages)", "RoadRacingTrackPack",
     ["Media/Tracks/Amalfi", "Media/AI/Tracks/*amalfi_*", "Media/Audio/tracks/Amalfi", "Media/DB/patch"]),
    ("NewYork (New York Circuit)", "disc1",
     ["Media/Tracks/NewYork", "Media/AI/Tracks/*NewYork_*", "Media/Audio/tracks/NewYork"]),
    ("LeMans (incl. the Bugatti layout)", "disc1",
     ["Media/Tracks/LeMans", "Media/AI/Tracks/*LeMans_*", "Media/Audio/tracks/LeMans"]),
    ("CrownJewel (Camino Viejo / Montserrat)", "disc1",
     ["Media/Tracks/CrownJewel", "Media/AI/Tracks/*CrownJewel_*", "Media/Audio/tracks/CrownJewel"]),
    ("TestTrackinfield (Sidewinder Proving Grounds)", "MotorsportLegends",
     ["Media/Tracks/TestTrackinfield", "Media/AI/Tracks/*TestTrackinfield_*",
      "Media/Audio/tracks/TestTrackinfield", "Media/UI/Textures/UI4/Track_Images"]),
    ("PhysicsTrack (Benchmark High Speed Ring; FM4 has it: paired sample)", "MotorsportLegends",
     ["Media/Tracks/PhysicsTrack", "Media/AI/Tracks/*PhysicsTrack_*", "Media/Audio/tracks/PhysicsTrack"]),
    ("AmalfiGP (Amalfi Coast circuit; FM4's 'Rally di Positano')", "disc1",
     ["Media/Tracks/AmalfiGP", "Media/AI/Tracks/*AmalfiGP_*", "Media/Audio/tracks/AmalfiGP"]),
    ("shared track files", "disc1", ["Media/Tracks/staticCarCubemap.xpr", "Media/Tracks/wfp.xds"]),
]

DB_DISC1 = ["Media/DB", "Media/StringTables", "default.xex", "Media/zipmanifest.xml",
            "Media/GameTunableSettings", "Media/Physics", "Media/ThumbnailCamSettings.xml",
            "Media/ProfileSchema", "Media/Camera", "Media/AI/PerfPrediction",
            "Media/Cars/ShaderSettings", "Media/Cars/GlobalCarAttribs.xml",
            "Media/Audio/cars/CarModelTuning.zip", "Media/Audio/cars/Engines/EngineTuning.zip",
            "Media/Audio/cars/Engines/HarmonicTuning.zip"]
DB_DISC2 = ["Media", "default.xex", "nxeart"]
DB_PACK = ["Media/DB", "Media/StringTables", "_package"]
# digital dashes (hzdash.py): FM3 finds a car's scene through Data_Car.GaugeID ->
# List_DigitalGauges (Dash_<name>); disc 1 keeps each scene in a zip of its own and the dash textures in
# Media/UI/Textures.zip (UI4/Dashboards/<folder>/), a package its scenes as folders and its textures loose
DASH_DISC1 = ["Media/DigitalGauges", "Media/UI/Textures.zip"]
DASH_PACK = ["Media/DigitalGauges", "Media/UI/Textures/UI4/Dashboards"]


def log(msg):
    print(msg, flush=True)


def now():
    return datetime.datetime.now().isoformat(timespec="seconds")


def short_name(zip_name):
    m = re.match(r"Forza Motorsport 3 - (.*?)( \(World\))? \(Addon\)\.zip$", zip_name)
    name = m.group(1) if m else Path(zip_name).stem
    name = re.sub(r"\b(Pack|Car and Track|Car Pack|Track)\b", "", name)
    name = re.sub(r"[^A-Za-z0-9]+", "", name.title())
    fixes = {"NurburgringGrandPrixCircuit": "NurburgringGP", "MotorsportLegends": "MotorsportLegends"}
    return fixes.get(name, name)


def free_gb(path):
    return shutil.disk_usage(xiso.existing_parent(path)).free / 2**30


class Sources:
    def __init__(self, src_dir):
        self.dir = Path(src_dir)
        files = sorted(p for p in self.dir.iterdir() if p.is_file())
        self.disc = {}
        for n in (1, 2):
            hits = [p for p in files if f"[DVD{n}]" in p.name and p.suffix.lower() in (".zip", ".iso")]
            if hits:
                self.disc[n] = hits[0]
        self.dlc = {short_name(p.name): p for p in files if p.name.endswith("(Addon).zip")}

    def describe(self):
        out = {}
        for n, p in self.disc.items():
            out[f"disc{n}"] = {"file": str(p), "size": p.stat().st_size}
        for k, p in sorted(self.dlc.items()):
            out[k] = {"file": str(p), "size": p.stat().st_size}
        return out


class Manifest:
    def __init__(self, path):
        self.path = Path(path)
        self.doc = json.loads(self.path.read_text(encoding="utf-8")) if self.path.is_file() else {}
        self.doc.setdefault("groups", {})
        self.doc.setdefault("packages", {})

    def save(self, out_dir):
        self.doc["updated"] = now()
        self.doc["free_gb_on_output_drive"] = round(free_gb(out_dir), 2)
        tmp = self.path.with_suffix(".tmp")
        tmp.write_text(json.dumps(self.doc, indent=1, ensure_ascii=False), encoding="utf-8")
        os.replace(tmp, self.path)


# -- packages ---------------------------------------------------------------------------------
class PackageView:
    """What an STFS package adds to game:\\ when mounted. Raw files are unpacked to a scratch dir."""

    def __init__(self, name, pkg_path, scratch):
        self.name = name
        self.pkg_path = Path(pkg_path)
        self.raw = Path(scratch) / "raw" / name
        p = stfs.Stfs(self.pkg_path)
        self.meta = {"package": self.pkg_path.name, "display_name": p.display_name,
                     "description": p.description, "title_id": f"{p.title_id:08X}",
                     "content_type": f"{p.content_type:08X}",
                     "licenses": [f"{bits:08X}" for _, bits, _ in p.licenses],
                     "size": self.pkg_path.stat().st_size}
        done = self.raw / ".complete"
        if not done.is_file():
            bad = 0
            for i, ent in enumerate(p.entries):
                rel = p.path_of(i)
                dst = stfs.inside(self.raw, rel)   # the names are checked as the table is read; this before a write
                if ent["dir"]:
                    dst.mkdir(parents=True, exist_ok=True)
                    continue
                dst.parent.mkdir(parents=True, exist_ok=True)
                left = ent["size"]
                with dst.open("wb") as out:
                    for idx, data in p.iter_file_blocks(ent):
                        sha, _, _ = p.hash_entry(idx, data)
                        if hashlib.sha1(data).digest() != sha:
                            bad += 1
                        out.write(data[:min(stfs.BLOCK, left)])
                        left -= stfs.BLOCK
            if bad:
                raise IOError(f"{pkg_path}: {bad} blocks failed SHA-1")
            done.write_text(now())
        p.f.close()
        self.meta["sha1_blocks_verified"] = True
        self._build()

    def _build(self):
        """self.files: game path (lower) -> (game path, kind, a, b)."""
        self.files = {}
        dz = self.raw / "Media" / "DLCZips"
        mounts = {}
        zm = dz / "zipmount.xml"
        if zm.is_file():
            for z in ET.fromstring(zm.read_bytes()).iter("zip"):
                m = z.get("Mount", "")
                m = re.sub(r"^game:\\", "", m, flags=re.I).replace("\\", "/").strip("/")
                mounts[z.get("Name").lower()] = m
        self.meta["mounts"] = mounts

        def add(game_path, kind, a, b=None):
            self.files[game_path.lower()] = (game_path, kind, a, b)

        for f in self.raw.rglob("*"):
            if not f.is_file() or f.name == ".complete":
                continue
            rel = f.relative_to(self.raw).as_posix()
            parts = rel.split("/")
            if len(parts) >= 4 and parts[0] == "Media" and parts[1] == "DLCZips" and re.search(r"_pri_\d+$", parts[2], re.I):
                # loose directory <tag>_pri_<n>/ mounted at game:\ (or where zipmount.xml says)
                base = mounts.get(parts[2].lower(), "")
                add("/".join(([base] if base else []) + parts[3:]), "file", f)
                continue
            if len(parts) == 3 and parts[1] == "DLCZips" and f.suffix.lower() == ".zip":
                m = mounts.get(f.name.lower())
                if m is None:  # the main zip: mounted at game:\
                    self._add_zip(f, "", add)
                    continue
                t = re.match(r"(?i)(media/tracks/[^/]+)/bin$", m)
                if t:  # a track's bin\ zip: keep it whole, as on the disc
                    add(f"{t.group(1)}/bin.zip", "file", f)
                    add("_package/" + rel, "link", f"{t.group(1)}/bin.zip")
                    continue
                add("_package/" + rel, "file", f)
                self._add_zip(f, m, add)
                continue
            add("_package/" + rel, "file", f)

    def _add_zip(self, zpath, mount, add):
        z = zipfile.ZipFile(zpath)
        for info in z.infolist():
            if info.is_dir():
                continue
            gp = f"{mount}/{info.filename}" if mount else info.filename
            add(gp, "zip", zpath, info.filename)
        z.close()

    def select(self, patterns):
        match = xiso.matcher(patterns)
        return [v for k, v in sorted(self.files.items()) if match(v[0]) and v[1] != "link"]


def copy_selected(view, sel, out_root):
    """Write the selected view files below out_root. Returns (files, bytes)."""
    zips = {}
    n = total = 0
    try:
        for game_path, kind, a, b in sel:
            dst = xiso.safe_dest(Path(out_root), game_path)
            dst.parent.mkdir(parents=True, exist_ok=True)
            if kind == "file":
                if not (dst.is_file() and dst.stat().st_size == Path(a).stat().st_size):
                    shutil.copyfile(a, dst)
            else:
                z = zips.get(a)
                if z is None:
                    z = zips[a] = fzip.FZip(a)
                if not (dst.is_file() and dst.stat().st_size == z.zip.getinfo(b).file_size):
                    dst.write_bytes(z.read(b))  # CRC-32 checked
            n += 1
            total += dst.stat().st_size
    finally:
        for z in zips.values():
            z.close()
    return n, total


# -- the extractor ----------------------------------------------------------------------------
class Extractor:
    def __init__(self, args):
        self.src = Sources(args.fm3_dir)
        self.out = Path(args.out_dir)
        self.out.mkdir(parents=True, exist_ok=True)
        self.scratch = Path(args.scratch) if args.scratch else Path(tempfile.gettempdir()) / "fm3_extract"
        self.scratch.mkdir(parents=True, exist_ok=True)
        self.min_free = args.min_free_gb
        self.man = Manifest(self.out / "extracted.json")
        self.man.doc["tool"] = "scripts/data/fm3_extract.py"
        self.man.doc["sources"] = self.src.describe()
        self.man.doc["layout"] = {
            "disc1/, disc2/": "files of FM3's two discs at their disc paths (a subset)",
            "packs/<Pack>/": "what one STFS package adds to game:\\ when mounted (see fm3_extract.py)",
            "packs/<Pack>/_package/": "the package's own files as shipped (zipmount.xml, LicenseMasks, string-table zips)",
        }
        self.views = {}
        self.cars_file = Path(args.cars) if args.cars else self.out / "cars_selected.json"

    def guard(self, need):
        free = free_gb(self.out)
        if free - need / 2**30 < self.min_free:
            raise SystemExit(f"refusing: {free:.2f} GiB free on the output drive, {need / 2**30:.2f} GiB "
                             f"needed, keeping {self.min_free} GiB free")

    def disc_extract(self, n, patterns, dest=None):
        """xiso extract from disc n into out/disc<n> (or dest). Returns (files, bytes)."""
        img = xiso.Image(self.src.disc[n], progress=False)
        listing = self.out / f"disc{n}.listing.json"
        try:
            part, entries = xiso.load_tree(img, str(listing))
            match = xiso.matcher(patterns)
            sel = [e for e in entries if not e[3] & xiso.ATTR_DIR and match(e[0])]
            dest = Path(dest) if dest else self.out / f"disc{n}"
            todo = []
            for e in sel:
                d = xiso.safe_dest(dest, e[0])
                if not (d.is_file() and d.stat().st_size == e[2]):
                    todo.append(e)
            self.guard(sum(e[2] for e in todo))
            todo.sort(key=lambda e: e[1])
            for path, sector, size, attr in todo:
                d = xiso.safe_dest(dest, path)
                d.parent.mkdir(parents=True, exist_ok=True)
                with d.open("wb") as f:
                    for chunk in img.iter_range(part["offset"] + sector * xiso.SECTOR, size):
                        f.write(chunk)
                if d.stat().st_size != size:
                    raise IOError(f"{path}: short write")
            if self.man.doc["sources"].get(f"disc{n}") is not None:
                self.man.doc["sources"][f"disc{n}"]["partition"] = part
            return len(sel), sum(e[2] for e in sel), [e[0] for e in sel]
        finally:
            img.close()

    def view(self, name):
        if name in self.views:
            return self.views[name]
        pkg_dir = self.scratch / "pkg"
        pkg_dir.mkdir(parents=True, exist_ok=True)
        if name in DISC2_PACKS.values():
            pid = [k for k, v in DISC2_PACKS.items() if v == name][0]
            dest = pkg_dir / "disc2"
            path = dest / DISC2_CONTENT / pid
            if not path.is_file():
                img = xiso.Image(self.src.disc[2], progress=False)
                try:
                    part, entries = xiso.load_tree(img, str(self.out / "disc2.listing.json"))
                    e = [e for e in entries if e[0].lower() == f"{DISC2_CONTENT}/{pid}".lower()][0]
                    path.parent.mkdir(parents=True, exist_ok=True)
                    with path.open("wb") as f:
                        for chunk in img.iter_range(part["offset"] + e[1] * xiso.SECTOR, e[2]):
                            f.write(chunk)
                finally:
                    img.close()
            source = f"disc2:{DISC2_CONTENT}/{pid}"
        else:
            zp = self.src.dlc[name]
            with zipfile.ZipFile(zp) as z:
                info = [i for i in z.infolist() if not i.is_dir()][0]
                path = pkg_dir / name / Path(info.filename).name
                if not (path.is_file() and path.stat().st_size == info.file_size):
                    path.parent.mkdir(parents=True, exist_ok=True)
                    with z.open(info) as f, path.open("wb") as o:  # zipfile checks the CRC-32 at EOF
                        shutil.copyfileobj(f, o, 8 << 20)
            source = f"{zp.name}!{info.filename}"
        v = PackageView(name, path, self.scratch)
        v.meta["source"] = source
        self.man.doc["packages"][name] = v.meta
        self.views[name] = v
        return v

    def pack_extract(self, name, patterns):
        v = self.view(name)
        sel = v.select(patterns)
        need = sum((Path(a).stat().st_size if k == "file" else 0) for _, k, a, _ in sel)
        self.guard(need)
        n, total = copy_selected(v, sel, self.out / "packs" / name)
        return n, total, [s[0] for s in sel]

    def run_group(self, group, items):
        g = self.man.doc["groups"].setdefault(group, {})
        g.update({"status": "running", "started": now(), "items": []})
        self.man.save(self.out)
        t0 = time.time()
        for label, source, patterns in items:
            log(f"[{group}] {label}  <- {source}")
            if source in ("disc1", "disc2"):
                n, total, paths = self.disc_extract(int(source[-1]), patterns)
                where = f"{source}/"
            else:
                n, total, paths = self.pack_extract(source, patterns)
                where = f"packs/{source}/"
            roots = {}
            for p in paths:  # first spelling of each folder (zip entries and loose files differ in case)
                r = "/".join(p.split("/")[:3]) if p.lower().startswith("media/") else p.split("/")[0]
                roots.setdefault(r.lower(), r)
            roots = sorted(roots.values(), key=str.lower)
            g["items"].append({"name": label, "source": source, "where": where, "patterns": patterns,
                               "files": n, "bytes": total, "roots": roots})
            log(f"    {n} files, {total:,} bytes -> {self.out / where}")
            self.man.save(self.out)
        g.update({"status": "done", "finished": now(), "seconds": round(time.time() - t0),
                  "files": sum(i["files"] for i in g["items"]), "bytes": sum(i["bytes"] for i in g["items"])})
        self.man.save(self.out)

    # -- groups -----------------------------------------------------------------------------
    def g_tracks(self):
        self.run_group("tracks", TRACKS)
        # where each environment folder ended up (the track agent's entry point)
        envs = {}
        for item in self.man.doc["groups"]["tracks"]["items"]:
            for r in item["roots"]:
                parts = r.split("/")
                if len(parts) == 3 and parts[1].lower() == "tracks" and "." not in parts[2]:
                    envs[parts[2]] = f"{item['where']}{r}"
        self.man.doc["groups"]["tracks"]["environments"] = envs
        self.man.save(self.out)

    def g_db(self):
        items = [("disc 1 database, string tables, tunables", "disc1", DB_DISC1),
                 ("disc 2 root files", "disc2", DB_DISC2)]
        for name in list(DISC2_PACKS.values()) + sorted(self.src.dlc):
            items.append((f"{name}: DB patches, string tables, ownership SQL", name, DB_PACK))
        self.run_group("db", items)

    def _car_items(self, group, cars):
        """cars: [{media, id, files: [[source, game-path pattern], ...]}] from the cars file."""
        by_src = {}
        for c in cars:
            for src, pat in c["files"]:
                by_src.setdefault(src, {}).setdefault(pat, set()).add(c["media"])
        items = []
        for src in sorted(by_src, key=lambda s: (s != "disc1", s)):
            pats = by_src[src]
            n = len(set().union(*pats.values()))
            items.append((f"{n} cars' files from {src}", src, sorted(pats, key=str.lower)))
        self.run_group(group, items)

    def g_cars(self):
        doc = json.loads(self.cars_file.read_text(encoding="utf-8"))
        self._car_items("cars", doc["dropped"])
        g = self.man.doc["groups"]["cars"]
        g["selection"] = {
            "file": self.cars_file.name,
            "cars": len(doc["dropped"]),
            "by_source": {s: sorted(c["media"] for c in doc["dropped"] if c["source"] == s)
                          for s in sorted({c["source"] for c in doc["dropped"]})},
            "intro_copies_not_extracted": [c["media"] for c in doc.get("intro_copies", [])],
        }
        self.man.save(self.out)

    def g_compare(self):
        doc = json.loads(self.cars_file.read_text(encoding="utf-8"))
        self._car_items("compare", doc["compare"])

    def g_dashes(self):
        items = [("disc 1 dash scenes and dashboard textures", "disc1", DASH_DISC1)]
        for name in [v for v in DISC2_PACKS.values() if v != "RoadRacingTrackPack"] + sorted(self.src.dlc):
            items.append((f"{name}: dash scenes and dashboard textures", name, DASH_PACK))
        self.run_group("dashes", items)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("fm3_dir")
    ap.add_argument("out_dir")
    ap.add_argument("--group", action="append", required=True,
                    choices=["tracks", "db", "cars", "compare", "dashes", "all"])
    ap.add_argument("--scratch", help="temporary directory (default: <temp>/fm3_extract)")
    ap.add_argument("--min-free-gb", type=float, default=10.0, help="keep this much free on the output drive")
    ap.add_argument("--cars", help="car selection JSON (default <out_dir>/cars_selected.json)")
    args = ap.parse_args()
    ex = Extractor(args)
    groups = args.group
    if "all" in groups:
        groups = ["tracks", "db", "cars", "compare", "dashes"]
    for g in groups:
        getattr(ex, "g_" + g)()
    log(f"done; {free_gb(ex.out):.2f} GiB free on the output drive")
    return 0


if __name__ == "__main__":
    sys.exit(main())
