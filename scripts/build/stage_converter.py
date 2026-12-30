#!/usr/bin/env python3
"""Puts the car converter next to FM4ever-Setup.exe (the build runs it after linking setup):

    python scripts\\build\\stage_converter.py <folder of FM4ever-Setup.exe> [--native <fm4native library>] [--no-python]
                                 [--jobs N]
    python scripts\\build\\stage_converter.py --leak-check <staged convert folder>
                                 only the check every staging ends with: no unreleased content (PRIVATE_DIRS) in it

  --jobs N: worker processes for staging the scripts' texts (stage_texts; default one per core the memory allows)

  --no-python: without python\\ (the Linux package brings its own Python: scripts\\build\\linux\\stage_linux_setup.py);
               the scripts are precompiled by this Python instead, which must be the same version (3.13)

  <folder>\\python\\           the Windows embeddable Python (Tools\\python-embed, bootstrap\\toolchain.json)
  <folder>\\convert\\scripts\\data\\   the converter scripts (stdlib-only) and their registries
                                (stage_texts, STAGE_CACHE), and
                                prompt_pictures.py (the loading screen's controller pictures);
                                with --native, the C library fzip.py and model3car.py load (setup\\native\\:
                                the LZX decoder, and the arcade cars' inner loops; the build
                                passes it; without it the scripts run their Python, slower)
  <folder>\\convert\\scripts\\**\\__pycache__\\   the scripts precompiled by the embedded Python (COMPILE: hash-
                                checked .pyc, the same bytes on every build)
                                fm23car.py and its modules (Forza Motorsport (2023)'s car packs, read from the
                                player's own install; newer_cars.json, the packs and their cars)
                                make_texts.txt: the new makes' names and texts (hzmakes.py)
  <folder>\\convert\\bundle\\art\\<MediaName>\\Thumbnail_<id>.png   the car-select pictures the dev build
                                rendered, the arcade cars' too, and
                                the newer Forza cars' in a pack
  <folder>\\convert\\bundle\\data\\mods\\makes\\...   the maker logos; \\horizon\\fm4_material_names.txt and
                                \\horizon\\fm4packs.json (the index of FM4's pack cars: cockpit head flags)
  <folder>\\convert\\scripts\\tracks\\, \\homespace\\   the ported FM3 tracks' builder (fm3env.py)
  <folder>\\python\\numpy, \\PIL   the libraries it needs (from Tools\\py)
  <folder>\\convert\\bundle\\data\\art\\fm3tracks\\<env>\\...   the tracks' art that ships (convert_manifest.json
                                "track_art": our track maps and track pictures as they are; the player's
                                repaints of FM3 textures only as patches, \\patches\\, made here from
                                data\\art\\fm3tracks\\<env>\\replacements by `fm3env.py stage-art`, so a new
                                repaint needs only a restage; no FM3 pixels)
  <folder>\\convert\\bundle\\data\\art\\fm1tracks\\<env>\\...   the same for FM1's tracks ("patch_folder"): the
                                track picture, and data\\art\\fm1tracks\\<env>\\patches copied as it is (36 MB, made
                                by `fm1env.py stage-art`, which takes minutes and needs FM1's disc; none of FM1's
                                pixels; of the FM4 / Xbox 360 logo boards only the player's margins, seams and paint,
                                no logo)

  <folder>\\convert\\bundle\\data\\mods\\homespaces\\kit\\<key>\\   a released homespace's kit (The Photo Studio:
                                made by a development tool; our own pieces and ranges of the player's Disc 1,
                                put together by setup's homespace step); a room not released ships neither its kit nor
                                its entry in homespaces.json

Only what changed is copied. Missing pieces (no Tools\\python-embed, no data\\ on a fresh clone) are
named and skipped: setup then says the conversion isn't available. Stdlib only.
"""
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = ("hzbatch.py", "hzcar.py", "hzcar_db.py", "fm3conv.py", "fm3carbin.py", "carbin.py", "hzstrings.py",
           "hzdash.py", "fsb3to4.py", "fm3_cars.py", "fm4packs.py", "hzmakes.py", "make_texts.txt", "hzmodelfix.py",
           "fzip.py",
           "xds.py", "stfs.py", "strtable.py", "fm3track.py", "homespace.py", "xiso.py", "fm3_extract.py",
           "model3car.py",   # hzcar.drawn_thumbnail: the picture of a port whose donor has none;
                             # the arcade cars from the player's own ROMs (setup's arcade folder)
           "model2car.py", "arcade_cars.json",   # Daytona USA's reader; the arcade cars' registry (and names)
           "carcut.py",      # registry model_cut: the Boxster's top taken off on every conversion
           "kitfix.py",      # registry kit_fixes: kit parts on the wrong texel, a removable bumper's shade
           "small_rim_depth.json",   # hzmodelfix.depth_factors: shop rims flush on the small-rim ports
           "car_native.py",  # the Horizon-family and FM3 converters' C in fm4native (setup\native\fm4cars.c)
           "dentsynth.py",   # registry dents: the ports' dent words (hzcar.py, fm23car.py and car_native.py import it)
           "convert_sources.py", "prompt_pictures.py", "horizon_ports.json", "homespaces.json", "frozen_figures.json",
           "convert_manifest.json",
           "pack_install.py",   # every installer's replace: the installed pack stays until the new copy is in
           "store_packs.py",    # which packages in the content store are FM4's and FM4ever's: the builders read only those
           "fm4reads.py",       # which FM4 files a conversion reads, for Setup's check after a failure (fzip.py loads it)
           "disc_listings.json",   # the known disc images' directory listings (convert_sources.py)
           # another edition's files made to read like the original's (the FM3 Ultimate Collection's Disc 1)
           "disc_editions.py", "disc_editions.json",
           "fm4track.py",   # the ported tracks' builder (below) uses it
           "fm1anim.py", "fm1pvs.py", "fm1track.py",   # FM1's Tokyo Circuit's builder (tracks/fm1env.py) uses them
           "jobcount.py",   # the job-count rule: fm1env.py's road bake (Tokyo), fm23sound.py, carscene.py check
           "track_native.py",   # the track builders' C in fm4native (setup\native\fm4track.c)
           # the newer Forza games' cars (Forza Motorsport (2023)'s car packs, from the player's own install), and the
           # modules fm23car.py imports (a static scan); their C in fm4native (setup\native\fm4newer.c)
           "fm23car.py", "newer_cars.json", "newer_registry.py", "fm23rig.py", "grannyfile.py", "modelbin.py", "bcn.py",
           "xamldash.py", "anark.py", "fm4upgrades.py", "newer_native.py",
           # FM7's car files read as FM2023's (fm23car.py imports it at the top, so the staged converter needs it)
           "fm7src.py",
           # FM2023's own engine sounds (fm23car.py imports it in its sound step); their C in fm4native
           # (setup\native\fm4sound.c, libvorbis)
           "fm23sound.py", "sound_native.py",
           # a port's kits decided from its source's own kit table (fm23car.py imports them for a car with
           # registry kits_from_table)
           "carscene.py", "kitplan.py",
           # registry flag livery-masks: livery masks made from a port's own body (hzcar.py imports it); its C in
           # fm4native (setup\native\fm4livery.c)
           "liverymask.py",
           # the make logos without their white card in the shared strings pack (hzstrings.py imports it); its C in
           # fm4native (setup\native\fm4logos.c)
           "makelogos.py",
           # the career races' extra AI opponents from the installed cars (hzbatch.py install / strings run it);
           # its C in fm4native (setup\native\fm4fields.c)
           "event_fields.py")
# Never staged: the cars of a pack not out yet (newer_registry.py), and a development-only converter step
# (hzcar.lamp_step, off unless FM4EVER_UNRELEASED=1); a copy an earlier staging left is removed, with its compiled file
UNSTAGED = ("newer_cars_unreleased.json", "carlamps.py",
            # the development-only cars (newer_registry.py: never shipped)
            "newer_cars_dev.json",
            # the makes of cars not released yet (hzmakes.py PRIVATE): their names, texts and logos never staged
            "makes_unreleased.json",
            # the ports' paint names made at install (fm23car.py / hzbatch.py run it when it is there):
            # held back with the rest of the paint names until they ship (1.0.0), then moved to SCRIPTS
            "paint_words.py")
assert not set(UNSTAGED) & set(SCRIPTS)
# The ported FM3 tracks' builder: scripts\tracks\fm3env.py and the modules it imports (a
# static scan of its imports), in the same folders under convert\scripts.
TRACK_SCRIPTS = ("tracks/fm3env.py", "tracks/rmb_convert.py", "tracks/track_mesh.py", "tracks/track_models.py",
                 "tracks/fm3cut.py",   # FM3's scenery FM4 cut from Montserrat, restored (the same modules)
                 # FM1's Tokyo Circuit (its other modules are in SCRIPTS and here), its pit lane, its maps' drawing
                 "tracks/fm1env.py", "tracks/fm1_tokyo_pit.json", "art/track_ribbons.py", "art/sign_patch.py", "art/logo_board.py",
                 "homespace/homespace_floor.py", "homespace/panorama.py",
                 # the repaints' patches and the logos, made on the player's PC (fm3env.ensure_art)
                 "art/track_art_patch.py", "art/unmatte_logo.py")
# Never staged either: the config of tracks not released yet (fm1env.py merges their entries in when the folder is
# there). The staging fails when the folder, or a word its modules list in LEAK_WORDS, reaches the staged tree
# (leak_check)
PRIVATE_DIRS = ("tracks/fm1_private",)
assert not any(p.startswith(d + "/") for p in TRACK_SCRIPTS for d in PRIVATE_DIRS)
# files a private word may appear in: the known disc images' whole directory listings (every folder of a disc)
LEAK_ALLOWED = ("disc_listings.json",)
LEAK_SUFFIXES = (".py", ".pyc", ".json", ".txt", ".xml", ".csv", ".md", ".toml", ".ini", ".ps1", ".sh", ".str")








# STAGE_CACHE, beside convert\ (never in it), keeps hashes of each staged file's inputs and output and of the files
# leak_check found clean, so what did not change is not done again.
STAGE_CACHE = "convert.stage-cache.json"
# ... and the libraries it needs beyond the standard library, from the development Python (Tools\py: the
# same Python version as python-embed) into python\ (on its path: python313._pth lists "."); their tests
# and caches left out. Licences: THIRD-PARTY-NOTICES.txt.
SITE_PACKAGES = ("numpy", "numpy.libs", "numpy-2.5.4.dist-info", "PIL", "pillow-13.0.0.dist-info")


def copy(src, dst):
    """Copy when missing or different in size / time; returns 1 when copied."""
    if dst.is_file() and dst.stat().st_size == src.stat().st_size and dst.stat().st_mtime >= src.stat().st_mtime:
        return 0
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)
    return 1


# Run by the embedded Python itself (its version, its magic number): every converter script compiled to
# __pycache__\<name>.cpython-<ver>.pyc, hash-checked (the source's hash inside, no time stamp: the same bytes
# from the same source on every build and PC, still valid after a zip or copy changes the times) and named by
# its path below convert\ (no build-machine folder inside). Setup runs the converters with
# PYTHONDONTWRITEBYTECODE, so without these every one of a conversion's ~300 processes compiled its imports
# again. A .pyc whose hash already matches its source is left as it is.
COMPILE = r"""
import importlib.util, py_compile, sys
from pathlib import Path
root = Path(sys.argv[1])
n = 0
for line in sys.stdin.read().splitlines():
    src = Path(line)
    pyc = Path(importlib.util.cache_from_source(str(src)))
    if pyc.is_file():
        head = pyc.read_bytes()[:16]
        if (head[:4] == importlib.util.MAGIC_NUMBER and int.from_bytes(head[4:8], "little") == 3
                and head[8:16] == importlib.util.source_hash(src.read_bytes())):
            continue
    py_compile.compile(str(src), cfile=str(pyc), dfile=src.relative_to(root).as_posix(), doraise=True,
                       invalidation_mode=py_compile.PycInvalidationMode.CHECKED_HASH)
    n += 1
print(n)
"""


def compile_scripts(out, conv, py=None):
    """The converter scripts' .pyc files, made by python\\python.exe (COMPILE); returns the number made."""
    py = py or out / "python" / "python.exe"
    if not py.is_file():
        print("stage_converter: no embedded Python, the scripts are not precompiled")
        return 0
    files = sorted(str(p) for p in (conv / "scripts").rglob("*.py") if "__pycache__" not in p.parts)
    r = subprocess.run([str(py), "-c", COMPILE, str(conv)], input="\n".join(files), capture_output=True, text=True,
                       env=dict(os.environ, PYTHONDONTWRITEBYTECODE="1"))
    if r.returncode:
        print(f"stage_converter: precompiling the scripts failed (the converters still run, slower): {r.stderr.strip()}")
        return 0
    return int(r.stdout.strip() or 0)


def private_makes(root=ROOT):
    """The makes of cars not released yet (hzmakes.py PRIVATE; [] without it)."""
    p = root / "scripts" / "data" / "makes_unreleased.json"
    return json.loads(p.read_text(encoding="utf-8")).get("makes", []) if p.is_file() else []


def private_make_art(root=ROOT):
    """The art folders of those makes, as registry paths in lower case with forward slashes (data/mods/makes/<code>)."""
    return [str(m["art"]).replace("\\", "/").lower().rstrip("/") for m in private_makes(root) if m.get("art")]


def private_words(root=ROOT):
    """The LEAK_WORDS of every module in PRIVATE_DIRS (read as text: `LEAK_WORDS = ("a", "b")` on one line), each
    unreleased make's name and leak_words (4 characters or more, as hzmakes.private_words), and the media, package, name
    and short name of each car of the private registries (as the release check looks for
    them)."""
    words = []
    for d in PRIVATE_DIRS:
        for p in sorted((root / "scripts" / d).glob("*.py")) if (root / "scripts" / d).is_dir() else []:
            m = re.search(r"^LEAK_WORDS\s*=\s*\(([^)]*)\)", p.read_text(encoding="utf-8"), re.M)
            if m:
                words += re.findall(r"[\"']([^\"']+)[\"']", m.group(1))
    for m in private_makes(root):
        words += [w for w in [m.get("name")] + list(m.get("leak_words", [])) if w and len(w) >= 4 and w not in words]
    for name in ("newer_cars_unreleased.json", "newer_cars_dev.json"):
        p = root / "scripts" / "data" / name
        for c in json.loads(p.read_text(encoding="utf-8")).get("cars", []) if p.is_file() else []:
            names = (c.get("media"), c.get("package"), c.get("name"), (c.get("text") or {}).get("ModelShort"))
            words += [w for w in names if isinstance(w, str) and w and w not in words]
    return words










def _sha(*parts):
    h = hashlib.sha256()
    for p in parts:
        h.update(p if isinstance(p, bytes) else str(p).encode("utf-8"))
        h.update(b"\0")
    return h.hexdigest()


def read_cache(out):
    """STAGE_CACHE of the staging folder `out`: {} when there is none (or it can't be read)."""
    try:
        cache = json.loads((out / STAGE_CACHE).read_text(encoding="utf-8"))
        return cache if isinstance(cache, dict) else {}
    except (OSError, ValueError):
        return {}


def write_cache(out, cache):
    """STAGE_CACHE written whole (a temporary file renamed over it), when it changed."""
    if read_cache(out) != cache:
        out.mkdir(parents=True, exist_ok=True)
        tmp = out / (STAGE_CACHE + ".tmp")
        tmp.write_text(json.dumps(cache, indent=0, sort_keys=True) + "\n", encoding="utf-8")
        os.replace(tmp, out / STAGE_CACHE)


def stage_texts(pairs, out, jobs=0, root=ROOT, cache=None):
    """Each (repository path, staged file) of `pairs` written into the staging; returns the number written. `jobs`:
    worker processes (0: one per core the memory allows); `cache`: the staging's STAGE_CACHE dict."""
    cache = {} if cache is None else cache



















































































    return sum(copy(src, dst) for src, dst in pairs)


def leak_check(conv, root=ROOT, cache=None):
    """Problems (a list of lines) when unreleased content reached the staged tree `conv`: a private folder, an UNSTAGED
    file (or its compiled copy), or a private word in a text or compiled file (LEAK_SUFFIXES; LEAK_ALLOWED files
    excepted). `cache`: the staging's STAGE_CACHE dict; a file found clean before, with the same bytes and the same
    words, is not searched again (its "leak" part)."""
    out = []
    for d in PRIVATE_DIRS:
        if (conv / "scripts" / d).exists():
            out.append(f"{(conv / 'scripts' / d)} is a private folder (never staged)")
    for name in UNSTAGED:
        found = [conv / "scripts" / "data" / name]
        if name.endswith(".py"):
            found += sorted((conv / "scripts" / "data" / "__pycache__").glob(name[:-3] + ".*.pyc"))
        out += [f"{p} is never staged (UNSTAGED)" for p in found if p.is_file()]
    for art in private_make_art(root):
        d = conv.joinpath("bundle", *art.split("/"))
        if d.exists():
            out.append(f"{d}is an unreleased make's art")
    # each word as UTF-8 and as UTF-16 in both byte orders (FM4's string tables are UTF-16 big-endian, LSB2)
    words = [(w, w.lower().encode(enc)) for w in private_words(root) for enc in ("utf-8", "utf-16-le", "utf-16-be")]
    if not words or not conv.is_dir():
        return out
    # a file without a NUL byte can't hold a word's UTF-16 form (every one has NULs: the words are ASCII)
    narrow = [(w, b) for w, b in words if b"\0" not in b]
    key = _sha(Path(__file__).read_bytes(), *(b for _, b in words))
    last = cache.get("leak") if cache is not None and isinstance(cache.get("leak"), dict) else {}
    clean_before = last.get("clean") if last.get("words") == key and isinstance(last.get("clean"), dict) else {}
    clean = {}
    for p in sorted(conv.rglob("*")):
        if not p.is_file() or p.suffix.lower() not in LEAK_SUFFIXES or p.name in LEAK_ALLOWED:
            continue
        data = p.read_bytes()
        rel = p.relative_to(conv).as_posix()
        digest = _sha(data)
        if clean_before.get(rel) == digest:
            clean[rel] = digest
            continue
        low = data.lower()
        hits = sorted({w for w, b in (words if b"\0" in data else narrow) if b in low})
        if hits:
            out.append(f"{p} names unreleased content ({', '.join(hits)})")
        else:
            clean[rel] = digest
    if cache is not None:
        cache["leak"] = {"words": key, "clean": clean}
    return out


def main():
    if sys.argv[1:2] == ["--leak-check"]:
        # the check alone, on a staged convert\ tree
        bad = leak_check(Path(sys.argv[2]))
        for b in bad:
            print(f"stage_converter: LEAK: {b}")
        print(f"stage_converter: leak check of {sys.argv[2]}: {'FAILED' if bad else 'clean'}")
        return 1 if bad else 0
    out = Path(sys.argv[1])
    flag = "--native" if "--native" in sys.argv[2:-1] else "--lzx"   # --lzx: the library's name earlier
    lzx = Path(sys.argv[sys.argv.index(flag) + 1]) if flag in sys.argv[2:-1] else None
    jobs = int(sys.argv[sys.argv.index("--jobs") + 1]) if "--jobs" in sys.argv[2:-1] else 0
    n = 0
    no_python = "--no-python" in sys.argv[2:]
    py = ROOT / "Tools" / "python-embed"
    if no_python:
        pass
    elif (py / "python.exe").is_file():
        for p in py.rglob("*"):
            if p.is_file():
                n += copy(p, out / "python" / p.relative_to(py))
    else:
        print("stage_converter: no Tools\\python-embed (bootstrap\\Install-Toolchain.ps1 -Only python-embed)")
    site = ROOT / "Tools" / "py" / "Lib" / "site-packages"
    for pkg in () if no_python else SITE_PACKAGES:
        if not (site / pkg).is_dir():
            print(f"stage_converter: missing Tools\\py\\Lib\\site-packages\\{pkg} (the ported tracks need it)")
            continue
        for p in (site / pkg).rglob("*"):
            rel = p.relative_to(site)
            if p.is_file() and not {"__pycache__", "tests"} & set(rel.parts[1:-1]) and p.suffix != ".pyc":
                n += copy(p, out / "python" / rel)
        # a run of this Python itself, in the build tree, leaves caches that name this PC's folders (the release check refuses
        # them; setup runs it with PYTHONDONTWRITEBYTECODE)
        for d in sorted((out / "python" / pkg).rglob("__pycache__")) if (out / "python" / pkg).is_dir() else []:
            shutil.rmtree(d)
            n += 1
    conv = out / "convert"
    data_dir = ROOT / "scripts" / "data"
    # the scripts, theirs and the tracks' (TRACK_SCRIPTS; stage_texts)
    pairs = []
    for name in SCRIPTS:
        src = data_dir / name
        if src.is_file():
            pairs.append((src, conv / "scripts" / "data" / name))
        else:
            print(f"stage_converter: missing scripts\\data\\{name}")
    for rel in TRACK_SCRIPTS:
        src = ROOT / "scripts" / rel
        if src.is_file():
            pairs.append((src, conv / "scripts" / rel))
        else:
            print(f"stage_converter: missing scripts\\{rel}")
    cache = read_cache(out)
    n += stage_texts(pairs, out, jobs, cache=cache)
    for name in UNSTAGED:
        stale = [conv / "scripts" / "data" / name]
        if name.endswith(".py"):
            stale += sorted((conv / "scripts" / "data" / "__pycache__").glob(name[:-3] + ".*.pyc"))
        for p in stale:
            if p.is_file():
                p.unlink()
                n += 1
    # the C library fzip.py (LZX) and model3car.py load, beside them under the name they look for;
    # the LZX-only library of before (fm4lzx) removed
    if lzx is not None:
        if lzx.is_file():
            n += copy(lzx, conv / "scripts" / "data" / lzx.name)
        else:
            print(f"stage_converter: missing {lzx} (the scripts run their Python)")
    for old in ("fm4lzx.dll", "fm4lzx.so", "fm4lzx.dylib"):
        if (conv / "scripts" / "data" / old).is_file():
            (conv / "scripts" / "data" / old).unlink()
            n += 1
    for d in PRIVATE_DIRS:
        if (conv / "scripts" / d).is_dir():
            shutil.rmtree(conv / "scripts" / d)
            n += 1
    # The ported tracks' art that ships (convert_manifest.json "track_art": our menu art and track pictures
    # as they are; the player's repaints as patches over FM3's textures, made by `fm3env.py stage-art`; the
    # logos made by the build from FM3's own; never FM3's pixels: fm3env.py makes those from the player's
    # FM3 files). Anything else under the bundle's fm3tracks folder (an earlier staging's) is removed.
    manifest = json.loads((data_dir / "convert_manifest.json").read_text(encoding="utf-8"))
    track_art = 0
    art_roots = [conv / "bundle" / "data" / "art" / d for d in ("fm3tracks", "fm1tracks")]
    keep = set()
    # `fm3env.py stage-art` for the tracks that need it, all at once (each writes only its own patches folder; most of
    # each run is its start-up); their output printed, and their results taken, in the manifest's order below
    stage_art = {}
    for track, art in manifest.get("track_art", {}).items():
        if not art.get("patch_folder") and (art.get("patched") or art.get("made")):
            stage_art[track] = subprocess.Popen(
                [sys.executable, str(ROOT / "scripts" / "tracks" / "fm3env.py"), "stage-art", track,
                 str(conv / "bundle" / "data")], env=dict(os.environ, PYTHONDONTWRITEBYTECODE="1"),
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    for track, art in manifest.get("track_art", {}).items():
        for rel in art["files"]:
            src = ROOT / "data" / art["dir"] / rel
            dst = conv / "bundle" / "data" / art["dir"] / rel
            keep.add(dst)
            if src.is_file():
                n += copy(src, dst)
                track_art += 1
            else:
                print(f"stage_converter: missing data\\{art['dir']}\\{rel} ({track}'s art)")
        if art.get("patch_folder"):
            # the patches as they are (fm1env.py stage-art made them): no FM1 disc needed for a restage
            pdir = ROOT / "data" / art["dir"] / "patches"
            if not (pdir / "patches.json").is_file():
                print(f"stage_converter: missing data\\{art['dir']}\\patches (fm1env.py stage-art {track}); setup can't build the track")
            for p in sorted(pdir.glob("*")) if pdir.is_dir() else []:
                if p.is_file():
                    dst = conv / "bundle" / "data" / art["dir"] / "patches" / p.name
                    keep.add(dst)
                    n += copy(p, dst)
                    track_art += 1
        elif art.get("patched") or art.get("made"):
            # stage-art writes only changed patches and removes stale ones in its own folder (started above)
            p = stage_art[track]
            text = p.communicate()[0]
            sys.stdout.flush()
            sys.stdout.buffer.write(text)
            sys.stdout.buffer.flush()
            if p.returncode:
                print(f"stage_converter: {track}'s repaint patches not made (fm3env.py stage-art exit {p.returncode}); "
                      f"setup can't build the track")
            pdir = conv / "bundle" / "data" / art["dir"] / "patches"
            keep |= set(pdir.glob("*")) if pdir.is_dir() else set()
    for art_root in art_roots:
        for p in sorted(art_root.rglob("*"), reverse=True) if art_root.is_dir() else []:
            if p.is_file() and p not in keep:
                p.unlink()
                n += 1
            elif p.is_dir() and not any(p.iterdir()):
                p.rmdir()
    # The mod's homespaces: a room that is not released (homespace.room_released: "released": false) never
    # ships - its entry dropped from the staged registry (so no strings pack built on a player's PC names it)
    # and its kit left out. A released room with a kit (data\mods\homespaces\kit\<key>, our own pieces and
    # the ranges of the player's Disc 1 it is put together from) ships the kit for setup's homespace step.
    hreg = json.loads((data_dir / "homespaces.json").read_text(encoding="utf-8"))
    released = [r for r in hreg.get("rooms", []) if r.get("released", True) is not False]
    staged_reg = conv / "scripts" / "data" / "homespaces.json"
    if staged_reg.is_file() and len(released) != len(hreg.get("rooms", [])):
        sreg = json.loads(staged_reg.read_text(encoding="utf-8"))
        sreg["rooms"] = [r for r in sreg.get("rooms", []) if r.get("released", True) is not False]
        staged_reg.write_text(json.dumps(sreg, indent=1, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")
        n += 1
    kit_root = conv / "bundle" / "data" / "mods" / "homespaces" / "kit"
    kits = 0
    keep_kits = set()
    for r in released:
        src = ROOT / "data" / "mods" / "homespaces" / "kit" / r["key"]
        if not r.get("pack"):
            continue                                   # the shared pack's rooms: dev profiles only, no kit
        if not (src / "manifest.json").is_file():
            print(f"stage_converter: missing data\\mods\\homespaces\\kit\\{r['key']} (its kit is not made); setup won't "
                  f"offer {r['name']}")
            continue
        keep_kits.add(r["key"])
        names = set()
        for p in sorted(src.iterdir()):
            if p.is_file() and (p.suffix == ".fzp" or p.name == "manifest.json"):
                n += copy(p, kit_root / r["key"] / p.name)
                names.add(p.name)
                kits += 1
        for p in sorted((kit_root / r["key"]).iterdir()):
            if p.name not in names:
                p.unlink()
                n += 1
    for d in sorted(kit_root.iterdir()) if kit_root.is_dir() else []:
        if d.is_dir() and d.name not in keep_kits:
            shutil.rmtree(d)
            n += 1
    if kits:
        print(f"stage_converter: {kits} homespace kit files ({', '.join(sorted(keep_kits))})")
    # The make names and texts are scripts\data\make_texts.txt (SCRIPTS); the copy an earlier staging made of them,
    # convert\, is removed (with its folder when nothing else is in it).
    old_texts = conv / "docs" / "make-logos.txt"
    if old_texts.is_file():
        old_texts.unlink()
        n += 1
        if not any(old_texts.parent.iterdir()):
            old_texts.parent.rmdir()
    reg = json.loads((data_dir / "horizon_ports.json").read_text(encoding="utf-8"))
    art = 0
    for c in reg["cars"]:
        png = ROOT / "data" / "mods" / "horizon" / c["media"] / "art" / f"Thumbnail_{c['car_id']}.png"
        if png.is_file():
            n += copy(png, conv / "bundle" / "art" / c["media"] / png.name)
            art += 1
    # the arcade cars' car-select pictures: FM4's own garage renders the dev build captured (model3car.py
    # picture), the PNG only - nothing else of the arcade cars
    arcade = json.loads((data_dir / "arcade_cars.json").read_text(encoding="utf-8"))
    for c in arcade["cars"]:
        png = ROOT / "data" / "mods" / "arcade" / c["media"] / "art" / f"Thumbnail_{c.get('car_id')}.png"
        if c.get("car_id") and png.is_file():
            n += copy(png, conv / "bundle" / "art" / c["media"] / png.name)
            art += 1
    # the newer Forza games' cars setup offers (newer_cars.json "packs"): FM4's own garage renders of the ports, as the
    # others' (playbook 5, car-select picture); a car in no pack ships nothing
    newer = json.loads((data_dir / "newer_cars.json").read_text(encoding="utf-8"))
    offered = {m for p in newer.get("packs", []) for m in p["cars"]}
    newer_cars = [c for c in newer["cars"] if c["media"] in offered]
    for c in newer_cars:
        png = ROOT / "data" / "mods" / "newer" / c["media"] / "art" / f"Thumbnail_{c.get('car_id')}.png"
        if c.get("car_id") and png.is_file():
            n += copy(png, conv / "bundle" / "art" / c["media"] / png.name)
            art += 1
        else:
            print(f"stage_converter: missing data\\mods\\newer\\{c['media']}\\art\\{png.name} (its car-select picture)")
    makes = ROOT / "data" / "mods" / "makes"
    # only the released makes' logos (the registry's "makes" art folders), never an unreleased make's, whichever tree
    # stages them; a copy an earlier staging left is removed
    released_art = {str(m["art"]).replace("\\", "/").lower().rstrip("/") for m in reg.get("makes", []) if m.get("art")}
    hidden_art = set(private_make_art())
    for p in makes.rglob("*.png") if makes.is_dir() else []:
        folder = "data/mods/makes/" + p.relative_to(makes).parts[0].lower()
        if "_preview" not in p.parts and folder in released_art and folder not in hidden_art:
            n += copy(p, conv / "bundle" / "data" / "mods" / "makes" / p.relative_to(makes))
    staged_makes = conv / "bundle" / "data" / "mods" / "makes"
    for d in sorted(staged_makes.iterdir()) if staged_makes.is_dir() else []:
        rel = "data/mods/makes/" + d.name.lower()
        if d.is_dir() and (rel not in released_art or rel in hidden_art):
            shutil.rmtree(d)
            n += 1
    # a make's decal taken from another game (registry decal_from: Bowler's from a Horizon download
    # pack, Eagle's from Horizon's disc): its file, for a player without that game or pack
    # (hzmakes.decal_bytes uses the player's own copy when it is there)
    sys.path.insert(0, str(data_dir))
    sys.dont_write_bytecode = True
    import xds
    for m in reg.get("makes", []):
        if not m.get("decal_from"):
            continue
        arc, _, member = m["decal_from"].partition("::")
        dst = conv / "bundle" / Path(m["art"]) / "decal_from.carbin"
        if (ROOT / arc).is_file():
            data = xds.read_spec(f"{ROOT / arc}::{member}")
            if not dst.is_file() or dst.read_bytes() != data:
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_bytes(data)
                n += 1
        elif not dst.is_file():
            print(f"stage_converter: missing {arc} (the decal of make {m.get('code')})")
    # FM4's material names; the index of FM4's pack cars (fm4packs.py: names, packages and each car's
    # cockpit head flag, which an FM3 port whose sibling lives in a pack copies)
    for name in ("fm4_material_names.txt", "fm4packs.json"):
        src = ROOT / "data" / "horizon" / name
        if src.is_file():
            n += copy(src, conv / "bundle" / "data" / "horizon" / name)
        else:
            print(f"stage_converter: missing data\\horizon\\{name}")
    pyc = compile_scripts(out, conv, Path(sys.executable) if no_python else None)
    print(f"stage_converter: {n} files copied, {pyc} scripts precompiled; {art} of "
          f"{len(reg['cars']) + len(arcade['cars']) + len(newer_cars)} "
          f"car-select pictures; {track_art} track art files")
    bad = leak_check(conv, cache=cache)
    write_cache(out, cache)
    for b in bad:
        print(f"stage_converter: LEAK: {b}")
    if bad:
        print("stage_converter: unreleased content reached the staged tree (PRIVATE_DIRS, or the names of unreleased cars); "
              "the staging failed")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
