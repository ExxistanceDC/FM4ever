#!/usr/bin/env python3
"""Which Forza Motorsport 3 cars FM4 lacks, where their files are, and what to extract for them.

    python fm3_cars.py <fm3_dir> [--out data/fm3] [--compare MEDIA ...] [--tsv FILE]

Needs the 'db' group of fm3_extract.py done first (FM3's database, string tables, DB patches and
audio tuning zips under <out>). Reads FM4's database from data/extracted/disc1 and FM4's DLC
patches from data/horizon/fm4dlc/*/main/media/db/patch/ (as extracted for the Horizon survey).

1. Merges each game's database with its DLC patches the way the games do (media\\db\\patch\\
   <n>_<merge|execute>.<slt|sql>, ascending n).
2. An FM3 car is "in FM4" when FM4 has a Data_Car row with the same Id or the same MediaName
   (both are franchise-wide keys; mismatches between the two are reported).
3. For every FM3 car FM4 lacks, and for the --compare cars, finds the car folder or zip, the
   stock wheel, the engine tuning (<MediaName>_ET.xml) and the harmonic tuning and sound banks it
   names, on disc 1 or in a mounted package (fm3_extract.PackageView), and writes
   <out>/cars_selected.json for 'fm3_extract.py --group cars / compare'.

Stdlib only.
"""
import argparse
import json
import re
import sqlite3
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fm3_extract  # noqa: E402
import fzip  # noqa: E402
import strtable  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
# FM4_DATA: another folder laid out like data\ (FM4ever Setup's staging on a player's PC);
# unset, data\ as always.
DATA = Path(os.environ["FM4_DATA"]) if os.environ.get("FM4_DATA") else ROOT / "data"
FM4_DB = DATA / "extracted" / "disc1" / "media" / "db" / "gamedb.slt"
FM4_DLC = DATA / "horizon" / "fm4dlc"
FM4_STR = DATA / "extracted" / "disc1" / "media" / "StringTables" / "EN.zip"
# A disc-1 road car (zip), a disc-1 car FM4 also has on disc, a disc-2 install-pack race car (folder)
# and a car FM3 sold as DLC (Hot Holidays pack) that FM4 has on disc. '#<Id>' selects by Id.
DEFAULT_COMPARE = ["AUD_R8V10_10", "DOD_ViperSRT10ACR_08", "FER_12_333SP_98", "#1128"]


def patch_files(dirs):
    out = []
    for d in dirs:
        for f in d.glob("*"):
            m = re.match(r"(\d+)_(merge|execute|insertignore|overwrite)\.(slt|sql)$", f.name, re.I)
            if m:
                out.append((int(m.group(1)), m.group(2).lower(), f))
    return sorted(out)


def merged_db(base, patches, log=print):
    mem = sqlite3.connect("file:merged?mode=memory", uri=True)  # URI mode so ATTACH can be read-only
    src = sqlite3.connect(f"file:{base}?mode=ro&immutable=1", uri=True)
    src.backup(mem)
    src.close()
    for num, mode, f in patches:
        if mode == "execute":
            try:
                mem.executescript(f.read_text(encoding="utf-8", errors="replace"))
            except sqlite3.Error as e:
                log(f"  {f.name}: {e}")
            continue
        mem.execute("ATTACH DATABASE ? AS filedb", (f"file:{f}?mode=ro&immutable=1",))
        for t, sql in mem.execute("SELECT name, sql FROM filedb.sqlite_master WHERE type='table'").fetchall():
            main_cols = [r[1] for r in mem.execute(f"PRAGMA main.table_info([{t}])")]
            if not main_cols:
                mem.execute(sql)
                main_cols = [r[1] for r in mem.execute(f"PRAGMA main.table_info([{t}])")]
            file_cols = {r[1].lower() for r in mem.execute(f"PRAGMA filedb.table_info([{t}])")}
            cols = ",".join(f"[{c}]" for c in main_cols if c.lower() in file_cols)
            verb = {"merge": "INSERT OR REPLACE", "insertignore": "INSERT OR IGNORE"}.get(mode, "INSERT OR REPLACE")
            if mode == "overwrite":
                mem.execute(f"DELETE FROM main.[{t}]")
            mem.execute(f"{verb} INTO main.[{t}] ({cols}) SELECT {cols} FROM filedb.[{t}]")
        mem.commit()
        mem.execute("DETACH DATABASE filedb")
    mem.row_factory = sqlite3.Row
    return mem


class Strings:
    """English strings of a game: table hash -> key -> text; later sources win."""

    def __init__(self, zips):
        self.t = {}
        for z in zips:
            for label, data in strtable.iter_tables([z]):
                name = re.split(r"[/:]", label)[-1]
                if not name.lower().endswith(".str"):
                    continue
                if "/" in label.split(":", 1)[-1] and not label.split(":", 1)[-1].upper().startswith("EN/"):
                    continue  # another language of a DLC string zip
                h = strtable.key_hash(name[:-4])
                tab = self.t.setdefault(h, {})
                for k, e in strtable.StrTable(data).entries.items():
                    tab[k] = e.text

    def __call__(self, s):
        if isinstance(s, str) and s.startswith("_&"):
            v = int(s[2:])
            return self.t.get(v >> 16, {}).get(v & 0xFFFF, s)
        return s


def car_name(db, strings, row):
    make = strings(row["MakeName"]) if "MakeName" in row.keys() else ""
    return f"{row['Year']} {make} {strings(row['DisplayName'])}".strip()


class Locator:
    """Finds game paths (case-insensitive) on disc 1 and in the mounted packages."""

    def __init__(self, ex):
        self.ex = ex
        listing = json.loads((ex.out / "disc1.listing.json").read_text(encoding="utf-8"))
        self.disc1 = {e[0].lower(): e for e in listing["entries"] if not e[3] & 0x10}
        self.views = {}
        for name in list(fm3_extract.DISC2_PACKS.values()) + sorted(ex.src.dlc):
            self.views[name] = ex.view(name)
        # every file and every directory prefix, per source
        self.index = {"disc1": self._paths(self.disc1)}
        for name, v in self.views.items():
            self.index[name] = self._paths(v.files)

    @staticmethod
    def _paths(keys):
        s = set()
        for k in keys:
            s.add(k)
            parts = k.split("/")
            for i in range(1, len(parts)):
                s.add("/".join(parts[:i]))
        return s

    def find(self, game_path):
        """[(source, game path)] for a file or a directory prefix."""
        gp = game_path.lower().rstrip("/")
        return [(src, game_path) for src, s in self.index.items() if gp in s]

    def read(self, source, game_path):
        gp = game_path.lower()
        if source == "disc1":
            p = self.ex.out / "disc1" / self.disc1[gp][0]
            return p.read_bytes() if p.is_file() else None
        _, kind, a, b = self.views[source].files[gp]
        if kind == "file":
            return Path(a).read_bytes()
        z = fzip.FZip(a)
        try:
            return z.read(b)
        finally:
            z.close()


class Tuning:
    """Engine / harmonic tuning XML of FM3 by file name (lower case), from disc 1 and the packs."""

    def __init__(self, ex, loc):
        self.et, self.ht = {}, {}
        disc = ex.out / "disc1" / "Media" / "Audio" / "cars" / "Engines"
        sources = [("disc1", disc / "EngineTuning.zip"), ("disc1", disc / "HarmonicTuning.zip")]
        for name in loc.views:
            for z in (ex.out / "packs" / name / "_package" / "Media" / "DLCZips").glob("*Tuning_pri_*.zip"):
                sources.append((name, z))
        for src, z in sources:
            if not z.is_file():
                continue
            fz = fzip.FZip(z)
            for info in fz.infos(["*.xml"]):
                self._add(src, Path(info.filename).name, fz.read(info), f"{z.name}:{info.filename}")
            fz.close()
        for name, v in loc.views.items():
            for k, (gp, kind, a, b) in v.files.items():
                if re.search(r"/(enginetuning|harmonictuning)/[^/]+\.xml$", k):
                    self._add(name, Path(gp).name, loc.read(name, gp), gp)

    def _add(self, src, fname, data, where):
        d = self.et if fname.lower().endswith("_et.xml") else self.ht
        d[fname.lower()] = (src, where, data.decode("utf-8", "replace"))


def audio_files(media, tuning, loc):
    """Sound bank game paths a car's engine tuning names, with their sources; and notes."""
    notes = []
    et = tuning.et.get(f"{media.lower()}_et.xml")
    if not et:
        return [], [f"no {media}_ET.xml"]
    hts = sorted(set(re.findall(r'"([^"]+_HT\.xml)"', et[2], re.I)), key=str.lower)
    banks = set(re.findall(r'([\w\-]+\.fsb)', et[2], re.I))
    for h in hts:
        t = tuning.ht.get(h.lower())
        if not t:
            notes.append(f"missing {h}")
            continue
        banks |= set(re.findall(r'name="([^"]+\.fsb)"', t[2], re.I))
    files = []
    for b in sorted(banks, key=str.lower):
        found = False
        for sub in ("LOD1", "Burbles", "LOD0", "LOD2"):
            gp = f"Media/Audio/cars/Engines/Soundbanks/{sub}/{b}"
            hits = loc.find(gp)
            if hits:
                files.append(list(hits[0]))
                found = True
                break
        if not found:
            notes.append(f"bank {b} not found")
    return files, notes


def car_files(row, wheels, tuning, loc):
    media = row["MediaName"]
    files, notes = [], []
    car = loc.find(f"Media/Cars/{media}.zip") or loc.find(f"Media/Cars/{media}")
    if not car:
        notes.append("car files not found")
    files += [list(h) for h in car[:1]]
    wheel = wheels.get(row["StockWheelID"])
    for w in dict.fromkeys([wheel, media]):
        if not w:
            continue
        hit = loc.find(f"Media/Wheels/{w}.zip") or loc.find(f"Media/Wheels/{w}")
        files += [list(h) for h in hit[:1]]
        if not hit and w == wheel:
            notes.append(f"wheel {w} not found")
    cmt = loc.find(f"Media/Audio/cars/CarModelTuning/{media}_CMT.xml")
    files += [list(h) for h in cmt[:1]]
    a, n = audio_files(media, tuning, loc)
    files += a
    notes += n
    return files, notes


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("fm3_dir")
    ap.add_argument("--out", default=str(ROOT / "data" / "fm3"))
    ap.add_argument("--scratch")
    ap.add_argument("--compare", nargs="*", default=DEFAULT_COMPARE)
    ap.add_argument("--tsv", help="also write the dropped-car table as TSV")
    args = ap.parse_args()
    ns = argparse.Namespace(fm3_dir=args.fm3_dir, out_dir=args.out, scratch=args.scratch,
                            min_free_gb=10.0, cars=None)
    ex = fm3_extract.Extractor(ns)
    out = Path(args.out)

    fm3_patches = patch_files(sorted(p for p in (out / "packs").glob("*/[Mm]edia/[Dd][Bb]/[Pp]atch")))
    print(f"FM3: {len(fm3_patches)} DB patches: {', '.join(f.name for _, _, f in fm3_patches)}")
    fm3 = merged_db(out / "disc1" / "Media" / "DB" / "gamedb.slt", fm3_patches)
    fm4_patches = patch_files(sorted(FM4_DLC.glob("*/main/media/db/patch")))
    print(f"FM4: {len(fm4_patches)} DB patches")
    fm4 = merged_db(FM4_DB, fm4_patches)

    str_zips = [out / "disc1" / "Media" / "StringTables" / "EN.zip"]
    pk = sorted((out / "packs").glob("*/_package/Media/DLCZips/StringTables_pri_*.zip"),
                key=lambda p: int(re.search(r"_pri_(\d+)", p.name).group(1)))
    s3 = Strings(str_zips + pk)

    cars3 = fm3.execute("SELECT * FROM Data_Car ORDER BY Id").fetchall()
    cars4 = fm4.execute("SELECT * FROM Data_Car ORDER BY Id").fetchall()
    by_id4 = {r["Id"]: r for r in cars4}
    by_media4 = {r["MediaName"].lower(): r for r in cars4}
    wheels3 = {r["ID"]: r["MediaName"] for r in fm3.execute("SELECT ID, MediaName FROM List_Wheels")}
    print(f"FM3 Data_Car rows {len(cars3)} (drivable rows with a MediaName: "
          f"{sum(1 for r in cars3 if r['MediaName'] and not r['MediaName'].upper().startswith('NUL_'))}); "
          f"FM4 {len(cars4)}")

    loc = Locator(ex)
    tuning = Tuning(ex, loc)
    dropped, mismatch = [], []
    for r in cars3:
        media = r["MediaName"]
        if not media or media.upper().startswith("NUL_"):
            continue
        a, b = by_id4.get(r["Id"]), by_media4.get(media.lower())
        if a is not None and b is not None and a["Id"] != b["Id"]:
            mismatch.append((r["Id"], media, a["MediaName"], b["Id"]))
        if a is not None and a["MediaName"].lower() != media.lower():
            mismatch.append((r["Id"], media, a["MediaName"], None))
        if a is None and b is None:
            dropped.append(r)
    print(f"FM3 cars FM4 lacks (no Id and no MediaName match): {len(dropped)}")
    for m in mismatch:
        print(f"  Id/MediaName disagreement: FM3 {m[0]} {m[1]} / FM4 {m[2]} {m[3] or ''}")

    def entry(r, kind):
        files, notes = car_files(r, wheels3, tuning, loc)
        src = files[0][0] if files else "missing"
        return {"media": r["MediaName"], "id": r["Id"], "name": car_name(fm3, s3, r), "kind": kind,
                "source": src, "files": files, "notes": notes}

    # FM3's intro race offers starter cars from IECars; the *IE_* MediaNames are FM3-only copies of
    # starter cars (Fit, Versa, Yaris, Aveo5), not cars of their own: listed, not extracted.
    ie = {r[0] for r in fm3.execute("SELECT CarId FROM IECars")}
    intro = [r for r in dropped if r["Id"] in ie and re.search(r"IE_\d\d$", r["MediaName"])]
    intro_ids = {r["Id"] for r in intro}
    dropped = [r for r in dropped if r["Id"] not in intro_ids]
    doc = {"dropped": [entry(r, "dropped") for r in dropped], "compare": [],
           "intro_copies": [{"media": r["MediaName"], "id": r["Id"], "name": car_name(fm3, s3, r)} for r in intro]}
    for m in args.compare:
        if m.startswith("#"):
            r3 = fm3.execute("SELECT * FROM Data_Car WHERE Id = ?", (int(m[1:]),)).fetchone()
            m = r3["MediaName"] if r3 else m
        r3 = fm3.execute("SELECT * FROM Data_Car WHERE MediaName = ? COLLATE NOCASE", (m,)).fetchone()
        r4 = by_media4.get(m.lower())
        if r3 is None or r4 is None:
            print(f"  compare car {m}: not in both games, skipped")
            continue
        e = entry(r3, "compare")
        e["fm4_id"] = r4["Id"]
        doc["compare"].append(e)
    # "added": cars listed by hand, kept as they are (the Ultimate Collection disc's cars,
    # whose packages are not sources of this script or of fm3_extract.py)
    if (out / "cars_selected.json").is_file():
        prev = json.loads((out / "cars_selected.json").read_text(encoding="utf-8")).get("added")
        if prev:
            doc["added"] = prev
    (out / "cars_selected.json").write_text(json.dumps(doc, indent=1, ensure_ascii=False), encoding="utf-8")
    print(f"wrote {out / 'cars_selected.json'}")

    rows = []
    for e in doc["dropped"]:
        rows.append([str(e["id"]), e["media"], e["name"], e["source"],
                     str(sum(1 for f in e["files"] if "/Soundbanks/" in f[1])), "; ".join(e["notes"])])
    for row in rows:
        print("  " + " | ".join(row))
    if args.tsv:
        Path(args.tsv).write_text("\n".join("\t".join(r) for r in
                                            [["Id", "MediaName", "Name", "Source", "Banks", "Notes"]] + rows) + "\n",
                                  encoding="utf-8")
    missing = [e for e in doc["dropped"] if e["source"] == "missing"]
    print(f"{len(doc['dropped'])} dropped, {len(missing)} without files in the player's sources; "
          f"intro copies not extracted: {', '.join(e['media'] for e in doc['intro_copies'])}")
    for e in doc["compare"]:
        print(f"  compare: {e['id']} {e['media']} {e['name']} ({e['source']}; FM4 Id {e['fm4_id']})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
