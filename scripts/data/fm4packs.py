#!/usr/bin/env python3
"""Index of the cars in FM4's own content packages (disc 2's four install packs and the downloads),
read in place: each package's main zip is opened through stfs.Stfs.open_entry, nothing is extracted.

    python fm4packs.py index [--out data\\horizon\\fm4packs.json]
    python fm4packs.py show <MediaName>

366 of FM4's 679 cars live only in packages, among them every Porsche (the Porsche Expansion Pack)
and most race cars of disc 2.  A port whose FM4 sibling is such a car needs a few facts from the
sibling's files that FM4's disc does not hold; the index records them per car:
  package, display  the STFS file name and its display name; offer: the <n>.puboffer number
  zip               the main zip's path inside the package
  cockpit_flag      the dword at 0x150 of <car>_cockpit.carbin (carbin.Carbin.body_flag): FM3 ports copy
                    the sibling's, FM4 writes 1 for 45 of 313 disc cockpits
  et                True when the pack's zip carries media\\audio\\cars\\Engines\\EngineTuning\\<car>_ET.xml
                    (download packs do, data\\horizon\\fm4dlc\\<pkg>\\main holds them extracted; disc 2's
                    cars have theirs on FM4's disc)
and per harmonic tuning (<name>_HT.xml) a download pack carries, the bank it names and where it is:
FM4's disc harmonictuning.zip holds those of disc 2's packs, the downloads ship their own (an FM3
port's sound substitute can be such a bank; hzcar.py then ships FM4's own harmonic tuning, read with
read_entry).
Stdlib only.
"""
import argparse
import json
import re
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import carbin                                    # noqa: E402
import stfs                                      # noqa: E402
from fzip import FZip                            # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
# FM4_DATA: another folder laid out like data\ (FM4ever Setup's staging on a player's PC);
# unset, data\ as always.
DATA = Path(os.environ["FM4_DATA"]) if os.environ.get("FM4_DATA") else ROOT / "data"
INDEX = DATA / "horizon" / "fm4packs.json"
DISC2 = DATA / "extracted" / "disc2" / "content" / "0000000000000000" / "4d530910" / "00000002"
DOWNLOADS = DATA / "dlc"


def packages(disc2=DISC2, downloads=DOWNLOADS):
    return [p for p in sorted(Path(disc2).glob("*")) + sorted(Path(downloads).glob("*")) if p.is_file()]


def index(args):
    cars, pkgs, hts = {}, [], {}
    for pk in packages(args.fm4_disc2, args.fm4_downloads):
        try:
            s = stfs.Stfs(pk)
        except ValueError:
            continue
        offer = next((s.path_of(i).split("/")[-1].split(".")[0] for i, e in enumerate(s.entries)
                      if s.path_of(i).lower().endswith(".puboffer")), None)
        mains = [i for i, e in enumerate(s.entries)
                 if not e["dir"] and re.search(r"DLCZips/\w+_pri_65\.zip$", s.path_of(i), re.I)]
        n = 0
        for i in mains:
            z = FZip(s.open_entry(i))
            names = {x.filename.lower(): x for x in z.zip.infolist()}
            media = sorted({x.filename.split("/")[2] for x in z.zip.infolist()
                            if x.filename.lower().startswith("media/cars/") and x.filename.count("/") >= 3})
            for low, x in names.items():
                if re.search(r"/harmonictuning/[^/]+_ht\.xml$", low):
                    b = re.search(rb'<Soundbank name="([^"]+)"', z.read(x))
                    hts[low.rsplit("/", 1)[1]] = {"name": x.filename.split("/")[-1], "bank": b.group(1).decode() if b else None,
                                                   "package": pk.name, "display": s.display_name, "zip": s.path_of(i),
                                                   "entry": x.filename}
            for m in media:
                ck = names.get(f"media/cars/{m.lower()}/{m.lower()}_cockpit.carbin")
                rec = {"media": m, "package": pk.name, "display": s.display_name,
                       "offer": int(offer) if offer and offer.isdigit() else offer, "zip": s.path_of(i),
                       "cockpit_flag": (carbin.Carbin.parse(z.read(ck)).body_flag or 0) if ck else None,
                       "et": f"media/audio/cars/engines/enginetuning/{m.lower()}_et.xml" in names}
                cars[m.lower()] = rec
                n += 1
        pkgs.append({"package": pk.name, "display": s.display_name, "offer": offer, "cars": n})
        print(f"  {pk.name[:16]}  {s.display_name}: {n} cars")
        s.f.close()
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps({"about": __doc__.splitlines()[0], "packages": pkgs, "cars": cars,
                               "harmonic_tunings": hts}, indent=1) + "\n", encoding="utf-8")
    print(f"{len(cars)} pack cars, {len(hts)} harmonic tunings of the download packs, in {len(pkgs)} packages: {out}")
    return 0


def load(path=INDEX, part="cars"):
    """{lower name: record} of the index's cars (lower MediaName) or harmonic_tunings (lower file
    name), or {} when it was not built."""
    p = Path(path)
    return json.loads(p.read_text(encoding="utf-8")).get(part, {}) if p.is_file() else {}


def main_zip(rec, disc2=DISC2, downloads=DOWNLOADS, store=None):
    """(FZip, close) of an index record's zip (rec: package, zip), or None when the player's files lack it: the STFS
    file <disc2>/<package> or <downloads>/<package> read in place (the dev tree), else the package as FM4ever Setup
    installs it, a folder in the content store's 00000002 folder `store`: <store>/<package>/<zip> (the same order as
    dentsynth.sibling_models_py and model3car.fm4_pack_zip)."""
    pk = next((p for p in packages(disc2, downloads) if p.name == rec["package"]), None)
    if pk is not None:
        s = stfs.Stfs(pk)
        try:
            i = next(i for i, e in enumerate(s.entries) if not e["dir"] and s.path_of(i) == rec["zip"])
            return FZip(s.open_entry(i)), s.f.close
        except BaseException:
            s.f.close()
            raise
    if store:
        z = Path(store) / rec["package"] / Path(*rec["zip"].split("/"))
        if z.is_file():
            fz = FZip(z)
            return fz, fz.close
    return None


def read_entry(rec, disc2=DISC2, downloads=DOWNLOADS, store=None):
    """The bytes of an index record's file (rec: package, zip, entry), read in place (main_zip: the STFS package, else
    Setup's content store `store`)."""
    got = main_zip(rec, disc2, downloads, store)
    if got is None:
        raise FileNotFoundError(f"{rec['entry']}: FM4's {rec.get('display', rec['package'])} is not among the "
                                f"player's files")
    z, close = got
    try:
        return z.read(rec["entry"])
    finally:
        close()


def show(args):
    rec = load(args.index).get(args.media.lower())
    print(json.dumps(rec, indent=1) if rec else f"{args.media}: not in {args.index} (an FM4 disc car, or no index)")
    return 0 if rec else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    i = sub.add_parser("index")
    i.add_argument("--out", default=str(INDEX))
    i.add_argument("--fm4-disc2", default=str(DISC2))
    i.add_argument("--fm4-downloads", default=str(DOWNLOADS))
    s = sub.add_parser("show")
    s.add_argument("media")
    s.add_argument("--index", default=str(INDEX))
    args = ap.parse_args()
    return {"index": index, "show": show}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
