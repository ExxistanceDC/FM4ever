#!/usr/bin/env python3
"""The paint-name table: every make's list in one flat file for the game.

    python paint_names.py build [--jobs N]   scripts\\data\\paint_names\\*.json -> fm4\\shipped\\paint-names.tsv
    python paint_names.py check [--jobs N]   the lists are valid and the committed table is up to date (exit 1 if not)
    python paint_names.py lookup <media> <sequence>   what the table says for one swatch

The lists (scripts\\data\\paint_names\\<make>.json, one per make) are our
own work from public sources: names, maker codes and source notes, keyed by the car's Data_Car.MediaName and the
swatch's Combo_Colors.Sequence (1-based). No game colour values and no game files go in them, and none go in the table.

The table (UTF-8, LF, no BOM): lines starting with '#' are comments; every other line is
    media<TAB>sequence<TAB>name
one per swatch of kind `factory` or `plain` (the name as the maker writes it; the game decides the display case), and
one with an empty name per `livery-none` swatch (a race car's livery: the game shows no line). A swatch with no line
in the table is one nobody has researched yet. Rows sorted by media name (case-insensitive), then sequence.

The game reads the table from bin\\ beside FM4ever.exe (fm4\\CMakeLists.txt copies it there, scripts\\build\\
ReleaseFiles.ps1 packs it, game\\paint_names.h parses it). Stdlib only. The lists are read in parallel (--jobs, default
from the core count); the output is the same as a serial run.

Ported cars not released yet never go in those lists or that table: the table ships in
packages, and a name in the lists counts as released for the unreleased-content checks.
Their lists are \\<make>.json (the same format), built into a table of their own. Only a
build with the unreleased features (FM4EVER_UNRELEASED=ON, never a package) copies it into
bin\\ and reads it, after the main table. Neither ships. When a car's pack is released, its
entry moves into the make's list in scripts\\data\\paint_names\\ (a car in both is refused).
"""
import argparse
import json
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
LISTS = HERE / "paint_names"
TABLE = ROOT / "fm4" / "shipped" / "paint-names.tsv"
UNRELEASED_LISTS = HERE / "paint_names_unreleased"
UNRELEASED_TABLE = ROOT / "fm4" / "shipped" / "paint-names-unreleased.tsv"

FORMAT = 1
KINDS = ("factory", "plain", "livery-none")
CONFIDENCE = ("certain", "likely", "guess")
SWATCH_KEYS = {"name", "code", "kind", "confidence", "source", "runner_up", "note", "variant"}
CAR_KEYS = {"car_id", "year", "make", "model", "origin", "swatches"}
# Keys that would hold game colour values: never allowed in a list (the "no Turn 10 data ships" rule).
COLOUR_KEYS = {"rgb", "colour", "color", "hex", "metallic", "argb"}


def default_jobs():
    sys.path.insert(0, str(HERE))
    try:
        import jobcount
        return jobcount.default_jobs(per_job=64 << 20)
    except Exception:
        import os
        return max(1, os.cpu_count() or 1)


def read_list(path):
    """One make's list: (rows, problems). A row is (media, sequence, name or '')."""
    problems = []
    rows = []
    try:
        doc = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        return [], [f"{path.name}: {e}"]
    where = path.name
    if doc.get("format") != FORMAT:
        problems.append(f"{where}: format {doc.get('format')!r}, expected {FORMAT}")
    sources = doc.get("sources") or {}
    cars = doc.get("cars")
    if not isinstance(cars, dict) or not cars:
        return [], problems + [f"{where}: no cars"]
    for media, car in cars.items():
        at = f"{where} {media}"
        if not media or any(c in media for c in "\t\r\n") or media != media.strip():
            problems.append(f"{at}: not a media name")
        extra = set(car) - CAR_KEYS
        if extra:
            problems.append(f"{at}: unknown keys {sorted(extra)}")
        swatches = car.get("swatches")
        if not isinstance(swatches, dict) or not swatches:
            problems.append(f"{at}: no swatches")
            continue
        for key, s in swatches.items():
            sat = f"{at} swatch {key}"
            if not key.isdigit() or int(key) < 1:
                problems.append(f"{sat}: the key must be the Combo_Colors.Sequence (1, 2, ...)")
                continue
            keys = {k.lower() for k in s}
            if keys & COLOUR_KEYS:
                problems.append(f"{sat}: colour values ({sorted(keys & COLOUR_KEYS)}) never go in a list")
            if set(s) - SWATCH_KEYS:
                problems.append(f"{sat}: unknown keys {sorted(set(s) - SWATCH_KEYS)}")
            kind, name = s.get("kind"), s.get("name")
            if kind not in KINDS:
                problems.append(f"{sat}: kind {kind!r}, expected one of {KINDS}")
                continue
            if s.get("confidence") not in CONFIDENCE:
                problems.append(f"{sat}: confidence {s.get('confidence')!r}, expected one of {CONFIDENCE}")
            for sid in s.get("source") or []:
                if sid not in sources:
                    problems.append(f"{sat}: source {sid!r} is not in the file's sources")
            if kind == "livery-none":
                if name is not None:
                    problems.append(f"{sat}: a livery-none swatch has no name (null)")
                rows.append((media, int(key), ""))
                continue
            if not isinstance(name, str) or not name.strip():
                problems.append(f"{sat}: a {kind} swatch needs a name")
                continue
            if any(c in name for c in "\t\r\n") or name != name.strip():
                problems.append(f"{sat}: the name {name!r} has a tab, a line break or outer spaces")
                continue
            rows.append((media, int(key), name))
    return rows, problems


def gather(jobs):
    """Both sets of lists: (released, unreleased), each (paths, rows), and the problems of both."""
    released = sorted(LISTS.glob("*.json"), key=lambda p: p.name.lower())
    unreleased = sorted(UNRELEASED_LISTS.glob("*.json"), key=lambda p: p.name.lower())
    with ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        results = list(pool.map(read_list, released + unreleased))
    problems, seen, cars = [], {}, {}
    sets = []
    for paths, part, where in ((released, results[:len(released)], "paint_names"),
                               (unreleased, results[len(released):], "paint_names_unreleased")):
        rows = []
        for path, (r, p) in zip(paths, part):
            problems += p
            for media, seq, name in r:
                key = (media.lower(), seq)
                if key in seen:
                    problems.append(f"{where}\\{path.name} {media} swatch {seq}: also in {seen[key]}")
                    continue
                seen[key] = f"{where}\\{path.name}"
                rows.append((media, seq, name))
                cars.setdefault(media.lower(), set()).add(where)
        rows.sort(key=lambda r: (r[0].lower(), r[0], r[1]))
        sets.append((paths, rows))
    # a car is released or not: never some swatches in each set
    for media, wheres in sorted(cars.items()):
        if len(wheres) > 1:
            problems.append(f"{media}: in both paint_names and paint_names_unreleased (a released car's entry moves)")
    return sets[0], sets[1], problems


def table_text(paths, rows, unreleased=False):
    named = sum(1 for r in rows if r[2])
    if unreleased:
        head = [
            "# FM4ever paint names of ported cars not released yet. Generated by scripts/data/paint_names.py",
            "# /*.json; do not edit by hand. Read after paint-names.tsv, only by a",
            "# build with the unreleased features; never in a package. Our own list from public sources, no game data.",
            "# media<TAB>Combo_Colors.Sequence<TAB>name; an empty name = a race livery (no line shown).",
            f"# {len(paths)} makes, {len(rows)} swatches, {named} named.",
        ]
    else:
        head = [
            "# FM4ever paint names. Generated by scripts/data/paint_names.py from scripts/data/paint_names/*.json;",
            "# do not edit by hand. Our own list from public sources (names as the makers write them), no game data.",
            "# media<TAB>Combo_Colors.Sequence<TAB>name; an empty name = a race livery (no line shown).",
            f"# {len(paths)} makes, {len(rows)} swatches, {named} named.",
        ]
    return "\n".join(head + [f"{m}\t{s}\t{n}" for m, s, n in rows]) + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("build", "check"):
        p = sub.add_parser(name)
        p.add_argument("--jobs", type=int, default=0, help="lists read at once (0: from the core count)")
    p = sub.add_parser("lookup")
    p.add_argument("media")
    p.add_argument("sequence", type=int)
    args = ap.parse_args()

    if args.cmd == "lookup":
        # the order the game reads them in: the main table, then the unreleased cars' table
        for table in (TABLE, UNRELEASED_TABLE):
            if not table.exists():
                continue
            for line in table.read_text(encoding="utf-8").splitlines():
                if line.startswith("#") or not line:
                    continue
                media, seq, name = line.split("\t")
                if media.lower() == args.media.lower() and int(seq) == args.sequence:
                    print(f"{name if name else '(a race livery: no line)'}  [{table.name}]")
                    return 0
        print("(not in the tables: the dev aid's placeholder)")
        return 1

    released, unreleased, problems = gather(args.jobs or default_jobs())
    for p in problems:
        print("problem:", p, file=sys.stderr)
    if problems:
        return 1
    stale = 0
    for table, (paths, rows), private in ((TABLE, released, False), (UNRELEASED_TABLE, unreleased, True)):
        text = table_text(paths, rows, private).encode("utf-8")
        if args.cmd == "build":
            table.parent.mkdir(parents=True, exist_ok=True)
            if not table.exists() or table.read_bytes() != text:
                table.write_bytes(text)
            print(f"{table}: {len(paths)} makes, {len(rows)} swatches, {sum(1 for r in rows if r[2])} named "
                  f"({len(text)} bytes)")
        elif not table.exists() or table.read_bytes() != text:
            print(f"{table} is not up to date: run python scripts\\data\\paint_names.py build", file=sys.stderr)
            stale += 1
        else:
            print(f"ok: {table.name}: {len(paths)} makes, {len(rows)} swatches, up to date")
    return 1 if stale else 0


if __name__ == "__main__":
    sys.exit(main())
