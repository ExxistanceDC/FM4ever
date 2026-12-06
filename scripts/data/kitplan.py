#!/usr/bin/env python3
"""A port's kits decided from its source game's own kit table (carscene.py): the registry "kits" block a car with
"kits_from_table": true gets at build time (fm23car.py build; Forza Motorsport 7, Forza Horizon 5 and Forza Motorsport
(2023) sources alike), in the form fm23car.add_kits and fm4upgrades.kit_rows read.

    python kitplan.py <car zip> [--map <registry media>]     the decisions in plain words and the block (JSON)

    import kitplan
    plan = kitplan.plan(scene, port_part, widths=None)   # {"kits", "lines", "unresolved", "notes"}
    kits = kitplan.merge(plan["kits"], registry_kits)    # the registry's own kits entries over the table's

How the table becomes FM4's kits (each rule is what the hand-made ports did, now read off the table):
  - Only upgrades for the stock car body count ("kit" in carscene.upgrades).  Source slots: front bumper (34) ->
    front_bumper, rear bumper (35) -> rear_bumper, rear wing (9) -> rear_wing, side skirts (37) -> side_skirt, roll cage
    (41) -> the roll cage (FM4's cagerace).  The hood (36): FM4's hood rows are not built by the converter, so a hood
    kit's new pieces (pins, aero catches) come with the front bumper's race kit (FM4 has no hood-pin category); a hood
    kit that replaces a hood panel is reported.  Any other slot with a visual upgrade is reported.
  - Per kit: a file listed under the stock id and the kit's is drawn with the kit (FM4: the variant keeps it); a stock
    file the kit's id does not list is taken off.  FM4 draws the selected variant part and hides the slot's stock part
    (bumperFa, bumperRa, skirtLa / skirtRa, winga): so when the kit takes none of that part's files off the variant
    starts as a copy of it ("keep_stock"); when it takes them all off it starts empty; when some, it starts empty with
    copies of the others ("add_stock").  Every file of the kit's own (add-on, replacement, new part) is added.  A
    replacement of a file FM4 keeps in an always-drawn part (the body, the trunk, an exhaust) becomes a "replace" (the
    stock file's own triangles move into the slot's stock part); one of a cockpit-file part (mirrors, the hood) or of
    the interior is left out with that reason; a taken-off file in an always-drawn part stays drawn (noted).
  - Copies: a kit's replacement whose LOD0 vertices lie on the stock file's (COPY_SHARE both ways on a COPY_MM grid:
    a static copy of a moving wing, a duplicate blade or lamp glass) is left out and the stock file counted as kept.
  - Levels: the source's tier (1 street, 2 sport, 3 race; 0 counts as 1).  FM4 has one race part a slot (bumperFrace,
    bumperRrace, wingrace): with two source kits at tier 3, the one with a `_race` file (else the first) keeps it and
    the other steps down to 2.  Street / sport parts are named b, c ... in shop order (bumperFb, wingb); FM4's side
    skirts exist at level 1 only.  A kit drawing exactly the stock files is skipped (no visual change).
  - The roll cage: the highest-tier cage upgrade's new files as cagerace; its replacements of interior pieces (a race
    pillar trim, a race dash pad) are left out (FM4 has no interior-trim category).
  - Wide bodies are never offered (FM4 keeps the stock track with any kit: the wheels would sit deep inside the
    flares).  Recognised by the table: a car-body slot (2) upgrade is a body kit, and its "body default" and "kit on
    body" upgrades in the other slots are the panels fitted with it; their files not also in a stock-body kit are left
    out with that reason.  The width is measured too when the caller gives widths (the files' LOD0 half-width): a body
    kit no wider than the stock body (a tuner's panels at the stock width) is reported, not left out, and each wide-body
    piece in a bumper / wing / hood / skirt slot gets its width against the slot's stock files in the notes (a candidate
    to offer on its own by a registry slot entry, as some hand-made ports do).
  - What FM4 cannot represent is reported ("unresolved"): the build stops on it unless the registry's own kits entries
    cover the files (a slot of theirs, or kits "left_out" with the reason).
Part makers, aero and prices stay fm4upgrades.kit_rows' (per level); a real tuner's kit needs the slot's "maker" by
hand.  Stdlib only.
"""
import argparse
import copy
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import carscene                                  # noqa: E402

BODY, WING, FRONT, REAR, HOOD, SKIRT, WEIGHT, CAGE = 2, 9, 34, 35, 36, 37, 40, 41
FM4_SLOT = {FRONT: "front_bumper", REAR: "rear_bumper", WING: "rear_wing", SKIRT: "side_skirt"}
SLOT_ORDER = ("front_bumper", "rear_bumper", "side_skirt", "rear_wing")
# FM4's stock part of each kit slot (fm23car.add_kits) and its variant names' stem (List_PartsStrings)
STOCK_PARTS = {"front_bumper": ("bumperFa",), "rear_bumper": ("bumperRa",), "side_skirt": ("skirtLa", "skirtRa"),
               "rear_wing": ("winga",)}
STEM = {"front_bumper": "bumperF", "rear_bumper": "bumperR", "rear_wing": "wing"}
LETTERS = "bcdefghijklmnopqrstuvwxyz"
WIDE_WHY = ("a wide body (the source's car-body kit and the panels fitted with it): never offered, FM4 keeps the stock "
            "track with any kit, so the wheels would sit deep inside the flares")
INTERIOR_WHY = "replaces {stock} inside FM4's always-drawn interior: FM4 has no interior-trim category"
COCKPIT_WHY = "replaces {stock}, which FM4 keeps in the cockpit file ({part}): no FM4 kit slot swaps it"
COPY_WHY = "a copy of the stock {stock} (the same shape): the stock file is kept with the kit instead"
WIDE_MARGIN_M = 0.01            # a body kit wider than the stock body by more than this is a wide body
RACE_FILE = re.compile(r"_race(_\d+)?$|_\d+_race$", re.I)


def _lvl(u):
    return min(3, max(1, int(u["level"])))


def _interior(m):
    return "\\interior\\" in m["path"].lower().replace("/", "\\")


def plan(sc, port_part, widths=None, cockpit_parts=(), same=None):
    """The kit decisions of a parsed scene (carscene.parse / from_zip).
    port_part(base, interior) -> the FM4 part the port puts a stock source file in, or None when the port leaves it out
    (fm23car: its part map, "interior" for an interior file, LEFT_OUT).  widths(bases) -> {base: LOD0 half-width in
    metres or None} (optional).  cockpit_parts: FM4 parts of the cockpit file (fm23car.COCKPIT_PARTS).  same(a, b) ->
    is kit file b a copy of stock file a (optional, ZipShapes.same): a kit's "replacement" that is a copy of the stock
    file (a static copy of a moving wing, a duplicate blade) is left out and the stock file counted as kept, so the
    variant keeps the stock part itself.
    Returns {"kits": a registry kits block, "lines": the decisions in plain words, "unresolved": [(text, [files])],
    "notes": [text]}."""
    ups = carscene.upgrades(sc)
    rows = carscene.classify(sc)
    stock_map = {}                       # stock source file -> FM4 part (None: not in the port)
    for r in rows:
        if r["stock"]:
            stock_map.setdefault(r["file"], None)
    models = {}
    for u in ups:
        for b, m in u["files"].items():
            models.setdefault(b, m)
    for p in sc["standard"]:
        for m in p["models"]:
            models.setdefault(carscene.file_base(m["path"])[0], m)
    for b in stock_map:
        m = models.get(b)
        stock_map[b] = port_part(b, _interior(m) if m else False)
    lines, notes, unresolved = [], [], []
    left_out = {}
    used = set()                         # kit files some offered entry draws
    by_slot = {}
    for u in ups:
        by_slot.setdefault(u["slot"], []).append(u)

    def files_of(parts):
        return [b for b, p in stock_map.items() if p in parts]

    # ---- wide bodies: the car-body slot's kits and everything fitted with them
    body_kits = [u for u in by_slot.get(BODY, []) if u["kind"] == "body kit"]
    stock_body_files = set()
    for u in ups:
        if u["kind"] in ("stock", "kit"):
            stock_body_files |= set(u["files"])
    base_body = next((u["body"] for s in by_slot.values() for u in s if u["kind"] == "stock" and u["body"] >= 0), -1)
    for k, bk in enumerate(sorted(body_kits, key=lambda u: (u["level"], u["id"])), 1):
        own = [(b, w) for b, role, w in carscene.diff(bk) if role != "taken off"]
        mine = [b for b, _ in own]
        fitted = [u for u in ups if u["kind"] in ("body default", "kit on body") and u["body"] - base_body == k]
        pieces = {}
        for u in fitted:
            for b, role, _ in carscene.diff(u):
                if role != "taken off" and b not in stock_body_files:
                    pieces.setdefault(b, u["slot"])
        wide = True
        how = "the car-body slot's kit"
        if widths is not None and (mine or pieces):
            # the kit's files against the stock files they stand over or for: the car-body files they replace / cover,
            # the stock files of the slots its fitted panels go in
            refs = {s for _, w in own if w for s in w.split(", ")}
            for s in set(pieces.values()):
                refs |= set(_slot_stock_files(by_slot, s))
            w = widths(mine + list(pieces) + sorted(refs))
            kw = max([w.get(b) or 0.0 for b in mine + list(pieces)] or [0.0])
            sw = max([w.get(b) or 0.0 for b in refs] or [0.0])
            if kw and sw:
                wide = kw > sw + WIDE_MARGIN_M
                how += f", {kw:.3f} m half-width against the stock panels' {sw:.3f}"
            else:
                how += ", width not measured"
        label = f"body kit {k} (car body L{bk['level']}, id {bk['id']})"
        files = mine + [b for b in pieces if b not in mine]
        if not files:
            continue
        if wide:
            for b in files:
                left_out[b] = WIDE_WHY
            lines.append(f"{label}: a wide body ({how}): left out, {len(files)} files ({', '.join(files)})")
            if widths is not None:
                w = widths(list(pieces) + [b for s in {pieces[p] for p in pieces} for b in _slot_stock_files(by_slot, s)])
                for b, s in pieces.items():
                    sw = max((w.get(x) or 0.0) for x in _slot_stock_files(by_slot, s)) if _slot_stock_files(by_slot, s) \
                        else 0.0
                    if w.get(b) and sw:
                        fits = "fits the narrow body" if w[b] <= sw + WIDE_MARGIN_M else "wider than the stock part"
                        notes.append(f"wide-body piece {b} ({carscene.slot_name(s)}): {w[b]:.3f} m half-width against "
                                     f"the stock {sw:.3f}: {fits}")
        else:
            unresolved.append((f"{label}: a body kit no wider than the stock body ({how}): FM4 has no car-body "
                               "category; split it over the slots by hand (a tuner's whole-panel kit) or leave it out "
                               "with a reason", files))
            lines.append(f"{label}: a body kit at the stock width ({how}): not decided automatically")

    # ---- the visual slots
    entries = {s: [] for s in SLOT_ORDER}
    for slot, fm4 in FM4_SLOT.items():
        P = STOCK_PARTS[fm4]
        for u in sorted((u for u in by_slot.get(slot, []) if u["kind"] == "kit"), key=lambda u: (u["level"], u["id"])):
            d = carscene.diff(u)
            own = [(b, role, w) for b, role, w in d if role != "taken off"]
            off = [b for b, role, w in d if role == "taken off"]
            label = f"{carscene.slot_name(slot)} L{u['level']} kit (id {u['id']})"
            copies = {}
            if same is not None:
                for b, role, w in own:
                    if role == "replacement":
                        s = next((s for s in w.split(", ") if same(s, b)), None)
                        if s is not None:
                            copies[b] = s
            if copies:
                own = [x for x in own if x[0] not in copies]
                off = [b for b in off if b not in set(copies.values())]
                for b, s in copies.items():
                    left_out.setdefault(b, COPY_WHY.format(stock=s))
                    notes.append(f"{label}: {b} is a copy of the stock {s} (the same shape): the stock file kept instead")
            if not own and not off:
                notes.append(f"{label}: the same files as the stock car: no visual change, nothing to offer")
                continue
            add, replace, why = [], {}, []
            for b, role, w in own:
                if b in left_out:
                    continue
                if role != "replacement":
                    add.append(b)
                    why.append(f"{b} {role}" + (f" over {w}" if w else ""))
                    continue
                s = w.split(", ")[0]
                part = stock_map.get(s)
                if part in P:
                    add.append(b)
                    why.append(f"{b} in place of {s}")
                elif part is None:
                    unresolved.append((f"{label}: {b} replaces {s}, which the port leaves out (map {s} in the registry's "
                                       f"part_map, or leave {b} out with a reason)", [b]))
                elif part == "interior":
                    left_out[b] = INTERIOR_WHY.format(stock=s)
                elif part in cockpit_parts:
                    left_out[b] = COCKPIT_WHY.format(stock=s, part=part)
                else:
                    replace[s] = b
                    why.append(f"{b} in place of {s} (in FM4's {part}: its own triangles move into "
                               f"{'/'.join(P)})")
            for b in off:
                part = stock_map.get(b)
                if part is not None and part not in P and b not in replace:
                    notes.append(f"{label}: {b} stays drawn (FM4 keeps it in {part}, which no kit hides)")
            files_p = files_of(P)
            off_p = [b for b in off if stock_map.get(b) in P]
            kept = [b for b in files_p if b not in off_p]
            e = {"slot": fm4, "level": _lvl(u), "keep_stock": not off_p, "add": add}
            if replace:
                e["replace"] = replace
            if off_p and kept:
                e["add_stock"] = kept
            if not add and not replace and not off_p:
                continue
            e["_u"], e["_why"], e["_race"] = u, why, any(RACE_FILE.search(b) for b in add + list(replace.values()))
            entries[fm4].append(e)

    # the hood: new pieces with the race front, a panel swap reported
    hood_add = []
    for u in sorted((u for u in by_slot.get(HOOD, []) if u["kind"] == "kit"), key=lambda u: (u["level"], u["id"])):
        label = f"hood L{u['level']} kit (id {u['id']})"
        for b, role, w in carscene.diff(u):
            if b in left_out:
                continue
            if role == "taken off":
                notes.append(f"{label}: {b} stays drawn (FM4's hood rows are not built: no kit hides it)")
            elif role == "replacement":
                unresolved.append((f"{label}: {b} replaces {w}: a hood kit (FM4's hood rows are not built by the "
                                   "converter)", [b]))
            else:
                hood_add.append((b, label))

    # FM4 levels and part names
    for fm4, es in entries.items():
        if fm4 == "side_skirt":
            for i, e in enumerate(es):
                if e["level"] != 1:
                    notes.append(f"{e['_u']['label']}: FM4's side skirts exist at level 1 only (the source's tier "
                                 f"{e['level']})")
                e["level"] = 1
                c = LETTERS[i]
                e["part"] = f"skirtL{c},skirtR{c}"
            continue
        top = [e for e in es if e["level"] == 3]
        if len(top) > 1:
            race = next((e for e in top if e["_race"]), top[0])
            for e in top:
                if e is not race:
                    e["level"] = 2
                    notes.append(f"{e['_u']['label']}: a second tier-3 kit; FM4 has one race part a slot, so this one "
                                 f"is a sport (level 2) part and {race['_u']['label']} the race part")
        es.sort(key=lambda e: (e["level"], e["_u"]["id"]))
        n = 0
        for e in es:
            if e["level"] == 3:
                e["part"] = STEM[fm4] + "race"
            else:
                e["part"] = STEM[fm4] + LETTERS[n]
                n += 1
    if hood_add:
        front = next((e for e in entries["front_bumper"] if e["level"] == 3), None)
        if front is None:
            unresolved.append(("hood kit pieces with no race front bumper to come with (FM4 has no hood-pin category): "
                               + ", ".join(b for b, _ in hood_add), [b for b, _ in hood_add]))
        else:
            for b, label in hood_add:
                if b not in front["add"]:
                    front["add"].append(b)
                    front["_why"].append(f"{b} (from {label}: FM4 has no hood-pin category, it comes with the race front)")

    # the roll cage
    cage = None
    cages = [u for u in by_slot.get(CAGE, []) if u["kind"] == "kit"]
    new_sets = []
    for u in sorted(cages, key=lambda u: (u["level"], u["id"])):
        label = f"roll cage L{u['level']} kit (id {u['id']})"
        new = []
        d = carscene.diff(u)
        # the stock pieces the kit takes off that FM4 keeps drawing (the interior is one always-drawn part)
        kept_off = [b for b, role, _ in d if role == "taken off" and stock_map.get(b) is not None]
        swapped = {s for _, role, w in d if role == "replacement" for s in w.split(", ")}
        for b in kept_off:
            if b not in swapped:
                notes.append(f"{label}: {b} stays drawn (FM4 keeps it in {stock_map[b]})")
        kept_off = [b for b in kept_off if b not in swapped]
        for b, role, w in d:
            if role == "taken off":
                continue
            if role == "replacement":
                s = w.split(", ")[0]
                part = stock_map.get(s) or ("interior" if models.get(b) and _interior(models[b]) else None)
                left_out[b] = INTERIOR_WHY.format(stock=s) if part == "interior" or part is None else \
                    COCKPIT_WHY.format(stock=s, part=part)
            elif role == "new part" and not b.startswith("rollcage") and kept_off:
                # a trim the source fits in place of a stock piece of another name (a race pillar trim for the stock
                # one): FM4 would draw both
                left_out[b] = INTERIOR_WHY.format(stock=", ".join(kept_off))
            else:
                new.append(b)
        if new:
            new_sets.append((u, new))
    if new_sets:
        u, new = new_sets[-1]
        cage = {"part": "cagerace", "add": new, "_u": u}
        for v, other in new_sets[:-1]:
            if set(other) - set(new):
                notes.append(f"roll cage L{v['level']} kit (id {v['id']}): its files {', '.join(sorted(set(other) - set(new)))} "
                             "are not in the highest cage; FM4 has one cage")

    # other slots with a visual upgrade
    for slot, us in by_slot.items():
        if slot in FM4_SLOT or slot in (BODY, HOOD, CAGE):
            continue
        for u in us:
            if u["kind"] != "kit":
                continue
            own = [b for b, role, _ in carscene.diff(u) if role != "taken off" and b not in left_out]
            if own:
                unresolved.append((f"{u['label']}: FM4 has no kit slot for {carscene.slot_name(slot)}", own))

    # the block.  A slot's entries with a "replace" first: add_kits moves the replaced file's own triangles into the
    # slot's stock part as it reaches the entry, and a keep_stock entry copies the stock part as it stands when reached
    # (one before the move would miss those triangles: a hole with that kit fitted).  The shop orders by level anyway.
    slots = []
    for fm4 in SLOT_ORDER:
        entries[fm4].sort(key=lambda e: 0 if e.get("replace") else 1)
        for e in entries[fm4]:
            u = e.pop("_u")
            why = e.pop("_why")
            e.pop("_race")
            e["why"] = (f"from the source's {u['label']}: " + ("; ".join(why) or "the stock files only") +
                        ("; a copy of the stock part under it" if e["keep_stock"] else
                         "; the stock part's other files copied in (add_stock)" if e.get("add_stock") else
                         "; in place of the stock part"))
            ordered = {"slot": e["slot"], "part": e["part"], "level": e["level"], "keep_stock": e["keep_stock"],
                       "add": e["add"]}
            for k in ("replace", "add_stock"):
                if k in e:
                    ordered[k] = e[k]
            ordered["why"] = e["why"]
            slots.append(ordered)
            used.update(e["add"])
            used.update(e.get("replace", {}).values())
            lines.append(f"{e['part']} ({fm4} L{e['level']}): " + _says(ordered))
    kits = {"about": "decided from the source game's kit table (kitplan.py; registry kits_from_table)", "slots": slots}
    if cage:
        u = cage.pop("_u")
        cage["why"] = f"from the source's {u['label']}: its new files as FM4's cagerace (the race chassis)"
        kits["roll_cage"] = cage
        used.update(cage["add"])
        lines.append(f"cagerace (roll cage): {', '.join(cage['add'])}")
    for b in list(left_out):
        if b in used:
            del left_out[b]
    if left_out:
        kits["left_out"] = dict(sorted(left_out.items()))
        for b, why in sorted(left_out.items()):
            if why != WIDE_WHY:
                lines.append(f"left out: {b}: {why}")
    return {"kits": kits, "lines": lines, "unresolved": unresolved, "notes": notes,
            "stock_parts": {p: files_of((p,)) for ps in STOCK_PARTS.values() for p in ps}}


def _slot_stock_files(by_slot, slot):
    st = next((u for u in by_slot.get(slot, []) if u["kind"] == "stock"), None)
    return list(st["files"]) if st else []


def _says(e):
    parts = []
    if e["keep_stock"]:
        parts.append("the stock part kept under it")
    elif e.get("add_stock"):
        parts.append(f"the stock part's {', '.join(e['add_stock'])} kept")
    else:
        parts.append("in place of the stock part")
    if e["add"]:
        parts.append("adds " + ", ".join(e["add"]))
    if e.get("replace"):
        parts.append("swaps " + ", ".join(f"{a} for {b}" for a, b in e["replace"].items()))
    return "; ".join(parts)


def merge(table_kits, registry_kits):
    """The block a build uses: the table's, with the registry's own "kits" entries over it (a car with kits_from_table
    may still carry a "kits" block, for opt-outs and fixes made by hand): its "slots" entries replace the table's
    entry of the same "part" (or are added), its "roll_cage" replaces the table's, its "left_out" files are taken out of
    every table entry (an entry left with nothing goes) and listed.  (block, [override texts])."""
    kits = copy.deepcopy(table_kits)
    told = []
    if not isinstance(registry_kits, dict):
        return kits, told
    out = {k.lower(): v for k, v in (registry_kits.get("left_out") or {}).items()}
    if out:
        slots = []
        for e in kits.get("slots", []):
            e["add"] = [s for s in e["add"] if s.split("[")[0].lower() not in out]
            e["replace"] = {a: b for a, b in (e.get("replace") or {}).items() if b.lower() not in out}
            if not e["replace"]:
                e.pop("replace")
            if e["add"] or e.get("replace") or not e["keep_stock"]:
                slots.append(e)
            else:
                told.append(f"{e['part']}: nothing left after the registry's left_out")
        kits["slots"] = slots
        if kits.get("roll_cage"):
            kits["roll_cage"]["add"] = [s for s in kits["roll_cage"]["add"] if s.lower() not in out]
            if not kits["roll_cage"]["add"]:
                kits.pop("roll_cage")
        kits.setdefault("left_out", {}).update(registry_kits["left_out"])
        told.append("left out by the registry: " + ", ".join(sorted(out)))
    for h in registry_kits.get("slots", []):
        i = next((i for i, e in enumerate(kits["slots"]) if e["part"].lower() == h["part"].lower()), None)
        if i is None:
            kits["slots"].append(copy.deepcopy(h))
            told.append(f"{h['part']}: the registry's own entry, added")
        else:
            kits["slots"][i] = copy.deepcopy(h)
            told.append(f"{h['part']}: the registry's own entry in place of the table's")
    if registry_kits.get("roll_cage"):
        kits["roll_cage"] = copy.deepcopy(registry_kits["roll_cage"])
        told.append("roll cage: the registry's own entry")
    lo = kits.get("left_out") or {}
    offered = {s.split("[")[0].lower() for e in kits["slots"] if e.get("offer", True) for s in e.get("add", [])}
    offered |= {b.lower() for e in kits["slots"] if e.get("offer", True) for b in (e.get("replace") or {}).values()}
    offered |= {s.lower() for s in (kits.get("roll_cage") or {}).get("add", [])}
    for b in [b for b in lo if b.lower() in offered]:
        del lo[b]
    return kits, told


def resolved(unresolved, kits):
    """The unresolved items the merged block does not cover (a file of theirs offered, or in its left_out)."""
    covered = {k.lower() for k in (kits.get("left_out") or {})}
    for e in kits.get("slots", []):
        covered |= {s.split("[")[0].lower() for s in e.get("add", [])}
        covered |= {b.lower() for b in (e.get("replace") or {}).values()}
    covered |= {s.lower() for s in (kits.get("roll_cage") or {}).get("add", [])}
    return [(t, fs) for t, fs in unresolved if not all(f.lower() in covered for f in fs)]


def text(p, title=""):
    """The decisions as a report."""
    out = [f"== kits from the source's kit table{': ' + title if title else ''}", "", "Decisions:"]
    out += [f"  {x}" for x in p["lines"]] or ["  no kit: the source has no visual upgrade for the stock body"]
    if p["notes"]:
        out += ["", "Notes:"] + [f"  {x}" for x in p["notes"]]
    if p["unresolved"]:
        out += ["", "Not decided (FM4 cannot represent it as it is; the registry's kits block decides):"]
        out += [f"  {t}" for t, _ in p["unresolved"]]
    out += ["", "Block:", json.dumps(p["kits"], indent=1)]
    return "\n".join(out) + "\n"


# ---------------------------------------------------------------------------------------------- widths

class ZipShapes:
    """Part files' LOD0 vertices (the scene's placement applied, rounded to COPY_MM) read from the car zip with
    modelbin.py, on demand: widths() and same() for plan().  A file this reader cannot take reads as unmeasured (None)."""

    def __init__(self, zip_path, sc):
        self.zip_path = zip_path
        self.paths = {}
        for p in sc["upgradable"]:
            for _, m in p["shared"]:
                b, slod = carscene.file_base(m["path"])
                if not slod:
                    self.paths.setdefault(b, m)
        self.cache = {}

    def points(self, bases):
        import modelbin
        from fzip import FZip
        need = [b for b in bases if b not in self.cache]
        if need:
            z = FZip(str(self.zip_path))
            try:
                names = {i.filename.lower().replace("\\", "/"): i for i in z.infos()}
                for b in need:
                    m = self.paths.get(b)
                    self.cache[b] = None
                    if m is None:
                        continue
                    tail = m["path"].lower().replace("\\", "/")
                    tail = tail[tail.find("/scene/") + 1:] if "/scene/" in tail else tail
                    info = names.get(tail)
                    if info is None:
                        continue
                    try:
                        md = modelbin.Model(z.read(info))
                        mx = m["matrix"]
                        q = 1000.0 / COPY_MM
                        pts = set()
                        for mesh in md.meshes:
                            if mesh["levels"] and "0" not in mesh["levels"] and 0 not in mesh["levels"]:
                                continue
                            for tri in md.triangles(mesh):
                                for x, y, zz in tri:
                                    pts.add(tuple(round((x * mx[i] + y * mx[4 + i] + zz * mx[8 + i] + mx[12 + i]) * q)
                                                  for i in range(3)))
                        self.cache[b] = pts or None
                    except Exception:            # noqa: BLE001 - a file this reader cannot take is reported unmeasured
                        self.cache[b] = None
            finally:
                z.close()
        return {b: self.cache.get(b) for b in bases}

    def widths(self, bases):
        """{base: LOD0 half-width in metres (largest |x|) or None}."""
        return {b: (max(abs(p[0]) for p in s) * COPY_MM / 1000.0 if s else None) for b, s in self.points(bases).items()}

    def same(self, a, b):
        """Is part file b a copy of a: at least COPY_SHARE of each file's LOD0 vertices on the other's (a source's static
        copy of a moving stock wing, a duplicate stock blade)?"""
        pa, pb = (self.points([a, b])[k] for k in (a, b))
        if not pa or not pb:
            return False
        n = len(pa & pb)
        return n >= COPY_SHARE * len(pa) and n >= COPY_SHARE * len(pb)


COPY_MM = 2.0                    # vertex positions compared on a 2 mm grid
COPY_SHARE = 0.95


def zip_widths(zip_path, sc):
    """widths(bases) for plan() (ZipShapes.widths)."""
    return ZipShapes(zip_path, sc).widths


# ---------------------------------------------------------------------------------------------- command

def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("zip", help="a car zip (FM2023 / FM7 / FH5) or a loose .carbin")
    ap.add_argument("--map", help="a registry car whose part_map to use (default: the converter's own map)")
    ap.add_argument("--no-shapes", action="store_true", help="no model files read (no widths, no copy check)")
    args = ap.parse_args()
    import fm23car
    car = {}
    if args.map:
        car = fm23car.entry_of(fm23car.load_registry(), args.map)
    sc = carscene.from_zip(args.zip)
    shapes = None if args.no_shapes or args.zip.lower().endswith(".carbin") else ZipShapes(args.zip, sc)
    p = plan(sc, fm23car.port_part_of(car), shapes and shapes.widths, fm23car.COCKPIT_PARTS, shapes and shapes.same)
    sys.stdout.write(text(p, Path(args.zip).stem))
    return 0


if __name__ == "__main__":
    sys.exit(main())
