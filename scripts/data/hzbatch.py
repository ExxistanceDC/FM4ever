#!/usr/bin/env python3
"""Batch port of Forza Horizon cars to FM4: one registry, one shared strings pack, every car pack
rebuilt deterministically.

    python hzbatch.py list                          the registry (scripts\\data\\horizon_ports.json)
    python hzbatch.py allocate [--write]            fill missing car ids / offers / packages and check
                                                    every allocation against FM4 (disc + TU + all packs)
    python hzbatch.py build [MediaName ...]         strings pack, then every car (or the named ones; a newer Forza
                                                    game's car named is built by fm23car.py, --fm2023 <folder>,
                                                    and install / uninstall take it by name too; FM4ever Setup)
    python hzbatch.py build-prep [MediaName ...] build in parts, for running the cars side by side (FM4ever
    Setup, python hzbatch.py build-car <MediaName> ...): build-prep does build's work before the cars,
    build-car python hzbatch.py build-finish builds cars of it (any order, several processes at once),
                                                    build-finish ends it; the same packs and batch.json as build,
                                                    and the parts' text in car order is build's
    python hzbatch.py verify [MediaName ...]        every pack offline, plus the cross-pack checks
    python hzbatch.py table                         the batch table (markdown) of the last build
    python hzbatch.py install <root> [--allow-player-profile] [--only MediaName ...] [--no-strings-pack]
    python hzbatch.py uninstall <root> [--allow-player-profile] [--only MediaName ...] [--keep-strings-pack]
    python hzbatch.py owned-pi --ids                the car ids for a measuring run (every port + controls)
    python hzbatch.py owned-pi <fm4 log> [--write]  the owned stock PI the game computed for each port
                                                    ("[pi] ... stock" lines of fm4_debug_pi_log) against
                                                    the pack's dealership PI; --write sets the registry's
                                                    pi_display and pi_index (the exact PerformanceIndex,
                                                    stored as it is) and card_ratings (the five ratings
                                                    of the "ratings" lines, which calibrate_ratings stores
                                                    as they are; then build, verify, install). It also
                                                    checks the log against FM4's own cars (--controls)

Registry rules: one entry per car, in build order (= database patch order, <offer> * 1000); new cars
are appended, never inserted, because a port counts the ids of the ports before it as taken.  A car
keeps its donor game's id unless FM4, an earlier port or another donor game's other car uses it, or it
lies above FM4's highest car (1637); then `allocate` takes the next id of 1500-1637 that no game and no
port uses, and when those run out the highest such id below 1500 (FM4's tables and disc thumbnails
mention none of them).  offer id / package = 4D530910480 + car id in hex (the 458
Spider's 4D53091048000614 = 1556), mapping id = car id * 10.  `flags` are hzcar.py build options without
the dashes; `material_map` {Horizon material: FM4 material or null} is a car's own material choice;
`tires_from` names the car whose car-specific tyre models the port ships as its own (hzcar.py
--tires-from; a car's own Tire*<MediaName> are always shipped); `stripe_tints`
{body texture: "RRGGBB"} (written by a development tool) gives the factory colours on those textures their
StripeColors rows, so their stripes / contrast roof change live in the paint shop;
`underside_from` [materials] (with `underside_why`) turns the body's underside in those materials into
`undercarriage`, which casts FM4's drop shadow (hzcar.py --underside-from, hzmodelfix.py).
A template rim below 13" is made real-scale and gets remapped tyres without any registry key
(hzmodelfix.fit_small_rim).

Donor games (`game`, default fh1): fh1 = Forza Horizon (disc, title update, its download packs;
`source` dlc = a download), fh2 = Forza Horizon 2 for Xbox 360 (data\\fh2\\disc, --fh2-root), fh2ff =
Forza Horizon 2 Presents Fast & Furious (data\\fh2ff\\disc, --fh2ff-root), fm3 = Forza Motorsport 3
(data\\fm3: disc 1 and its packages, --fm3-root; its own PI offset, measured on FM3 ports only; a bank
only FM3 has is FSB3 or an older FSB4 and is shipped converted to FM4's FSB4 by fsb3to4.py). FM3
entries may carry: `sound_substitutes` {FM3 bank: FM4 bank} with `sound_why` (an FM4 bank instead of
the car's own; no entry needs it since the converter), `sound_from` (an FM4 car whose whole engine
tuning is used: the car has none in FM3's sources), `car_type`, `family_model`, `family_body`
(Data_Car classification in FM4's numbering, hzcar_db.fm3_classify), `model_cut` (with
`model_cut_why`: a carcut.py recipe that cuts and adds geometry on every build, e.g. the Boxster's top
taken off), the flag `fm4-needle-emission` (FM3's cockpit needle emission moved to FM4's scale) with
`needle_emission` (a value of its own instead of the rescaled one), the flag `fm4-metal-paint`
(cockpit_metal PaintScale, so FM3's metal colour shows). Any entry may carry `drag_from_sibling`: the
evidence that its FM4 sibling is the same body (the same model generation and kind of car, equal
Data_CarBody / BodyAeroLongitudinalDrag); the port then takes the sibling's Data_Car.GameDragScale
(hzcar_db.same_body_drag; FM4 gives every body one value). GameTorqueScale stays the port's unless the
entry also carries `torque_from_sibling`: the evidence that the port is a race livery of the sibling
with its engine data (FM4 balanced those with both scales together; hzcar_db.same_car_torque).
`tire_compounds_from` (with `tire_compounds_why`) names an FM4 car whose tyre-compound rows, stock and
upgrades, the port takes instead of the donor's (FH2 puts its road cars on compounds above FM4's;
hzcar_db.tire_compounds_from_car). `rows_from_sibling` [group, ...] (with `rows_from_sibling_why`):
physics rows the port takes from its FM4 sibling, by upgrade level (groups
hzcar_db.SIBLING_ROW_GROUPS: gearing, clutch, cmh, springs, aero, downforce, brakes;
hzcar_db.rows_from_sibling). An FM3 prototype that FM4 also has and that rates above R1 takes FM4's
own rebalance of the same car, as Turn 10 kept its prototypes inside R1. `kit_maker_rule` true (with
`kit_maker_rule_why`): the donor's kit rows on part maker 1 ("Stock", whose logo is FM4's HPD picture)
take FM4's maker, Forza on race kits, the car's own part maker on the rest (hzcar_db.kit_maker_rule).
`kit_makers` {upgrade table: {level: part maker}} (with `kit_makers_why`): a chosen maker on those kit
rows, after kit_maker_rule (hzcar_db.apply_kit_makers). `kit_parts` {bumper table: {level:
List_PartsStrings id}} (with `kit_parts_why`): those bumper rows name that part (a donor "remove
bumper" row with part string 0, which FM4 lacks, gets FM4's BumperFz 26 / BumperRz 53;
hzcar_db.apply_kit_parts). `kit_fixes` [names] (with `kit_fixes_why`): the car's fixes of kitfix.py's
table applied on every build (kit parts on the wrong texel, a removable bumper's shade left on the
body). `shader_values` {material: {parameter: number}} (with `shader_values_why`): those values set in
the car's shadersettings.xml after every other step (hzcar.shader_values; the Solstice's unlit
reversing lamps). `colour_shader_values` {"<colour Sequence>": {material: {parameter: number}}} (with
`colour_shader_values_why`): the same for one factory colour's colorshadersettings<n>.xml
(hzcar.colour_shader_values; the Gallardo Spyder's matte white). `split_pieces` (default true): every
model subsection of more than 20,000 indices split as FM4's own cars are built (carcut.split_pieces;
FM4 draws a bigger one in chunks and a chunk
starting on an odd strip triangle leaves a hole). Every
port converted before the split carries `split_pieces` false and builds as it did; new entries leave
the key out (on). `damage_table` FM4 car (with `damage_why`): that FM4 disc car's damage response in
carattribs.xml (DamageScalars, DamageScrape, CarDebris; the source's partDrop rows kept;
hzcar.damage_table). `dents` "synth" | "sibling": the body's per-vertex dent words made by
dentsynth.py, or FM4's own from the sibling's models where a vertex sits on one of the same part, made
elsewhere and throughout when the player's FM4 files lack the sibling (hzcar.apply_dents). `dash_from`
FM4 car (with `dash_from_why`; FM3 cars FM3 gives no scene): that car's dash scene, the cockpit's
digital_gauge screen fitted onto its window (hzcar.apply_dash_screen; the FM4 car may live in one of
FM4's packages). `dash_screen` {"islands_from": [materials], "tolerance_mm": n, "add_missing": bool}
(with dash_from and `dash_screen_why`) instead maps the cockpit's screen pieces point by point from
the FM4 car's screens: digital_gauge and the listed materials' pieces lying on the FM4 car's screen
surface (FM3's reflector shift lights and MoTeC glass) become digital_gauge, add_missing copies FM4's
screen pieces the port lacks (hzcar.apply_screen_islands). `dash_page` {"screens", "texts", "lights"}
(with `dash_page_why`; FM3 cars FM3 gives no scene and whose cockpit no FM4 car has): a scene of the
car's own, built from that description, on the cockpit's own windows and shift light lenses
(hzcar.dash_page_scene / apply_dash_page). Every port's six CamFollowLow* / CamFollowHigh* columns of
CameraOverrides are 0, so FM4's chase cameras use their default framing, as on 671 of FM4's 679 cars
(hzcar_db.fm4_chase_camera). An entry may carry `chase_camera` (with `chase_camera_why`): "sibling"
takes the FM4 sibling's six values instead (FM4 raises the camera on a few tall vehicles), "donor"
keeps the donor game's row. `countdown_anchor` ("grips", "grips_xy" or "eye", with
`countdown_anchor_why`) moves CarPartPositions PartId 9 to the donor cockpit's grips so the
countdown's in-car camera looks over the wheel, the race cockpit eye kept
(hzcar_db.apply_countdown_anchor); unset, nothing changes. `countdown_forward_m` (metres, with
`countdown_forward_m_why`) then moves PartId 9 that far forward, the race eye kept, so that camera is
in front of the driver's seat on a cramped race cabin (hzcar_db.apply_countdown_forward); unset,
nothing changes. `eye_raise_m` (meters, with `eye_raise_m_why`) moves the race cockpit eye alone that
far up, negative: down (hzcar_db.apply_eye_raise); unset, nothing changes. Horizon entries may carry
(unset, nothing changes): `needle_material` "gauge_needle" (the cockpit's needle parts from Horizon's
gauge_emissive to FM4's needle material, the dial faces unchanged; hzcar.needle_material) and
`window_glass` ("fm4": the car's <window><GlassColor> dropped, so FM4's default glass applies; a
number: that alpha with the car's own tint; hzcar.window_glass). Any entry may carry `shadow_parts`
[part names] (with `shadow_parts_why`): FM4's RemoveFromShadow cleared on those parts in the LOD1-5
body model, so they cast the race sun shadow as they do in photo mode (hzcar.shadow_parts); unset,
nothing changes. Any entry may carry `part_uv` {part: {material: [u, v]}} (with `part_uv_why`): one
part's subsections of one material drawn with that one texel of their sheet, in every body model
(hzcar.part_uv); unset, nothing changes. `part_materials` [{"part", "from", "to", "files", "lods"}]
renames one part's subsections of one material in the named model files (and, with `lods`, at those
LODs only), the entries in order; a source material the default map drops is kept for it by a
`material_map` of its name to itself (the F-150 Raptors' `reserved`), and with `split` {"count",
material: [[first, last], ...]} a subsection of merged materials is taken apart by triangle numbers
(the Scirocco R LCE's far exhaust); `uv_windows` [{"part", "material", "from", "to"}] maps that part's
triangles inside one UV rectangle onto another (a subsection of their own); `shader_drop` [blocks]
removes shadersettings.xml blocks (hzcar.apply_part_materials / shader_drop; each with its `_why`).
Every build warns about a shadersettings block that names a material in another letter case only (FM4
never reads it; hzcar.shader_case_check). `collision_from` FM4 car (with `collision_from_why`): that
car's collision spheres mapped onto the body and end spheres added, as a placeholder's are, whatever
the donor's sphere count (hzcar.fix_placeholder_collision; Horizon and FM3 ports). Every measure of a
car's spheres takes them as FM4 places them (hzcar.game_spheres: the <CollSpheres> PosOffset /
PosScale / RadiusScale applied), and verify notes a car whose walls stop further short of the body
than on any of FM4's own cars. Backfire flames (hzcar.apply_exhaust / backfire_direction; unset,
nothing changes): `exhaust_points` [[x, y, z], ...] (1 or 2 model-space points, with
`exhaust_points_why`) replace the LOD1-5 body model's backfire points; `lod0_from_lod1` [part names]
copies parts the source carries only at LOD1-5 into the LOD0 model from their LOD1 subsections;
`backfire_yaw` (radians) sets carattribs' OverrideBackireDirection with that BackfireYaw, pitch 0 (FM4
fires a flame out of the car box's nearest face, left, right or rear; the yaw turns it, mirrored on
the right). `driver_seat` {"butt_lod0": [x, y, z], "butt": [x, y, z], "lean", "scale"} (with
`driver_seat_why`; each part optional): the driver seen from outside, carattribs' ButtOffsetLOD0 (the
player's car), ButtOffset (every other car), BodyLean and BodyScale (hzcar.driver_seat; Horizon and
FM3 ports). An FM3 car without a carattribs.xml gets one with these alone.

`build` runs, in order: the strings pack (hzstrings.py), the database patch of every registry car in
registry order (each with the earlier ones as --other-patches; the donor's physics rows on FM4's scale,
hzcar_db.fm4_physics), `hzcar.py build --no-strings` per
selected car (log in <out>\\_batch\\logs), a check that the pack's patch equals the batch's, the engine
sound banks (a bank FM4 has nowhere is shipped from the donor game in the loose <offer>_pri_65 folder,
where FM4's own packs keep theirs; FM3's converted to FSB4), `hzcar.py verify`, and finally
<out>\\_batch\\batch.json.

`verify` also runs the digital-dash converter's self-test (hzdash.py selftest: every
Horizon / Horizon 2 dash scene converted, and FM3's under --fm3-root, the cars FM4
also has compared with FM4's own bytes), merges FM4's database with every port's
patch in patch order and checks that no port replaces another port's row and that
every car still resolves (hzcar_db.check_car), and lists the audio files several
packs ship under one game path with different bytes (the game sees one of them).

`install` copies the strings pack and every car pack whose last build verified into a
profile's content store; like hzcar.py it refuses data\\user unless --allow-player-profile
is given. `install`, `strings --install` and `uninstall` then bring the career races' extra
AI opponents up to date with the cars installed in that profile (event_fields.refresh, the
package 4d530910480f0002, rebuilt only when the installed packages changed; `install`
reports a failure there and goes on, the cars being in). Stdlib only.
"""
import argparse
import hashlib
import json
import re
import shutil
import subprocess
import os
import sys
from collections import OrderedDict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import hzcar                                       # noqa: E402  (content layout, install, profile guard)
import hzcar_db                                    # noqa: E402
import hzdash                                      # noqa: E402
import event_fields                                # noqa: E402  (the career races' extra AI opponents)
import fsb3to4                                   # noqa: E402
import hzstrings                                   # noqa: E402
import stfs                                        # noqa: E402
import xds                                         # noqa: E402
from fzip import FZip                              # noqa: E402

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
# FM4_DATA: another folder laid out like data\ (FM4ever Setup's staging on a player's PC);
# unset, data\ as always.
DATA = Path(os.environ["FM4_DATA"]) if os.environ.get("FM4_DATA") else ROOT / "data"
REGISTRY = HERE / "horizon_ports.json"
OFFER_BASE = 0x4D53091048000000
ID_POOL = range(1500, 1638)                        # FM4's own car-id range (its highest car is 1637)
ID_POOL_MORE = range(1499, 999, -1)                # then FM4's unused ids below it, highest first
UNICORN_OFFER = 4001


# --progress (FM4ever Setup): one machine-readable line per step, "@progress {json}", flushed at once.
def progress(args, **fields):
    if getattr(args, "progress", False):
        print("@progress " + json.dumps(fields), flush=True)


def load(path):
    return json.loads(Path(path).read_text(encoding="utf-8"))


def strings_args(args):
    """hzstrings.py's arguments from ours."""
    return argparse.Namespace(registry=args.registry, out=args.out, fm4_dlc=args.fm4_dlc,
                              hz_root=args.hz_root, hz_dlc=args.hz_dlc, hz_strings=args.hz_strings,
                              fm4_db=args.fm4_db, hz_db=args.hz_db, fm4_patches=args.fm4_patches,
                              hz_patches=args.hz_patches, fh2_root=args.fh2_root, fh2ff_root=args.fh2ff_root,
                              fm4_store=getattr(args, "fm4_store", None), names_cache=getattr(args, "names_cache", None),
                              cars_from_cache=getattr(args, "cars_from_cache", False))


def save(path, reg):
    Path(path).write_text(json.dumps(reg, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


NEWER_REGISTRY = HERE / "newer_cars.json"


def newer_registry():
    """The newer Forza games' cars (fm23car.py, newer_cars.json: its cars and their packs; newer_registry.py)."""
    import newer_registry
    return newer_registry.load() if NEWER_REGISTRY.is_file() else {"cars": [], "packs": []}


def cars_of(reg, names=None):
    """The registry's cars, or those named; a name may also be a newer Forza game's car (FM4ever Setup converts and
    installs them in the same run: build, install and uninstall take them by name only), marked "newer"."""
    cars = reg["cars"]
    if names:
        known = {c["media"].lower(): c for c in cars}
        for c in newer_registry()["cars"]:
            known.setdefault(c["media"].lower(), dict(c, game="fm2023", newer=True))
        missing = [n for n in names if n.lower() not in known]
        if missing:
            raise SystemExit(f"not in the registry: {', '.join(missing)}")
        return [known[n.lower()] for n in names]
    return cars


def class_letters(f):
    return {r[0]: r[1].replace("CLASS_", "") for r in f.execute("SELECT Id, BadgeTexturePathPrefix FROM CarClasses")}


# ----------------------------------------------------------------------------------------------
# list / allocate

def cmd_list(args):
    reg = load(args.registry)
    print(f"strings pack: {reg['strings_pack']}")
    for c in reg["cars"]:
        print(f"{c.get('car_id') or '-':>5} {c['media']:26} {hzcar_db.game_of(c)} {c.get('horizon_id') or '-':>5} "
              f"offer {c.get('offer') or '-':>3} {c.get('package') or '-':18} sibling {c.get('sibling') or '-':24} "
              f"{' '.join(c.get('flags', []))}" + ("" if c.get("install", True) else "  (not installed by default)"))
    return 0


def fm4_patch_numbers():
    nums = {int(p.name.split("_", 1)[0]) for p in hzcar_db.default_fm4_patches()}
    return nums | {900000000}                       # the unicorn unlock's execute patch


def fm4_name_keys(fm4_dlc):
    """Every key of Data_Car.str in FM4's newest string zip (all languages): the strings pack is built
    on it, so a port's name must hash to none of them (strtable.key_hash is 16 bits: IDS_DisplayName_1488
    and FM4's IDS_DisplayName_1089 share 0x1A5B)."""
    z = FZip(hzstrings.fm4_string_zips(fm4_dlc)[0][1])
    keys = set()
    for i in z.infos(["*/Data_Car.str"]):
        keys |= set(hzstrings.strtable.StrTable(z.read(i)).entries)
    z.close()
    return keys


def choose_names(car_id, taken):
    """(DisplayName, ModelShort) string names: IDS_DisplayName_<id> / IDS_ModelShort_<id>, or with a
    suffix _FH, _FH2, ... when the key is taken."""
    out = []
    for prefix in ("IDS_DisplayName_", "IDS_ModelShort_"):
        for suffix in [""] + ["_FH"] + [f"_FH{i}" for i in range(2, 100)]:
            name = f"{prefix}{car_id}{suffix}"
            k = hzstrings.strtable.key_hash(name)
            if k not in taken:
                taken.add(k)
                out.append(name)
                break
    return out


def allocate(args):
    reg = load(args.registry)
    f, _ = hzcar_db.fm4_db(args)
    dbs = hzstrings.donor_dbs(reg, args)
    fm4_ids = {r[0] for r in f.execute("SELECT Id FROM Data_Car")}
    donor_ids = {g: {r[0]: r[1] for r in d.execute("SELECT Id, MediaName FROM Data_Car")} for g, d in dbs.items()}
    hz_ids = set().union(*donor_ids.values())       # every donor game's car ids
    fm4_offers = {r[0] for r in f.execute("SELECT PubOfferingID FROM ContentOffers")}
    fm4_offer_ids = {r[0] for r in f.execute("SELECT OfferId FROM ContentOffers")}
    fm4_maps = {r[0] for r in f.execute("SELECT Id FROM ContentOffersMapping")}
    patch_nums = fm4_patch_numbers()
    problems, used = [], {"car": set(), "offer": set(), "offer_id": set(), "package": set(), "mapping": set()}
    sp = reg["strings_pack"]
    used["offer"] |= {sp["offer"], UNICORN_OFFER}
    used["package"] |= {sp["package"], "4d530910480f0001"}
    # the arcade cars' allocations (model3car.py, arcade_cars.json) are taken too
    arcade = hzstrings.arcade_cars()
    for c in arcade:
        for kind, key in (("car", "car_id"), ("offer", "offer"), ("offer_id", "offer_id"), ("package", "package"),
                          ("mapping", "mapping_id")):
            if c.get(key) is not None:
                used[kind].add(c[key])
    changed = 0
    next_offer = max([c["offer"] for c in reg["cars"] if c.get("offer")] + [41]) + 1
    fm4_keys = fm4_name_keys(args.fm4_dlc)
    name_keys = set(fm4_keys)
    for c in arcade:
        for n in c.get("string_names", []):
            name_keys.add(hzstrings.strtable.key_hash(n))
    for c in reg["cars"]:
        for n in c.get("string_names", []):
            name_keys.add(hzstrings.strtable.key_hash(n))
    for c in reg["cars"]:
        m = c["media"]
        game = hzcar_db.game_of(c)
        h = dbs[game]
        donor = "Horizon" if game == "fh1" else hzcar_db.GAME_NAMES[game]
        try:
            r = (hzcar_db.car_id_of(h, m),)
        except SystemExit:
            problems.append(f"{m}: not in {donor}'s Data_Car")
            continue
        if c.get("horizon_id") not in (None, r[0]):
            problems.append(f"{m}: registry horizon_id {c['horizon_id']} but {donor} says {r[0]}")
        if c.get("horizon_id") is None:
            c["horizon_id"] = r[0]
            changed += 1
        if c.get("car_id") is None:
            # the donor's id when FM4 does not use it and it lies in FM4's own range (its highest car is
            # 1637; Horizon's downloads go to 1685, FH2-360's new cars to 51536, and nothing shows FM4
            # accepts ids past its own), unless an earlier port or another donor game's other car has it
            port = next((x["media"] for x in reg["cars"] if x is not c and x.get("car_id") == r[0]), None)
            foreign = next((f"{hzcar_db.GAME_NAMES[g]}'s {ids[r[0]]}" for g, ids in donor_ids.items()
                            if g != game and r[0] in ids and ids[r[0]].lower() != m.lower()), None)
            if r[0] not in fm4_ids and r[0] not in used["car"] and r[0] <= max(fm4_ids) and not port and not foreign:
                c["car_id"] = r[0]
            else:
                taken_ids = {x.get("car_id") for x in reg["cars"]}
                pool = [i for i in list(ID_POOL) + list(ID_POOL_MORE) if i not in fm4_ids and i not in hz_ids
                        and i not in used["car"] and i not in taken_ids]
                c["car_id"] = pool[0]
                owner = f.execute("SELECT MediaName FROM Data_Car WHERE Id=?", (r[0],)).fetchone()
                why = (f"is FM4's {owner[0]}" if owner else f"is the port {port}'s" if port else f"is {foreign}"
                       if foreign else f"is above FM4's highest car id ({max(fm4_ids)})")
                note = (f"{donor} id {r[0]} {why}: renumbered to {pool[0]}"
                        + ("" if pool[0] in ID_POOL else f" (1500-{ID_POOL[-1]} are all taken: the highest free id "
                                                         f"below 1500)"))
                c["notes"] = note + (". " + c["notes"] if c.get("notes") else "")
            changed += 1
        if c.get("offer") is None:
            while next_offer in fm4_offers or next_offer in used["offer"] or next_offer * 1000 in patch_nums:
                next_offer += 1
            c["offer"] = next_offer
            next_offer += 1
            changed += 1
        for k, v in (("offer_id", f"{OFFER_BASE | c['car_id']:016X}"), ("package", f"{OFFER_BASE | c['car_id']:016x}"),
                     ("mapping_id", c["car_id"] * 10)):
            if c.get(k) is None:
                c[k] = v
                changed += 1
        if not c.get("string_names"):
            c["string_names"] = choose_names(c["car_id"], name_keys)
            changed += 1
        # checks
        cid = c["car_id"]
        for n in c["string_names"]:
            k = hzstrings.strtable.key_hash(n)
            if k in fm4_keys:
                problems.append(f"{m}: string name {n} has key 0x{k:04X}, used in FM4's Data_Car.str")
            if k in used.setdefault("name_key", set()):
                problems.append(f"{m}: string name {n} has key 0x{k:04X}, used by another port")
            used["name_key"].add(k)
        if cid in fm4_ids:
            problems.append(f"{m}: car id {cid} is an FM4 car")
        # (Horizon ports were checked against Horizon's ids when they were allocated; FH2-360 reuses some of
        # their numbers for its own new cars, which then get new ids themselves)
        if cid != r[0] and cid in (set(donor_ids[game]) if game == "fh1" else hz_ids):
            problems.append(f"{m}: car id {cid} is another {donor} car's id (a later port of it would clash)")
        for kind, val in (("car", cid), ("offer", c["offer"]), ("offer_id", c["offer_id"]), ("package", c["package"]),
                          ("mapping", c["mapping_id"])):
            if val in used[kind]:
                problems.append(f"{m}: {kind} {val} used twice")
            used[kind].add(val)
        if c["offer"] in fm4_offers or c["offer"] * 1000 in patch_nums:
            problems.append(f"{m}: offer {c['offer']} (patch {c['offer'] * 1000}) is FM4's")
        if int(c["offer_id"], 16) in fm4_offer_ids:
            problems.append(f"{m}: offer id {c['offer_id']} is FM4's")
        if c["mapping_id"] in fm4_maps:
            problems.append(f"{m}: ContentOffersMapping id {c['mapping_id']} is FM4's")
        if len(c["package"]) > 42 or c["package"] != c["offer_id"].lower():
            problems.append(f"{m}: package {c['package']} is not the offer id in lower case")
        if not c.get("sibling"):
            problems.append(f"{m}: no FM4 sibling chosen")
        elif not f.execute("SELECT 1 FROM Data_Car WHERE MediaName=?", (c["sibling"],)).fetchone():
            problems.append(f"{m}: sibling {c['sibling']} is not an FM4 car")
    for c in reg["cars"]:
        print(f"{c.get('car_id') or '-':>5} {c['media']:26} hz {c.get('horizon_id') or '-':>5} offer {c.get('offer') or '-':>3} "
              f"{c.get('offer_id') or '-':17} map {c.get('mapping_id') or '-':>6} sibling {c.get('sibling')}")
    for p in problems:
        print("PROBLEM " + p)
    if args.write and changed and not problems:
        save(args.registry, reg)
        print(f"registry updated ({changed} fields): {args.registry}")
    elif changed:
        print(f"{changed} fields would be filled; run with --write")
    print("OK" if not problems else f"{len(problems)} problem(s)")
    return 1 if problems else 0


# ----------------------------------------------------------------------------------------------
# engine sound banks

class Banks:
    """Where each engine sound bank is: FM4's disc, one of FM4's content packages (disc 2 or the
    downloads; the banks sit in their loose <tag>_pri_65\\Media\\audio\\cars\\Engines\\Soundbanks\\LOD1),
    or only the donor game (Horizon's disc and downloads, FH2-360's disc).  NA.fsb is FM4's own
    placeholder: FM4's NA_EngAmb_HT.xml names it for the Volt and the Leaf, and no game ships it
    (FH2-360's Tipo 61 uses the same file)."""

    def __init__(self, args):
        # the Horizon-engine games read from one file tree (FH2-360, FH2 Presents Fast & Furious)
        self.donor = {}
        for g in hzcar_db.TREE_ROOTS:
            eng = hzcar_db.tree_root(args, g) / "media" / "audio" / "cars" / "Engines"
            self.donor[g] = {p.name.lower(): p for p in (eng / "Soundbanks" / "LOD1").glob("*.fsb")}
        ht = FZip(Path(args.fm4_root) / "media" / "audio" / "cars" / "Engines" / "harmonictuning.zip")
        self.fm4_named = {b.decode().lower() for i in ht.infos() for b in re.findall(rb'<Soundbank name="([^"]+)"', ht.read(i))}
        ht.close()
        self.fm4 = {p.name.lower() for p in (Path(args.fm4_root) / "media" / "audio" / "cars" / "Engines" /
                                            "soundbanks" / "lod1").glob("*.fsb")}
        self.fm4_burbles = {p.name.lower() for p in (Path(args.fm4_root) / "media" / "audio" / "cars" / "Engines" /
                                                    "soundbanks" / "burbles").glob("*.fsb")}
        self.hz = {p.name.lower(): p for p in (Path(args.hz_root) / "media" / "audio" / "cars" / "Engines" /
                                              "Soundbanks" / "LOD1").glob("*.fsb")}
        # Horizon's downloadable packs keep their banks in the loose <offer>_pri_65 folder, as FM4's do
        for p in sorted(Path(args.hz_dlc).glob("*/Media/DLCZips/*_pri_65/Media/audio/cars/Engines/Soundbanks/LOD1/*.fsb")):
            self.hz.setdefault(p.name.lower(), p)
        self.donor["fh1"] = self.hz
        # Forza Motorsport 3: disc 1's banks and its packages' loose ones.  FSB3 or an older FSB4: a bank
        # only FM3 has is shipped converted by fsb3to4.py.
        fm3 = Path(getattr(args, "fm3_root", None) or hzcar_db.FM3_ROOT)
        self.donor["fm3"] = {p.name.lower(): p for p in sorted(fm3.glob("disc1/Media/Audio/cars/Engines/Soundbanks/*/*.fsb"))
                             + sorted(fm3.glob("packs/*/[Mm]edia/[Aa]udio/cars/Engines/Soundbanks/*/*.fsb"))}
        self.packs = {}
        # Which FM4 pack has which bank: the dev build's index when frozen (a player's packages are
        # installed, not lying in folders; and a bank's place must not depend on which packs a player has)
        frozen = hzcar_db._frozen().get("fm4", {}).get("banks", {}).get("packs")
        if frozen is not None:
            self.packs = {k: list(v) for k, v in frozen.items()}
            return
        pkgs = sorted(Path(args.fm4_disc2).glob("*")) + sorted(Path(args.fm4_downloads).glob("*"))
        for p in pkgs:
            if not p.is_file():
                continue
            try:
                s = stfs.Stfs(p)
            except ValueError:
                continue
            offer = next((s.path_of(i).split("/")[-1].split(".")[0] for i, e in enumerate(s.entries)
                          if s.path_of(i).lower().endswith(".puboffer")), "?")
            label = f"{s.display_name} (offer {offer})"
            for i, e in enumerate(s.entries):
                path = s.path_of(i).lower()
                if not e["dir"] and re.search(r"/soundbanks/lod1/[^/]+\.fsb$", path):
                    self.packs.setdefault(path.rsplit("/", 1)[1], []).append(label)
            s.f.close()
        if os.environ.get("FM4_FREEZE_RECORD"):
            hzcar_db.frozen("fm4", "banks", "packs", lambda: self.packs)

    def where(self, bank, game="fh1"):
        b = bank.lower()
        if b in self.fm4:
            return "FM4 disc"
        if b in self.packs:
            return "FM4 pack: " + "; ".join(sorted(set(self.packs[b])))
        if b in self.donor[game]:
            return "Horizon only" if game == "fh1" else f"{hzcar_db.GAME_NAMES[game]} only"
        if b in self.fm4_named:
            return "none: FM4's own placeholder (FM4's harmonic tuning names it, no game ships it)"
        return "missing"


def car_banks(stage, media, fm4_root, banks, game="fh1"):
    """[(HT file, bank, wavebank, where)] for the car's engine tuning in the stage folder."""
    et = stage / "media" / "audio" / "cars" / "Engines" / "EngineTuning" / f"{media}_ET.xml"
    text = et.read_text(encoding="latin-1")
    hts = sorted(set(re.findall(r'"([^"]+_HT\.xml)"', text)))
    fm4_ht = FZip(Path(fm4_root) / "media" / "audio" / "cars" / "Engines" / "harmonictuning.zip")
    fm4_names = {i.filename.split("/")[-1].lower(): i for i in fm4_ht.infos()}
    out = []
    for ht in hts:
        shipped = stage / "media" / "audio" / "cars" / "Engines" / "HarmonicTuning" / ht
        data = shipped.read_bytes() if shipped.is_file() else fm4_ht.read(fm4_names[ht.lower()])
        for bank in re.findall(rb'<Soundbank name="([^"]+)"', data):
            out.append((ht, bank.decode(), banks.where(bank.decode(), game)))
        for wb in re.findall(rb'<Wavebank name="([^"]+)"', data):
            w = wb.decode()
            if w.lower() not in banks.fm4_burbles:
                out.append((ht, w, "wavebank missing from FM4's burbles"))
    fm4_ht.close()
    return out


# ----------------------------------------------------------------------------------------------
# Horizon's downloadable cars

def dlc_packs(hz_dlc):
    """{package folder (first 8 hex digits): (offer, main zip)} of Horizon's downloaded packs."""
    out = {}
    for z in Path(hz_dlc).glob("*/Media/DLCZips/*_pri_65.zip"):
        tag = z.stem.split("_pri_")[0]
        if tag.isdigit():
            out[z.parents[2].name] = (int(tag), z)
    return out


def car_pack(packs, reg, c):
    """(offer, main zip) of a download car's pack: its own (horizon_pack), else the first pack the registry's
    horizon_pack_copies lists as holding the same cars (the October Car Pack for the LCE: Day1 DLC Pack)."""
    for tag in [c["horizon_pack"]] + reg.get("horizon_pack_copies", {}).get(c["horizon_pack"], []):
        if tag in packs:
            return packs[tag]
    raise SystemExit(f"{c['media']}: no download pack {c['horizon_pack']} (or a copy of it) in the staged packs")


def make_dlc_root(args, cars):
    """A tree shaped like Horizon's disc for the cars of Horizon's downloadable packs, so `hzcar.py
    build --hz-root <it>` converts them unchanged: media\\cars\\<MediaName>.zip and
    media\\wheels\\<MediaName>.zip (the car's folders out of its pack's <offer>_pri_65.zip, names relative
    as in the disc's per-car zips), the three audio tuning zips (the disc's entries, then every pack's in
    offer order, as Horizon's mounts override them), media\\ui\\Textures.zip with the cars' thumbnails, and
    the disc zips of FM4 siblings on Horizon's disc (lamp-material pairs).  Engine banks stay where they
    are (Banks reads the packs' loose folders)."""
    from fzip import write_zip
    root = Path(args.hz_dlc_root) / "media"
    disc = Path(args.hz_root) / "media"
    packs = dlc_packs(args.hz_dlc)
    reg = load(args.registry)
    # made again only when something it reads changed: the packs, the disc zips, the cars' entries and this
    # code, by path, size and time; the files it made are checked by size
    stamp_file = Path(args.hz_dlc_root) / "dlcroot-stamp.json"

    def stamp(p):
        p = Path(p)
        if not p.is_file():
            return [str(p), None]
        st = p.stat()
        return [str(p.resolve()), st.st_size, st.st_mtime_ns]
    reads = [zp for _, zp in sorted(packs.values(), key=lambda v: str(v[1]))]
    reads += [disc.joinpath(*r) for r in (("audio", "cars", "CarModelTuning.zip"),
                                          ("audio", "cars", "Engines", "EngineTuning.zip"),
                                          ("audio", "cars", "Engines", "HarmonicTuning.zip"))]
    for c in cars:
        reads.append(disc / "cars" / f"{c['sibling']}.zip")
        reads += [disc / "wheels" / f"Tire{x}{n}.zip" for n in sorted({c.get("tires_from"), c.get("sibling")} - {None})
                  for x in "ABC"]
    code = [hashlib.sha1(Path(m.__file__).read_bytes()).hexdigest() for m in (sys.modules[__name__],
                                                                               sys.modules[write_zip.__module__])]
    key = hashlib.sha1(json.dumps([[stamp(p) for p in reads], code, reg.get("horizon_pack_copies", {}),
                                   [{k: c.get(k) for k in ("media", "horizon_pack", "horizon_id", "sibling", "tires_from")}
                                    for c in cars]], sort_keys=True, default=str).encode("utf-8")).hexdigest()
    try:
        old = json.loads(stamp_file.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        old = None
    if old and old.get("key") == key and all(Path(p).is_file() and Path(p).stat().st_size == n
                                             for p, n in old.get("files", {}).items()):
        for c in cars:
            offer, zp = car_pack(packs, reg, c)
            print(f"  {c['media']}: from {zp.parents[2].name} ({offer}_pri_65.zip)")
        print(f"  {root}: {len(cars)} cars, {old.get('thumbnails')} thumbnails")
        return
    if stamp_file.is_file():
        stamp_file.unlink()                         # a run stopped half-way leaves no stamp
    made = []

    def wz(p, ents):
        write_zip(p, ents)
        made.append(p)

    def cp(a, b):
        shutil.copyfile(a, b)
        made.append(b)
    thumbs = []
    for c in cars:
        offer, zp = car_pack(packs, reg, c)
        z = FZip(zp)
        infos = list(z.infos())
        for kind in ("cars", "wheels"):
            pre = f"media/{kind}/{c['media']}/".lower()
            ents = [(i.filename[len(pre):], z.read(i)) for i in infos if i.filename.lower().startswith(pre)]
            if not ents:
                raise SystemExit(f"{c['media']}: no media/{kind}/ folder in {zp}")
            out = root / kind / f"{c['media']}.zip"
            out.parent.mkdir(parents=True, exist_ok=True)
            wz(out, ents)
        tn = f"media/ui/textures/thumbnails/thumbnail_{c['horizon_id']}.xds"
        t = next((i for i in infos if i.filename.lower() == tn), None)
        if t is not None:
            thumbs.append((f"Thumbnails/Thumbnail_{c['horizon_id']}.xds", z.read(t)))
        # car-specific tyres: the car's own folders in its pack, then the disc's of tires_from / sibling
        for x in "ABC":
            pre = f"media/wheels/tire{x}{c['media']}/".lower()
            ents = [(i.filename[len(pre):], z.read(i)) for i in infos if i.filename.lower().startswith(pre)]
            if ents:
                wz(root / "wheels" / f"Tire{x}{c['media']}.zip", ents)
        z.close()
        sib = disc / "cars" / f"{c['sibling']}.zip"
        if sib.is_file():
            cp(sib, root / "cars" / sib.name)
        for name in {c.get("tires_from"), c.get("sibling")} - {None}:
            for x in "ABC":
                tz = disc / "wheels" / f"Tire{x}{name}.zip"
                if tz.is_file():
                    cp(tz, root / "wheels" / tz.name)
        print(f"  {c['media']}: from {zp.parents[2].name} ({offer}_pri_65.zip)")
    (root / "ui").mkdir(parents=True, exist_ok=True)
    wz(root / "ui" / "Textures.zip", thumbs)
    for rel, pre in ((("audio", "cars", "CarModelTuning.zip"), "media/audio/cars/carmodeltuning/"),
                     (("audio", "cars", "Engines", "EngineTuning.zip"), "media/audio/cars/engines/enginetuning/"),
                     (("audio", "cars", "Engines", "HarmonicTuning.zip"), "media/audio/cars/engines/harmonictuning/")):
        ents = OrderedDict()
        dz = FZip(disc.joinpath(*rel))
        for i in dz.infos():
            ents[i.filename.lower()] = (i.filename, dz.read(i))
        dz.close()
        for tag, (offer, zp) in sorted(packs.items(), key=lambda kv: kv[1][0]):
            z = FZip(zp)
            for i in z.infos():
                if i.filename.lower().startswith(pre):
                    b = i.filename[len(pre):]
                    ents[b.lower()] = (b, z.read(i))
            z.close()
        out = root.joinpath(*rel)
        out.parent.mkdir(parents=True, exist_ok=True)
        wz(out, list(ents.values()))
    print(f"  {root}: {len(cars)} cars, {len(thumbs)} thumbnails")
    stamp_file.write_text(json.dumps({"key": key, "thumbnails": len(thumbs),
                                     "files": {str(p): Path(p).stat().st_size for p in made}}, indent=0)
                          + "\n", encoding="utf-8")


# ----------------------------------------------------------------------------------------------
# build

def run(cmd, log_path):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8",
                       errors="replace", cwd=str(ROOT))
    Path(log_path).parent.mkdir(parents=True, exist_ok=True)
    Path(log_path).write_text(p.stdout, encoding="utf-8")
    return p.returncode, p.stdout


def run_hzcar(argv, log_path):
    """`hzcar.py <argv>` in this process (one interpreter start less a car), its output and exit code as run()
    gives them: printed text, SystemExit's message or code, a fault's traceback with exit code 1."""
    import contextlib
    import io
    import traceback
    buf = io.StringIO()
    old_argv = sys.argv
    sys.argv = [str(HERE / "hzcar.py")] + [str(a) for a in argv]
    rc = 0
    try:
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):
            try:
                r = hzcar.main()
                rc = r if isinstance(r, int) else (0 if r is None else 1)
            except SystemExit as e:
                if e.code is None:
                    rc = 0
                elif isinstance(e.code, int):
                    rc = e.code
                else:
                    print(e.code, file=sys.stderr)
                    rc = 1
            except Exception:
                traceback.print_exc()
                rc = 1
    finally:
        sys.argv = old_argv
    text = buf.getvalue()
    Path(log_path).parent.mkdir(parents=True, exist_ok=True)
    Path(log_path).write_text(text, encoding="utf-8")
    return rc, text


def common_paths(args, car=None):
    if car and hzcar_db.game_of(car) == "fm3":
        # Forza Motorsport 3: data\fm3 (disc 1 and the packages); models through fm3conv
        return ["--game", "fm3", "--fm3-root", str(args.fm3_root), "--hz-root", str(args.fm3_root),
                "--fm4-root", args.fm4_root, "--fm4-dlc", args.fm4_dlc]
    if car and hzcar_db.game_of(car) in hzcar_db.TREE_ROOTS:
        # FH2-360 / FH2 Presents Fast & Furious: the game's file tree and database, no patches (no title
        # update, no downloads)
        g = hzcar_db.game_of(car)
        return ["--hz-root", str(hzcar_db.tree_root(args, g)), "--hz-db", str(hzcar_db.tree_db_path(args, g)),
                "--hz-patches", "--fm4-root", args.fm4_root, "--fm4-dlc", args.fm4_dlc]
    hz = args.hz_dlc_root if car and car.get("source") == "dlc" else args.hz_root
    return ["--hz-root", hz, "--fm4-root", args.fm4_root, "--fm4-dlc", args.fm4_dlc]


def pi_offset_of(reg, f, dbs, games=hzcar_db.HORIZON_GAMES):
    """(display offset, evidence): the mean of (PI the game computes for the owned car - the fit's
    estimate) over the ports measured in game (registry `pi_display`).  The dealership PI should be the
    owned car's, so event class filters agree with how the port drives.  dbs:
    {game: donor database}; each measured car's fit uses its own game's.  `games`: the donor games the
    offset is measured over and applies to (the Horizon games share theirs, FM3 has its own: its rows
    come from FM4's own franchise lineage, downforce cause does not apply).
    Every port is measured and the physics is on FM4's scale:
    the offset is +0.6 (Horizon / FH2, 72 ports) and +2.0 (FM3, 84) and only serves a new port until
    it is measured."""
    classes = hzcar_db.class_table(f)
    pts = []
    for c in reg["cars"]:
        if hzcar_db.game_of(c) not in games or hzcar_db.game_of(c) not in dbs:
            continue
        # a car at FM4's floor (PI 0.0 = display 100, as FM4's 1963 Beetle) says nothing about an
        # offset: its owned PI is clamped there and its estimate extrapolates below it
        if c.get("pi_display") and c["pi_display"] > 100:
            h = dbs[hzcar_db.game_of(c)]
            if not h.execute("SELECT 1 FROM Data_Car WHERE Id=?", (c["horizon_id"],)).fetchone():
                # the car's pack isn't here (FM4ever Setup): left out of the mean, which serves only
                # ports without pi_display (none), so no port's figures change
                continue
            est = max(0.0, hzcar_db.pi_fit(f, h, c["horizon_id"])[0])
            pts.append((c["media"], c["pi_display"], hzcar_db.display_pi_exact(classes, est)))
    if not pts:
        return 0.0, []
    off = sum(m - e for _, m, e in pts) / len(pts)
    return round(off, 1), [f"{m}: owned {d}, fit {e:.1f} ({d - e:+.1f})" for m, d, e in pts]


CLASSIFY_FIELDS = (("car_type", "CarTypeID", "--car-type"), ("family_model", "FamilyModelID", "--family-model"),
                   ("family_body", "FamilyBodyID", "--family-body"))


def classify_of(c):
    """FM3 ports: the registry's explicit classification (hzcar_db.fm3_classify), None for the rest."""
    return {col: c[k] for k, col, _ in CLASSIFY_FIELDS if c.get(k) is not None} or None


def sibling_rows_of(c):
    """The registry's rows_from_sibling [group, ...] as hzcar_db.rows_from_sibling takes it, {group: evidence} (the
    entry's rows_from_sibling_why), or None."""
    groups = c.get("rows_from_sibling")
    if not groups:
        return None
    if not isinstance(groups, list) or not c.get("rows_from_sibling_why"):
        raise SystemExit(f"{c['media']}: rows_from_sibling is a list of groups, with rows_from_sibling_why")
    return {g: c["rows_from_sibling_why"] for g in groups}


def countdown_anchor_of(args, c, game):
    """(registry countdown_anchor, the donor cockpit's grips' midpoint) of a car, or None; the donor's
    file tree as common_paths gives it to hzcar.py."""
    if not c.get("countdown_anchor"):
        return None
    if game == "fm3":
        root = None
    elif game in hzcar_db.TREE_ROOTS:
        root = hzcar_db.tree_root(args, game)
    else:
        root = args.hz_dlc_root if c.get("source") == "dlc" else args.hz_root
    return c["countdown_anchor"], hzcar_db.donor_cockpit_grips(c["media"], game, root)


def patches_phase(reg, args, work):
    """Every registry car's database patch, in registry order, each with the earlier ones as `others`.
    Returns {media: (patch path or None, report or error)}."""
    f, _ = hzcar_db.fm4_db(args)
    dbs = hzstrings.donor_dbs(reg, args)
    classes = class_letters(f)
    args.pi_offset, evidence = pi_offset_of(reg, f, dbs)
    print(f"  PI offset {args.pi_offset:+.1f} display, from " + ("; ".join(evidence) or "no measured port"))
    args.pi_offsets = {g: args.pi_offset for g in hzcar_db.HORIZON_GAMES}
    if "fm3" in dbs:
        args.pi_offsets["fm3"], ev3 = pi_offset_of(reg, f, dbs, games=("fm3",))
        print(f"  FM3 ports: PI offset {args.pi_offsets['fm3']:+.1f} display, from " + ("; ".join(ev3) or "no measured port"))
    out, done = OrderedDict(), []
    (work / "patches").mkdir(parents=True, exist_ok=True)
    grown = None                                   # ports_db(done), grown by one patch a car
    for c in reg["cars"]:
        rep = OrderedDict()
        try:
            others = grown
            game = hzcar_db.game_of(c)
            if game not in dbs:
                # the donor game's files are not here (FM4ever Setup converts the games a player has)
                raise SystemExit(f"{hzcar_db.GAME_NAMES[game]}'s files are not here")
            h = dbs[game]
            rows = hzcar_db.convert(f, h, c["horizon_id"], c["offer"], int(c["offer_id"], 16), [c["mapping_id"]],
                                    rep, new_id=c["car_id"], others=others, names=c["string_names"],
                                    pi_display=c.get("pi_display"), pi_index=c.get("pi_index"), sibling=c.get("sibling"),
                                    pi_offset=args.pi_offsets[game], sibling_variant=c.get("sibling_variant", False),
                                    make=c.get("make"), game=game, classify=classify_of(c),
                                    stripe_tints=c.get("stripe_tints"), drag_from_sibling=c.get("drag_from_sibling"),
                                    torque_from_sibling=c.get("torque_from_sibling"),
                                    card_ratings=c.get("card_ratings"), chase_camera=c.get("chase_camera"),
                                    tire_compounds_from=c.get("tire_compounds_from"),
                                    rows_from_sibling_groups=sibling_rows_of(c),
                                    kit_maker_fix=bool(c.get("kit_maker_rule")), kit_makers=c.get("kit_makers"),
                                    kit_parts=c.get("kit_parts"),
                                    countdown_anchor=countdown_anchor_of(args, c, game),
                                    countdown_forward=c.get("countdown_forward_m"), eye_raise=c.get("eye_raise_m"))
        except (SystemExit, Exception) as e:
            # one car's rows failing (its donor files not all here) stops only that car
            err = str(e) if isinstance(e, SystemExit) else f"{type(e).__name__}: {e}"
            out[c["media"]] = (None, {"error": err})
            print(f"  {c['media']:26} DATABASE FAILED: {err}")
            continue
        p = work / "patches" / f"{c['offer'] * 1000}_merge.slt"
        hzcar_db.write_patch(f, rows, p)
        pi = rep["PI"]
        rep["class letter"] = classes.get(pi["class"], str(pi["class"]))
        out[c["media"]] = (p, rep)
        done.append(p)
        if grown is None:
            grown = hzcar_db.ports_db([])
        hzcar_db.ports_db_add(grown, p)
        print(f"  {c['media']:26} {p.name}: {rep['fm4 rows']} rows; PI {pi['display']} {rep['class letter']}"
              + (f"; {rep['car id renumbered']}" if "car id renumbered" in rep else "")
              + (f"; make {rep['make'].split(' (')[0]}" if "make" in rep else ""))
    return out


def parse_build_log(text):
    info = {"warnings": [], "unknown_materials": [], "dropped_blocks": [], "material_maps": [], "carattribs": "",
            "sibling_pairs": [], "subsections_dropped": 0}
    for line in text.splitlines():
        s = line.strip()
        if s.startswith("sound substitute: "):
            info.setdefault("sound_substitutes", []).append(s[len("sound substitute: "):].split(" (registry")[0])
        elif "(registry sound_from;" in s:
            info["sound_from"] = s
        elif s.startswith("classification: "):
            info["classification"] = s[len("classification: "):]
        if s.startswith("WARNING") and "unknown to FM4" in s:
            info["unknown_materials"].append(s)
        elif s.startswith("WARNING") or s.startswith("PROBLEM"):
            info["warnings"].append(s)
        elif s.startswith("shadersettings: dropped block"):
            info["dropped_blocks"].append(s.split("<")[1].split(">")[0])
        elif s.startswith("carattribs: elements vs FM4 sibling"):
            info["carattribs"] = s.split(": ", 1)[1]
        elif s.startswith("sibling ") and "->" in s:
            info["sibling_pairs"].append(s)
        m = re.search(r"subsections dropped \(material without FM4 equivalent\) (\d+)", s)
        if m:
            info["subsections_dropped"] += int(m.group(1))
        for a, b in re.findall(r"material (\S+) -> (\S+) \d+", s):
            if f"{a} -> {b}" not in info["material_maps"]:
                info["material_maps"].append(f"{a} -> {b}")
    return info


def classify_verify(text, allow_unknown=False):
    problems, warnings = [], []
    for line in text.splitlines():
        s = line.strip()
        if not s.startswith("PROBLEM "):
            continue
        s = s[8:]
        # the sibling is only a comparison: a category the sibling has and the port lacks is a
        # difference between two cars, not a defect of the pack; material names the registry accepted
        # (flag allow-unknown-materials, with its reason in the notes) are warnings too
        if re.match(r"List_Upgrade\w+: the sibling has \d+ rows, the port none", s) or "thumbnail" in s.lower() \
                or (allow_unknown and "unknown to FM4" in s):
            warnings.append(s)
        else:
            problems.append(s)
    return problems, warnings


def same_rows(a, b):
    import sqlite3

    def dump(p):
        db = sqlite3.connect(f"file:{Path(p).as_posix()}?mode=ro", uri=True)
        d = {t: sorted(repr(r) for r in db.execute(f"SELECT * FROM [{t}]"))
             for (t,) in db.execute("SELECT name FROM sqlite_master WHERE type='table'")}
        db.close()
        return d
    return dump(a) == dump(b)


def build_prepare(args):
    """`build` up to its cars: the strings pack, every registry car's database patch, the sound bank index and
    Horizon's download cars' tree (printed as `build` prints them). Returns the batch's context."""
    reg = load(args.registry)
    missing = [c["media"] for c in reg["cars"] if not all(c.get(k) for k in ("car_id", "offer", "offer_id", "package",
                                                                             "mapping_id", "horizon_id", "string_names"))]
    if missing:
        raise SystemExit(f"not allocated: {', '.join(missing)} (run hzbatch.py allocate --write)")
    out = Path(args.out)
    work = out / "_batch"
    work.mkdir(parents=True, exist_ok=True)
    # FM4's merged database made once for the batch and copied by every car's process (hzcar_db.fm4_db)
    os.environ.setdefault("FM4_FM4DB_CACHE", str((work / "fm4db").resolve()))
    sel = cars_of(reg, args.media)
    # the newer games' cars named too (FM4ever Setup): built by fm23car.py after the others (build_newer)
    newer = [c for c in sel if c.get("newer")]
    sel = [c for c in sel if not c.get("newer")]
    total = len(sel) + len(newer)
    if not args.skip_strings:
        progress(args, step="strings")
        print("== shared strings pack")
        rc = hzstrings.build(strings_args(args))
        if rc:
            raise SystemExit("strings pack failed")
    progress(args, step="patches")
    if newer and not sel:
        # only newer Forza cars: no registry car's rows or engine banks to make
        patches, banks = {}, None
    else:
        print("== database patches (registry order)")
        patches = patches_phase(reg, args, work)
        print("== sound bank index")
        banks = Banks(args)
        print(f"  FM4 disc {len(banks.fm4)}, FM4 packages {len(banks.packs)}, Horizon {len(banks.hz)}, "
              + ", ".join(f"{hzcar_db.GAME_NAMES[g]} {len(banks.donor[g])}" for g in hzcar_db.TREE_ROOTS))
    dlc = [c for c in sel if c.get("source") == "dlc" and patches[c["media"]][0] is not None]
    if dlc:
        print(f"== Horizon download cars: {args.hz_dlc_root}")
        make_dlc_root(args, dlc)
    return argparse.Namespace(reg=reg, work=work, sel=sel, newer=newer, total=total, patches=patches, banks=banks,
                              order=[c["media"] for c in reg["cars"]])


def build(args):
    ctx = build_prepare(args)
    state_path = ctx.work / "batch.json"
    state = load(state_path) if state_path.is_file() else {}
    for n, c in enumerate(ctx.sel):
        # --stop-file (FM4ever Setup's cancel): stop between cars, the finished ones kept
        if getattr(args, "stop_file", None) and Path(args.stop_file).exists():
            progress(args, step="stopped", done=n, total=ctx.total)
            print("== stopped (stop file)")
            break
        state[c["media"]] = build_car(args, c, n, ctx.total, car_plan(args, c, ctx.patches, ctx.order), ctx.banks,
                                      ctx.work)
    if ctx.newer:
        build_newer(args, ctx.newer, state, ctx.work, len(ctx.sel), ctx.total)
    return build_done(args, ctx.sel + ctx.newer, state, state_path)


def build_done(args, sel, state, state_path):
    """The end of `build`: batch.json, the done line and the cars that are not OK."""
    state_path.write_text(json.dumps(state, indent=2) + "\n", encoding="utf-8")
    ok = [m for m in (c["media"] for c in sel) if state.get(m, {}).get("status") == "OK"]
    progress(args, step="done", done=len(ok), total=len(sel))
    print(f"== {len(ok)} of {len(sel)} OK; state: {state_path}")
    for c in sel:
        if state.get(c["media"], {}).get("status") != "OK":
            print(f"  {c['media']}: {state.get(c['media'], {}).get('status')}")
    return 0 if len(ok) == len(sel) else 1


def car_plan(args, c, patches, order):
    """(record so far, hzcar.py build command, database patch) of one registry car, from the batch's patches; the
    command and patch are None when its database rows failed (the record says so)."""
    m = c["media"]
    game = hzcar_db.game_of(c)
    rec = OrderedDict([("media", m), ("name", c.get("name")), ("car_id", c["car_id"]),
                       ("horizon_id", c["horizon_id"]), ("offer", c["offer"]), ("package", c["package"]),
                       ("sibling", c.get("sibling")), ("flags", c.get("flags", []))])
    if game != "fh1":
        rec["game"] = game
    patch, rep = patches[m]
    if patch is None:
        rec["status"] = "FAILED (database): " + rep["error"]
        return rec, None, None
    rec["db"] = {k: (dict(rep[k]) if isinstance(rep[k], dict) else rep[k])
                 for k in ("car id renumbered", "make", "family ids FM4 does not list", "strings", "renumbered",
                           "shared engines kept as FM4 has them",
                           "shared drivetrains kept as FM4 has them", "leaf rows renumbered", "IsUnicorn",
                           "upgrade rows at levels FM4 has no upgrade for (Horizon rally parts), left out",
                           "ratings to FM4's scale", "classification", "cockpit eye", "fm4 rows", "fm4 tables",
                           "spec columns the donor leaves at -1", "chase camera", "countdown camera")
                 + hzcar_db.PHYSICS_REPORT_KEYS if k in rep}
    if "measured in game" in rep["PI"]:
        rec["db"]["PI measured in game"] = rep["PI"]["measured in game"]
    if "offset" in rep["PI"]:
        rec["db"]["PI offset"] = rep["PI"]["offset"]
    rec["pi"] = {"display": rep["PI"]["display"], "class": rep["class letter"], "fm4": rep["PI"]["fm4 estimate"],
                 "horizon": rep["PI"]["horizon"], "horizon class id": rep["PI"]["horizon class"]}
    earlier = [str(patches[x][0]) for x in order[:order.index(m)] if patches[x][0] is not None]
    cmd = [sys.executable, str(HERE / "hzcar.py"), "build", m, "--out", args.out, "--no-strings",
           "--car-id", str(c["car_id"]), "--offer", str(c["offer"]), "--offer-id", c["offer_id"],
           "--mapping-id", str(c["mapping_id"]), "--package", c["package"], "--sibling", c["sibling"],
           "--display", c.get("display") or f"{c.get('name', m)} ({hzcar_db.GAME_NAMES[game]})",
           "--string-names"] + c["string_names"] + common_paths(args, c)
    if c.get("material_map"):
        cmd += ["--material-map", ",".join(f"{k}={v or ''}" for k, v in c["material_map"].items())]
    if getattr(args, "fm4_store", None):
        cmd += ["--fm4-store", args.fm4_store]   # a donor's FM4 pack as installed (setup)
    if earlier:
        cmd += ["--other-patches"] + earlier
    if c.get("pi_display"):
        cmd += ["--pi-display", str(c["pi_display"])]
        if c.get("pi_index") is not None:
            cmd += ["--pi-index", repr(c["pi_index"])]
    elif args.pi_offsets.get(game):
        cmd += ["--pi-offset", str(args.pi_offsets[game])]
    if c.get("sibling_variant"):
        cmd += ["--sibling-variant"]
    if c.get("tires_from"):
        cmd += ["--tires-from", c["tires_from"]]
    if c.get("underside_from"):
        cmd += ["--underside-from", ",".join(c["underside_from"])]
    if c.get("stripe_tints"):
        cmd += ["--stripe-tints", ",".join(f"{k}={v}" for k, v in c["stripe_tints"].items())]
    if c.get("make"):
        cmd += ["--make", str(c["make"])]
    if c.get("drag_from_sibling"):
        cmd += ["--drag-from-sibling", c["drag_from_sibling"]]
    if c.get("torque_from_sibling"):
        cmd += ["--torque-from-sibling", c["torque_from_sibling"]]
    if c.get("tire_compounds_from"):
        cmd += ["--tire-compounds-from", c["tire_compounds_from"]]
    if sibling_rows_of(c):
        cmd += ["--rows-from-sibling", json.dumps(sibling_rows_of(c), sort_keys=True)]
    if c.get("kit_maker_rule"):
        cmd += ["--kit-maker-rule"]
    if c.get("kit_makers"):
        cmd += ["--kit-makers", json.dumps(c["kit_makers"], sort_keys=True)]
    if c.get("kit_parts"):
        cmd += ["--kit-parts", json.dumps(c["kit_parts"], sort_keys=True)]
    if c.get("kit_fixes"):
        cmd += ["--kit-fixes", ",".join(c["kit_fixes"])]
    if c.get("shader_values"):
        cmd += ["--shader-values", json.dumps(c["shader_values"], sort_keys=True)]
    if c.get("colour_shader_values"):
        cmd += ["--colour-shader-values", json.dumps(c["colour_shader_values"], sort_keys=True)]
    if not c.get("split_pieces", True):
        cmd += ["--split-pieces", "off"]
    if c.get("damage_table"):
        cmd += ["--damage-table", c["damage_table"]]
    if c.get("dents"):
        cmd += ["--dents", c["dents"]]
    if c.get("dash_from"):
        cmd += ["--dash-from", c["dash_from"]]
    if c.get("part_materials"):
        cmd += ["--part-materials=" + json.dumps(c["part_materials"], sort_keys=True)]
    if c.get("uv_windows"):
        cmd += ["--uv-windows=" + json.dumps(c["uv_windows"], sort_keys=True)]
    if c.get("shader_drop"):
        cmd += ["--shader-drop", ",".join(c["shader_drop"])]
    if c.get("collision_from"):
        cmd += ["--collision-from", c["collision_from"]]
    if c.get("dash_screen"):
        cmd += ["--dash-screen=" + json.dumps(c["dash_screen"], sort_keys=True)]
    if c.get("dash_page"):
        cmd += ["--dash-page=" + json.dumps(c["dash_page"], sort_keys=True)]
    if c.get("card_ratings"):
        cmd += ["--card-ratings", ",".join(f"{k}={v!r}" for k, v in c["card_ratings"].items())]
    if c.get("chase_camera"):
        cmd += ["--chase-camera", c["chase_camera"]]
    if c.get("countdown_anchor"):
        cmd += ["--countdown-anchor", c["countdown_anchor"]]
    if c.get("countdown_forward_m") is not None:
        cmd += ["--countdown-forward", repr(float(c["countdown_forward_m"]))]
    if c.get("eye_raise_m") is not None:
        cmd += ["--eye-raise=" + repr(float(c["eye_raise_m"]))]
    # (option=value: a value starting with '-', as most ports' DriverHandsOffset x, is otherwise read as an option)
    if c.get("hands_offset"):
        cmd += ["--hands-offset=" + ",".join(repr(float(v)) for v in c["hands_offset"])]
    if c.get("hands_spread") is not None:
        cmd += ["--hands-spread=" + repr(float(c["hands_spread"]))]
    if c.get("hands_scale") is not None:
        cmd += ["--hands-scale=" + repr(float(c["hands_scale"]))]
    if c.get("driver_seat"):
        cmd += ["--driver-seat=" + json.dumps(c["driver_seat"], sort_keys=True)]
    if c.get("needle_material"):
        cmd += ["--needle-material", c["needle_material"]]
    if c.get("window_glass") is not None:
        cmd += ["--window-glass", str(c["window_glass"])]
    if c.get("shadow_parts"):
        cmd += ["--shadow-parts", ",".join(c["shadow_parts"])]
    if c.get("part_uv"):
        cmd += ["--part-uv", ",".join(f"{p}/{m}={uv[0]!r}:{uv[1]!r}" for p, ms in c["part_uv"].items()
                                      for m, uv in ms.items())]
    if c.get("exhaust_points"):
        cmd += ["--exhaust-points=" + json.dumps(c["exhaust_points"])]
    if c.get("lod0_from_lod1"):
        cmd += ["--lod0-from-lod1", ",".join(c["lod0_from_lod1"])]
    if c.get("backfire_yaw") is not None:
        cmd += ["--backfire-yaw=" + repr(float(c["backfire_yaw"]))]
    # FM3: engine-sound substitutes for FSB3-only banks, another FM4 car's engine tuning, classification
    if c.get("sound_substitutes"):
        cmd += ["--sound-substitutes", ",".join(f"{k}={v}" for k, v in c["sound_substitutes"].items())]
    if c.get("sound_from"):
        cmd += ["--sound-from", c["sound_from"]]
    if c.get("model_cut"):
        cmd += ["--model-cut", c["model_cut"]]
    if c.get("needle_emission") is not None:
        cmd += ["--needle-emission", repr(c["needle_emission"])]
    for k, _, opt in CLASSIFY_FIELDS:
        if c.get(k) is not None:
            cmd += [opt, str(c[k])]
    cmd += [f"--{fl}" for fl in c.get("flags", [])]
    return rec, cmd, patch


def fm4_reads_of(media):
    """FM4ever Setup: the FM4 files read from here on are this car's (fm4reads.py)."""
    if os.environ.get("FM4_READS"):
        import fm4reads
        fm4reads.begin(media)


def build_car(args, c, n, total, plan, banks, work):
    """One registry car of `build` (the n-th of total), from its car_plan: hzcar.py build, the patch check, the engine
    sound banks, hzcar.py verify. Prints and reports as `build` does; returns its record."""
    m = c["media"]
    fm4_reads_of(m)
    progress(args, step="build", car=m, done=n, total=total)
    print(f"== {m} ({c['car_id']}, offer {c['offer']})")
    rec, cmd, patch = plan
    # every car ends with its "built" line, a failed one too (FM4ever Setup counts and names the cars that failed;
    # a car whose rows or build failed had none, so setup said nothing of it)
    if cmd is None:
        progress(args, step="built", car=m, status=rec["status"], done=n + 1, total=total)
        return rec
    game = hzcar_db.game_of(c)
    out = Path(args.out)
    rc, text = run(cmd, work / "logs" / f"{m}.build.txt")
    info = parse_build_log(text)
    rec["build"] = info
    if rc != 0:
        last = [ln for ln in text.strip().splitlines() if ln.strip()][-1:] or ["?"]
        rec["status"] = "FAILED (build): " + last[0]
        print(f"  BUILD FAILED: {last[0]}")
        progress(args, step="built", car=m, status=rec["status"], done=n + 1, total=total)
        return rec
    car_root = out / m
    stage, pkg = car_root / "stage", car_root / "pack" / c["package"]
    built_patch = stage / "media" / "db" / "patch" / f"{c['offer'] * 1000}_merge.slt"
    rec["patch matches batch"] = same_rows(built_patch, patch)
    # engine sound banks
    bl = car_banks(stage, m, args.fm4_root, banks, game)
    rec["banks"] = []
    loose = pkg / "Media" / "DLCZips" / f"{c['offer']}_pri_65"
    for ht, bank, where in bl:
        if where.endswith(" only"):
            dst = loose / "Media" / "audio" / "cars" / "Engines" / "Soundbanks" / "LOD1" / bank
            dst.parent.mkdir(parents=True, exist_ok=True)
            src_bank = banks.donor[game][bank.lower()]
            if game == "fm3":
                # FSB3 (XMA1) or FM3's older FSB4: rewritten in FM4's FSB4 form, the audio frames
                # unchanged (fsb3to4.py)
                data = src_bank.read_bytes()
                try:
                    conv, _ = fsb3to4.convert(data, src_bank.name)
                except fsb3to4.FsbError as e:
                    rec["banks"].append({"ht": ht, "bank": bank, "where": f"missing: FM3 only, not converted ({e})"})
                    continue
                dst.write_bytes(conv)
                where = (f"shipped from {hzcar_db.GAME_NAMES[game]}, {data[:4].decode()} converted to FM4's "
                         f"FSB4 (loose folder)")
            else:
                shutil.copyfile(src_bank, dst)
                where = f"shipped from {'Horizon' if game == 'fh1' else hzcar_db.GAME_NAMES[game]} (loose folder)"
        rec["banks"].append({"ht": ht, "bank": bank, "where": where})
    # verify
    vargs = ["verify", str(pkg), "--sibling", c["sibling"], "--tmp", str(work / "tmp")] + common_paths(args)
    vrc, vtext = run_hzcar(vargs, work / "logs" / f"{m}.verify.txt")
    probs, warns = classify_verify(vtext, "allow-unknown-materials" in c.get("flags", []))
    rec["verify problems"], rec["verify warnings"] = probs, warns
    main_zip = pkg / "Media" / "DLCZips" / f"{c['offer']}_pri_65.zip"
    rec["main zip"] = {"bytes": main_zip.stat().st_size,
                       "sha256": hashlib.sha256(main_zip.read_bytes()).hexdigest().upper()}
    bad_banks = [b for b in rec["banks"] if b["where"].startswith("missing") or b["where"].startswith("wavebank")]
    if probs or not rec["patch matches batch"] or bad_banks:
        rec["status"] = "FAILED (verify): " + "; ".join(probs[:3] + [f"bank {b['bank']} {b['where']}" for b in bad_banks]
                                                       + ([] if rec["patch matches batch"] else ["patch differs"]))
    else:
        rec["status"] = "OK"
    progress(args, step="built", car=m, status=rec["status"], done=n + 1, total=total)
    print(f"  {rec['status']}; PI {rec['pi']['display']} {rec['pi']['class']}; banks: "
          + ", ".join(f"{b['bank']} ({b['where'].split(':')[0]})" for b in rec["banks"])
          + (f"; unknown materials {len(info['unknown_materials'])}" if info["unknown_materials"] else ""))
    return rec


def build_newer(args, cars, state, work, first, total):
    """The newer Forza games' cars named (FM4ever Setup): `fm23car.py build` each, from the player's Forza Motorsport
    (2023) folder (--fm2023, the folder setup found; read in place) on the FM4 packs installed
    (--fm4-store), into <out>\\<MediaName>\\pack as fm23car.py writes it, which `install` takes. A pack
    (newer_cars.json "packs") is all or nothing: when one of its cars named here did not build, or the
    run stopped before it, none of them is installed. Their "built" lines come after the whole set, so
    the counts setup shows are the outcome. FM2023's own engine sounds are made inside fm23car.py's
    build from the same folder; a car whose sound could not be made is built with its sound donor's FM4
    banks and still counts as built: its "built" line says "what": "donor engine sound" (setup tells."""
    done = {}
    for k, c in enumerate(cars):
        if getattr(args, "stop_file", None) and Path(args.stop_file).exists():
            progress(args, step="stopped", done=first + k, total=total)
            print("== stopped (stop file)")
            break
        done[c["media"]] = newer_car(args, c, first + k, total, work)
    newer_done(args, cars, done, state, first, total)


def newer_car(args, c, n, total, work):
    """One newer Forza game's car of `build` (the n-th of total): `fm23car.py build`. Returns its record."""
    m = c["media"]
    fm4_reads_of(m)
    progress(args, step="build", car=m, done=n, total=total)
    print(f"== {m} ({c['car_id']}, offer {c['offer']}): Forza Motorsport (2023) {c['source']} on {c['donor']}")
    cmd = [sys.executable, str(HERE / "fm23car.py"), "build", m, "--out", args.out]
    if getattr(args, "fm2023", None):
        cmd += ["--fm2023", args.fm2023]
    if getattr(args, "fm4_store", None):
        cmd += ["--fm4-store", args.fm4_store]
    rc, text = run(cmd, work / "logs" / f"{m}.build.txt")
    rec = OrderedDict([("media", m), ("name", c.get("name")), ("car_id", c["car_id"]), ("offer", c["offer"]),
                       ("package", c["package"]), ("game", "fm2023"), ("donor", c["donor"])])
    if rc != 0:
        last = [ln for ln in text.strip().splitlines() if ln.strip()][-1:] or ["?"]
        rec["status"] = "FAILED (build): " + last[0]
        print(f"  BUILD FAILED: {last[0]}")
    else:
        main_zip = Path(args.out) / m / "pack" / c["package"] / "Media" / "DLCZips" / f"{c['offer']}_pri_65.zip"
        rec["main zip"] = {"bytes": main_zip.stat().st_size,
                           "sha256": hashlib.sha256(main_zip.read_bytes()).hexdigest().upper()}
        rec["status"] = "OK"
        # FM2023's own engine sound could not be made: the car is in with its sound donor's (FM4ever Setup
        # says how many)
        fell = [ln for ln in text.splitlines() if ln.startswith("SOUND_FALLBACK ")]
        if fell:
            rec["engine sound"] = "the sound donor's: " + fell[0].split(": ", 1)[-1]
        print("  OK" + ("; FM2023's engine sound could not be made, the sound donor's stays" if fell else ""))
    return rec


def newer_done(args, cars, done, state, first, total):
    """After the newer cars of `build`: each pack all or nothing, then their "built" lines and records."""
    for pack in newer_registry().get("packs", []):
        mine = [c["media"] for c in cars if c["media"] in pack["cars"]]
        bad = [m for m in mine if done.get(m, {}).get("status") != "OK"]
        for m in mine:
            if bad and m in done and done[m]["status"] == "OK":
                done[m]["status"] = f"FAILED (pack): {pack['name']} is all or nothing, and {bad[0]} did not build"
    for k, c in enumerate(cars):
        rec = done.get(c["media"])
        if rec is None:
            continue
        state[c["media"]] = rec
        extra = {"what": "donor engine sound"} if rec["status"] == "OK" and rec.get("engine sound") else {}
        progress(args, step="built", car=c["media"], status=rec["status"], done=first + k + 1, total=total, **extra)
        if rec["status"] != "OK":
            print(f"  {c['media']}: {rec['status']}")


# ----------------------------------------------------------------------------------------------
# build in parts (FM4ever Setup): build-prep, then build-car for every car (several at once, in any order),
# then build-finish. Each car is built by the same functions as in `build`, from the same plan, so the packs and
# batch.json are build's, and the parts' text, put together in car order, is build's text.

PARALLEL = "parallel.json"


def banks_json(banks):
    """The sound bank index (Banks) as JSON, for build-car."""
    if banks is None:
        return None
    return {"donor": {g: {k: str(p) for k, p in d.items()} for g, d in banks.donor.items()},
            "fm4_named": sorted(banks.fm4_named), "fm4": sorted(banks.fm4), "fm4_burbles": sorted(banks.fm4_burbles),
            "packs": banks.packs}


def banks_from_json(j):
    if j is None:
        return None
    b = Banks.__new__(Banks)
    b.donor = {g: {k: Path(p) for k, p in d.items()} for g, d in j["donor"].items()}
    b.hz = b.donor["fh1"]
    b.fm4_named, b.fm4, b.fm4_burbles = set(j["fm4_named"]), set(j["fm4"]), set(j["fm4_burbles"])
    b.packs = {k: list(v) for k, v in j["packs"].items()}
    return b


def cmd_build_prep(args):
    """build-prep [MediaName ...]: build's first part (build_prepare), then <out>\\_batch\\parallel.json: every car's
    plan (car_plan), the bank index, and the jobs in build's order (the n-th of total), which setup runs build-car with."""
    ctx = build_prepare(args)
    plans = OrderedDict((c["media"], car_plan(args, c, ctx.patches, ctx.order)) for c in ctx.sel)
    jobs = [{"media": c["media"], "n": n, "newer": False} for n, c in enumerate(ctx.sel)]
    jobs += [{"media": c["media"], "n": len(ctx.sel) + k, "newer": True} for k, c in enumerate(ctx.newer)]
    doc = {"total": ctx.total, "jobs": jobs, "banks": banks_json(ctx.banks),
           "plans": {m: [rec, cmd, None if patch is None else str(patch)] for m, (rec, cmd, patch) in plans.items()}}
    cars = ctx.work / "cars"
    cars.mkdir(exist_ok=True)
    for p in cars.glob("*.json"):
        p.unlink()                                 # an earlier batch's records
    (ctx.work / PARALLEL).write_text(json.dumps(doc) + "\n", encoding="utf-8")
    # the job list alone, for FM4ever Setup (plain JSON: a plan may hold a NaN, which only Python reads)
    (ctx.work / "jobs.json").write_text(json.dumps({"total": ctx.total, "jobs": jobs}, indent=1) + "\n", encoding="utf-8")
    return 0


def parallel_doc(work):
    return json.loads((work / PARALLEL).read_text(encoding="utf-8"), object_pairs_hook=OrderedDict)


def cmd_build_car(args):
    """build-car <MediaName> ...: those cars of the last build-prep, one after another, each as build builds it (its
    text and progress lines as build prints them); each record into <out>\\_batch\\cars\\<MediaName>.json. A car this
    script fails on is recorded as not built, with a "built" line (exit 0); another exit code means no record."""
    work = Path(args.out) / "_batch"
    os.environ.setdefault("FM4_FM4DB_CACHE", str((work / "fm4db").resolve()))
    doc = parallel_doc(work)
    reg = load(args.registry)
    jobs = {j["media"].lower(): j for j in doc["jobs"]}
    banks = None
    for name in args.media:
        job = jobs.get(name.lower())
        if job is None:
            raise SystemExit(f"{name}: not in {work / PARALLEL} (build-prep)")
        m = job["media"]
        c = cars_of(reg, [m])[0]
        try:
            if job["newer"]:
                rec = newer_car(args, c, job["n"], doc["total"], work)
            else:
                if banks is None:
                    banks = banks_from_json(doc["banks"])
                rec, cmd, patch = doc["plans"][m]
                rec = build_car(args, c, job["n"], doc["total"], (rec, cmd, patch and Path(patch)), banks, work)
        except Exception as e:
            # a fault of this script (build would have stopped here): the car is recorded as not built
            import traceback
            traceback.print_exc(file=sys.stdout)
            rec = OrderedDict([("media", m), ("status", f"FAILED (build): {type(e).__name__}: {e}")])
            if not job["newer"]:                   # a newer car's "built" line comes from build-finish
                progress(args, step="built", car=m, status=rec["status"], done=job["n"] + 1, total=doc["total"])
        p = work / "cars" / f"{m}.json"
        tmp = p.with_suffix(".tmp")
        tmp.write_text(json.dumps(rec) + "\n", encoding="utf-8")
        os.replace(tmp, p)
    return 0


def cmd_build_finish(args):
    """build-finish: build's end after the build-car runs of the last build-prep: the newer cars' packs all or nothing,
    batch.json (the cars in build's order) and the done line. A car with no record (not built: stopped) is left out,
    as build leaves out the cars after a stop."""
    work = Path(args.out) / "_batch"
    doc = parallel_doc(work)
    reg = load(args.registry)
    state_path = work / "batch.json"
    state = load(state_path) if state_path.is_file() else {}
    recs = OrderedDict()
    for j in doc["jobs"]:
        p = work / "cars" / f"{j['media']}.json"
        if p.is_file():
            recs[j["media"]] = json.loads(p.read_text(encoding="utf-8"), object_pairs_hook=OrderedDict)
    sel = [cars_of(reg, [j["media"]])[0] for j in doc["jobs"] if not j["newer"]]
    newer = [cars_of(reg, [j["media"]])[0] for j in doc["jobs"] if j["newer"]]
    if len(recs) < len(doc["jobs"]):
        # stopped before them, or their build-car process ended without a record (setup counts those as not built)
        missing = [j["media"] for j in doc["jobs"] if j["media"] not in recs]
        progress(args, step="stopped", done=len(recs), total=doc["total"])
        print(f"== not built (stopped, or their process ended early): {', '.join(missing)}")
    for c in sel:
        if c["media"] in recs:
            state[c["media"]] = recs[c["media"]]
    if newer:
        newer_done(args, newer, {c["media"]: recs[c["media"]] for c in newer if c["media"] in recs}, state, len(sel),
                   doc["total"])
    return build_done(args, sel + newer, state, state_path)


# ----------------------------------------------------------------------------------------------
# verify (cross-pack)

def shared_audio(reg, out, sel, problems):
    """Engine sound files across all built packs.  Every bank a selected pack ships must read as FM4's
    FSB4 with XMA2 packets (fsb3to4.py).  A bank or harmonic tuning several packs ship under one game
    path is seen once by the game (each loose folder and main zip mounts at game:\\): listed when the
    bytes differ.  Not a problem in itself (e.g. Horizon's and FM3's 8N1_E92M3_Int.fsb hold the same
    17 recordings in the same order), but whichever copy the game finds serves every car."""
    print("== engine sound files in the packs")
    seen = OrderedDict()
    nbanks = 0
    for c in reg["cars"]:
        pkg = out / c["media"] / "pack" / c["package"]
        dz = pkg / "Media" / "DLCZips"
        main = dz / f"{c['offer']}_pri_65.zip"
        if not main.is_file():
            continue
        loose = dz / f"{c['offer']}_pri_65"
        for p in sorted(loose.rglob("*.fsb")) if loose.is_dir() else []:
            data = p.read_bytes()
            key = p.relative_to(loose).as_posix().lower()
            seen.setdefault(key, []).append((c["media"], hashlib.sha1(data).hexdigest()[:12]))
            if c in sel:
                nbanks += 1
                try:
                    bank = fsb3to4.Bank(data, p.name)
                    if bank.magic != b"FSB4" or (hzcar_db.game_of(c) == "fm3" and bank.flags != fsb3to4.FM4_BANK_FLAGS):
                        raise fsb3to4.FsbError(f"{bank.magic.decode()} flags {bank.flags:#x}, not FM4's FSB4")
                    for s in bank.samples:
                        if fsb3to4.Frames(s.data).variant != "xma2":
                            raise fsb3to4.FsbError("XMA1 packets")
                except fsb3to4.FsbError as e:
                    problems.append(f"{c['media']}: shipped bank {p.name}: {e}")
        z = FZip(main)
        for i in z.infos(["media/audio/cars/engines/harmonictuning/*"]):
            seen.setdefault(i.filename.lower(), []).append((c["media"], f"{i.CRC:08x}"))
        z.close()
    print(f"  shipped banks read as FM4's FSB4 / XMA2: {nbanks} in the selected packs")
    multi = {k: v for k, v in seen.items() if len({h for _, h in v}) > 1}
    for k, v in multi.items():
        groups = OrderedDict()
        for m, h in v:
            groups.setdefault(h, []).append(m)
        print(f"  {k}: {len(groups)} versions: " + "; ".join(", ".join(ms) for ms in groups.values()))
    print(f"  game paths shipped by several packs with different bytes: {len(multi)}")


def verify(args):
    reg = load(args.registry)
    out = Path(args.out)
    work = out / "_batch"
    state = load(work / "batch.json") if (work / "batch.json").is_file() else {}
    problems = []
    print("== shared strings pack")
    if hzstrings.verify(argparse.Namespace(registry=args.registry, out=args.out, fm4_dlc=args.fm4_dlc,
                                           hz_root=args.hz_root, hz_dlc=args.hz_dlc, hz_strings=args.hz_strings,
                                           fm4_db=args.fm4_db, hz_db=args.hz_db, fm4_patches=args.fm4_patches,
                                           hz_patches=args.hz_patches, fh2_root=args.fh2_root,
                                           fh2ff_root=args.fh2ff_root)):
        problems.append("strings pack")
    print("== digital-dash converter self-test (hzdash.py selftest)")
    if hzdash.selftest(argparse.Namespace(hz_root=args.hz_root, hz_dlc=args.hz_dlc, fh2_root=args.fh2_root,
                                          fm4_root=args.fm4_root, fm4_disc2=args.fm4_disc2,
                                          fm4_downloads=args.fm4_downloads, expect_exact=hzdash.EXPECT_EXACT,
                                          list=False,
                                          fm3_root=getattr(args, "fm3_root", None) or hzcar_db.FM3_ROOT)):
        problems.append("digital-dash converter self-test")
    sel = cars_of(reg, args.media)
    print("== packs")
    patches, thumbs_checked = [], []
    for c in reg["cars"]:
        m = c["media"]
        pkg = out / m / "pack" / c["package"]
        main = pkg / "Media" / "DLCZips" / f"{c['offer']}_pri_65.zip"
        if not main.is_file():
            if c in sel:
                print(f"  {m}: not built")
            continue
        dz = pkg / "Media" / "DLCZips"
        strays = [p.name for p in dz.iterdir() if p.name.lower().startswith("stringtables") or
                  p.name.lower() in ("zipmount.xml", "stringtables.xml")]
        if strays:
            problems.append(f"{m}: the pack still has {strays} (built without --no-strings?)")
        z = FZip(main)
        patch = next(i for i in z.infos() if i.filename.lower().startswith("media/db/patch/"))
        tmp = work / "tmp" / "cross" / Path(patch.filename).name
        tmp.parent.mkdir(parents=True, exist_ok=True)
        tmp.write_bytes(z.read(patch))
        if c in sel:
            # the pack's thumbnail must be its art\Thumbnail_<Id>.png pixel for pixel (a stale pack
            # with older art was once installed)
            art = out / m / "art" / f"Thumbnail_{c['car_id']}.png"
            ti = next(z.infos([f"media/ui/textures/thumbnails/thumbnail_{c['car_id']}.xds"]), None)
            if art.is_file() and ti is not None:
                tw, th, trgba = xds.Xds(z.read(ti), ti.filename).decode_rgba()
                aw, ah, argba = xds.read_png(art)[:3]
                if (tw, th, bytes(trgba)) != (aw, ah, bytes(argba)):
                    problems.append(f"{m}: the pack's Thumbnail_{c['car_id']}.xds differs from {art} (rebuild the pack)")
                else:
                    thumbs_checked.append(m)
            elif art.is_file():
                problems.append(f"{m}: the pack has no Thumbnail_{c['car_id']}.xds")
        z.close()
        patches.append((c, tmp))
        if c in sel:
            st = state.get(m, {}).get("status", "not built by hzbatch")
            print(f"  {m:26} {st}")
            if st != "OK":
                problems.append(f"{m}: {st}")
    print(f"  thumbnails equal to their art PNG: {len(thumbs_checked)} of the selected packs")



    shared_audio(reg, out, sel, problems)
    # merge FM4 + every port in patch order; no port may replace another's row; every car resolves
    print("== cross-pack database check (FM4 + every port, in patch order)")
    import sqlite3
    f, _ = hzcar_db.fm4_db(args)
    owner = {}
    for c, p in sorted(patches, key=lambda cp: cp[0]["offer"]):
        db = sqlite3.connect(f"file:{p.as_posix()}?mode=ro", uri=True)
        for (t,) in db.execute("SELECT name FROM sqlite_master WHERE type='table'"):
            pk = hzcar_db.pk_of(f, t)
            if not pk:
                continue
            i = hzcar_db.columns(f, t).index(pk[0])
            for r in db.execute(f"SELECT * FROM [{t}]"):
                key = (t, r[i])
                prev = owner.get(key)
                if prev and prev[0] != c["media"] and prev[1] != r:
                    problems.append(f"{t} {pk[0]}={r[i]}: {c['media']} replaces {prev[0]}'s row")
                owner[key] = (c["media"], r)
        db.close()
    for c, p in sorted(patches, key=lambda cp: cp[0]["offer"]):
        hzcar_db.apply_patch(f, p)
    # every port's name ids are in the strings pack, under the registry's names, in every language
    root, spkg, _ = hzstrings.paths(reg, out)
    sp = reg["strings_pack"]
    sz = FZip(spkg / "Media" / "DLCZips" / f"StringTables_pri_{sp['priority']}.zip")
    tabs = {i.filename: hzstrings.strtable.StrTable(sz.read(i)) for i in sz.infos(["*/Data_Car.str"])}
    sz.close()
    for c, p in patches:
        db = sqlite3.connect(f"file:{p.as_posix()}?mode=ro", uri=True)
        sids = db.execute("SELECT DisplayName, ModelShort FROM Data_Car").fetchone()
        db.close()
        for sid, name in zip(sids, c["string_names"]):
            if sid != hzcar_db.string_id(name):
                problems.append(f"{c['media']}: patch string id {sid} is not {name}'s")
            for lang, t in tabs.items():
                e = t.entries.get(int(sid[2:]) & 0xFFFF)
                if e is None or not e.text or e.name.lower() != name.lower():
                    problems.append(f"{c['media']}: {name} missing from the strings pack's {lang}")
    print(f"  name ids of {len(patches)} ports found in {len(tabs)} languages of the strings pack")
    for c, p in patches:
        probs, _ = hzcar_db.check_car(f, p, c["car_id"], None)       # re-applies the patch: same rows
        for pr in probs:
            problems.append(f"{c['media']} (all packs merged): {pr}")
        mk = f.execute("SELECT MediaName FROM Data_Car WHERE Id=?", (c["car_id"],)).fetchone()
        if not mk or mk[0] != c["media"]:
            problems.append(f"{c['media']}: car id {c['car_id']} resolves to {mk}")
    print(f"  {len(patches)} ports merged, {len(owner)} keyed rows")
    for p in problems:
        print("PROBLEM " + p)
    print("OK" if not problems else f"{len(problems)} problem(s)")
    return 1 if problems else 0























































# ----------------------------------------------------------------------------------------------
# table

def table(args):
    reg = load(args.registry)
    state = load(Path(args.out) / "_batch" / "batch.json")
    print("| Car | Id (Horizon) | Offer / package | FM4 sibling | PI, class | Engine sound | Status | Notes |")
    print("|---|---|---|---|---|---|---|---|")
    for c in reg["cars"]:
        s = state.get(c["media"], {})
        pi = s.get("pi", {})
        banks = s.get("banks", [])
        kinds = []
        if any(b["where"] == "FM4 disc" for b in banks):
            kinds.append("disc")
        offers = sorted({int(o) for b in banks if b["where"].startswith("FM4 pack")
                         for o in re.findall(r"offer (\d+)", b["where"])})
        if offers:
            kinds.append("FM4 pack " + "/".join(map(str, offers)))
        if any(b["where"].startswith("shipped") for b in banks):
            kinds.append({"fh1": "Horizon bank shipped", "fm3": "FM3 bank shipped (converted)",
                          "fh2ff": "FH2 Fast & Furious bank shipped"}.get(hzcar_db.game_of(c), "FH2 bank shipped"))
        if any(b["where"].startswith("none: FM4's own placeholder") for b in banks):
            kinds.append("FM4 placeholder NA.fsb")
        snd = ", ".join(kinds) or "-"
        notes = []
        db = s.get("db", {})
        if "car id renumbered" in db:
            notes.append("id " + db["car id renumbered"].split(" (")[0])
        if "make" in db:
            notes.append("make " + db["make"].split(" (")[0].replace("Horizon ", "").replace("FM4 ", ""))
        for fam in db.get("family ids FM4 does not list", []):
            notes.append(fam.split(" (")[0])
        if hzcar_db.game_of(c) != "fh1":
            notes.insert(0, hzcar_db.game_of(c).upper())
        if c.get("install") is False:
            notes.append("not installed by default")
        um = s.get("build", {}).get("unknown_materials", [])
        if um:
            notes.append(f"{len(um)} unknown-material warnings")
        subs = s.get("build", {}).get("sound_substitutes", [])
        if subs:
            notes.append("sound: " + "; ".join(x.split(", ")[0] for x in subs))
        if c.get("sound_from"):
            notes.append(f"engine tuning of FM4's {c['sound_from']}")
        notes += [w.split(":")[0] + " (sibling has, port lacks)" for w in s.get("verify warnings", [])
                  if "sibling has" in w]
        idcol = f"{c['car_id']}" + (f" ({c['horizon_id']})" if c["car_id"] != c["horizon_id"] else "")
        print(f"| {c.get('name', c['media'])} `{c['media']}` | {idcol} | {c['offer']} / `{c['package']}` | "
              f"`{c['sibling']}` | {pi.get('display', '-')} {pi.get('class', '')} | {snd} | "
              f"{s.get('status', 'not built').split(':')[0]} | {'; '.join(notes)} |")
    return 0


# ----------------------------------------------------------------------------------------------
# install / uninstall

def install(args):
    hzcar.guard_profile(args.root, args.allow_player_profile)
    reg = load(args.registry)
    out = Path(args.out)
    state = load(out / "_batch" / "batch.json") if (out / "_batch" / "batch.json").is_file() else {}
    cars = cars_of(reg, args.only)
    if not args.no_strings_pack:
        root, pkg, hdr = hzstrings.paths(reg, out)
        if not pkg.is_dir():
            raise SystemExit(f"strings pack not built: {pkg} (hzbatch.py build)")
        hzcar.install(argparse.Namespace(root=args.root, allow_player_profile=args.allow_player_profile,
                                         pack=str(pkg), license=None))
    n = 0
    newer_in = []
    for c in cars:
        st = state.get(c["media"], {}).get("status")
        pkg = out / c["media"] / "pack" / c["package"]
        if c.get("install") is False and not args.only:
            print(f"skipped {c['media']}: the registry keeps it out of the default install ({c.get('notes', '')[:80]}...); "
                  f"name it with --only to install it")
            continue
        if st != "OK" and not args.force:
            print(f"skipped {c['media']}: last build status {st!r} (--force installs it anyway)")
            continue
        if not pkg.is_dir():
            print(f"skipped {c['media']}: {pkg} missing")
            continue
        progress(args, step="install", car=c["media"], done=n, total=len(cars))
        hzcar.install(argparse.Namespace(root=args.root, allow_player_profile=args.allow_player_profile,
                                         pack=str(pkg), license=None))
        n += 1
        if c.get("newer"):
            newer_in.append(c)



    print(f"installed {n} car pack(s)" + ("" if args.no_strings_pack else " and the shared strings pack"))
    # the career races' extra AI opponents from the cars now installed; the cars are in either way
    try:
        career_opponents(args.root, args)
    except (SystemExit, Exception) as e:
        print(f"career opponents not updated: {e}")
    return 0


def career_opponents(root, args):
    """The career races' extra AI opponents for the cars installed in `root` (event_fields.refresh; up to date when
    the installed packages are the ones they were built from). A pack left out for its database (event_fields.LeftOut)
    is one "career-left-out" progress line, with or without --progress: FM4ever Setup tells the player which."""
    left_out = event_fields.LeftOut()
    event_fields.refresh(root, Path(args.out), getattr(args, "allow_player_profile", False), left_out=left_out)
    for name, why in sorted(left_out.items()):
        print("@progress " + json.dumps({"step": "career-left-out", "what": name, "status": why}), flush=True)


def strings(args):
    """The shared strings pack alone, on the FM4 packs installed now (FM4ever Setup, after
    FM4 packs are installed, so their car names and cameras are not hidden by a pack built
    on an older base); the ports' names from the names cache, no donor game needed. With
    --install, then the career races' extra AI opponents for the cars installed there."""
    rc = strings_pack(args)
    if rc == 0 and args.install:
        try:
            career_opponents(args.install, args)
        except (SystemExit, Exception):
            # the names cache forgets the revision, so the next run (FM4ever Setup: the next update or install) makes
            # both again; the opponents installed before stay
            p = Path(args.names_cache) if getattr(args, "names_cache", None) else None
            if p is not None and p.is_file():
                cache = json.loads(p.read_text(encoding="utf-8"))
                cache.pop("strings_rev", None)
                tmp = p.with_name(p.name + ".tmp")
                tmp.write_text(json.dumps(cache, indent=1, sort_keys=True, ensure_ascii=False) + "\n", encoding="utf-8")
                os.replace(tmp, p)
            raise
    return rc


def strings_pack(args):
    reg = load(args.registry)
    cache = hzstrings.load_names_cache(args)
    installed = hzstrings.installed_packages(args.fm4_store) or set()
    arcade = installed & {c["package"].lower() for c in hzstrings.arcade_cars()}
    ported = installed & {c["package"].lower() for c in reg["cars"] if c.get("package")}
    if (not cache.get("cars") and not hzstrings.track_packs_stamp(args.fm4_store) and not arcade and ported
            and reg["strings_pack"]["package"].lower() in installed):
        # ported cars installed but no names of theirs: a build here would hold none of their names, so the installed
        # pack stays as it is (with FM3 track ports, the mod's own homespaces (in track_packs_stamp) or the arcade
        # cars installed it is built: their names; the ported cars', if any, from the cache). With no ported car
        # installed, or no pack yet, it is built: FM4's own tables, the new makes and the make logos (every install
        # gets the logos)
        print("== shared strings pack: no names cache (--names-cache) for the ported cars installed, not rebuilt")
        return 0
    if args.if_changed:
        now = hzstrings.fm4_base_stamp(args.fm4_dlc, args.fm4_store)
        # and the same FM3 track ports installed (a cache from before this stamp: rebuilt, as its pack may
        # name tracks that aren't installed - an outside tester's Benchmark)
        tracks = hzstrings.track_packs_stamp(args.fm4_store)
        # and built at the pack's current revision (hzstrings.STRINGS_REV: the make logos)
        if cache.get("fm4_base") == now and ("track_packs" in cache or tracks is None) and \
                cache.get("track_packs") == tracks and cache.get("track_names_rev") == hzstrings.TRACK_NAMES_REV and \
                cache.get("strings_rev", 0) == hzstrings.STRINGS_REV:
            print("== shared strings pack: up to date (the same FM4 packs and track ports)")
            return 0
    progress(args, step="strings")
    print("== shared strings pack")
    if hzstrings.build(strings_args(args)):
        raise SystemExit("strings pack failed")
    if args.install:
        hzcar.guard_profile(args.install, args.allow_player_profile)
        root, pkg, hdr = hzstrings.paths(reg, Path(args.out))
        hzcar.install(argparse.Namespace(root=args.install, allow_player_profile=args.allow_player_profile,
                                         pack=str(pkg), license=None))
        progress(args, step="install", car="", done=1, total=1)
    return 0


def uninstall(args):
    hzcar.guard_profile(args.root, args.allow_player_profile)
    reg = load(args.registry)
    for c in cars_of(reg, args.only):
        hzcar.uninstall(argparse.Namespace(root=args.root, allow_player_profile=args.allow_player_profile,
                                           package=c["package"]))



    if not args.keep_strings_pack and not args.only:
        hzcar.uninstall(argparse.Namespace(root=args.root, allow_player_profile=args.allow_player_profile,
                                           package=reg["strings_pack"]["package"]))
        # every port gone: the career races' extra AI opponents follow, rebuilt for the FM4 packs left
    try:
        career_opponents(args.root, args)
    except (SystemExit, Exception) as e:
        print(f"career opponents not updated: {e}")
    return 0


# ----------------------------------------------------------------------------------------------
# owned-pi: the PI the game computes for an owned car

# FM4 cars measured alongside the ports: the game's computed PI must equal their stored one, which
# checks the measurement itself (disc cars of several classes; the Elan Sprint is in the TU's
# CarPIOverrides list, the others are not).
OWNED_PI_CONTROLS = ("NIS_Fairlady432Z_69", "LOT_ElanSprint_72", "LAN_Stratos_74", "FER_F142_10",
                     "FOR_ShelbyGT500_10")
PI_LINE = re.compile(r"\[pi\] car (\d+): the game computes PI (-?\d+\.\d+) .*\(stock: being added")
# the five card ratings the game copies to the owned car (car+0x294..0x2A4), in this order; verified
# against FM4's own Data_Car values
RATING_ORDER = ("SpeedRating", "AccelerationRating", "LaunchRating", "BrakingRating", "HandlingRating")
RATING_LINE = re.compile(r"\[pi\] car (\d+): ratings ((?:-?\d+\.\d+ ){4}-?\d+\.\d+)")


def set_registry_keys(path, media, values):
    """Set keys of one registry car in place (the file keeps its own layout: one key per line, the
    makes' compact lists, CRLF); new keys go after the car's car_id line."""
    raw = Path(path).read_bytes().decode("utf-8")
    nl = "\r\n" if "\r\n" in raw else "\n"
    lines = raw.split(nl)
    start = lines.index(f'      "media": "{media}",')
    end = next(j for j in range(start, len(lines)) if lines[j] in ("    }", "    },"))
    for key, value in values.items():
        enc = json.dumps(value, ensure_ascii=False)
        at = [j for j in range(start, end) if lines[j].startswith(f'      "{key}": ')]
        if at:
            lines[at[0]] = f'      "{key}": {enc}' + ("," if lines[at[0]].endswith(",") else "")
        else:
            cid = next(j for j in range(start, end) if lines[j].startswith('      "car_id": '))
            lines.insert(cid + 1, f'      "{key}": {enc},')
            end += 1
    text = nl.join(lines)
    expect = json.loads(raw)
    next(c for c in expect["cars"] if c["media"] == media).update(values)
    if json.loads(text) != expect:
        raise SystemExit(f"registry edit of {media} went wrong; file left unchanged")
    Path(path).write_bytes(text.encode("utf-8"))


def owned_pi(args):
    reg = load(args.registry)
    f, _ = hzcar_db.fm4_db(args)
    if args.ids:
        ids = [c["car_id"] for c in reg["cars"] if c.get("install", True) and c.get("car_id")]
        ids += [r[0] for m in OWNED_PI_CONTROLS for r in f.execute("SELECT Id FROM Data_Car WHERE MediaName=?", (m,))]
        print(",".join(str(i) for i in ids))
        return 0
    if not args.log:
        raise SystemExit("owned-pi: name the fm4 log (or --ids)")
    classes = hzcar_db.class_table(f)
    measured, ratings = {}, {}
    for line in Path(args.log).read_text(encoding="utf-8", errors="replace").splitlines():
        m = PI_LINE.search(line)
        if m:
            measured.setdefault(int(m.group(1)), float(m.group(2)))     # the first: as bought, stock
        m = RATING_LINE.search(line)
        if m:
            ratings.setdefault(int(m.group(1)), {k: round(float(v), 6) for k, v in zip(RATING_ORDER, m.group(2).split())})
    out = Path(args.out)
    print("FM4 cars (the game's PI must equal the stored one):")
    for media in OWNED_PI_CONTROLS:
        r = f.execute("SELECT Id, PerformanceIndex FROM Data_Car WHERE MediaName=?", (media,)).fetchone()
        if r and r[0] in measured:
            print(f"  {media:28} stored {r[1]:.6f}  computed {measured[r[0]]:.6f}  ({measured[r[0]] - r[1]:+.6f})")
    worst = 0.0
    print("FM4 cars, card ratings (stored in Data_Car vs the game's computed; max |difference| over the five):")
    for media in OWNED_PI_CONTROLS + tuple(a for a in args.controls or ()):
        r = f.execute("SELECT Id, " + ", ".join(RATING_ORDER) + " FROM Data_Car WHERE MediaName=?", (media,)).fetchone()
        if r and r[0] in ratings:
            d = max(abs(ratings[r[0]][k] - v) for k, v in zip(RATING_ORDER, r[1:]))
            worst = max(worst, d)
            print(f"  {media:28} max |stored - computed| {d:.6f}")
    print(f"  worst over the controls: {worst:.6f}")
    print(f"{'port':28} {'game':4} {'dealership':>10} {'owned':>6} {'diff':>5}  stored - computed  registry pi_display")
    changed, missing, exact, card_gaps = [], [], 0, []
    for c in reg["cars"]:
        if c.get("car_id") not in measured:
            if c.get("install", True):
                missing.append(c["media"])
            continue
        patch = out / c["media"] / "stage" / "media" / "db" / "patch" / f"{c['offer'] * 1000}_merge.slt"
        dealer = stored = None
        if patch.is_file():
            db = hzcar_db.connect_ro(patch)
            stored = db.execute("SELECT PerformanceIndex FROM Data_Car").fetchone()[0]
            if c["car_id"] in ratings:
                row = db.execute("SELECT " + ", ".join(RATING_ORDER) + " FROM Data_Car").fetchone()
                # the built card holds hzcar_db.card_rating(computed): a value within 0.05 of a clamp
                # is stored as the clamp, so it reads "10" like FM4's cards, not "10.0"
                gap = max(abs(hzcar_db.card_rating(ratings[c["car_id"]][k]) - v) for k, v in zip(RATING_ORDER, row))
                card_gaps.append((gap, c["media"]))
            dealer = hzcar_db.display_pi(classes, stored)
            db.close()
        pi = round(measured[c["car_id"]], 6)
        owned = hzcar_db.display_pi(classes, pi)
        if stored is not None and abs(stored - pi) <= 0.0000015:
            exact += 1
        print(f"{c['media']:28} {hzcar_db.game_of(c):4} {dealer if dealer is not None else '-':>10} {owned:>6} "
              f"{(owned - dealer) if dealer is not None else 0:>+5}  "
              f"{(f'{stored - pi:+.6f}' if stored is not None else '-'):>16}  {c.get('pi_display', '-')}")
        if c.get("pi_display") != owned or c.get("pi_index") != pi or \
                (c["car_id"] in ratings and c.get("card_ratings") != ratings[c["car_id"]]):
            changed.append((c["media"], owned, pi))
    print(f"stored PI = computed PI (within 0.000001) for {exact} of {len([c for c in reg['cars'] if c.get('car_id') in measured])} ports")
    if card_gaps:
        off = [(g, m) for g, m in card_gaps if g > 0.000003]
        print(f"built dealership ratings = computed ratings (within 0.000003; card_rating at the clamps) for {len(card_gaps) - len(off)} of "
              f"{len(card_gaps)} ports" + ("" if not off else "; largest gaps: " + ", ".join(
                  f"{m} {g:.3f}" for g, m in sorted(off, reverse=True)[:5])))
    if missing:
        print(f"not in the log ({len(missing)}): {', '.join(missing)}")
    if args.write:
        source = f"owned stock PI computed by the game (fm4_debug_pi_log, {Path(args.log).name})"
        by_media = {c["media"]: c["car_id"] for c in reg["cars"]}
        for media, owned, pi in changed:
            keys = {"pi_display": owned, "pi_index": pi, "pi_display_from": source}
            if by_media[media] in ratings:
                keys["card_ratings"] = ratings[by_media[media]]
                keys["card_ratings_from"] = (f"the five card ratings the game computes for the owned stock car "
                                                  f"(fm4_debug_pi_log, {Path(args.log).name})")
            set_registry_keys(args.registry, media, keys)
        print(f"registry: pi_display / pi_index / card_ratings set for {len(changed)} car(s); next: hzbatch.py build, verify, install")
    elif changed:
        print(f"{len(changed)} car(s) would change (--write)")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)

    def common(p):
        p.add_argument("--registry", default=str(REGISTRY))
        p.add_argument("--out", default=str(DATA / "mods" / "horizon"))
        p.add_argument("--hz-root", default=str(DATA / "horizon" / "disc"))
        p.add_argument("--hz-dlc", default=str(DATA / "horizon" / "dlc"))
        p.add_argument("--fh2-root", default=str(hzcar_db.FH2_ROOT),
                       help="Forza Horizon 2 (Xbox 360) disc extraction, for registry cars with game fh2")
        p.add_argument("--hz-dlc-root", default=str(DATA / "horizon" / "dlcroot"),
                       help="disc-shaped tree written for the cars of Horizon's downloadable packs")
        p.add_argument("--hz-strings", nargs="*")
        p.add_argument("--fm4-root", default=str(DATA / "extracted" / "disc1"))
        p.add_argument("--fm4-dlc", default=str(DATA / "horizon" / "fm4dlc"))
        p.add_argument("--fm4-disc2", default=str(DATA / "extracted" / "disc2" / "content" / "0000000000000000" /
                                                  "4d530910" / "00000002"), help="FM4 disc 2 packages (STFS)")
        p.add_argument("--fm4-downloads", default=str(DATA / "dlc"), help="FM4's downloaded packages (STFS)")
        p.add_argument("--progress", action="store_true", help="machine-readable \"@progress {json}\" lines")
        p.add_argument("--fm4-store", help="a content store's 00000002 folder: the strings pack is built on its "
                                           "installed FM4 packs too (FM4ever Setup; hzstrings.py)")
        p.add_argument("--names-cache", help="the strings pack's names cache (FM4ever Setup; hzstrings.py)")
        p.add_argument("--fm2023", help="the player's Forza Motorsport (2023) folder, for the newer cars named "
                                        "(fm23car.py build --fm2023; FM4ever Setup passes the folder it found)")
        hzcar_db.add_common(p)
    common(sub.add_parser("list"))
    a = sub.add_parser("allocate")
    a.add_argument("--write", action="store_true")
    common(a)
    b = sub.add_parser("build")
    b.add_argument("media", nargs="*")
    b.add_argument("--skip-strings", action="store_true")
    b.add_argument("--stop-file", help="stop before the next car once this file exists (FM4ever Setup's cancel)")
    common(b)
    # build in parts (FM4ever Setup runs the cars side by side)
    bp = sub.add_parser("build-prep")
    bp.add_argument("media", nargs="*")
    bp.add_argument("--skip-strings", action="store_true")
    common(bp)
    bc = sub.add_parser("build-car")
    bc.add_argument("media", nargs="+")
    common(bc)
    bf = sub.add_parser("build-finish")
    common(bf)
    s = sub.add_parser("strings")
    s.add_argument("--install", metavar="ROOT", help="then install it into this user data root")
    s.add_argument("--if-changed", action="store_true",
                   help="only when the FM4 packs under --fm4-store differ from the names cache's (exit 0 either way)")
    s.add_argument("--allow-player-profile", action="store_true")
    s.add_argument("--cars-from-cache", action="store_true",
                   help="the ports' names from the names cache only, never from a donor game's files here (FM4ever "
                        "Setup's track step: FM3's disc is staged for the track names, not its cars' files)")
    common(s)
    v = sub.add_parser("verify")
    v.add_argument("media", nargs="*")
    common(v)
    common(sub.add_parser("table"))
    i = sub.add_parser("install")
    i.add_argument("root")
    i.add_argument("--only", nargs="*")
    i.add_argument("--allow-player-profile", action="store_true")
    i.add_argument("--no-strings-pack", action="store_true")
    i.add_argument("--force", action="store_true", help="also install cars whose last build did not verify")
    common(i)
    u = sub.add_parser("uninstall")
    u.add_argument("root")
    u.add_argument("--only", nargs="*")
    u.add_argument("--allow-player-profile", action="store_true")
    u.add_argument("--keep-strings-pack", action="store_true")
    common(u)
    o = sub.add_parser("owned-pi")
    o.add_argument("log", nargs="?")
    o.add_argument("--write", action="store_true")
    o.add_argument("--ids", action="store_true")
    o.add_argument("--controls", nargs="*", help="more FM4 MediaNames in the log, checked like the built-in controls")
    common(o)
    args = ap.parse_args()
    return {"list": cmd_list, "allocate": allocate, "build": build, "verify": verify, "table": table,
            "install": install, "uninstall": uninstall, "owned-pi": owned_pi, "strings": strings,
            "build-prep": cmd_build_prep, "build-car": cmd_build_car, "build-finish": cmd_build_finish}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
