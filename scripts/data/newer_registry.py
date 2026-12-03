"""The newer Forza games' car registry (fm23car.py): newer_cars.json, plus the unreleased cars' private file beside it
when that file is there.

The private file of unreleased cars holds the cars built for a pack that is not out yet, as entries of the same form as
newer_cars.json's "cars" (and, under "port_hashes", their frozen packs' rows for the release check). It is a
development file: FM4ever Setup never stages it (stage_converter.py), so nothing that
ships names such a car. Without it every tool sees the released cars only, as a player's setup does.

Releasing a car: its entry moves from the private file into newer_cars.json (its "rev" raised, the car named in
a pack), its "port_hashes" row is dropped, and content\\inventory.json is rebuilt.

    load(unreleased_too=True)   the registry: newer_cars.json's, the unreleased cars appended to its "cars"
    unreleased()            the unreleased cars' private file ({"cars": []} when absent)
    unreleased_media()      the unreleased cars' media names, lower case
    save(reg)               writes a registry from load() back, each car to the file it came from
    dev_cars()              the development-only cars, each "variant_of" entry laid over its base car (below)
    held_back_media()       the media names no shipped file may hold: the unreleased cars and the development-only ones

A private file holds development-only cars: built for the developer's own profiles, never for a pack, setup, a
release (stricter than unreleased: never meant to ship). load() takes them only with
FM4EVER_DEV_CARS=1 in the environment; save() never writes them (the file is edited by hand). An entry may be a variant
of another registered car: {"media": ..., "variant_of": <that car's media>, ...} starts from a copy of that car's entry
and replaces the keys it gives (whole values; "variant_drop": [keys] removes the base's keys). Every guard that keeps
the unreleased cars out (setup's converter staging and the release tools) keeps these out too.


Stdlib only.
"""
import copy
import json
import os
from pathlib import Path

HERE = Path(__file__).resolve().parent
PUBLIC = HERE / "newer_cars.json"
UNRELEASED = HERE / "newer_cars_unreleased.json"
DEV = HERE / "newer_cars_dev.json"
DEV_ENV = "FM4EVER_DEV_CARS"


def _read(path):
    return json.loads(Path(path).read_text(encoding="utf-8-sig"))


def dev_media(path=DEV):
    """The development-only cars' media names, lower case (the file read whatever the environment says)."""
    return {c["media"].lower() for c in _read(path).get("cars", [])} if Path(path).is_file() else set()


def held_back_media(private=UNRELEASED, dev=DEV):
    """Media names (lower case) no shipped file may name: the unreleased cars and the development-only ones."""
    return unreleased_media(private) | dev_media(dev)


def dev_cars(base_cars, path=DEV):
    """Cars, each "variant_of" entry resolved against base_cars (the registry's other cars)."""
    if not Path(path).is_file():
        return []
    by_media = {c["media"].lower(): c for c in base_cars}
    out = []
    for c in _read(path).get("cars", []):
        if c.get("variant_of"):
            base = by_media.get(c["variant_of"].lower())
            if base is None:
                raise SystemExit(f"{Path(path).name}: {c['media']} is a variant of {c['variant_of']}, which no registry has")
            car = copy.deepcopy(base)
            for k in c.get("variant_drop", []):
                car.pop(k, None)
            car.update({k: copy.deepcopy(v) for k, v in c.items() if k != "variant_drop"})
            # the base's freeze and pack bookkeeping are its own, never the variant's
            for k in ("signed_off", "signed_off_why", "rev_note"):
                if k not in c:
                    car.pop(k, None)
        else:
            car = copy.deepcopy(c)
        car["dev_only"] = True
        out.append(car)
    return out


def unreleased(path=UNRELEASED):
    return _read(path) if Path(path).is_file() else {"cars": []}


def unreleased_media(path=UNRELEASED):
    return {c["media"].lower() for c in unreleased(path).get("cars", [])}


def load(unreleased_too=True, path=PUBLIC, private=UNRELEASED):
    reg = _read(path) if Path(path).is_file() else {"cars": [], "packs": []}
    if unreleased_too:
        extra = unreleased(private).get("cars", [])
        have = {c["media"].lower() for c in reg.get("cars", [])}
        both = sorted(have & {c["media"].lower() for c in extra})
        if both:
            raise SystemExit(f"{Path(private).name} and {Path(path).name} both hold {', '.join(both)}: a released car's "
                             f"entry leaves {Path(private).name}")
        reg["cars"] = reg.get("cars", []) + extra
    # development-only cars: only when asked for, never in a released file
    held = sorted({c["media"].lower() for c in reg.get("cars", [])} & dev_media())
    if held:
        raise SystemExit(f"{', '.join(held)}: a development-only car in {Path(path).name} or "
                         f"{Path(private).name}")
    if os.environ.get(DEV_ENV) == "1":
        reg["cars"] = reg.get("cars", []) + dev_cars(reg.get("cars", []))
    return reg


def _write(path, doc):
    # LF as the repository keeps it (write_text's default newline is CRLF on Windows)
    Path(path).write_text(json.dumps(doc, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")


def save(reg, path=PUBLIC, private=UNRELEASED):
    """A registry from load(): each car back to its own file (a new car to newer_cars.json)."""
    mine = unreleased_media(private)
    # development-only cars are never written back (is edited by hand)
    reg = dict(reg, cars=[c for c in reg["cars"] if not c.get("dev_only") and c["media"].lower() not in dev_media()])
    pub = dict(reg, cars=[c for c in reg["cars"] if c["media"].lower() not in mine])
    _write(path, pub)
    if mine:
        doc = unreleased(private)
        doc["cars"] = [c for c in reg["cars"] if c["media"].lower() in mine]
        _write(private, doc)
