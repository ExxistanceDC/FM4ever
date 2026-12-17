#!/usr/bin/env python3
"""The donor games' files the car converters read, staged from the player's own discs, packs and zips
(FM4ever Setup converting the ported cars on the player's PC).

    python convert_sources.py manifest [--out convert_manifest.json] [--reads <reads.txt> | --all] [--only TREE]
        (dev tree) the files of the extractions the converters read (trees data\\horizon\\disc, \\dlc\\*,
        \\tu\\media, \\fm4dlc\\*, data\\fh2\\disc, data\\fh2ff\\disc, data\\fm3\\disc1, \\disc2, \\packs\\*,
        data\\research\\tu_media), each with its size and SHA-1, grouped by the source it comes from:
        names, sizes and hashes only.  Which files: --reads, the ones a trace saw read (below); --all,
        every file of the trees; neither, the same files as the current manifest (hashes taken again).
        Accepted other versions of a file (see "Alternates") are kept.  --only TREE makes that tree alone
        (a source added later: a trace of its cars' build, --reads) and keeps the others as they are.
    python convert_sources.py prepare <sources.json> <stage> [--bundle <dir>] [--progress] [--stop-file F]
                                      [--strings-only] [--manifest M]
        (setup) the manifest's files, out of the player's sources, into <stage>\\data in the dev tree's
        layout (FM4_DATA=<stage>\\data for hzbatch.py), each checked against the manifest; <stage>\\data\\
        extracted\\disc1 is a link to the installed game; the bundle's files (car-select pictures, maker
        logos, material names) go where the converters look for them
    python convert_sources.py prepare <sources.json> <stage> --tracks newyork,positano,... [--bundle ...] [...]
        (setup) the same for the ported tracks (fm3env.py / fm1env.py build): the manifest's
        "track_trees" of those tracks (and of "strings", the files the shared strings pack's track names are
        read from), FM4's update files and the link to the game as --strings-only stages them, the car
        bundle (the strings pack's makes) and the tracks' art (bundle\\data\\art\\fm3tracks\\<env>\\: our
        menu art and track pictures, the player's repaints as patches; "track_art").  A track tree with
        "instead_of" (another pack's copy of a tree, TRACK_EDITIONS) is staged only when that tree's own
        source isn't there
    python convert_sources.py prepare <sources.json> <stage> --also-tracks newyork,... [...]
        (setup) the cars' files and the tracks' in one staging, so each disc image is read once; when every
        file the tracks need is there, <stage>\\tracks_staged.json says so and setup's track step skips its own
        staging. A file only the tracks need that is missing or of another version doesn't stop the cars: it is
        noted, the marker isn't written, and the tracks' own step stages and reports it as before.
        Every prepare takes a disc's directory tree from disc_listings.json when the disc is known (its volume
        descriptor: root directory and mastering time; --listings another file), else reads it from the disc
        as before; packages inside a disc image are read out in disc order.
    python convert_sources.py listings <name>=<image>[::<zip member>] ... [--out disc_listings.json]
        (dev tree) the directory listings of disc images (names, sectors, sizes) into disc_listings.json
    python convert_sources.py trace-tracks <scratch> [--out convert_manifest.json]
        (dev tree) builds every track of fm3env.ENVS and scenery pack of fm3cut.ENVS (and reads the shared
        strings pack's track names) in
        the dev tree with convert_trace\\sitecustomize.py recording what they read, then `track-manifest`
    python convert_sources.py track-manifest --trace <scratch>\\trace [--out convert_manifest.json]
        (dev tree) "track_trees" and "track_art" from a trace-tracks run: per track, the donor files its
        build read (sizes and SHA-1s; accepted other versions kept; another pack's copy, TRACK_EDITIONS), and
        the art files it read, split by how they ship (split_art: "files" as they are, "patched" the
        player's repaints as patches, "made" the logos the build makes; FM3's own textures, originals\\
        _0x*.png, never: fm3env.ensure_art makes them on the PC)
    python convert_sources.py trace <sources.json> <scratch> --bundle <dir> [--manifest M] [--no-trace]
        (dev tree) one full conversion of every registry car as setup runs it (prepare, hzbatch.py build,
        install, then the names-refresh pass: prepare --strings-only, hzbatch.py strings), with
        convert_trace\\sitecustomize.py on PYTHONPATH recording every path under the staging's data\\
        folder the Pythons open, list or probe; writes <scratch>\\reads.txt.  Without --manifest it
        stages every file of the trees (a manifest made with --all).  --no-trace runs the same steps
        without recording (to compare a manifest's outputs with a traced run's: <scratch>\\stage\\out,
        \\user, \\strings\\out, \\user_strings).

How the manifest is made (after a tester's Redump Horizon disc failed on a program file
no converter reads): stage only what the converters read.  On the dev PC: write a sources.json for the
developer's own discs, packs and zips (fm4ever_setup_tests --measure <repo> convert-plan "<folder>;..."
<game> <update> <user with the FM4 packs installed> <sources.json>; its sources must be the editions
the data\\ trees were extracted from: where it names the Ultimate Collection's Disc 2 image for
fm3.pack.0013 / 0014 / 0015 / 0060, point those at the original Disc 2 zip instead, "in_image": true,
"member": its .iso), run `trace` into a scratch folder
on a drive with ~30 GB free (about an hour: every car is converted), then `manifest --reads
<scratch>\\reads.txt`.  A file is kept when the trace saw it opened, connected to as a database, copied,
or probed for its existence or size; a folder a converter lists keeps only those of its files (the
listings themselves are in reads.txt, and a run of `trace --manifest convert_manifest.json --no-trace`
compared with the traced run's outputs shows that the converters don't miss the others).  The trace
covers every car of the registry, those off by default too, with every FM4 pack installed.

Alternates: a tree's file entry is [path, size, SHA-1] or [path, size, SHA-1, [[size, SHA-1, note],
...]]: other versions of the file known to convert the same (another edition or dump, confirmed from a
tester's log).  A file matching none of them is reported.  An other version disc_editions.json has a
recipe for (another edition of a whole disc, the FM3 Ultimate Collection's Disc 1: its database and zips hold
more than the original's) is made to read like the original's once staged (disc_editions.py; made with
`disc_editions.py make`, which also adds the edition's versions here).

Other names: a tree can carry "renamed": {path: [other path, ...]}: where another edition of
the source holds the same file under another name, it is taken from there and staged under the
manifest's path, then checked as usual (so the converters see the same tree). The FM3 Ultimate
Collection Disc 2's editions of the Asian, European, American and Road Racing packs hold their
database patch, byte for byte the original disc's, numbered <n>005 instead of <n>000
(19005_execute.sql for 19000_...); no other FM3 patch is numbered in between, so the patches
apply in the same order either way. `manifest` keeps the renames of the paths it keeps.

<sources.json> (FM4ever Setup writes it): {"fm4_game", "fm4_update", "content_store", "sources": [{"id",
"path", "member" (inside a .zip), "in_image" (a package inside a disc image), "file_name"}], "cars"}.
A source can be a plain file, an entry of a .zip, a package inside a disc image (itself plain or
zipped), or a folder: a game kept as its own file tree (tree kind "folder": Forza Horizon 2 Presents Fast
& Furious, a download, data\\fh2ff\\disc; its files found by name in the folder, any case).  Trees whose source is not there are left out (the cars that need them are not converted).
Every file of every tree is checked before prepare gives up: each one missing or of another version
is a "MISMATCH" / "MISSING" line, then one line per tree, then the summary line.
Exit 0 done, 2 stopped (the stop file), 3 files missing or of another version (the lines above say
which), 1 another failure (the last line says what).

Stdlib only; uses xiso.py, stfs.py, fzip.py and fm3_extract.py's package view.
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path, PurePosixPath

sys.path.insert(0, str(Path(__file__).resolve().parent))
import disc_editions                            # noqa: E402
import stfs                                     # noqa: E402
import store_packs                              # noqa: E402
import xiso                                    # noqa: E402
from fzip import FZip                           # noqa: E402

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DATA = ROOT / "data"
MANIFEST = HERE / "convert_manifest.json"
REGISTRY = HERE / "horizon_ports.json"
CHUNK = 8 << 20
# The directory listings of the known disc images (`listings`; names, sectors and sizes only), and the file
# a merged staging (--also-tracks) leaves for setup's track step
LISTINGS = HERE / "disc_listings.json"
LISTINGS_VERSION = 1
TRACKS_STAGED = "tracks_staged.json"


def listing_key(part):
    """A disc's identity: its volume descriptor's root directory (sector, size) and mastering time. Sectors
    count from the partition, so a full and a trimmed image of one disc share it."""
    return (part["root_sector"], part["root_size"], part["filetime"])


def load_listings(path):
    """{listing_key: entries} of a listings file; {} when it is missing or of another version."""
    p = Path(path)
    if not p.is_file():
        return {}
    doc = json.loads(p.read_text(encoding="utf-8"))
    if doc.get("version") != LISTINGS_VERSION:
        return {}
    return {listing_key(d["partition"]): d["entries"] for d in doc.get("discs", [])}

# FM3 package folders (fm3_extract.py's names) the inventory knows by another file than the extraction's
# own record: the Ultimate Collection Disc 2's packs.
FM3_PACK_IDS = {"UltimateCollection": ["fm3.pack.0030"], "UltimateCarPack2": ["fm3.pack.0035"],
                "UltimateCarPack3": ["fm3.pack.0040"], "UltimateTrackPack": ["fm3.pack.0045"]}


class Stop(Exception):
    pass


class Mismatch(Exception):
    """Files missing or of another version (listed before it): exit 3."""


class TreeMissing(Exception):
    """A tree's container (its package, its zip) isn't in the source."""


# ----------------------------------------------------------------------------------------------
# manifest (dev tree)

def sha1_of(p):
    h = hashlib.sha1()
    with open(p, "rb") as f:
        while True:
            b = f.read(CHUNK)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def files_of(root, keep=None):
    """[[path, size, SHA-1]] of the files under root (keep(path) says which; all without it)."""
    out = []
    for p in sorted(root.rglob("*")):
        if p.is_file() and not p.name.endswith(".list.txt"):
            rel = p.relative_to(root).as_posix()
            if keep is None or keep(rel):
                out.append([rel, p.stat().st_size, sha1_of(p)])
    return out


# What a trace's line kinds mean for the manifest (convert_trace\sitecustomize.py): a file opened for
# reading, connected to or ATTACHed as a database, copied, or probed for existence or size is kept.
READ_KINDS = ("open", "sqlite", "copy", "stat")


def load_reads(path):
    """reads.txt (`trace`): the data-relative paths (lower case) the converters read, and the folders
    whose whole contents a copytree took."""
    files, trees = set(), set()
    for line in Path(path).read_text(encoding="utf-8").splitlines():
        kind, _, rel = line.partition("\t")
        if kind in READ_KINDS:
            files.add(rel)
        elif kind == "tree":
            trees.add(rel.rstrip("/") + "/")
    return files, trees


def entry_files(t):
    """A manifest tree's files as (path, size, SHA-1, alternates)."""
    for f in t["files"]:
        yield f[0], f[1], f[2], (f[3] if len(f) > 3 else [])


def names_of(t, rel):
    """A file's manifest path, then the other names another edition holds it under ("renamed")."""
    return [rel] + list(t.get("renamed", {}).get(rel, []))


def find_entry(t, rel, index):
    """(name found, entry) of a manifest file in a lower-case index of a source, by its path or one of
    its other names; (None, None) when it has none of them."""
    for name in names_of(t, rel):
        e = index.get(name.lower())
        if e is not None:
            return name, e
    return None, None


def missing_why(t, rel, why):
    other = t.get("renamed", {}).get(rel)
    return f"{why} (nor as {', '.join(PurePosixPath(o).name for o in other)})" if other else why


def cmd_manifest(args):
    old, old_renamed, old_trees = {}, {}, {}
    if Path(args.out).is_file():
        for t in json.loads(Path(args.out).read_text(encoding="utf-8"))["trees"]:
            old[t["tree"]] = {f[0].lower(): f for f in t["files"]}
            old_renamed[t["tree"]] = {k.lower(): v for k, v in t.get("renamed", {}).items()}
            old_trees[t["tree"]] = t
    only = getattr(args, "only", None)
    reads = load_reads(args.reads) if args.reads else None
    if not args.all and reads is None and not old:
        raise SystemExit(f"no manifest at {args.out} to take the file list from: use --reads or --all")

    def keeper(tree):
        if args.all:
            return None
        if reads is not None:
            files, trees = reads
            return lambda rel: (f"{tree}/{rel}".lower() in files or
                                any(f"{tree}/{rel}".lower().startswith(d) for d in trees))
        return lambda rel: rel.lower() in old.get(tree, {})   # the current manifest's files

    inv = json.loads((ROOT / "content" / "inventory.json").read_text(encoding="utf-8"))
    by_file = {}
    for s in inv["sources"]:
        by_file.setdefault(s.get("file_name", "").lower(), []).append(s["id"])
    same_as = {}
    for s in inv["sources"]:
        if s.get("same_as"):
            same_as.setdefault(s["same_as"], []).append(s["id"])
    fm3_pkgs = json.loads((DATA / "fm3" / "extracted.json").read_text(encoding="utf-8")).get("packages", {})
    trees = []

    def add(tree, kind, ids, root, **extra):
        if only and tree != only:
            # --only: every other tree stays as the manifest has it (not hashed again)
            if tree in old_trees:
                trees.append(old_trees[tree])
            return
        files = files_of(root, keeper(tree))
        for f in files:
            alt = old.get(tree, {}).get(f[0].lower())
            if alt is not None and len(alt) > 3 and alt[3]:
                f.append(alt[3])   # accepted other versions stay
        if not files:
            print(f"  {tree}: nothing read, left out")
            return
        renamed = {f[0]: old_renamed[tree][f[0].lower()] for f in files if f[0].lower() in old_renamed.get(tree, {})}
        if renamed:
            extra["renamed"] = renamed   # other editions' names for files kept stay
        trees.append(dict(tree=tree, kind=kind, sources=ids, files=files, **extra))
        print(f"  {tree}: {len(files)} files, {sum(f[1] for f in files) / 1e6:.0f} MB ({kind}, {', '.join(ids)})")

    add("horizon/disc", "image", ["fh1.disc"], DATA / "horizon" / "disc")
    add("horizon/tu/media", "package-zip", ["fh1.tu1"], DATA / "horizon" / "tu" / "media", zip="media.zip")
    for d in sorted((DATA / "horizon" / "dlc").iterdir()):
        if d.is_dir():
            add(f"horizon/dlc/{d.name}", "package-raw", [f"fh1.dlc.{d.name.lower()}"], d)
    for d in sorted((DATA / "horizon" / "fm4dlc").iterdir()):
        if d.is_dir():
            ids = [s["id"] for s in inv["sources"] if s["game"] == "fm4" and s.get("content_id", "").upper().startswith(d.name.upper())]
            add(f"horizon/fm4dlc/{d.name}", "fm4-pack", ids, d)
    add("research/tu_media", "fm4-update-zip", [], DATA / "research" / "tu_media")
    add("fh2/disc", "image", ["fh2.disc"], DATA / "fh2" / "disc")
    # Forza Horizon 2 Presents Fast & Furious: a download, kept as the game's file tree (no disc image)
    add("fh2ff/disc", "folder", ["fh2ff.disc"], DATA / "fh2ff" / "disc")
    add("fm3/disc1", "image", ["fm3.disc1"], DATA / "fm3" / "disc1")
    add("fm3/disc2", "image", ["fm3.disc2"], DATA / "fm3" / "disc2")
    for d in sorted((DATA / "fm3" / "packs").iterdir()):
        if not d.is_dir():
            continue
        if d.name in FM3_PACK_IDS:
            ids = list(FM3_PACK_IDS[d.name])
        else:
            rec = fm3_pkgs.get(d.name, {})
            pkg = (rec.get("meta") or rec).get("package", "")
            ids = list(by_file.get(pkg.lower(), []))
        if not ids:
            print(f"  fm3/packs/{d.name}: no inventory source, left out")
            continue
        ids += [x for i in list(ids) for x in same_as.get(i, []) if x not in ids]
        add(f"fm3/packs/{d.name}", "fm3-package", ids, d, name=d.name)
    out = Path(args.out)
    doc = json.loads(out.read_text(encoding="utf-8")) if out.is_file() else {}
    doc.update({"about": __doc__.splitlines()[0], "trees": trees})   # the tracks' entries stay
    write_manifest(out, doc)
    print(f"{len(trees)} trees, {sum(len(t['files']) for t in trees)} files, "
          f"{sum(f[1] for t in trees for f in t['files']) / 1e9:.2f} GB -> {out}")
    return 0


def write_manifest(out, doc):
    keys = ["about", "trees", "track_trees", "track_art"]
    doc = {k: doc[k] for k in keys + sorted(set(doc) - set(keys)) if k in doc}
    Path(out).write_text(json.dumps(doc, indent=0) + "\n", encoding="utf-8", newline="\n")


# ----------------------------------------------------------------------------------------------
# the ported FM3 tracks (dev tree): which files fm3env.py build reads

# Other versions of a track file known to build the same (track-manifest adds them as accepted
# alternates): the FM3 Ultimate Collection Disc 2's Road Racing Track Pack carries FM3 title update 4's
# three Rally di Positano camera files in place of the original disc's. fm3env.py
# takes the update's own when the update is there, so either way the built track is the same.
TRACK_ALTERNATES = {
    "fm3/packs/RoadRacingTrackPack": {
        "media/tracks/amalfi/ribbon_04/preracecams.xml": "tracks/Amalfi/Ribbon_04/PreRaceCams.xml",
        "media/tracks/amalfi/ribbon_04/tracksegcams.xml": "tracks/Amalfi/Ribbon_04/TrackSegCams.xml",
        "media/tracks/amalfi/ribbon_10/preracecams.xml": "tracks/Amalfi/Ribbon_10/PreRaceCams.xml",
    },
}
# The edition a track tree is staged from when the player has several: Rally di Positano needs
# title update 4's cameras; setup offers it with the
# update or with the Ultimate Collection's copy of the pack, which carries them. With that copy and the original
# disc both there and no update, the copy is the one staged.
TRACK_PREFER = {"fm3/packs/RoadRacingTrackPack": "fm3.pack.0060.uc"}
TRACK_ALT_SOURCE = ("fm3/update/tu4/disc001/media.zip", "FM3 Ultimate Collection Disc 2's Road Racing Track Pack: "
                    "FM3 title update 4's file")


def track_tree_of(rel, inv):
    """(tree, kind, sources, extra, root) of a data-relative path (lower case) a track build read; None for
    the game itself (data\\extracted\\disc1, a link to the installed game) and the art (track_art)."""
    parts = rel.split("/")
    if parts[:2] == ["extracted", "disc1"] or parts[0] == "art":
        return None

    def real(parent, name):
        return next((d for d in sorted(parent.iterdir()) if d.is_dir() and d.name.lower() == name), None)
    if parts[:2] == ["fm3", "disc1"]:
        return "fm3/disc1", "image", ["fm3.disc1"], {}, DATA / "fm3" / "disc1"
    if parts[:3] == ["fm3", "update", "tu4"]:
        return "fm3/update/tu4", "package-raw", ["fm3.tu4"], {}, DATA / "fm3" / "update" / "tu4"
    if parts[:2] == ["fm3", "packs"] and len(parts) > 3:
        d = real(DATA / "fm3" / "packs", parts[2])
        return f"fm3/packs/{d.name}", "fm3-package", fm3_pack_sources(d.name, inv), {"name": d.name}, d
    if parts[:2] == ["horizon", "fm4dlc"] and len(parts) > 3:
        d = real(DATA / "horizon" / "fm4dlc", parts[2])
        ids = [s["id"] for s in inv["sources"] if s["game"] == "fm4" and s.get("content_id", "").upper().startswith(d.name.upper())]
        return f"horizon/fm4dlc/{d.name}", "fm4-pack", ids, {}, d
    raise SystemExit(f"{rel}: no source for this folder (track_tree_of)")


def fm3_pack_sources(name, inv):
    """The inventory sources of an FM3 package folder (fm3_extract.py's name), its other editions too."""
    if name in FM3_PACK_IDS:
        ids = list(FM3_PACK_IDS[name])
    else:
        rec = json.loads((DATA / "fm3" / "extracted.json").read_text(encoding="utf-8")).get("packages", {}).get(name, {})
        pkg = (rec.get("meta") or rec).get("package", "").lower()
        ids = [s["id"] for s in inv["sources"] if s.get("file_name", "").lower() == pkg and pkg]
    return ids + [s["id"] for s in inv["sources"] if s.get("same_as") in ids and s["id"] not in ids]


# Another FM3 pack that holds a track's files: the FM3 Ultimate Collection Disc 2's Forza Ultimate
# Track Pack (fm3.pack.0045) has every Motorsport Legends file the Sidewinder build and its names read, byte for byte
# (255 files, checked), but its own db patch (4069_merge.slt for 5005_merge.slt: other packs' rows too, the
# same ones for Sidewinder) and string tables (more tracks; the same names for Sidewinder).
# tree: (the other pack's tree, its inventory sources, {path (lower case): the other pack's file name}). The other
# pack's tree is staged only when the first's source isn't there ("instead_of"); its own files (the renamed ones and
# the string tables) are hashed from its extraction (data\fm3\packs\UltimateTrackPack: those files only), the others
# are the first pack's entries.
TRACK_EDITIONS = {
    "fm3/packs/MotorsportLegends": ("fm3/packs/UltimateTrackPack", ["fm3.pack.0045"],
                                    {"media/db/patch/5005_merge.slt": "4069_merge.slt"}),
}


def track_editions(track_trees):
    """track_trees plus, for each tree TRACK_EDITIONS knows, the same files out of the other pack (see there)."""
    out = list(track_trees)
    for t in track_trees:
        if t["tree"] not in TRACK_EDITIONS:
            continue
        other, ids, renames = TRACK_EDITIONS[t["tree"]]
        root = DATA / PurePosixPath(other)
        files = []
        for f in t["files"]:
            rel = f[0]
            if rel.lower() in renames:
                rel = PurePosixPath(rel).with_name(renames[rel.lower()]).as_posix()
            own = rel != f[0] or rel.lower().startswith("media/stringtables/")
            p = root / PurePosixPath(rel)
            if p.is_file():
                files.append([rel, p.stat().st_size, sha1_of(p)])
            elif own:
                raise SystemExit(f"{other}/{rel}: not extracted (the pack's own file)")
            else:
                files.append(list(f[:3]))
        name = other.rsplit("/", 1)[-1]
        out.append(dict(tree=other, kind=t["kind"], sources=ids, track=t["track"], files=files, name=name,
                        instead_of=t["tree"]))
        print(f"  {t['track']}: {other}: {len(files)} files, {sum(f[1] for f in files) / 1e6:.0f} MB "
              f"({t['kind']}, {', '.join(ids)}; instead of {t['tree']})")
    return out


def split_art(track, adir, files):
    """A track's art as setup ships it: "files" as they are (our track maps, drawn from the AI line by
    track_ribbons.py; the track pictures, in-game captures), "patched" the player's repaints of FM3 textures
    (replacements\\_0x*.png: setup ships only their patches, fm3env.py stage-art), "made" the logos the build makes
    from FM3's own logo by the environment's recipe (fm3env.ENVS "logo"). No FM3 pixels ship."""
    sys.path.insert(0, str(ROOT / "scripts" / "tracks"))
    import fm3env
    cfg = fm3env.ENVS[track]
    logos = {fm3env.logo_rel(cfg, f).lower() for f in fm3env.LOGO_FOLDERS} if cfg.get("logo") else set()
    out = {"dir": adir, "files": [], "patched": [], "made": []}
    for rel in files:
        p = PurePosixPath(rel)
        if p.parent.as_posix() == "replacements" and p.name.lower().startswith("_0x"):
            out["patched"].append(rel)
        elif rel.lower() in logos:
            out["made"].append(rel)
        else:
            out["files"].append(rel)
    print(f"  {track}: art {adir}: {len(out['files'])} files ship, {len(out['patched'])} repaints as patches, "
          f"{len(out['made'])} logos made by the build")
    return out


def cmd_track_manifest(args):
    """track_trees / track_art from a trace-tracks run (<trace>\\<env or strings>\\reads.*.txt)."""
    out = Path(args.out)
    doc = json.loads(out.read_text(encoding="utf-8")) if out.is_file() else {"about": __doc__.splitlines()[0], "trees": []}
    old = {(t["tree"], t["track"]): {f[0].lower(): f for f in t["files"]} for t in doc.get("track_trees", [])}
    inv = json.loads((ROOT / "content" / "inventory.json").read_text(encoding="utf-8"))
    root = os.path.normcase(str(DATA)).rstrip("\\/") + os.sep
    trace = Path(args.trace)
    track_trees, track_art = [], {}
    for d in sorted(p for p in trace.iterdir() if p.is_dir()):
        track = d.name
        reads, art = set(), set()
        for log in sorted(d.glob("reads.*.txt")):
            for line in log.read_text(encoding="utf-8").splitlines():
                kind, _, p = line.partition("\t")
                if kind not in READ_KINDS or not p.startswith(root) or not os.path.isfile(p):
                    continue
                rel = p[len(root):].replace(os.sep, "/")
                (art if rel.startswith("art/") else reads).add(rel)
        groups = {}
        for rel in sorted(reads):
            hit = track_tree_of(rel, inv)
            if hit is not None:
                groups.setdefault(hit[0], (hit, set()))[1].add(rel)
        for tree, ((_, kind, ids, extra, troot), rels) in sorted(groups.items()):
            files = files_of(troot, lambda r, tree=tree, rels=rels: f"{tree}/{r}".lower() in rels)
            prev = old.get((tree, track), {})
            alts = TRACK_ALTERNATES.get(tree, {})
            for f in files:
                p = prev.get(f[0].lower())
                kept = list(p[3]) if p is not None and len(p) > 3 else []
                if f[0].lower() in alts:
                    z = FZip(DATA / PurePosixPath(TRACK_ALT_SOURCE[0]))
                    info = next(i for i in z.infos() if i.filename.lower() == alts[f[0].lower()].lower())
                    data = z.read(info)
                    alt = [len(data), hashlib.sha1(data).hexdigest(), TRACK_ALT_SOURCE[1]]
                    if not any(a[:2] == alt[:2] for a in kept) and alt[:2] != f[1:3]:
                        kept.append(alt)
                if kept:
                    f.append(kept)
            if not ids:
                raise SystemExit(f"{tree}: no inventory source")
            track_trees.append(dict(tree=tree, kind=kind, sources=ids, track=track, files=files, **extra))
            print(f"  {track}: {tree}: {len(files)} files, {sum(f[1] for f in files) / 1e6:.0f} MB ({kind}, {', '.join(ids)})")
        if art:
            # the art the build read, without FM3's own textures (originals\_0x*.png, made on the player's PC from
            # their files by fm3env.ensure_originals)
            dirs = {"/".join(r.split("/")[:3]) for r in art}
            if len(dirs) != 1:
                raise SystemExit(f"{track}: art read from {sorted(dirs)}")
            adir = DATA / PurePosixPath(dirs.pop())
            keep = {r for r in art if not (r.split("/")[3] == "originals" and r.rsplit("/", 1)[1].startswith("_0x"))}
            real = [p.relative_to(adir).as_posix() for p in sorted(adir.rglob("*"))
                    if p.is_file() and adir.relative_to(DATA).as_posix().lower() + "/" + p.relative_to(adir).as_posix().lower() in keep]
            track_art[track] = split_art(track, adir.relative_to(DATA).as_posix(), real)
    # FM1's tracks aren't traced here: their entries (fm1env.py manifest) stay
    track_trees += [t for t in doc.get("track_trees", []) if t["tree"].startswith("fm1/")]
    track_art.update({k: v for k, v in doc.get("track_art", {}).items() if v.get("patch_folder")})
    doc["track_trees"] = track_editions(track_trees)
    doc["track_art"] = track_art
    write_manifest(out, doc)
    print(f"{len(track_trees)} track trees, {sum(len(t['files']) for t in track_trees)} files -> {out}")
    return 0


def cmd_trace_tracks(args):
    """Every track of fm3env.ENVS and every scenery pack of fm3cut.ENVS built in the dev tree, and the shared strings
    pack's track names read, with the trace hook; then track-manifest."""
    scratch = Path(args.scratch).resolve()
    if (scratch / "trace").exists():
        raise SystemExit(f"{scratch / 'trace'} is there from an earlier run: use a new scratch folder")
    sys.path.insert(0, str(ROOT / "scripts" / "tracks"))
    import fm3env
    hook = HERE / "convert_trace"

    def run(step, cmd):
        env = dict(os.environ, PYTHONUTF8="1", PYTHONIOENCODING="utf-8", PYTHONDONTWRITEBYTECODE="1",
                   PYTHONPATH=str(hook), FM4_TRACE_ROOT=str(DATA), FM4_TRACE_LOG=str(scratch / "trace" / step))
        env.pop("FM4_DATA", None)
        log = scratch / f"{step}.log"
        log.parent.mkdir(parents=True, exist_ok=True)
        with open(log, "w", encoding="utf-8") as f:
            rc = subprocess.run([sys.executable] + [str(c) for c in cmd], env=env, stdout=f, stderr=subprocess.STDOUT).returncode
        print(f"== {step}: exit {rc} (log {log})", flush=True)
        if rc:
            raise SystemExit(f"{step} failed")
    for e in fm3env.ENVS:
        run(e, [ROOT / "scripts" / "tracks" / "fm3env.py", "build", e, "--out", scratch / "out", "--stage", scratch / "stage" / e])
    # FM3's scenery FM4 cut from a shared track, restored (fm3cut.py): built in the track step too
    import fm3cut
    for e in fm3cut.ENVS:
        run(e, [ROOT / "scripts" / "tracks" / "fm3cut.py", "build", e, "--out", scratch / "cut"])
    # the names: the shared strings pack's track names with every track port installed (hzstrings.extra_tables)
    run("strings", ["-c", "import sys; sys.path.insert(0, sys.argv[1]); import fm3track, hzstrings; "
                          "hzstrings.extra_tables(None, None, {}, fm3track.track_packages())", HERE])
    return cmd_track_manifest(argparse.Namespace(trace=str(scratch / "trace"), out=args.out))


# ----------------------------------------------------------------------------------------------
# prepare (the player's PC)

def long_path(p):
    """Windows: a \\\\?\\ path, so the player's long folder names (the Ultimate Collection disc's is over
    260 characters) open."""
    p = os.path.abspath(str(p))
    if os.name == "nt" and not p.startswith("\\\\?\\"):
        p = "\\\\?\\UNC\\" + p[2:] if p.startswith("\\\\") else "\\\\?\\" + p
    return p


class Prepare:
    def __init__(self, args):
        self.args = args
        self.src = json.loads(Path(args.sources).read_text(encoding="utf-8"))
        self.by_id = {s["id"]: s for s in self.src.get("sources", [])}
        self.manifest = json.loads(Path(args.manifest).read_text(encoding="utf-8"))
        self.stage = Path(args.stage)
        self.data = self.stage / "data"
        self.scratch = self.stage / "scratch"
        self.done = 0
        self.total = 0
        self.images = {}
        self.problems = []   # MISMATCH / MISSING lines
        self.checked = {}    # tree: files checked
        self.bad = {}        # tree: files missing or of another version
        self.editions = {}   # tree: another edition's files made to read like the original's (disc_editions)
        self.listings = load_listings(getattr(args, "listings", None) or LISTINGS)
        # --also-tracks: the cars' files and the tracks' in one staging (merge_tracks); the files only the
        # tracks need are then checked apart from the cars' (track_problems): a fault in one of them leaves
        # the cars' staging as it would have been and the tracks to their own step
        self.car_files = None
        self.car_trees = None
        self.merged = False
        self.track_problems = []

    def progress(self, what):
        if self.args.progress:
            print("@progress " + json.dumps({"step": "prepare", "what": what, "done": self.done, "total": self.total}),
                  flush=True)
        if self.args.stop_file and Path(self.args.stop_file).exists():
            raise Stop()

    def image(self, s):
        key = (s["path"], s.get("member") or "")
        if key not in self.images:
            img = xiso.Image(long_path(s["path"]), s.get("member") or None, progress=False)
            part, entries = None, None
            if self.listings:
                # a known disc (its volume descriptor: root directory and mastering time): its directory
                # listing shipped with setup, so the image is read once, for the files, not first for its
                # directories (in a zipped image, a pass through gigabytes of compressed data)
                part = xiso.find_partition(img)
                entries = self.listings.get(listing_key(part))
                if entries is not None and any(e[2] and part["offset"] + e[1] * xiso.SECTOR + e[2] > img.size
                                               for e in entries):
                    entries = None   # extents past this image's end: not the disc the listing was made from
                if entries is not None:
                    print(f"  {img.name}: a known disc, its directory listing from setup ({len(entries)} entries)",
                          flush=True)
            if entries is None:
                part, entries = xiso.load_tree(img, None)
            self.images[key] = (img, part, {e[0].lower(): e for e in entries})
        return self.images[key]

    def image_package(self, s):
        """(image, partition, entry) of a source that is a package on a disc image."""
        img, part, entries = self.image(s)
        want = s["file_name"].lower()
        hit = next((e for p, e in entries.items() if p.startswith("content/") and p.rsplit("/", 1)[-1] == want), None)
        if hit is None:
            raise TreeMissing(f"{s['id']}: {s['file_name']} is not on {Path(s['path']).name}")
        return img, part, hit

    def package_file(self, s):
        """The STFS package of a source as a file: itself, its zip entry unzipped, or read out of its
        disc image (by its inventory file name under content\\)."""
        if not s.get("member") and not s.get("in_image"):
            return Path(long_path(s["path"]))
        out = self.scratch / "packages" / (s["file_name"] or s["id"])
        if out.is_file():
            return out
        out.parent.mkdir(parents=True, exist_ok=True)
        if s.get("in_image"):
            img, part, hit = self.image_package(s)
            with open(out, "wb") as f:
                for chunk in img.iter_range(part["offset"] + hit[1] * xiso.SECTOR, hit[2]):
                    f.write(chunk)
        else:
            with zipfile.ZipFile(long_path(s["path"])) as z, z.open(s["member"]) as r, open(out, "wb") as f:
                shutil.copyfileobj(r, f, CHUNK)
        return out

    def put(self, tree, f, data=None, src=None):
        """One file staged and checked: its size and SHA-1 against the manifest's (or an accepted other
        version's); a file that matches none is noted, and the staging goes on (every file is checked
        before prepare gives up)."""
        rel, size, sha, alts = f
        dst = self.data / tree / PurePosixPath(rel)
        if self.args.resume and dst.is_file() and dst.stat().st_size == size:
            self.done += size   # --resume: a file staged before (its size right) is kept
            return
        if src is not None and not os.path.isfile(long_path(src)):
            self.missing(tree, f, "not in the installed pack")
            return
        Path(long_path(dst.parent)).mkdir(parents=True, exist_ok=True)  # deep trees: as the file below
        h = hashlib.sha1()
        n = 0
        with open(long_path(dst), "wb") as out:
            for chunk in (data if data is not None else []):
                out.write(chunk)
                h.update(chunk)
                n += len(chunk)
            if src is not None:
                with open(long_path(src), "rb") as r:
                    while True:
                        b = r.read(CHUNK)
                        if not b:
                            break
                        out.write(b)
                        h.update(b)
                        n += len(b)
        if not self.track_only(tree, rel):
            self.checked[tree] = self.checked.get(tree, 0) + 1
        got = h.hexdigest()
        if (n, got) != (size, sha) and not any((n, got) == (a[0], a[1]) for a in alts):
            more = f" (or one of {len(alts)} other known versions)" if alts else ""
            self.problem(tree, f"MISMATCH {tree}/{rel}: {n} bytes, SHA-1 {got}; expected {size} bytes, {sha}{more}",
                         rel)
        elif (n, got) != (size, sha):
            # another edition's file (the FM3 Ultimate Collection's Disc 1): made to read like the original's where
            # it differs in more than its bytes (disc_editions.json), so the converters see what they see from it
            rec = disc_editions.recipe_for(tree, rel, n, got)
            if rec is not None:
                disc_editions.apply(dst, rec)
                self.editions[tree] = self.editions.get(tree, 0) + 1
        self.done += size
        if self.done - getattr(self, "_last", 0) > (64 << 20):
            self._last = self.done
            self.progress(tree)

    def missing(self, tree, f, why):
        """A manifest file the source doesn't have: an empty one (a stray of the dev tree's tools) is
        made empty; anything else is noted."""
        rel, size, sha, _ = f
        if size == 0:
            self.put(tree, f, data=[])
            return
        if not self.track_only(tree, rel):
            self.checked[tree] = self.checked.get(tree, 0) + 1
        self.problem(tree, f"MISSING {tree}/{rel}: {why}", rel)
        self.done += size

    def track_only(self, tree, rel=None):
        """A file (or with rel None, a whole tree) only the tracks need, in a merged staging."""
        if not self.merged:
            return False
        return tree not in self.car_trees if rel is None else (tree, rel.lower()) not in self.car_files

    def problem(self, tree, line, rel=None):
        if self.track_only(tree, rel):
            self.track_problems.append(line)
            print(f"  (a file of the tracks, staged again by their own step) {line}", flush=True)
            return
        self.problems.append(line)
        self.bad[tree] = self.bad.get(tree, 0) + 1
        print(line, flush=True)

    def lookup(self, t, rel, index):
        """A manifest file's entry in a source's lower-case index, by its path or another edition's name
        for it (staged under the manifest's path either way); None when neither is there."""
        name, e = find_entry(t, rel, index)
        if e is not None and name != rel:
            print(f"  {t['tree']}/{rel}: taken from {PurePosixPath(name).name} (another edition's name for it)",
                  flush=True)
        return e

    # one tree per kind
    def tree_image(self, t, s):
        img, part, entries = self.image(s)
        want = []
        for f in entry_files(t):
            e = self.lookup(t, f[0], entries)
            if e is None:
                self.missing(t["tree"], f, missing_why(t, f[0], f"not on {Path(s['path']).name}"))
                continue
            want.append((e[1], e[2], f))
        # the file's own size on this disc: another edition's may differ from the manifest's (the FM3 Ultimate
        # Collection's Disc 1); reading the manifest's size gave a cut-off or overlong file of the right size
        for sector, size, f in sorted(want, key=lambda w: w[0]):
            self.put(t["tree"], f, data=img.iter_range(part["offset"] + sector * xiso.SECTOR, size))

    def tree_package_raw(self, t, s):
        pkg = stfs.Stfs(self.package_file(s))
        idx = {pkg.path_of(i).lower(): i for i, e in enumerate(pkg.entries) if not e["dir"]}
        mains = None
        for f in entry_files(t):
            rel = f[0]
            if rel.lower().startswith("main/"):
                if mains is None:
                    zname = next((p for p in idx if p.startswith("media/dlczips/") and p.endswith("_pri_65.zip")), None)
                    fz = FZip(pkg.open_entry(idx[zname])) if zname is not None else None
                    mains = (fz, {"main/" + i.filename.lower(): i for i in fz.infos()} if fz else {})
                if mains[0] is None:
                    self.missing(t["tree"], f, "the package has no main zip")
                    continue
                info = self.lookup(t, rel, mains[1])
                if info is None:
                    self.missing(t["tree"], f, missing_why(t, rel, "not in the package's main zip"))
                    continue
                self.put(t["tree"], f, data=[mains[0].read(info)])
                continue
            i = self.lookup(t, rel, idx)
            if i is None:
                self.missing(t["tree"], f, missing_why(t, rel, "not in the package"))
                continue
            ent = pkg.entries[i]

            def blocks(ent=ent):
                left = ent["size"]
                for _, data in pkg.iter_file_blocks(ent):
                    yield data[:min(stfs.BLOCK, left)]
                    left -= stfs.BLOCK
            self.put(t["tree"], f, data=blocks())
        pkg.f.close()

    def tree_package_zip(self, t, s):
        pkg = stfs.Stfs(self.package_file(s))
        zname = next((pkg.path_of(i) for i, e in enumerate(pkg.entries)
                      if not e["dir"] and pkg.path_of(i).lower().endswith("/" + t["zip"]) or pkg.path_of(i).lower() == t["zip"]), None)
        if zname is None:
            pkg.f.close()
            raise TreeMissing(f"no {t['zip']} in the package")
        i = next(i for i in range(len(pkg.entries)) if pkg.path_of(i) == zname)
        self.zip_tree(t, FZip(pkg.open_entry(i)))
        pkg.f.close()

    def zip_tree(self, t, fz):
        infos = {i.filename.lower(): i for i in fz.infos()}
        for f in entry_files(t):
            info = self.lookup(t, f[0], infos)
            if info is None:
                self.missing(t["tree"], f, missing_why(t, f[0], "not in the zip"))
                continue
            self.put(t["tree"], f, data=[fz.read(info)])

    def installed_pack(self, t):
        """The installed FM4 pack of an fm4-pack tree (horizon/fm4dlc/<first 8 digits of its content id>):
        its folder in the content store (setup installs the found packs before converting), or None."""
        store = Path(self.src["content_store"]) / "00000002"
        want = t["tree"].rsplit("/", 1)[-1].upper()
        if not store.is_dir():
            return None
        # FM4's own package only: a third-party folder whose name starts with the same digits is never read
        return next((d for d in sorted(store.iterdir()) if d.is_dir() and d.name.upper().startswith(want)
                     and store_packs.is_fm4(d.name)), None)

    def tree_fm4_pack(self, t, folder):
        mains = None
        for f in entry_files(t):
            rel = f[0]
            if rel.lower().startswith("main/"):
                if mains is None:
                    z = next(iter(sorted((folder / "Media" / "DLCZips").glob("*_pri_65.zip"))), None)
                    fz = FZip(z) if z is not None else None
                    mains = (fz, {i.filename.lower(): i for i in fz.infos()} if fz else {})
                if mains[0] is None:
                    self.missing(t["tree"], f, "the pack has no main zip")
                    continue
                info = mains[1].get(rel[5:].lower())
                if info is None:
                    self.missing(t["tree"], f, "not in the pack's main zip")
                    continue
                self.put(t["tree"], f, data=[mains[0].read(info)])
            else:
                self.put(t["tree"], f, src=folder / PurePosixPath(rel))
        return True

    def tree_folder(self, t, s):
        """A game kept as its own file tree (Forza Horizon 2 Presents Fast & Furious: default.xex and
        media\\, as downloaded): the source's path is that folder; names matched without regard to case."""
        root = Path(long_path(s["path"]))
        if not root.is_dir():
            raise TreeMissing(f"{s['path']} is not a folder")
        index = {}
        for d, _, names in os.walk(root):
            for n in names:
                p = Path(d) / n
                index[p.relative_to(root).as_posix().lower()] = p
        for f in entry_files(t):
            hit = self.lookup(t, f[0], index)
            if hit is None:
                self.missing(t["tree"], f, missing_why(t, f[0], f"not in {s['path']}"))
                continue
            self.put(t["tree"], f, src=hit)

    def tree_fm3_package(self, t, s):
        import fm3_extract
        view = fm3_extract.PackageView(t["name"], self.package_file(s), self.scratch / "fm3")
        for f in entry_files(t):
            v = self.lookup(t, f[0], view.files)
            if v is None:
                self.missing(t["tree"], f, missing_why(t, f[0], f"not in the package {s['id']}"))
                continue
            _, kind, a, b = v
            if kind == "zip":
                fz = FZip(a)   # Forza zips: stored or LZX
                self.put(t["tree"], f, data=[fz.read(b)])
                fz.close()
            else:
                self.put(t["tree"], f, src=a)

    def track_trees(self):
        """The car manifest's FM4 update trees (the shared strings pack's makes read them, as --strings-only
        stages them) and the track_trees of the tracks asked for and of "strings" (their names), one entry
        per tree (files used by several tracks once)."""
        want = set(self.tracks) | {"strings"}
        unknown = set(self.tracks) - {t["track"] for t in self.manifest.get("track_trees", [])}
        if unknown:
            raise SystemExit(f"not in the manifest's tracks: {', '.join(sorted(unknown))}")
        out = [t for t in self.manifest["trees"] if t["kind"] == "fm4-update-zip"]
        merged = {}
        for t in self.manifest.get("track_trees", []):
            if t["track"] not in want:
                continue
            m = merged.setdefault(t["tree"], dict(t, files=[], renamed={}, _seen=set()))
            for f in t["files"]:
                if f[0].lower() not in m["_seen"]:
                    m["_seen"].add(f[0].lower())
                    m["files"].append(f)
            m["renamed"].update(t.get("renamed", {}))
        for m in merged.values():
            del m["_seen"]
            out.append(m)
        return out

    def select(self, pool, tracks):
        """(tree, source) of each tree of the pool whose source is there."""
        trees = []
        # another pack's copy of a tree (TRACK_EDITIONS) only when the tree's own source isn't there
        have = {t["tree"] for t in pool if any(i in self.by_id for i in t.get("sources", []))}
        for t in pool:
            if t.get("instead_of") in have:
                continue
            if t["kind"] == "fm4-update-zip":
                media = Path(self.src["fm4_update"]) / "media.zip"
                if media.is_file():
                    trees.append((t, {"id": "fm4.update", "path": str(media)}))
                continue
            if t["kind"] == "fm4-pack":
                if self.args.strings_only:
                    continue   # the strings pack reads the installed packs where they are (--fm4-store)
                folder = self.installed_pack(t)
                if folder is not None:
                    trees.append((t, folder))
                continue
            ids = list(t["sources"])
            if tracks and TRACK_PREFER.get(t["tree"]) in ids:
                ids.insert(0, ids.pop(ids.index(TRACK_PREFER[t["tree"]])))
            s = next((self.by_id[i] for i in ids if i in self.by_id), None)
            if s is not None:
                trees.append((t, s))
        return trees

    def track_ports_installed(self):
        """A ported track's package is in the content store (sources.json's content_store)."""
        store = Path(self.src.get("content_store") or "") / "00000002"
        if not self.src.get("content_store") or not store.is_dir():
            return False
        import fm3track   # its names only; FM4_DATA is the stage's, as for the converters
        return any((store / p).is_dir() for p in fm3track.track_packages())

    def merge_tracks(self, trees, keys):
        """--also-tracks: the tracks' trees (as `prepare --tracks` picks them) added to the cars' staging, so a
        disc image is read once for both. A tree from the same source gains the files only the tracks
        read; one from another source (Rally di Positano's pack from the Ultimate Collection) is staged
        beside it. Where a file the cars read would come out different for the tracks, nothing is merged:
        the cars' staging stays as it was and the tracks keep their own step."""
        def sid(s):
            return s["id"] if isinstance(s, dict) else str(s)
        try:
            self.tracks = keys
            extra = self.select(self.track_trees(), True)
        except SystemExit as e:
            self.tracks = []
            print(f"  the tracks' files are left to their own step: {e}", flush=True)
            return trees
        car_files = {}
        for t, s in trees:
            for f in t["files"]:
                car_files[(t["tree"], f[0].lower())] = (f[1], f[2], sid(s))
        for t, s in extra:
            for f in t["files"]:
                c = car_files.get((t["tree"], f[0].lower()))
                if c is not None and c != (f[1], f[2], sid(s)):
                    self.tracks = []
                    print(f"  the tracks' files are left to their own step: {t['tree']}/{f[0]} is another file "
                          f"for them", flush=True)
                    return trees
        out = [(dict(t, files=list(t["files"]), renamed=dict(t.get("renamed", {})), _car_n=len(t["files"])), s)
               for t, s in trees]
        jobs = {(t["tree"], sid(s)): t for t, s in out}
        added = 0
        for t, s in extra:
            new, seen = [], set()
            for f in t["files"]:
                k = (t["tree"], f[0].lower())
                if k not in car_files and k not in seen:
                    seen.add(k)
                    new.append(f)
            job = jobs.get((t["tree"], sid(s)))
            if job is not None:
                have = {f[0].lower() for f in job["files"]}
                new = [f for f in new if f[0].lower() not in have]
                job["files"] += new
                job["renamed"].update(t.get("renamed", {}))
            elif new:
                job = dict(t, files=new, renamed=dict(t.get("renamed", {})), _track_only=True)
                out.append((job, s))
                jobs[(t["tree"], sid(s))] = job
            added += len(new)
        self.car_files = set(car_files)
        self.car_trees = {t["tree"] for t, _ in trees}
        self.merged = True
        print(f"  the tracks' files ({', '.join(keys) or 'their names only'}) staged with the cars': {added} more files",
              flush=True)
        return out

    def extract_packages(self, trees):
        """The packages read out of disc images, before the trees: per image in disc order (a zipped image is
        a forward stream, and a package behind its position would decompress the image again from its
        start)."""
        todo = {}
        for t, s in trees:
            if isinstance(s, dict) and s.get("in_image") and t["kind"] in ("package-raw", "package-zip", "fm3-package"):
                todo.setdefault(s.get("file_name") or s["id"], s)
        order = []
        for s in todo.values():
            try:
                img, part, hit = self.image_package(s)
            except TreeMissing:
                continue   # its trees say so, one line each
            order.append((id(img), hit[1], s))
        for _, _, s in sorted(order, key=lambda o: (o[0], o[1])):
            self.progress("packages")
            self.package_file(s)

    def run(self):
        self.tracks = [x for x in (self.args.tracks or "").split(",") if x]
        pool = self.track_trees() if self.tracks else self.manifest["trees"]
        trees = self.select(pool, bool(self.tracks))
        also = [x for x in (getattr(self.args, "also_tracks", None) or "").split(",") if x]
        if not self.tracks and not self.args.strings_only and (also or self.track_ports_installed()):
            # with no tracks as well, the "strings" track trees alone (about 14 MB) when a track port is installed:
            # the shared strings pack the cars' build makes keeps its names (a car run with FM3's disc but not
            # Sidewinder's pack lost them)
            trees = self.merge_tracks(trees, also)
        self.total = sum(f[1] for t, _ in trees for f in t["files"])
        self.progress("starting")
        try:
            self.extract_packages(trees)
            for t, s in trees:
                self.progress(t["tree"])
                k = t["kind"]
                try:
                    if k == "image" and os.path.isdir(long_path(s["path"])):
                        self.tree_folder(t, s)   # an extracted disc (FM1's, found by its .xbe)
                    elif k == "image":
                        self.tree_image(t, s)
                    elif k == "package-raw":
                        self.tree_package_raw(t, s)
                    elif k == "package-zip":
                        self.tree_package_zip(t, s)
                    elif k == "fm4-pack":
                        self.tree_fm4_pack(t, s)
                    elif k == "fm4-update-zip":
                        self.zip_tree(t, FZip(Path(long_path(s["path"]))))
                    elif k == "fm3-package":
                        self.tree_fm3_package(t, s)
                    elif k == "folder":
                        self.tree_folder(t, s)
                except TreeMissing as e:
                    # the whole tree: one line for it, its files counted
                    self.done += sum(f[1] for f in t["files"])
                    if t.get("_track_only"):
                        self.track_problems.append(f"MISSING {t['tree']}: {e}")
                        print(f"  (the tracks' files, staged again by their own step) MISSING {t['tree']}: {e}",
                              flush=True)
                        continue
                    n = t.get("_car_n", len(t["files"]))
                    self.checked[t["tree"]] = self.checked.get(t["tree"], 0) + n
                    self.problem(t["tree"], f"MISSING {t['tree']}: {e} ({n} files)")
                    self.bad[t["tree"]] += n - 1
        finally:
            for img, _, _ in self.images.values():
                # how the disc images were read: a rewind decompresses a zipped image again from its start
                if img.zip:
                    print(f"  {img.name}: {img.bytes_read / 2**30:.2f} GiB read, {img.rewinds} rewinds", flush=True)
                img.close()
        if self.problems:
            shutil.rmtree(self.scratch, ignore_errors=True)
            # after the list, one line per tree with a fault, then the summary (setup's Details shows the
            # log's last lines; the whole log keeps every line)
            for tree in sorted(self.bad):
                print(f"  {tree}: {self.bad[tree]} of {self.checked.get(tree, 0)} files missing or another version")
            raise Mismatch(f"{sum(self.bad.values())} of {sum(self.checked.values())} files the converters read are "
                           f"missing or another version (another edition or dump, or a damaged copy): nothing was "
                           f"converted")
        for tree, n in sorted(self.editions.items()):
            print(f"  {tree}: {n} files of another edition made to read like the original's (disc_editions.json)",
                  flush=True)
        self.link_game()
        self.bundle()
        if self.merged:
            try:
                self.bundle_tracks()
            except SystemExit as e:
                self.track_problems.append(str(e))
                print(f"  the tracks' art is left to their own step: {e}", flush=True)
            if self.track_problems:
                print(f"  {len(self.track_problems)} of the tracks' files missing or another version: the tracks' "
                      f"own step stages them again and reports them", flush=True)
            elif self.tracks:
                # setup's track step finds the tracks staged here and skips its own staging
                (self.stage / TRACKS_STAGED).write_text(json.dumps({"tracks": self.tracks}), encoding="utf-8")
        else:
            self.bundle_tracks()
        shutil.rmtree(self.scratch, ignore_errors=True)
        self.progress("done")

    def bundle_tracks(self):
        """The tracks' art that ships with setup (track_art: our track maps and track pictures as they are, the
        player's repaints as patches) into data\\art\\fm3tracks\\<env>\\, where fm3env.py reads it
        (art_dir under FM4_DATA) and makes the repaints and logos from the player's FM3 files (ensure_art)."""
        b = Path(self.args.bundle) if self.args.bundle else None
        for track in self.tracks:
            art = self.manifest.get("track_art", {}).get(track)
            if not art:
                continue   # a track with no art of its own (Le Mans Bugatti: FM4's Le Mans pictures)
            missing = []
            rels = list(art["files"])
            pdir = b / "data" / PurePosixPath(art["dir"]) / "patches" if b else None
            if art.get("patched") or art.get("patch_folder"):
                rels.append("patches/patches.json")
            if pdir is not None and pdir.is_dir():
                rels += [f"patches/{p.name}" for p in sorted(pdir.iterdir()) if p.is_file() and p.name != "patches.json"]
            for rel in rels:
                src = b / "data" / PurePosixPath(art["dir"]) / PurePosixPath(rel) if b else None
                if src is None or not src.is_file():
                    missing.append(rel)
                    continue
                dst = self.data / PurePosixPath(art["dir"]) / PurePosixPath(rel)
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(src, dst)
            if missing:
                # setup's own files: a fault of ours, not the player's
                raise SystemExit(f"{track}: {len(missing)} of setup's art files missing, e.g. {missing[0]}")

    def link_game(self):
        """data\\extracted\\disc1: the installed game (its files are what the converters read of FM4)."""
        link = self.data / "extracted" / "disc1"
        link.parent.mkdir(parents=True, exist_ok=True)
        if link.exists() or link.is_symlink():
            return
        target = os.path.abspath(self.src["fm4_game"])
        if os.name == "nt":
            import _winapi
            _winapi.CreateJunction(target, str(link))   # no rights needed, unlike a symbolic link
        else:
            os.symlink(target, link, target_is_directory=True)

    def bundle(self):
        """The files that ship with setup: car-select pictures into the converters' --out folders, maker
        logos, FM4's material names and the index of FM4's pack cars (fm4packs.py) into data\\."""
        b = Path(self.args.bundle) if self.args.bundle else None
        if not b or not b.is_dir():
            return
        out = self.stage / "out"
        for d in sorted((b / "art").glob("*")):
            dst = out / d.name / "art"
            dst.mkdir(parents=True, exist_ok=True)
            for p in d.glob("*.png"):
                shutil.copyfile(p, dst / p.name)
        for rel in ("mods/makes", "horizon/fm4_material_names.txt", "horizon/fm4packs.json"):
            src = b / "data" / PurePosixPath(rel)
            dst = self.data / PurePosixPath(rel)
            if src.is_dir():
                shutil.copytree(src, dst, dirs_exist_ok=True)
            elif src.is_file():
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(src, dst)


def cmd_listings(args):
    """(dev tree) the directory listings of disc images into the listings file, with the discs already there
    kept (a disc listed again replaces its entry)."""
    out = Path(args.out)
    doc = json.loads(out.read_text(encoding="utf-8")) if out.is_file() else {}
    discs = ({listing_key(d["partition"]): d for d in doc.get("discs", [])}
             if doc.get("version") == LISTINGS_VERSION else {})
    for spec in args.images:
        name, _, rest = spec.partition("=")
        path, _, member = rest.partition("::")
        if not name or not path:
            raise SystemExit(f"{spec}: expected <name>=<image>[::<zip member>]")
        img = xiso.Image(long_path(path), member or None, progress=True)
        part, entries = xiso.read_tree(img)
        img.close()
        part = {k: part[k] for k in ("kind", "root_sector", "root_size", "filetime")}
        discs[listing_key(part)] = {"name": name, "image_size": img.size, "partition": part, "entries": entries}
        print(f"  {name}: {len(entries)} entries ({part['kind']}, {img.size / 2**30:.2f} GiB)")
    # one entry per line: small diffs when a disc is added
    lines = ["{", f'"version": {LISTINGS_VERSION},',

             '"about": ' + json.dumps("The directory trees of known disc images (convert_sources.py listings): "
                                      "names, sectors and sizes only, so setup reads a known disc "
                                      "once, for its files.") + ",",
             '"discs": [']
    ds = sorted(discs.values(), key=lambda d: d["name"].lower())
    for i, d in enumerate(ds):
        head = {k: d[k] for k in ("name", "image_size", "partition")}
        lines.append(json.dumps(head)[:-1] + ', "entries": [')
        lines += [json.dumps(e) + ("," if j + 1 < len(d["entries"]) else "") for j, e in enumerate(d["entries"])]
        lines.append("]}" + ("," if i + 1 < len(ds) else ""))
    lines += ["]", "}"]
    out.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    print(f"{len(ds)} discs, {sum(len(d['entries']) for d in ds)} entries -> {out}")
    return 0


def cmd_prepare(args):
    try:
        Prepare(args).run()
    except Stop:
        print("stopped (stop file)")
        return 2
    except Mismatch as e:
        print(str(e), flush=True)
        return 3
    return 0


# ----------------------------------------------------------------------------------------------
# trace (dev tree): which files the converters read

def cmd_trace(args):
    scratch = Path(args.scratch).resolve()
    stage, strings = scratch / "stage", scratch / "strings"
    for d in (stage, strings, scratch / "user", scratch / "user_strings", scratch / "trace"):
        if d.exists():
            raise SystemExit(f"{d} is there from an earlier run: use a new scratch folder")
    scratch.mkdir(parents=True, exist_ok=True)
    src = json.loads(Path(args.sources).read_text(encoding="utf-8"))
    store = Path(src["content_store"]) / "00000002"
    manifest = Path(args.manifest) if args.manifest else scratch / "manifest_all.json"
    if not args.manifest:
        print(f"== every file of the trees -> {manifest}", flush=True)
        cmd_manifest(argparse.Namespace(out=str(manifest), reads=None, all=True))
    reg = json.loads(REGISTRY.read_text(encoding="utf-8"))
    cars = [c["media"] for c in reg["cars"]]
    py = sys.executable
    hook = HERE / "convert_trace"

    def run(step, cmd, data, cwd):
        env = dict(os.environ, FM4_DATA=str(data), PYTHONUTF8="1", PYTHONIOENCODING="utf-8",
                   PYTHONDONTWRITEBYTECODE="1", PYTHONUNBUFFERED="1")
        if not args.no_trace and not step.startswith("prepare"):   # prepare reads what it stages
            env["PYTHONPATH"] = str(hook) + (os.pathsep + env["PYTHONPATH"] if env.get("PYTHONPATH") else "")
            env["FM4_TRACE_ROOT"] = str(data)
            env["FM4_TRACE_LOG"] = str(scratch / "trace" / step)
        else:
            env.pop("FM4_TRACE_ROOT", None)
        log = scratch / f"{step}.log"
        print(f"== {step}: {' '.join(str(c) for c in cmd[1:4])} ... (log {log})", flush=True)
        with open(log, "w", encoding="utf-8") as f:
            rc = subprocess.run([str(c) for c in cmd], env=env, cwd=str(cwd), stdout=f, stderr=subprocess.STDOUT).returncode
        print(f"   {step}: exit {rc}", flush=True)
        return rc

    # 1. as RunConversion: prepare, build, install
    stage.mkdir()
    if run("prepare", [py, HERE / "convert_sources.py", "prepare", args.sources, stage, "--bundle", args.bundle,
                       "--manifest", manifest], stage / "data", stage):
        raise SystemExit("prepare failed")
    if run("build", [py, HERE / "hzbatch.py", "build", "--out", stage / "out", "--fm4-store", store,
                     "--names-cache", scratch / "names.json"], stage / "data", stage):
        print("   (some cars failed: see the log)")
    run("install", [py, HERE / "hzbatch.py", "install", scratch / "user", "--out", stage / "out", "--only"] + cars,
        stage / "data", stage)
    # 2. as RunNamesRefresh: no donor game, the strings pack from the names cache
    strings.mkdir()
    (scratch / "sources_strings.json").write_text(json.dumps(
        {k: src[k] for k in ("fm4_game", "fm4_update", "content_store")} | {"sources": [], "cars": []}),
        encoding="utf-8")
    if run("prepare_strings", [py, HERE / "convert_sources.py", "prepare", scratch / "sources_strings.json", strings,
                               "--bundle", args.bundle, "--manifest", manifest, "--strings-only"],
           strings / "data", strings):
        raise SystemExit("prepare --strings-only failed")
    run("strings", [py, HERE / "hzbatch.py", "strings", "--out", strings / "out", "--fm4-store", store,
                    "--names-cache", scratch / "names.json", "--install", scratch / "user_strings"],
        strings / "data", strings)
    if args.no_trace:
        return 0
    # the paths, relative to each staging's data\ folder
    lines = set()
    for step, data in (("build", stage / "data"), ("install", stage / "data"), ("strings", strings / "data")):
        root = os.path.normcase(str(data)).rstrip("\\/") + os.sep
        for log in sorted((scratch / "trace" / step).glob("reads.*.txt")):
            for line in log.read_text(encoding="utf-8").splitlines():
                kind, _, p = line.partition("\t")
                if p.startswith(root):
                    lines.add(f"{kind}\t{p[len(root):].replace(os.sep, '/')}")
    out = scratch / "reads.txt"
    out.write_text("".join(f"{x}\n" for x in sorted(lines, key=lambda x: (x.split("\t")[1], x))), encoding="utf-8")
    print(f"{len(lines)} lines -> {out}; next: convert_sources.py manifest --reads {out}")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    m = sub.add_parser("manifest")
    m.add_argument("--out", default=str(MANIFEST))
    g = m.add_mutually_exclusive_group()
    g.add_argument("--reads", help="reads.txt of a trace: only the files it saw read")
    g.add_argument("--all", action="store_true", help="every file of the trees")
    m.add_argument("--only", metavar="TREE", help="(re)make this tree alone (e.g. fh2ff/disc, a new source); the "
                                                  "manifest's other trees stay as they are")
    t = sub.add_parser("trace")
    t.add_argument("sources")
    t.add_argument("scratch")
    t.add_argument("--bundle", required=True)
    t.add_argument("--manifest", help="stage this manifest's files (default: every file of the trees)")
    t.add_argument("--no-trace", action="store_true")
    p = sub.add_parser("prepare")
    p.add_argument("sources")
    p.add_argument("stage")
    p.add_argument("--manifest", default=str(MANIFEST))
    p.add_argument("--bundle")
    p.add_argument("--progress", action="store_true")
    p.add_argument("--stop-file")
    p.add_argument("--resume", action="store_true", help="keep files staged before (checked by size only)")
    p.add_argument("--strings-only", action="store_true",
                   help="only what rebuilding the shared strings pack needs (hzbatch.py strings): FM4's update "
                        "files, the link to the game, the bundle")
    p.add_argument("--tracks", help="the ported FM3 tracks to build (fm3env.py keys, comma-separated): their "
                                    "files instead of the cars'")
    p.add_argument("--also-tracks", help="the cars' files and these tracks' in one staging (a disc read once); "
                                         "<stage>\\" + TRACKS_STAGED + " says the tracks' files are all there")
    p.add_argument("--listings", help=f"the known discs' directory listings (default {LISTINGS.name}; a missing "
                                      f"file: every disc's directories read from the disc)")
    t = sub.add_parser("listings")
    t.add_argument("images", nargs="+", help="<name>=<image>[::<zip member>]")
    t.add_argument("--out", default=str(LISTINGS))
    t = sub.add_parser("trace-tracks")
    t.add_argument("scratch")
    t.add_argument("--out", default=str(MANIFEST))
    t = sub.add_parser("track-manifest")
    t.add_argument("--trace", required=True)
    t.add_argument("--out", default=str(MANIFEST))
    args = ap.parse_args()
    return {"manifest": cmd_manifest, "prepare": cmd_prepare, "trace": cmd_trace, "trace-tracks": cmd_trace_tracks,
            "track-manifest": cmd_track_manifest, "listings": cmd_listings}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
