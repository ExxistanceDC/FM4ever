#!/usr/bin/env python3
"""Port one Forza Horizon (Xbox 360) car into Forza Motorsport 4 as a content pack.

    python hzcar.py build <MediaName> [--out data\\mods\\horizon] [options]
        convert the car's files, database rows and strings and write an installed-form pack:
        <out>\\<MediaName>\\pack\\<package>\\Media\\...  and  <out>\\<MediaName>\\pack\\<package>.header
    python hzcar.py verify <pack dir> [--sibling <FM4 MediaName>]
        re-read everything in the pack offline (zips, models with the FM4 grammar, database patch
        merged into FM4's database, string tables, header)
    python hzcar.py install <pack dir> <content root> [--license N]
        copy the pack into a profile's content store, e.g. data\\user-test (never the player's
        data\\user unless --allow-player-profile is given)
    python hzcar.py uninstall <package> <content root>
    python hzcar.py thumbnail <art.png> [--preview <out.png>]
        check a car-select thumbnail PNG (768x288 RGBA atlas) against FM4's layout and optionally
        write a preview of the big car-select view and the strip tile; `build` converts the PNG
        (--thumbnail, or <out>\\<MediaName>\\art\\Thumbnail_<Id>.png when present)
    python hzcar.py racetest <car id> [--event 500]
        TEST-ONLY pack (4d530910480f4198): the car as every AI car of the test profile's opening race

Donor games (--game, the registry's `game`): fh1 Forza Horizon (default), fh2 Forza Horizon
2 and fh2ff Forza Horizon 2 Presents Fast & Furious (their own --hz-root / --hz-db; a car
the donor has no picture of gets one drawn from its model, build_thumbnail), fm3 Forza
Motorsport 3 (--fm3-root data\\fm3; models through fm3conv.py, database rows through
hzcar_db.fm3_fill, audio XML from FM3's tuning zips, names only from the shared strings
pack; --sound-substitutes (an FM4 bank instead of an FM3-only one; hzbatch.py ships FM3's
own converted by fsb3to4.py), --sound-from, --car-type / --family-model / --family-body; a
sibling in one of FM4's packages gives its cockpit head flag through fm4packs.py's index).

Stdlib only.  Uses carbin.py (models), hzcar_db.py (database), strtable.py (strings), fzip.py
(archives), xds.py (textures).  Inputs default to the project's extractions: the Horizon disc tree in data\\horizon\\disc,
FM4's disc in data\\extracted\\disc1, FM4's car-pack extractions in data\\horizon\\fm4dlc.  Evidence for
every rule

Pack layout (as FM4's own monthly packs): Media\\<offer>.puboffer,
Media\\DLCZips\\<offer>_pri_65.zip (the car, stored entries), StringTables_pri_<25000+offer>.zip
(FM4's newest string tables plus the car's names), stringtables.xml, zipmount.xml.  The installed
form is that folder plus a .header (XCONTENT_AGGREGATE_DATA + license mask) as the runtime's
ContentManager writes it.  With --no-strings (the batch, hzbatch.py) the pack has no string zip,
stringtables.xml or zipmount.xml: one shared strings pack names every port.
"""
import argparse
import copy
import json
import math
import re
import shutil
import struct
import os
import sys
import xml.etree.ElementTree as ET
from collections import Counter, OrderedDict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import carbin                                    # noqa: E402
import car_native                                # noqa: E402
import hzcar_db                                  # noqa: E402
import hzdash                                    # noqa: E402
import hzmodelfix                                # noqa: E402
import liverymask                                # noqa: E402
import strtable                                 # noqa: E402
import xds                                       # noqa: E402
from fzip import FZip, write_zip, check_layout, CAR_PACKAGE_DEFLATE   # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
# FM4_DATA: another folder laid out like data\ (FM4ever Setup's staging on a player's PC);
# unset, data\ as always.
DATA = Path(os.environ["FM4_DATA"]) if os.environ.get("FM4_DATA") else ROOT / "data"
TITLE_ID = 0x4D530910

# Per-car choices.  sibling: the FM4 car whose Horizon and FM4 versions are paired to choose the
# FM4 material for each Horizon-only lamp material (falls back to carbin.HZ_MATERIAL_MAP).
CARS = {
    "FER_458Spider_12": {"sibling": "FER_F142_10", "display": "Ferrari 458 Spider (Forza Horizon)"},
    "FOR_ShelbyGT500_13": {"sibling": "FOR_ShelbyGT500_10", "display": "Ford Shelby GT500 '13 (Forza Horizon)"},
}

# Files of a Horizon car folder that FM4 does not use.
DROP_PATTERNS = [r"^stripped_.*\.carbin$", r"^physicsdefinition\.bin$", r"^buildnumber\.txt$",
                 r".*_build_report\.html$", r"^interior_emissive_lod0\.xds$"]
CARATTRIBS_DROP = ("CockpitShadowDepthBias", "CockpitShadowSlopeScaleDepthBias", "DropShadowFadeOut")
FM4_CARATTRIBS_VERSION = 17

# Car-select thumbnail atlas: the fetch constant of all 503 FM4 disc thumbnails
# (768x288 k_8_8_8_8, tiled, 8in32, swizzle ZYXW); the game's own thumbnail renderer's layout (block at
# 0x82008E98: a 608x288 view at (0, 0) and a 288x160 view at (608, 0), rotated); the boxes the
# car-select draws of an F10 frame dump read (big view: u 0..0.7916 at 1:1; strip tile: u
# 0.8323..0.9962, v 0.1096..0.8710, the region rotated 90 degrees clockwise) and the alpha boxes of
# FM4's thumbnails (median, 5th-95th %).
THUMB_FETCH = [0x86000002, 0x00000086, 0x0023E2FF, 0x00000C14, 0x00000000, 0x00000A00]
THUMB_SIZE = (768, 288)
THUMB_34_BOX = (0, 0, 608, 288)           # x0, y0, x1, y1 (exclusive): the 3/4 view, big car-select view
THUMB_SIDE_BOX = (608, 0, 768, 288)       # the 288x160 side view rotated 90 deg CCW: roof toward x=608
THUMB_STRIP_CROP = (639, 32, 765, 251)    # the part of the side box the strip tile shows
THUMB_SIDE_HEADROOM = 640                 # x 608..639: above the roof; empty in all of FM4's, not in the strip
FM4_34_TYPICAL = {"x0": (16, 50, 76), "x1": (513, 555, 597), "bottom": (277, 279, 281)}
FM4_SIDE_TYPICAL = {"roof x": (695, 703, 712), "wheels x": (752, 752, 752), "front y": (46, 57, 69),
                    "rear y": (215, 228, 241)}


def log(rep, line):
    rep.append(line)
    print(line)


# ----------------------------------------------------------------------------------------------
# Sources

class Sources:
    def __init__(self, args):
        self.hz = Path(args.hz_root)
        self.fm4 = Path(args.fm4_root)
        self.fm4dlc = Path(args.fm4_dlc)

    def hz_zip(self, *parts):
        p = self.hz.joinpath("media", *parts)
        if not p.is_file():
            raise SystemExit(f"missing Horizon input {p}")
        return FZip(p)

    def fm4_zip(self, *parts):
        p = self.fm4.joinpath("media", *parts)
        return FZip(p) if p.is_file() else None

    def newest_fm4_strings(self):
        """The string-table zip of highest priority among FM4's car packs (it wins in game)."""
        best = None
        for z in self.fm4dlc.glob("*/Media/DLCZips/StringTables_pri_*.zip"):
            pri = int(z.stem.rsplit("_", 1)[1])
            if best is None or pri > best[0]:
                best = (pri, z)
        if best is None:
            raise SystemExit(f"no FM4 StringTables_pri_*.zip under {self.fm4dlc}")
        return best


def is_dropped(name):
    low = name.lower()
    return any(re.match(p, low) for p in DROP_PATTERNS)


# ----------------------------------------------------------------------------------------------
# Material choices from the sibling car

def sibling_overrides(src, sibling, rep):
    """Pair the sibling's Horizon and FM4 models (same part, LOD and identical index data) and return
    {Horizon-only material: FM4 material} by majority."""
    hz = src.hz.joinpath("media", "cars", f"{sibling}.zip")
    fm = src.fm4.joinpath("media", "cars", f"{sibling}.zip")
    if not hz.is_file() or not fm.is_file():
        log(rep, f"  sibling {sibling}: not on both discs, default material map only")
        return {}
    pairs = Counter()
    hzz, fmz = FZip(hz), FZip(fm)
    fm_names = {i.filename.split("/")[-1].lower(): i for i in fmz.infos(["*.carbin"])}
    for info in hzz.infos(["*.carbin"]):
        n = info.filename.split("/")[-1].lower()
        if n.startswith("stripped_") or n not in fm_names:
            continue
        a = carbin.Carbin.parse(hzz.read(info))
        b = carbin.Carbin.parse(fmz.read(fm_names[n]))
        idx = {}
        for p in b.model.parts:
            for s in p.subs:
                idx.setdefault((p.name, s.lod, s.ib.data), s.material)
        for p in a.model.parts:
            for s in p.subs:
                m = idx.get((p.name, s.lod, s.ib.data))
                if m is not None:
                    pairs[(s.material, m)] += 1
    hzz.close()
    fmz.close()
    out = {}
    hz_only = {k.lower() for k in carbin.HZ_MATERIAL_MAP}
    for hm in sorted({a for a, _ in pairs}):
        if hm.lower() not in hz_only:
            continue
        cand = Counter({b: n for (a, b), n in pairs.items() if a == hm})
        best, n = cand.most_common(1)[0]
        out[hm] = best
        log(rep, f"  sibling {sibling}: {hm} -> {best} ({n} of {sum(cand.values())} paired subsections)")
    return out


# ----------------------------------------------------------------------------------------------
# Car files

def convert_carattribs(text, rep, ref_text=None):
    for tag in CARATTRIBS_DROP:
        text, n = re.subn(rf"[ \t]*<{tag}\b[^>]*/>[ \t]*\r?\n?", "", text)
        if n:
            log(rep, f"  carattribs: dropped <{tag}> (Horizon-only)")
    text, n = re.subn(r'(<CarAttributes Version=")(\d+)(")', rf'\g<1>{FM4_CARATTRIBS_VERSION}\3', text, count=1)
    root = ET.fromstring(text)
    if ref_text:
        ref = ET.fromstring(ref_text)
        a, b = [c.tag for c in root], [c.tag for c in ref]
        extra = [t for t in a if t not in b]
        missing = [t for t in b if t not in a]
        log(rep, f"  carattribs: elements vs FM4 sibling: extra {extra or 'none'}, missing {missing or 'none'}")
    return text


def hands_placement(text, args, rep):
    """carattribs with the registry's hand placement (set): DriverHandsOffset
    (hands_offset, model space metres), DriverHandsSteeringWheelOverride (hands_spread) and DriverHandsScale
    (hands_scale); an element the file lacks (FM3's Version 4 files have none of the three) is added before the
    root's end.  Unset, the text is returned unchanged."""
    vals = []
    if getattr(args, "hands_offset", None):
        x, y, z = (float(v) for v in args.hands_offset.split(","))
        vals.append(("DriverHandsOffset", f'value.x="{x:.6f}" value.y="{y:.6f}" value.z="{z:.6f}" value.w="0.000000"'))
    if getattr(args, "hands_spread", None) is not None:
        vals.append(("DriverHandsSteeringWheelOverride", f'value="{float(args.hands_spread):.6f}"'))
    if getattr(args, "hands_scale", None) is not None:
        vals.append(("DriverHandsScale", f'value="{float(args.hands_scale):.6f}"'))
    for tag, attrs in vals:
        text, n = re.subn(rf"<{tag}\b[^>]*?/>", f"<{tag} {attrs}/>", text, count=1)
        if not n:
            text, n = re.subn(r"(\s*)(</CarAttributes>)", rf"\1  <{tag} {attrs}/>\1\2", text, count=1)
            if not n:
                raise SystemExit(f"carattribs.xml: no <{tag}> and no </CarAttributes> to add it before")
        log(rep, f"  carattribs: {tag} {attrs} (registry hands_*)")
    return text


DRIVER_SEAT = {"butt_lod0": "ButtOffsetLOD0", "butt": "ButtOffset", "lean": "BodyLean", "scale": "BodyScale"}
# <Driver Version="6">'s three vectors for the player's car; the game reads them from version 6 on (sub_8290F120)
DRIVER_LOD0 = "".join(f' {name}.{a}="0.000000"' for name in ("ButtOffsetLOD0", "LeftHandOffsetLOD0", "RightHandOffsetLOD0")
                      for a in "xyzw")
# a carattribs.xml for a car without one: <Driver> alone, at the values the game starts from (sub_82910DB0); it keeps its
# own value for everything a file does not name
DRIVER_ONLY = (
    '\r\n<CarAttributes Version="17">\r\n  <Driver Version="6" BodyLean="0.000000"'
    + "".join(f' ButtOffset.{a}="0.000000"' for a in "xyzw") + ' BodyScale="1.000000"'
    + "".join(f' {name}.{a}="0.000000"' for name in ("LeftHandOffset", "RightHandOffset", "ShifterOffset", "HandBrakeOffset")
              for a in "xyzw")
    + ' HasPaddleShifter="0" HasNoHandBrake="0" ForwardAccelerationScale="0.500000" LateralAccelerationScale="1.000000"'
    ' IKGuideScale.x="2.000000" IKGuideScale.y="1.000000" IKGuideScale.z="-2.000000" IKGuideScale.w="0.000000"'
    ' IKGuideTranslation.x="0.000000" IKGuideTranslation.y="-0.500000" IKGuideTranslation.z="0.000000"'
    ' IKGuideTranslation.w="0.000000"' + DRIVER_LOD0 + "/>\r\n</CarAttributes>")


def driver_seat(text, args, rep):
    """carattribs with the registry's place of the driver seen from outside (driver_seat): <Driver>
    ButtOffsetLOD0 (butt_lod0: the player's car, on the cockpit file's hip point), ButtOffset
    (butt: every other car, on the body file's), BodyLean (radians back) and BodyScale. FM4
    reads the four for its third-person driver alone: no camera, cockpit hand or countdown shot
    uses them. Only the given values are written, every other character is kept; unset, the text
    is returned unchanged. butt_lod0 on a <Driver Version="5">, which has no vectors for the
    player's car: raised to version 6 with the three at 0, what the game uses without them."""
    if not getattr(args, "driver_seat", None):
        return text
    want = json.loads(args.driver_seat)
    if not want or set(want) - set(DRIVER_SEAT):
        raise SystemExit(f"driver_seat: takes {', '.join(DRIVER_SEAT)}, not {', '.join(sorted(want)) or 'nothing'}")
    el = re.findall(r"<Driver\b[^>]*>", text)
    if len(el) != 1:
        raise SystemExit(f"driver_seat: carattribs.xml has {len(el)} <Driver> elements, expected 1")
    new = el[0]
    if "butt_lod0" in want and "LOD0" not in new and re.search(r'<Driver Version="5"', new):
        new = re.sub(r"\s*/>$", lambda _: DRIVER_LOD0 + "/>", new.replace('<Driver Version="5"', '<Driver Version="6"', 1))
        log(rep, "  carattribs: <Driver> version 5 -> 6, the vectors for the player's car added at 0")
    for key, name in DRIVER_SEAT.items():
        if key not in want:
            continue
        pairs = [(name, want[key])]
        if key.startswith("butt"):
            if len(want[key]) != 3:
                raise SystemExit(f"driver_seat: {key} takes x, y, z")
            pairs = list(zip((name + ".x", name + ".y", name + ".z"), want[key]))
        for attr, v in pairs:
            new, n = re.subn(rf'(?<![\w.]){re.escape(attr)}="[^"]*"', f'{attr}="{float(v):.6f}"', new)
            if n != 1:
                raise SystemExit(f"driver_seat: <Driver> has {n} {attr}, expected 1")
    log(rep, "  carattribs: the driver seen from outside, " + ", ".join(
        f"{DRIVER_SEAT[k]} {want[k]}" for k in DRIVER_SEAT if k in want) + " (registry driver_seat)")
    return text.replace(el[0], new)


DAMAGE_TAGS = (r"<DamageScrape\b[^>]*/>", r"<PartDropGlobalScalar\b[^>]*/>")
CAR_DEBRIS = r"<CarDebris\s*/>|<CarDebris>.*?</CarDebris>"


def damage_table(text, src, donor, rep):
    """carattribs with FM4 car `donor`'s damage response (registry damage_table): its three <DamageScalars>
    rows, <DamageScrape>, <PartDropGlobalScalar> and <CarDebris> in place of the source's, the source's <partDrop> rows
    kept. Forza Horizon's own table (1 / 25 / 200 mph, scrape off, global scalar 0.15, no debris) barely dents a car and
    drops mirrors at a touch (GitHub issue 28); FM4's standard rows are on
    79 % of its own cars. Read from the player's FM4 files on every build: nothing of Turn 10's is shipped."""
    z = src.fm4_zip("cars", f"{donor}.zip")
    info = next(z.infos(["carattribs.xml"]), None) if z is not None else None
    if info is None:
        raise SystemExit(f"damage_table {donor}: no media\\cars\\{donor}.zip with a carattribs.xml on FM4's disc")
    other = z.read(info).decode("latin-1")
    z.close()
    nl = "\r\n" if "\r\n" in text else "\n"
    rows = re.findall(r"<DamageScalars\b[^>]*/>", other)
    mine = list(re.finditer(r"<DamageScalars\b[^>]*/>", text))
    if len(rows) != 3 or len(mine) != 3:
        raise SystemExit(f"damage_table {donor}: {len(rows)} DamageScalars rows in the donor, {len(mine)} in the car "
                         f"(three each expected)")
    for m, row in reversed(list(zip(mine, rows))):
        text = text[:m.start()] + row + text[m.end():]
    for pat in DAMAGE_TAGS + (CAR_DEBRIS,):
        theirs = re.search(pat, other, re.S)
        if theirs is None or not re.search(pat, text, re.S):
            raise SystemExit(f"damage_table {donor}: {pat.split(chr(92))[0]} missing in the donor or the car")
        block = re.sub(r"\r?\n", nl, theirs.group(0))
        text = re.sub(pat, lambda _: block, text, count=1, flags=re.S)
    log(rep, f"  carattribs: damage response (DamageScalars, DamageScrape, PartDropGlobalScalar, CarDebris) FM4 "
             f"{donor}'s, the source's partDrop rows kept (registry damage_table)")
    return text


def apply_dents(args, src, media, sib, models, rep, known):
    """The registry's dents (dentsynth.py): every body model's per-vertex dent words made from its positions
    (synth), or FM4's own words from the sibling's models where a vertex sits on one of the same part and made
    elsewhere (sibling); outside parts the source left without words get them. Brake files untouched; without the key
    the models are returned as they are."""
    mode = getattr(args, "dents", None)
    if not mode:
        return models
    import dentsynth
    lod0 = f"{media.lower()}_lod0.carbin"
    if lod0 not in models:
        raise SystemExit(f"dents: no {lod0} among the converted models")
    fr = dentsynth.frame(carbin.Carbin.parse(models[lod0]), car_native.dent_box)
    seed = dentsynth.seed_of(media)
    fm4_words = None
    if mode == "sibling":
        fm4_words, why = sibling_word_maps(src, sib)
        log(rep, f"  dents: FM4's own words from {sib} ({why})" if fm4_words else
                 f"  dents: {sib}'s models are not among the player's FM4 files ({why}): made words throughout")
    out = OrderedDict()
    for n, d in models.items():
        if re.search(r"caliper|rotor", n):
            out[n] = d
            continue
        c = carbin.Carbin.parse(d)
        added = dentsynth.add_pools(c)
        maps = fm4_words.get(sibling_role(n, media)) if fm4_words else None
        made = dentsynth.apply(c, fr, seed, car_native.dent_words)
        took = dentsynth.take_words(c, maps, car_native.copy_words) if maps else 0
        d = c.to_bytes()
        # the file's layout only: materials were checked at conversion (some ports keep unknown ones on purpose,
        # registry flag allow-unknown-materials), and the words change none
        for p in carbin.check(carbin.Carbin.parse(d), strict_rev=carbin.FM4):
            raise SystemExit(f"{n}: the dent words fail the FM4 checks: {p}")
        log(rep, f"  dents {n}: {made:,} vertices" + (f", {took:,} of them FM4's own words" if maps else "") +
                 (f"; words given to {', '.join(added)}" if added else ""))
        out[n] = d
    log(rep, f"  dents: frame centre ({fr[0]:.3f}, {fr[1]:.3f}, {fr[2]:.3f}), half size ({fr[3]:.3f}, {fr[4]:.3f}, "
             f"{fr[5]:.3f}), floor {fr[6]:.3f}, seed {seed:08x} (registry dents {mode})")
    return out


def sibling_role(name, media):
    low = name.lower()
    if low == f"{media.lower()}_lod0.carbin":
        return "lod0"
    if low == f"{media.lower()}_cockpit.carbin":
        return "cockpit"
    if low == f"{media.lower()}.carbin":
        return "lods"
    return None


def sibling_word_maps(src, sib):
    """({role: dentsynth.ref_pools}, where) of the FM4 sibling's own three body models (dents sibling), read from the
    player's FM4 files: FM4's disc, else the FM4 package that carries it (model3car.fm4_pack_zip: disc 2's install packs,
    the downloads, Setup's content store). (None, why) when they are not there: the car then takes made words throughout
    (a missing pack is no reason to stop)."""
    import dentsynth
    import fm4packs
    import model3car
    if not sib:
        raise SystemExit("dents sibling: the car has no FM4 sibling")
    st, models, where, why = car_native.sibling_models(
        sib, str(src.fm4 / "media" / "cars" / f"{sib}.zip"), str(fm4packs.INDEX), str(fm4packs.DISC2),
        str(fm4packs.DOWNLOADS), str(model3car.FM4_STORE or ""))
    if st <= 0:
        return None, (f"{where}: {why}" if st < 0 else "neither on FM4's disc nor in an FM4 package the player has")
    return {role: dentsynth.ref_pools(carbin.Carbin.parse(data))
            for role, data in zip(("lod0", "lods", "cockpit"), models)}, where


def fm4_shader_tokens(src):
    lib = src.fm4 / "media" / "Shaders" / "Cars" / "shaders_v16.fxobj"
    return set(m.decode() for m in re.findall(rb"[A-Za-z][A-Za-z0-9_]{2,48}", lib.read_bytes()))


def parse_shadersettings(text, rep):
    """ShaderSettings.xml as an element tree.  A few Horizon files are not well-formed, always in
    Horizon-only lamp blocks (AUS_MiniCooperS_65: a <taillight2S> block without its opening tag;
    DOD_ViperSRT10ACRX_12: a missing quote in <taillight2S>), so then the well-formed top-level
    blocks are kept and the rest is dropped."""
    try:
        return ET.fromstring(text)
    except ET.ParseError as e:
        log(rep, f"  shadersettings: not well-formed ({e}); keeping its well-formed blocks")
    body = re.search(r"<ShaderSettings>(.*)</ShaderSettings>", text, re.S)
    root = ET.Element("ShaderSettings")
    pos = 0
    for m in re.finditer(r"<(\w+)>(.*?)</\1>", body.group(1) if body else text, re.S):
        stray = (body.group(1) if body else text)[pos:m.start()].strip()
        if stray:
            log(rep, f"  shadersettings: dropped stray text {' '.join(stray.split())[:120]!r}")
        pos = m.end()
        try:
            root.append(ET.fromstring(m.group(0)))
        except ET.ParseError:
            log(rep, f"  shadersettings: dropped malformed block <{m.group(1)}>")
    return root


def drop_repeated_attributes(text, rep, name):
    """An attribute written twice in one tag with the same value kept once: XML forbids the repeat, so
    a strict parser (hzcar.py verify) stops at it.  FM3's AUD_4_R8_01 liverymasks\\masks.xml writes
    valid="true" twice in <Front>, <Top>, <Left>, <Right> and <Wing>; the only donor car file that does
    (checked over every FM3, Horizon and Horizon 2 XML).  A repeat with another value is left
    as it is."""
    attr = re.compile(r"""\s+([\w:.-]+)\s*=\s*("[^"]*"|'[^']*')""")
    dropped = []

    def tag(m):
        seen, cut = {}, []
        for a in attr.finditer(m.group(2)):
            if a.group(1) in seen and seen[a.group(1)] == a.group(2)[1:-1]:
                cut.append(a.span())
                dropped.append(f"<{m.group(1)}> {a.group(1)}")
            seen.setdefault(a.group(1), a.group(2)[1:-1])
        body = m.group(2)
        for s, e in reversed(cut):
            body = body[:s] + body[e:]
        return f"<{m.group(1)}{body}>"
    out = re.sub(r"<([A-Za-z_][\w:.-]*)([^<>]*)>", tag, text)
    if dropped:
        log(rep, f"  {name}: a repeated attribute kept once ({', '.join(dropped)})")
    return out


# FM4's livery load (default.xex 0.0.4.8, own analysis): CLivery's state machine
# (sub_828513A0, state at +0x1FC) loads the car's livery-mask pictures (CLiverySetup slot 12, sub_8240AD80: each of
# LiveryMasks\{Front,Back,Top,Left,Right,Wing}.tga that exists, whatever its side's `valid`) and then waits in
# state 4 until sub_828432D0 reports them loaded (2) or failed (3). That check skips the sides without a picture and
# starts from 0, so a car with no mask picture at all reports 0 for ever: the paint shop (PAINT CAR, APPLY DECALS,
# TINT WINDOWS) stays on its loading screen. FM4's only such car is its null car. Four Fast & Furious donors ship
# Masks.xml with every side off and no picture (the 2015 Charger, Road Runner, 'Cuda and Ghibli S); every other
# port has five or six pictures, so this changes no other pack.
BLANK_MASK_NAME = "front.tga"


def blank_mask_tga():
    """A 1024 x 1024, 32-bit, run-length TGA of zeros: the form of FM4's own mask pictures (type 10, bottom-up),
    nothing paintable. Runs of 128 pixels, 8 to a row, so no run crosses a row."""
    head = bytes([0, 0, 10, 0, 0, 0, 0, 0, 0, 0, 0, 0]) + (1024).to_bytes(2, "little") * 2 + bytes([32, 0])
    return head + (bytes([0xFF]) + bytes(4)) * (1024 * 1024 // 128)


def mask_pictures(names):
    """The livery-mask pictures among `names` (file names in a car's liverymasks folder)."""
    return [n for n in names if n.lower().endswith((".tga", ".xds"))]


def add_blank_mask(car_dir, rep):
    """A car whose Masks.xml has no side on and whose donor ships no mask picture gets one blank picture, so FM4's
    livery load finishes (see BLANK_MASK_NAME). Every side stays off: no vinyl side is offered, the car looks the
    same."""
    folder = car_dir / "liverymasks"
    xml = folder / "masks.xml"
    if not xml.is_file() or mask_pictures(p.name for p in folder.iterdir()):
        return
    if re.search(r'valid\s*=\s*"true"', xml.read_text(encoding="latin-1"), re.I):
        return
    (folder / BLANK_MASK_NAME).write_bytes(blank_mask_tga())
    log(rep, f"  liverymasks: every side off and no mask picture: a blank {BLANK_MASK_NAME} added (FM4's livery "
             "load waits for a mask picture; without one the paint shop never loads)")


# Car collision (own analysis, default.xex 0.0.4.8). FM4 collides a car's body through the
# spheres of physics\maxdata.xml's <Collision><CollSpheres> (sub_828298A0 reads them: <Sphere0> .. <Sphere39> at most,
# 0x30-byte records, the array ending where the <CollSpheres> attributes start; Flags 3 when the attribute is absent).
# The file's frame: x and y of the model, z = minus the model's z minus <BottomCenterWheelbasePos z> (box ends against
# the LOD0 mesh ends over FM4's 313 disc cars: spread 0.12 m without the offset, 0.08 with it). FM4's own cars carry
# 26-42 spheres (5 cm corner points, Flags 1; body spheres, Flags 2). 26 Forza Horizon donors ship a placeholder
# instead: four spheres of radius 0.35-0.375 around the car's middle, every one Flags 3, beside a box from y 0 (Horizon
# collides through physicsdefinition.bin's hulls, which FM4 does not read); in FM4 such a car's nose, tail and roof go
# through walls and other cars. Such a car gets its FM4 sibling's <Collision> mapped onto its own body (map_collision),
# then body spheres added where its ends still reach past them (add_end_spheres); every other port keeps its file.
MIN_COLL_SPHERES = 8
MAX_COLL_SPHERES = 40
COLL_SLAB = 0.01
COLL_SKIP_PARTS = re.compile(r"^(wheel|mirror|antenna|aerial)", re.I)
# Wall intrusion (wall_intrusion): how far a vertical wall reaches into the body before it meets a sphere, per
# direction (every 5 degrees) and wall height above the body's floor (None: a wall taller than the car).
COLL_WALL_HEIGHTS = (0.35, 0.6, None)
COLL_WALL_DIRS = 72
# hzcar.py verify: FM4's own 313 disc cars at worst (walls 0.6 m and taller; front 0.49 m, the MC12; rear 0.70,
# the S7; side 0.31); the median car: front 0.09, rear 0.02 (E-Type '61: 0.12, 0.13)
COLL_WALL_LIMIT = {"front": 0.49, "rear": 0.70, "side": 0.31}
# hzcar.py verify's note: how far short of the body a wall stops at most (spheres standing past it, walls 0.35 m, 0.6 m
# and full height, the spheres as FM4 places them): FM4's own 313 disc cars at worst; medians 0.13 / 0.15 / 0.17
COLL_GAP_LIMIT = {"front": 0.48, "rear": 0.50, "side": 0.34}


def coll_gaps(intr):
    """{'front', 'rear', 'side'}: the furthest a wall stops short of the body (wall_intrusion's depth negated), per sector."""
    out = {"front": -1e9, "rear": -1e9, "side": -1e9}
    for h, row in intr.items():
        for k, (v, _) in enumerate(row):
            a = 360.0 * k / COLL_WALL_DIRS
            s = "front" if a <= 60 or a >= 300 else "rear" if 120 <= a <= 240 else "side"
            out[s] = max(out[s], -v)
    return out
# add_end_spheres: body spheres are added (pairs, or one on the centre line) until the body spheres alone keep every
# wall within this of the body, at most MAX_COLL_SPHERES in all
COLL_FIT_TARGET = 0.05
COLL_FIT_RADII = (0.30, 0.25, 0.20, 0.15, 0.10)
# refit_collision: a body sphere may be dropped for room when no wall cell deepens by more than this, m
COLL_PRUNE_HARM = 0.03


def collision_spheres(text):
    """[(radius, x, y, z, flags)] of a maxdata.xml's <CollSpheres>, every one listed (FM4 reads the first 40)."""
    out = []
    for m in re.finditer(r"<Sphere\d+\b([^>]*)>", text):
        a = dict(re.findall(r'(\w+)="([^"]*)"', m.group(1)))
        out.append((float(a["Radius"]), float(a["PosX"]), float(a["PosY"]), float(a["PosZ"]), int(a.get("Flags", 3))))
    return out


def game_spheres(text):
    """collision_spheres as FM4 places them: centre Pos * PosScale + PosOffset, radius Radius * RadiusScale, from the
    <CollSpheres> attributes (sub_82824958, default.xex 0.0.4.8; 12 of FM4's 313
    disc cars and 12 ports carry a transform: FM4's GTO Judge '69 and Thunderbird
    '57 PosScale 1.06, its FG Falcon '11 and Micra '11 0.915 with PosOffsetZ 0.085)."""
    h = re.search(r"<CollSpheres\b([^>]*)>", text)
    a = dict(re.findall(r'(\w+)="([^"]*)"', h.group(1))) if h else {}
    ox, oy, oz = (float(a.get(k, 0.0)) for k in ("PosOffsetX", "PosOffsetY", "PosOffsetZ"))
    ps, rs = float(a.get("PosScale", 1.0)), float(a.get("RadiusScale", 1.0))
    return [(r * rs, x * ps + ox, y * ps + oy, z * ps + oz, f) for r, x, y, z, f in collision_spheres(text)]


def collision_frame_z(text):
    """The maxdata.xml's <BottomCenterWheelbasePos z> (0 when absent): its frame's z = minus model z minus this."""
    m = re.search(r'<BottomCenterWheelbasePos\b[^>]*\bz="([^"]+)"', text)
    return float(m.group(1)) if m else 0.0


def _subs_c(subs):
    """Subsections as fm4cars takes them: the index buffers joined, then arrays of offsets, counts, sizes, prims."""
    import array
    offs, o = [], 0
    for s in subs:
        offs.append(o)
        o += len(s.ib.data)
    q = lambda xs: array.array("q", xs or [0])                       # noqa: E731
    return (b"".join(s.ib.data for s in subs) or b"\0", q(offs), q([s.ib.count for s in subs]),
            q([s.ib.size for s in subs]), q([s.prim for s in subs]))


def _ptr(arr):
    import ctypes
    return ctypes.c_void_p(arr.buffer_info()[0])


def body_points(c, frame_z=0.0):
    """A body model's LOD0 vertices in a maxdata.xml's frame (x, y, minus z minus frame_z), the wheel, mirror and
    aerial parts left out.  The vertex loop in C when fm4native is there (car_native), the same values."""
    L = car_native.lib()
    if L is not None:
        import array
        P = []
        for p in c.model.parts:
            if COLL_SKIP_PARTS.match(p.name):
                continue
            off, hm = hzmodelfix.part_scale(p)
            subs = [s for s in p.subs if s.lod == 0]
            n = p.pool_lod0.count
            if not n:
                continue
            ibs, a_off, a_cnt, a_sz, a_pr = _subs_c(subs)
            out = array.array("d", bytes(24 * n))
            a_xyz = array.array("d", off)              # held here: the C reads it during the call
            m = L.fm4cars_body_points(car_native.ro(p.pool_lod0.data), p.pool_lod0.stride, n, ibs, _ptr(a_off),
                                      _ptr(a_cnt), _ptr(a_sz), _ptr(a_pr), len(subs), _ptr(a_xyz),
                                      hm, frame_z, _ptr(out))
            if m < 0:
                raise MemoryError("fm4cars_body_points")
            P += zip(out[0:3 * m:3], out[1:3 * m:3], out[2:3 * m:3])
        return P
    P = []
    for p in c.model.parts:
        if COLL_SKIP_PARTS.match(p.name):
            continue
        off, hm = hzmodelfix.part_scale(p)
        used = set()
        for s in p.subs:
            if s.lod == 0:
                for t in hzmodelfix.tris(s):
                    used.update(t)
        for i in sorted(used):
            if i < p.pool_lod0.count:
                x, y, z = hzmodelfix.read_pos(p.pool_lod0, i, off, hm)
                P.append((x, y, -z - frame_z))
    return P


def body_extents(P):
    """Extents of body_points without thin spikes: along each axis the outermost 1 cm slab whose vertices still span
    a quarter of the body across it (x for the top, front and rear; z for the sides). {'x': the larger half width,
    'top', 'front', 'rear'}, or None without vertices."""
    if not P:
        return None
    L = car_native.lib()
    if L is not None:
        import array
        flat = array.array("d", [x for q in P for x in q])
        out = array.array("d", bytes(32))
        if L.fm4cars_body_extents(_ptr(flat), len(P), COLL_SLAB, _ptr(out)) == 0:
            return {"x": out[0], "top": out[1], "front": out[2], "rear": out[3]}
    full = [max(q[k] for q in P) - min(q[k] for q in P) for k in range(3)]

    def edge(axis, across, sign):
        slabs = {}
        for q in P:
            v = q[axis] * sign
            s = math.floor(v / COLL_SLAB)
            lo, hi, top = slabs.get(s, (q[across], q[across], v))
            slabs[s] = (min(lo, q[across]), max(hi, q[across]), max(top, v))
        for s in sorted(slabs, reverse=True):
            lo, hi, top = slabs[s]
            if hi - lo >= 0.25 * full[across]:
                return sign * top
        return sign * max(q[axis] * sign for q in P)
    return {"x": max(edge(0, 2, 1), -edge(0, 2, -1)), "top": edge(1, 0, 1), "front": edge(2, 0, 1),
            "rear": edge(2, 0, -1)}


def _hull_xz(P):
    """Convex hull of points (x, y, z) in plan (x, z), the points themselves (monotone chain)."""
    pts = sorted(set(P), key=lambda q: (q[0], q[2], q[1]))
    if len(pts) < 3:
        return pts

    def cross(o, a, b):
        return (a[0] - o[0]) * (b[2] - o[2]) - (a[2] - o[2]) * (b[0] - o[0])
    lower, upper = [], []
    for q in pts:
        while len(lower) >= 2 and cross(lower[-2], lower[-1], q) <= 0:
            lower.pop()
        lower.append(q)
    for q in reversed(pts):
        while len(upper) >= 2 and cross(upper[-2], upper[-1], q) <= 0:
            upper.pop()
        upper.append(q)
    return lower[:-1] + upper[:-1]


def wall_profile(P):
    """(floor, {wall height: plan hull of the body points below it}) for wall_intrusion; the floor is the 0.5th
    percentile of the points' heights."""
    L = car_native.lib()
    if L is not None and P:
        import array
        n = len(P)
        flat = array.array("d", [x for q in P for x in q])
        hs = array.array("d", [math.nan if h is None else h for h in COLL_WALL_HEIGHTS])
        hull = array.array("q", bytes(8 * len(hs) * (2 * n + 1)))
        cnt = array.array("q", bytes(8 * len(hs)))
        fl = array.array("d", [0.0])
        if L.fm4cars_wall_profile(_ptr(flat), n, _ptr(hs), len(hs), _ptr(fl), _ptr(hull), _ptr(cnt)) == 0:
            stride = 2 * n + 1
            return fl[0], {h: [P[i] for i in hull[k * stride:k * stride + cnt[k]]]
                           for k, h in enumerate(COLL_WALL_HEIGHTS)}
    ys = sorted(q[1] for q in P)
    floor = ys[int(0.005 * (len(ys) - 1))]
    return floor, {h: _hull_xz([q for q in P if h is None or q[1] <= floor + h]) for h in COLL_WALL_HEIGHTS}


def _dirs():
    return [(math.sin(2 * math.pi * k / COLL_WALL_DIRS), math.cos(2 * math.pi * k / COLL_WALL_DIRS))
            for k in range(COLL_WALL_DIRS)]


_support_memo = []                  # [(hull, its support points)]: the last few hulls wall_intrusion met


def _support(hull, dirs):
    """The hull's point furthest along each direction (max keeps the first of equal ones), remembered per hull object:
    add_end_spheres asks wall_intrusion about the same profile hundreds of times, and only the spheres change."""
    for h, n, d, s in _support_memo:
        if h is hull and n == len(hull) and d == dirs:
            return s
    s = [max(hull, key=lambda p: p[0] * dx + p[2] * dz) for dx, dz in dirs]
    _support_memo.append((hull, len(hull), dirs, s))
    del _support_memo[:-8]
    return s


def wall_intrusion(profile, spheres, mask=3):
    """{wall height: [(depth, body point)] per direction} (direction k: 5k degrees from straight ahead, +x side at
    90): how far a vertical wall of that height, coming from that side, reaches into the body once it meets the first
    sphere (flags & mask) below its top; a sphere reaching above the top meets the wall with its horizontal radius
    there. The first MAX_COLL_SPHERES spheres count, as in the game."""
    floor, hulls = profile
    out = {}
    for h, hull in hulls.items():
        top = None if h is None else floor + h
        sp = []
        for r, x, y, z, f in spheres[:MAX_COLL_SPHERES]:
            if not f & mask or (top is not None and y - r >= top):
                continue
            sp.append((x, z, r if top is None or y <= top else math.sqrt(max(r * r - (y - top) ** 2, 0.0))))
        row = []
        dirs = _dirs()
        support = _support(hull, dirs) if hull else None
        for k, (dx, dz) in enumerate(dirs):
            if not hull:
                row.append((0.0, None))
                continue
            q = support[k]
            wall = max((x * dx + z * dz + r for x, z, r in sp), default=-1e9)
            row.append((q[0] * dx + q[2] * dz - wall, q))
        out[h] = row
    return out


def wall_sectors(intr, heights=COLL_WALL_HEIGHTS):
    """{'front', 'rear', 'side'}: the deepest wall_intrusion within 60 degrees of straight ahead / behind, and between."""
    out = {"front": -1e9, "rear": -1e9, "side": -1e9}
    for h in heights:
        for k, (v, _) in enumerate(intr[h]):
            a = 360.0 * k / COLL_WALL_DIRS
            s = "front" if a <= 60 or a >= 300 else "rear" if 120 <= a <= 240 else "side"
            out[s] = max(out[s], v)
    return out


def map_collision(text, donor_text, donor_ext, ext):
    """`text` (a maxdata.xml) with its <Collision> replaced by the donor's, mapped per axis from the donor's body
    onto this one (body_extents of each, each in its own file's frame): x and y scaled about 0 by the half widths and
    the roof heights (y 0 is the floor of both bodies), z mapped from the donor's rear..front onto the car's, radii
    scaled by the mean of the x and y scales; <Misc> (wheelbase, track, ride heights, the frame) stays the car's.
    Returns (text, scales)."""
    sx = ext["x"] / donor_ext["x"]
    sy = ext["top"] / donor_ext["top"]
    sz = (ext["front"] - ext["rear"]) / (donor_ext["front"] - donor_ext["rear"])
    bz = ext["front"] - sz * donor_ext["front"]
    sr = math.sqrt(sx * sy)
    block = re.search(r"<Collision>.*?</Collision>", donor_text, re.S)
    head = re.search(r"<CollSpheres([^>]*)>", donor_text)
    if block is None or head is None:
        raise SystemExit("the collision donor's maxdata.xml has no <Collision> / <CollSpheres>")
    for k, v in re.findall(r'(\w+)="([^"]*)"', head.group(1)):
        if abs(float(v) - (1.0 if k.endswith("Scale") else 0.0)) > 1e-9:
            raise SystemExit(f"the collision donor's <CollSpheres> {k}={v}: only the identity offset / scale is mapped")
    scale = {"MinX": sx, "MaxX": sx, "BevelFrontX": sx, "BevelRearX": sx, "PosX": sx, "MinY": sy, "MaxY": sy,
             "PosY": sy, "BevelFrontZ": sz, "BevelRearZ": sz, "Radius": sr}
    shift = {"MinZ", "MaxZ", "PosZ"}

    def attr(m):
        k, v = m.group(1), float(m.group(2))
        if k in shift:
            return f'{k}="{sz * v + bz:.6f}"'
        if k in scale:
            return f'{k}="{scale[k] * v:.6f}"'
        return m.group(0)

    new = re.sub(r'\b(\w+)="(-?[\d.]+(?:[eE][-+]?\d+)?)"', attr, block.group(0))
    nl = "\r\n" if "\r\n" in text else "\n"
    new = new.replace("\r\n", "\n").replace("\n", nl)
    out, n = re.subn(r"<Collision>.*?</Collision>", lambda m: new, text, count=1, flags=re.S)
    if n != 1:
        raise SystemExit("maxdata.xml has no <Collision> to replace")
    return out, (sx, sy, sz, sr)


def add_end_spheres(spheres, P, ext, above_floor=False):
    """Body spheres (Flags 2) added to `spheres` where a wall still reaches more than COLL_FIT_TARGET into the body
    (a long low tail, a nose), first past every sphere, then past the body spheres alone (which flags the game's walls
    meet is not known): for the deepest wall, a sphere whose surface meets the body point
    it reaches, the largest of COLL_FIT_RADII that keeps inside the body's plan outline (2 cm slack), under its roof
    and no lower than the lowest body sphere already there (so nothing new can meet the road), mirrored unless it sits
    on the centre line. Stops at MAX_COLL_SPHERES. Returns the added spheres."""
    profile = wall_profile(P)
    floor, hulls = profile
    full = hulls[None]
    dirs = _dirs()
    support = [max(q[0] * dx + q[2] * dz for q in full) for dx, dz in dirs]
    body = [s for s in spheres if s[4] & 2]
    bottom = min((s[2] - s[0] for s in body), default=floor)
    if above_floor:
        # refit_collision: nor below the body's own underside (a donor's spheres can hang far below it)
        bottom = max(bottom, floor)
    added, skipped = [], set()
    # first against every sphere (whichever flags the game's walls use), then against the body spheres alone; coarse
    # targets first, so that the 40 slots go to the deepest ends of both front and rear
    for mask, target in ((3, 0.10), (3, 0.075), (3, COLL_FIT_TARGET), (2, COLL_FIT_TARGET)):
        skipped.clear()
        _add_for(mask, target, profile, spheres, added, skipped, dirs, support, bottom, ext)
    return added


def _add_for(mask, target, profile, spheres, added, skipped, dirs, support, bottom, ext):
    floor, _ = profile
    while True:
        intr = wall_intrusion(profile, spheres + added, mask=mask)
        worst = max(((v, h, k, q) for h, row in intr.items() for k, (v, q) in enumerate(row)
                     if q is not None and (h, k) not in skipped), default=None, key=lambda t: t[0])
        if worst is None or worst[0] <= target:
            break
        v, h, k, q = worst
        dx, dz = dirs[k]
        top = None if h is None else floor + h
        new = None
        # the sphere's surface on the body point, or up to 4 cm inside it (a sphere cannot fill a sharp corner of the
        # outline without standing proud of it)
        for R, inset in ((R, s) for s in (0.0, 0.02, 0.04) for R in COLL_FIT_RADII):
            cy = max(q[1], bottom + R)
            if top is not None and cy - R >= top:
                continue
            reach = R if top is None or cy <= top else math.sqrt(R * R - (cy - top) ** 2)
            cx, cz = q[0] - (reach + inset) * dx, q[2] - (reach + inset) * dz
            centre = abs(cx) < 0.05
            if centre:
                cx = 0.0
            pair = [(R, cx, cy, cz, 2)] if centre else [(R, cx, cy, cz, 2), (R, -cx, cy, cz, 2)]
            if len(spheres) + len(added) + len(pair) > MAX_COLL_SPHERES:
                continue
            if cy + R > ext["top"] + 0.02:
                continue
            if all(x * ex + z * ez + r <= sup + 0.02 for r, x, y, z, f in pair
                   for (ex, ez), sup in zip(dirs, support)):
                new = pair
                break
        if new is None:
            skipped.add((h, k))
            continue
        added += new


def write_spheres(text, added):
    """`text` with spheres appended to its <CollSpheres>, numbered on from the last, in the file's own form."""
    if not added:
        return text
    n = len(collision_spheres(text))
    last = list(re.finditer(r"([ \t]*)<Sphere\d+\b[^>]*>(\r?\n)", text))[-1]
    ind, nl = last.group(1), last.group(2)
    lines = "".join(f'{ind}<Sphere{n + i} Radius="{r:.6f}" PosX="{x:.6f}" PosY="{y:.6f}" PosZ="{z:.6f}" '
                    f'Flags="{f}"/>{nl}' for i, (r, x, y, z, f) in enumerate(added))
    return text[:last.end()] + lines + text[last.end():]


def rewrite_spheres(text, keep, added):
    """`text` with its <CollSpheres> list replaced by the spheres at indices `keep` (their own lines, renumbered: the
    game reads <Sphere0>, <Sphere1> ... until one is missing) and then `added`."""
    lines = list(re.finditer(r"([ \t]*)<Sphere(\d+)\b[^>]*>(\r?\n)", text))
    ind, nl = lines[-1].group(1), lines[-1].group(3)
    out = []
    for n, i in enumerate(keep):
        m = lines[i]
        out.append(re.sub(r"<Sphere\d+", f"<Sphere{n}", m.group(0), count=1))
    out += [f'{ind}<Sphere{len(keep) + i} Radius="{r:.6f}" PosX="{x:.6f}" PosY="{y:.6f}" PosZ="{z:.6f}" Flags="{f}"/>{nl}'
            for i, (r, x, y, z, f) in enumerate(added)]
    return text[:lines[0].start()] + "".join(out) + text[lines[-1].end():]


def _worst(profile, spheres):
    return max(max(wall_sectors(wall_intrusion(profile, spheres, mask)).values()) for mask in (3, 2))


def refit_collision(text, P):
    """An existing collision file brought to the refit standard (the Fast & Furious cars with more than
    40 spheres or uncovered low bodywork, the newer-Forza ports): the first MAX_COLL_SPHERES spheres
    (all the game reads), less body spheres that lie inside another one, then add_end_spheres. Only when that still
    leaves a wall deeper than COLL_FIT_TARGET with every slot used: body spheres whose removal deepens no wall by more
    than COLL_PRUNE_HARM (never a corner point, one reaching within 15 cm of the roof or one within 2 cm of the lowest
    sphere's bottom) are dropped first, least first; the added spheres then take the room.
    Returns (text, report line)."""
    S = collision_spheres(text)
    ext = body_extents(P)
    profile = wall_profile(P)

    lowest = min(s[2] - s[0] for s in S[:MAX_COLL_SPHERES])
    lowest_body = min((s[2] - s[0] for s in S[:MAX_COLL_SPHERES] if s[4] & 2), default=lowest)

    def prunable(s):
        # never a corner point, a roof sphere or one of the lowest (what can meet the road stays as it was)
        return s[4] == 2 and s[2] + s[0] < ext["top"] - 0.15 and s[2] - s[0] > max(lowest, lowest_body) + 0.02
    keep = list(range(min(len(S), MAX_COLL_SPHERES)))
    inside = [i for i in keep if prunable(S[i]) and any(
        j != i and S[j][4] & 2 and math.dist(S[i][1:4], S[j][1:4]) + S[i][0] <= S[j][0] + 0.01 and
        not (j < i and math.dist(S[i][1:4], S[j][1:4]) + S[j][0] <= S[i][0] + 0.01) for j in keep)]
    keep = [i for i in keep if i not in inside]
    added = add_end_spheres([S[i] for i in keep], P, ext, above_floor=True)
    redundant = []
    if len(keep) + len(added) >= MAX_COLL_SPHERES - 1 and _worst(profile, [S[i] for i in keep] + added) > COLL_FIT_TARGET:
        while True:
            base = [S[i] for i in keep]
            cells = {mask: wall_intrusion(profile, base, mask) for mask in (3, 2)}
            best = None
            for i in keep:
                if not prunable(S[i]):
                    continue
                rest = [S[j] for j in keep if j != i]
                harm = max(v - cells[mask][h][k][0] for mask in (3, 2)
                           for h, row in wall_intrusion(profile, rest, mask).items() for k, (v, _) in enumerate(row))
                if harm <= COLL_PRUNE_HARM and (best is None or harm < best[0]):
                    best = (harm, i)
            if best is None:
                break
            keep.remove(best[1])
            redundant.append(best[1])
        added = add_end_spheres([S[i] for i in keep], P, ext, above_floor=True)
    out = rewrite_spheres(text, keep, added)
    before = wall_sectors(wall_intrusion(profile, S))
    after = wall_sectors(wall_intrusion(profile, collision_spheres(out)))
    line = (f"collision refit: {len(S)} spheres ({min(len(S), MAX_COLL_SPHERES)} read by the game), {len(inside)} inside "
            f"another and {len(redundant)} redundant dropped, {len(added)} end spheres added = {len(keep) + len(added)}; "
            "deepest wall into the body, front / rear / side m: before " + " / ".join(f"{before[s]:+.2f}" for s in
                                                                                     ("front", "rear", "side"))
            + ", after " + " / ".join(f"{after[s]:+.2f}" for s in ("front", "rear", "side")))
    return out, line


def donor_collision(src, donor):
    """(maxdata.xml text, LOD0 body model bytes, where) of an FM4 car: its zip on FM4's disc 1, else its folder in
    the FM4 package that carries it (model3car.fm4_pack_zip); None when neither has it."""
    z = src.fm4_zip("cars", f"{donor}.zip")
    if z is not None:
        pre, close, where = "", z.close, f"FM4 disc 1 {donor}.zip"
    else:
        import model3car
        got = model3car.fm4_pack_zip(donor)
        if got is None:
            return None
        z, close, rec = got
        pre, where = f"media/cars/{donor.lower()}/", f"FM4's {rec['display']}"
    md = l0 = None
    for i in z.infos():
        rel = i.filename.replace("\\", "/").lower()
        if not rel.startswith(pre):
            continue
        rel = rel[len(pre):]
        if rel == "physics/maxdata.xml":
            md = z.read(i).decode("latin-1")
        elif rel == f"{donor.lower()}_lod0.carbin":
            l0 = z.read(i)
    close()
    return (md, l0, where) if md is not None and l0 is not None else None


def fix_placeholder_collision(src, media, car_dir, sib, rep, force_from=None):
    """A car whose maxdata.xml has fewer than MIN_COLL_SPHERES spheres (Horizon's placeholder, see above) gets its
    FM4 sibling's collision mapped onto its own body, then end spheres added (add_end_spheres); any other car is left
    as it is.  force_from (registry collision_from): that FM4 car's collision mapped the same way whatever
    the donor's sphere count (FH2's Jeep Willys MB: 0.4-0.55 m of spheres past its body, past FM4's worst car)."""
    path = car_dir / "physics" / "maxdata.xml"
    if not path.is_file():
        return
    text = path.read_bytes().decode("latin-1")
    n = len(collision_spheres(text))
    if force_from:
        sib = force_from
    elif n >= MIN_COLL_SPHERES:
        return
    if not sib:
        raise SystemExit(f"physics\\maxdata.xml has {n} collision spheres (a placeholder) and the car has no FM4 sibling "
                         "to take collision from")
    got = donor_collision(src, sib)
    if got is None:
        raise SystemExit(f"physics\\maxdata.xml has {n} collision spheres (a placeholder); the sibling {sib} is "
                         "neither on FM4's disc nor in its packages")
    donor_text, donor_l0, where = got
    P = body_points(carbin.Carbin.parse((car_dir / f"{media.lower()}_lod0.carbin").read_bytes()), collision_frame_z(text))
    DP = body_points(carbin.Carbin.parse(donor_l0), collision_frame_z(donor_text))
    ext, donor_ext = body_extents(P), body_extents(DP)
    out, (sx, sy, sz, sr) = map_collision(text, donor_text, donor_ext, ext)
    mapped = collision_spheres(out)
    added = add_end_spheres(mapped, P, ext)
    out = write_spheres(out, added)
    path.write_bytes(out.encode("latin-1"))
    profile = wall_profile(P)
    walls = {k: wall_sectors(wall_intrusion(profile, s)) for k, s in (("mapped", mapped), ("final", mapped + added))}
    donor_walls = wall_sectors(wall_intrusion(wall_profile(DP), game_spheres(donor_text)))
    if force_from:
        before = wall_sectors(wall_intrusion(profile, game_spheres(text)))
        log(rep, "  collision: the car's own spheres as FM4 places them, deepest wall into the body front / rear / side "
                 "m: " + " / ".join(f"{before[s]:+.2f}" for s in ("front", "rear", "side")))
    log(rep, f"  collision: {n} {'donor' if force_from else 'placeholder'} spheres -> {sib}'s {len(mapped)} ({where}), "
             f"mapped onto this body (x {sx:.3f}, "
             f"y {sy:.3f}, z {sz:.3f}, radii {sr:.3f}), {len(added)} end spheres added; deepest wall into the body, "
             "front / rear / side m: " + "; ".join(
                 f"{k} " + " / ".join(f"{w[s]:+.2f}" for s in ("front", "rear", "side"))
                 for k, w in (("the sibling itself", donor_walls), ("mapped", walls["mapped"]), ("final", walls["final"]))))


def convert_shadersettings(text, known_materials, tokens, rep):
    root = parse_shadersettings(text, rep)
    for block in list(root):
        name = block.tag
        known = name.lower() in known_materials or name in tokens
        if not known:
            root.remove(block)
            log(rep, f"  shadersettings: dropped block <{name}> (material unknown to FM4)")
            continue
        for param in list(block):
            if param.tag not in tokens:
                block.remove(param)
                log(rep, f"  shadersettings: dropped <{name}>/<{param.tag}> (parameter unknown to FM4's shaders)")
    ET.indent(root, space="  ")
    return ET.tostring(root, encoding="unicode") + "\n"


# The cockpit needles' material.  Horizon draws the
# needle parts (speed_* / tach_* / fuel_* ... _min / _mid / _max) with gauge_emissive; FM4 draws them with
# gauge_needle on 227 of its 241 disc cars with needle parts (FM4's GT500 '10 included).  In FM4 gauge_emissive is
# the dial faces' shader, about a third as bright as the needle shader where the cluster is in shadow, and Horizon's
# needle glow (interior_emissive_LOD0.xds) has no sampler in FM4's shaders.  Registry needle_material
# "gauge_needle": the needle parts' gauge_emissive subsections become gauge_needle; the faces (interior) and the
# needles' other materials (plastic) stay.  Both materials are in the same draw list, as on FM4's GT500 '10.
NEEDLE_PART = re.compile(r"^(speed|tach|fuel|boost|temp|oil|water)_(min|mid|max)$", re.I)
NEEDLE_MATERIALS = ("gauge_needle",)


def needle_material(c, material, rep, name):
    """The needle parts' gauge_emissive subsections of a cockpit model moved to `material`."""
    moved = Counter()
    for p in c.model.parts:
        if not NEEDLE_PART.match(p.name):
            continue
        for s in p.subs:
            if s.material.lower() == "gauge_emissive":
                s.material = material
                moved[p.name] += 1
    if carbin.relist(c.model):
        raise SystemExit(f"{name}: needle material {material} moved draw-list entries")
    log(rep, f"  {name}: needle parts gauge_emissive -> {material} (registry needle_material): "
             + (", ".join(sorted(moved)) if moved else "none found"))
    return sum(moved.values())


# Parts let back into the player's car's sun shadow.  A
# subsection header's byte after its version is FM4's RemoveFromShadow (CCarMaterialData's loader sub_82874860); the
# followed car's sun shadow map leaves those subsections out (sub_82905080).  Races draw that map from the LOD1-5
# file, photo mode from the LOD0 and cockpit files, so a source flagging a part only at LOD1-5 (FH1's Apollo
# Enraged: the mirrors' plastic2 arms) casts it in photo mode and not in races: the mirror head's shadow floats.
# Registry shadow_parts [part names]: the flag cleared on those parts' subsections in the LOD1-5 body file only.
def shadow_parts(c, parts, rep, name):
    """Clear RemoveFromShadow on the named parts' subsections of a LOD1-5 body model; the count cleared."""
    want = set(parts)
    cleared = Counter()
    for p in c.model.parts:
        if p.name not in want:
            continue
        for s in p.subs:
            if s.head5[4]:
                s.head5 = s.head5[:4] + b"\x00"
                cleared[p.name] += 1
    missing = want - {p.name for p in c.model.parts}
    if missing:
        raise SystemExit(f"{name}: shadow_parts names parts the model lacks: {', '.join(sorted(missing))}")
    log(rep, f"  {name}: RemoveFromShadow cleared on {sum(cleared.values())} subsections (registry shadow_parts): "
             + (", ".join(f"{k} {v}" for k, v in sorted(cleared.items())) if cleared else "none flagged"))
    return sum(cleared.values())


# Registry part_uv {part: {material: [u, v]}}: one part's subsections of one material drawn with one
# texel of their sheet, in every body file: their UV0 transform set to offset (u, v), scale 0, so every vertex reads
# that point whatever its stored UV (the vertex bytes stay; a vertex shared with another subsection keeps that one's
# reading). The Alpine A110's race bumper headlamp covers (detail_glass_clear) had FH2's UVs on the red tail-lamp lens.
def parse_part_uv(text):
    """'part/material=u:v,...' -> {part: {material: (u, v)}}."""
    out = {}
    for item in (text or "").split(","):
        if item.strip():
            key, _, uv = item.partition("=")
            part, _, mat = key.strip().partition("/")
            u, v = (float(x) for x in uv.split(":"))
            out.setdefault(part, {})[mat] = (u, v)
    return out


def part_uv(c, spec, rep, name):
    """Point the named parts' subsections of the named materials at one texel in one body model; the count changed."""
    changed = Counter()
    for p in c.model.parts:
        for s in p.subs:
            uv = spec.get(p.name, {}).get(s.material)
            if uv is not None:
                s.uvx = struct.pack(">4f", uv[0], 0.0, uv[1], 0.0) + s.uvx[16:]
                changed[f"{p.name}/{s.material} LOD{s.lod} -> ({uv[0]}, {uv[1]})"] += 1
    if changed:
        log(rep, f"  {name}: registry part_uv: " + ", ".join(sorted(changed)))
    return sum(changed.values())


# Backfire flames.  FM4 fires a flame at each of the LOD1-5 body model's
# 0x8C-byte records (u32 0, i32 -1, a 4x4 matrix whose translation row is the point in model space, front -z, a 4x4
# identity, u32 id; FM4's own cars carry 0-2, ids 2 / 3, one alone id 3): the backfire update (sub_82378588) reads the
# translation and shoots the flame out of the face of the car model's box nearest it, left side, right side or rear
# (the record's rotation is not read), turned by carattribs <General BackfireYaw / BackirePitch> when
# OverrideBackireDirection is 1 (yaw mirrored on the right side; FM4's R15 TDI '09: yaw 1.565 turns side-nearest rear
# exhausts to the rear).  Registry exhaust_points [[x, y, z], ...] (1 or 2 points): the records replaced by those
# points; lod0_from_lod1 [part names]: parts the source carries only at LOD1-5 copied into the LOD0 file from their LOD1
# subsections (FM3 draws such a part close up, FM4 does not: the Forza Motorsport NSX's exhaust tips); backfire_yaw
# (radians): the carattribs override.  Unset, nothing changes.
EXHAUST_IDS = {1: (3,), 2: (2, 3)}
_IDENTITY16 = (1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0)


def exhaust_records(points):
    """The model records of FM4's backfire points for `points` [(x, y, z), ...] in model space."""
    if len(points) not in EXHAUST_IDS:
        raise SystemExit(f"exhaust_points: {len(points)} points (FM4's cars carry 1 or 2)")
    out = b""
    for (x, y, z), rid in zip(points, EXHAUST_IDS[len(points)]):
        out += struct.pack(">Ii", 0, -1) + struct.pack(">16f", *(_IDENTITY16[:12] + (x, y, z, 1.0)))
        out += struct.pack(">16f", *_IDENTITY16) + struct.pack(">I", rid)
    return out


def lod1_part_as_lod0(p, like):
    """A LOD1-5 part's LOD1 subsections as a LOD0 part (its LOD1-5 vertex pool becomes the LOD0 pool); `like` a part of
    the LOD0 file, whose empty LOD1-5 pools are copied."""
    q = copy.copy(p)
    q.subs = []
    for s in p.subs:
        if s.lod == 1:
            t = copy.copy(s)
            t.lod = 0
            q.subs.append(t)
    if not q.subs:
        raise SystemExit(f"lod0_from_lod1: part {p.name} has no LOD1 subsection")
    q.pool_lod0, q.pool_lod = p.pool_lod, copy.copy(like.pool_lod)
    q.aux_lod0, q.aux_lod = p.aux_lod, copy.copy(like.aux_lod)
    return q


def apply_exhaust(args, models, rep, known):
    """The registry's exhaust_points and lod0_from_lod1 applied to the converted body models; unset, unchanged."""
    points = json.loads(args.exhaust_points) if getattr(args, "exhaust_points", None) else None
    lift = [n for n in (getattr(args, "lod0_from_lod1", None) or "").split(",") if n]
    if not points and not lift:
        return models
    body = [n for n in models if not re.search(r"caliper|rotor", n) and not carbin.is_cockpit_name(n)]
    ext = [n for n in body if not n.endswith("_lod0.carbin")]
    lod0 = [n for n in body if n.endswith("_lod0.carbin")]
    if len(ext) != 1 or len(lod0) != 1:
        raise SystemExit(f"exhaust: body models {body}: expected one LOD1-5 file and one _lod0 file")
    out = OrderedDict(models)
    src = carbin.Carbin.parse(models[ext[0]])
    if points:
        recs = exhaust_records([tuple(float(v) for v in p) for p in points])
        old = [struct.unpack_from(">3f", src.model.recs8c, k * 0x8C + 56) for k in range(src.model.n1)]
        src.model.n1, src.model.recs8c = len(points), recs
        log(rep, f"  {ext[0]}: backfire points " + ", ".join(f"({a:.3f}, {b:.3f}, {c:.3f})" for a, b, c in old)
                 + " -> " + ", ".join("({:.3f}, {:.3f}, {:.3f})".format(*p) for p in points)
                 + " (registry exhaust_points)")
        data = src.to_bytes()
        for p in carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4, known_materials=known):
            raise SystemExit(f"{ext[0]}: exhaust_points fail the FM4 checks: {p}")
        out[ext[0]] = data
    if lift:
        dst = carbin.Carbin.parse(models[lod0[0]])
        have = {p.name for p in dst.model.parts}
        by = {p.name: p for p in src.model.parts}
        for name in lift:
            if name in have:
                raise SystemExit(f"lod0_from_lod1: {lod0[0]} already has {name}")
            if name not in by:
                raise SystemExit(f"lod0_from_lod1: {ext[0]} has no part {name}")
            q = lod1_part_as_lod0(by[name], dst.model.parts[0])
            pi = len(dst.model.parts)
            dst.model.parts.append(q)
            for si, s in enumerate(q.subs):
                clear = s.material.lower() in carbin.TRANSPARENT_MATERIALS
                dst.model.lists[0 if clear else 1].append((pi << 16) | si)
            log(rep, f"  {lod0[0]}: {name} added from the LOD1-5 model's LOD1 ({len(q.subs)} subsections, "
                     f"{q.pool_lod0.count} vertices; registry lod0_from_lod1)")
        data = dst.to_bytes()
        for p in carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4, known_materials=known):
            raise SystemExit(f"{lod0[0]}: lod0_from_lod1 fails the FM4 checks: {p}")
        out[lod0[0]] = data
    return out


def _model_kind(name):
    n = name.lower()
    return "cockpit" if carbin.is_cockpit_name(n) else ("lod0" if n.endswith("_lod0.carbin") else "lod1")


# Registry part_materials [{"part": name or "*", "from": material, "to": material, "files":
# [lod0|lod1|cockpit], "lods": [n, ...] (optional: those LODs only)}], applied in order, so a later "*"
# takes what is left With "split" {"count": n, "<material>": [[first, last], ...], ...}: a subsection of n
# triangles in which the source merged several materials; those triangles (their numbers in drawing order,
# degenerate ones not counted) go to subsections of their own in the named materials, the rest gets "to".
# Another count: left as it is, with a warning. One part's subsections of one material renamed in the named
# model files (the Escalade '12's right fog lens is a tail_light subsection of the stock front bumper: lit
# with the brakes, as in Forza Horizon; the NSX race cars' cockpit carbon_fiber, FM4's NSX
# carbon_fiber_no_env). Registry uv_windows [{"part", "material", "from": [u0, v0, u1, v1], "to": [...]}]:
# that part's triangles of that material whose UV centroid lies in `from` moved to a subsection of their own
# whose UV transform maps `from` onto `to`, in every body file (mapped onto the band's plain carbon rows).
def apply_part_materials(args, models, rep, known):
    spec = json.loads(args.part_materials) if getattr(args, "part_materials", None) else []
    wins = json.loads(args.uv_windows) if getattr(args, "uv_windows", None) else []
    if not spec and not wins:
        return models
    import carcut
    out = OrderedDict(models)
    for name, data in models.items():
        if re.search(r"caliper|rotor", name):
            continue
        kind = _model_kind(name)
        c = carbin.Carbin.parse(data)
        if c.kind != carbin.KIND_BODY:
            continue
        changed = Counter()
        cut = carcut.ModelEdit(c, name)
        for r in spec:
            if kind not in r.get("files", ["lod0", "lod1"]):
                continue
            if "split" in r:
                for v in cut.subs(r["part"], materials=[r["from"]], lods=r.get("lods")):
                    ids = v.ids()
                    if len(ids) != r["split"]["count"]:
                        log(rep, f"  WARNING {name}: {r['part']}/{r['from']} has {len(ids)} triangles, not "
                                 f"{r['split']['count']}: not split (registry part_materials)")
                        continue
                    for mat, runs in r["split"].items():
                        if mat != "count":
                            pick = [t for a, b in runs for t in ids[a:b + 1]]
                            cut.move_tris(v, pick, mat)
                            changed[f"{r['part']}/{r['from']}: {len(pick)} triangles -> {mat} LOD{v.lod}"] += 1
                    v.sub.material = r["to"]
                    changed[f"{r['part']}/{r['from']} -> {r['to']} LOD{v.lod}"] += 1
                continue
            for p in c.model.parts:
                if r["part"] not in ("*", p.name):
                    continue
                for s in p.subs:
                    if s.material == r["from"] and s.lod in r.get("lods", (s.lod,)):
                        s.material = r["to"]
                        changed[f"{p.name}/{r['from']} -> {r['to']} LOD{s.lod}"] += 1
        if cut.views:
            cut.commit(Counter())
        elif changed:
            carbin.relist(c.model)
        if wins and kind != "cockpit":
            e = carcut.ModelEdit(c, name)
            for w in wins:
                f0u, f0v, f1u, f1v = w["from"]
                t0u, t0v, t1u, t1v = w["to"]
                bu, bv = (t1u - t0u) / (f1u - f0u), (t1v - t0v) / (f1v - f0v)
                au, av = t0u - bu * f0u, t0v - bv * f0v
                for v in e.subs(w["part"], materials=[w["material"]]):
                    tr = struct.unpack(">8f", v.sub.uvx)
                    pick = []
                    for t in v.ids():
                        uv = [struct.unpack_from(">2H", v.vp.data, i * 32 + 8) for i in v.tris[t]]
                        u = tr[0] + sum(x[0] for x in uv) / 3 / 65535 * tr[1]
                        vv = tr[2] + sum(x[1] for x in uv) / 3 / 65535 * tr[3]
                        if f0u <= u <= f1u and f0v <= vv <= f1v:
                            pick.append(t)
                    if not pick:
                        continue
                    dst = e.move_tris(v, pick, v.material)
                    dst.sub.uvx = struct.pack(">4f", au + bu * tr[0], bu * tr[1], av + bv * tr[2], bv * tr[3]) + v.sub.uvx[16:]
                    changed[f"{w['part']}/{w['material']} LOD{v.lod}: {len(pick)} triangles onto UV {w['to']}"] += 1
            e.commit(Counter())
        if changed:
            d = c.to_bytes()
            for prob in carbin.check(carbin.Carbin.parse(d), strict_rev=carbin.FM4, known_materials=known):
                if args.allow_unknown_materials and "unknown to FM4" in prob:
                    continue                       # kept on purpose, warned about at conversion (convert_models)
                raise SystemExit(f"{name}: part_materials / uv_windows fail the FM4 checks: {prob}")
            out[name] = d
            log(rep, f"  {name}: " + "; ".join(f"{k} ({n})" for k, n in sorted(changed.items()))
                     + " (registry part_materials / uv_windows)")
    return out


def shader_drop(car_dir, blocks, rep):
    """The registry's shader_drop: those top-level blocks of the car's shadersettings.xml removed (exact names)."""
    path = next((p for p in car_dir.iterdir() if p.name.lower() == "shadersettings.xml"), None)
    if path is None:
        raise SystemExit("shader_drop: the car has no shadersettings.xml")
    root = ET.fromstring(path.read_bytes().decode("latin-1"))
    gone = []
    for b in list(root):
        if b.tag in blocks:
            root.remove(b)
            gone.append(b.tag)
    missing = sorted(set(blocks) - set(gone))
    if missing:
        raise SystemExit(f"shader_drop: shadersettings.xml has no {', '.join(missing)}")
    ET.indent(root, space="  ")
    path.write_text(ET.tostring(root, encoding="unicode") + "\n", encoding="latin-1", newline="\n")
    log(rep, f"  shadersettings: dropped {', '.join(gone)} (registry shader_drop)")


def shader_case_check(car_dir, models, rep):
    """A WARNING for each shadersettings.xml block that names one of the car's materials (or cockpit_ + one) in
    another letter case only: FM4 matches block names by exact case, so
    such a block is never read (the GT3 Cup the reverse_light_LOD0)."""
    path = next((p for p in car_dir.iterdir() if p.name.lower() == "shadersettings.xml"), None)
    if path is None:
        return
    mats = set()
    for name, data in models.items():
        try:
            c = carbin.Carbin.parse(data)
        except carbin.CarbinError:
            continue
        for p in c.model.parts:
            for s in p.subs:
                mats.add(s.material)
                if carbin.is_cockpit_name(name):
                    mats.add("cockpit_" + s.material)
    low = {}
    for m in mats:
        low.setdefault(m.lower(), set()).add(m)
    for tag in re.findall(r"^\s{0,2}<([A-Za-z0-9_]+)>", path.read_bytes().decode("latin-1"), re.M):
        if tag in mats or tag.lower() not in low:
            continue
        log(rep, f"  WARNING shadersettings block <{tag}> is never read: the car's material is "
                 f"{', '.join(sorted(low[tag.lower()]))} (FM4 matches block names by exact case)")


def backfire_direction(text, args, rep):
    """carattribs <General> with the registry's backfire_yaw (FM4's override, pitch 0); unset, unchanged."""
    yaw = getattr(args, "backfire_yaw", None)
    if yaw is None:
        return text
    m = list(re.finditer(r"<General\b[^>]*?/?>", text))
    if len(m) != 1:
        raise SystemExit(f"backfire_yaw: carattribs.xml has {len(m)} <General> elements, expected 1")
    g = m[0].group(0)
    for a in ("Version", "OverrideBackireDirection", "BackirePitch", "BackfireYaw"):
        g = re.sub(rf'\s{a}="[^"]*"', "", g)
    end = "/>" if g.endswith("/>") else ">"
    g = g[:-len(end)].rstrip()
    g = (g.replace("<General", '<General Version="3"', 1)
         + f' OverrideBackireDirection="1" BackirePitch="0.000000" BackfireYaw="{float(yaw):.6f}"' + end)
    log(rep, f"  carattribs: {g} (registry backfire_yaw)")
    return text[:m[0].start()] + g + text[m[0].end():]


# The car's window tint.  FM4 reads <window><GlassColor>.a as the
# glass's base opacity; its default is (0, 0.10, 0.08, a 0.29) and none of its 317 cars sets a window GlassColor.
# Some Horizon-only cars set a near-black one with a 0.5 - 0.9 (the RS500: 0.01 / 0.01 / 0.01, a 0.74), which
# shows about a quarter of the cabin.  Registry window_glass: "fm4" drops the car's <window><GlassColor>, so FM4's
# default applies; a number keeps the car's tint at that alpha (e.g. 0.5, a lighter privacy tint).  The block's
# other parameters stay.
def window_glass(text, value, rep):
    root = ET.fromstring(text)
    block = root.find("window")
    glass = block.find("GlassColor") if block is not None else None
    if glass is None:
        raise SystemExit("window_glass: the car's shadersettings.xml has no <window><GlassColor>")
    old = " / ".join(glass.get(k, "?") for k in "rgba")
    if value == "fm4":
        block.remove(glass)
        if not len(block):
            root.remove(block)
        how = "dropped: FM4's default window glass (a 0.29)"
    else:
        a = float(value)
        if not 0.0 <= a <= 1.0:
            raise SystemExit(f"window_glass {value!r}: fm4 or an alpha 0..1")
        glass.set("a", f"{a:.6f}")
        how = f"alpha {a:.6f}, the car's tint kept"
    log(rep, f"  shadersettings: <window>/<GlassColor> {old} {how} (registry window_glass)")
    ET.indent(root, space="  ")
    return ET.tostring(root, encoding="unicode") + "\n"


def convert_engine_tuning(text, rep):
    text, n1 = re.subn(r'\s+ShiftVolume="[^"]*"', "", text)
    text, n2 = re.subn(r"[ \t]*<ShiftVolumeScalar\b[^>]*/>[ \t]*\r?\n?", "", text)
    if n1 or n2:
        log(rep, f"  engine tuning: dropped ShiftVolume ({n1}) and <ShiftVolumeScalar> ({n2}) (Horizon-only)")
    return text


def convert_models(models, material_map, move_headlights, rep, known, allow_unknown=False):
    """models: {lower name: bytes}.  Returns {lower name: FM4 bytes}."""
    conv = {}
    for name, data in models.items():
        report = Counter()
        c = carbin.convert_bytes(data, carbin.is_cockpit_name(name), material_map, report)
        conv[name] = c
        changes = ", ".join(f"{k} {v}" for k, v in sorted(report.items()) if not k.startswith("head 0x150"))
        log(rep, f"  {name}: {len(data):,} bytes, {len(c.model.parts)} parts; {changes}")
    cockpit = next((n for n in conv if n.endswith("_cockpit.carbin")), None)
    lod0 = next((n for n in conv if n.endswith("_lod0.carbin") and "caliper" not in n and "rotor" not in n), None)
    if move_headlights and cockpit and lod0:
        lod0_names = [p.name for p in conv[lod0].model.parts]
        want = {"headlightL", "headlightR"} - set(lod0_names)
        # FM4 puts the headlights right before the first headlight glass (glassLHL / glassRHL)
        before = next((n for n in lod0_names if n.startswith("glass") and n.endswith("HL")), None)
        moved = carbin.move_parts(conv[cockpit], conv[lod0], want, before=before)
        if moved:
            log(rep, f"  moved {moved} from {cockpit} to {lod0} (FM4 keeps the headlights in _lod0; "
                     f"Horizon moved them to _cockpit)")
    out = {}
    for name, c in conv.items():
        data = c.to_bytes()
        probs = carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4, known_materials=known)
        if allow_unknown:
            for p in [p for p in probs if "unknown to FM4" in p]:
                log(rep, f"  WARNING {name}: {p} (kept; --allow-unknown-materials)")
            probs = [p for p in probs if "unknown to FM4" not in p]
        for p in probs:
            log(rep, f"  PROBLEM {name}: {p}")
        if probs:
            raise SystemExit(f"{name}: converted model fails the FM4 checks (a material FM4's own models "
                             f"never use: add it to carbin.HZ_MATERIAL_MAP, or --allow-unknown-materials)")
        out[name] = data
    return out


TIRE_LETTERS = "ABC"


def tire_zips(src, name):
    """The car-specific tyre models of `name`: {letter: (game, zip path)} from the Horizon-side source
    first (Horizon / FH2 disc, or the download-car tree), then FM4's disc."""
    for game, root in (("horizon", src.hz), ("fm4", src.fm4)):
        found = {x: (game, root / "media" / "wheels" / f"Tire{x}{name}.zip") for x in TIRE_LETTERS}
        found = {x: v for x, v in found.items() if v[1].is_file()}
        if found:
            return found
    return {}


def build_tires(src, media, tires_from, sibling, stage, material_map, rep, known, allow_unknown, remap=None):
    """media\\wheels\\Tire<A|B|C><media>\\.  Both games draw a car's tyres from
    game:\\media\\wheels\\tire<letter><MediaName>\\ when that folder exists, else from the generic tirea /
    tireb / tirec, a template whose sidewall comes out too low for tall truck tyres.  A port has a new
    MediaName, so it needs its own copy: `tires_from`'s (registry, an explicit choice: e.g. the FM4
    sibling's, when its tyre sits the car as FM4 sits the sibling), else the car's own car-specific
    tyres in its source game (Horizon's download packs ship them in media\\wheels\\Tire<X><media>\\).
    `remap` (inner, outer): a small rim made real-scale (hzmodelfix.fit_small_rim): the
    templates (FM4's generic ones when the car has none) are remapped onto the wheel's own tyre, their rim-size morph
    channel made neutral (hzmodelfix.neutral_rim_channel)."""
    own = tire_zips(src, media)
    chosen, why = (own, f"the car's own Tire*{media}") if own else ({}, "")
    if tires_from:
        chosen = tire_zips(src, tires_from)
        why = f"Tire*{tires_from} (registry tires_from)" + (f"; the car's own Tire*{media} not used" if own else "")
        if not chosen:
            raise SystemExit(f"tires_from {tires_from}: no Tire<A|B|C>{tires_from}.zip in {src.hz} or {src.fm4}")
    if remap and not chosen:
        chosen = {x: ("fm4", src.fm4 / "media" / "wheels" / f"Tire{x}.zip") for x in TIRE_LETTERS}
        why = "FM4's generic tyres"
    if remap:
        why += f", remapped onto the wheel's own tyre (radius {remap[0]:.4f}..{remap[1]:.4f}; small rim)"
    if not chosen:
        if sibling and tire_zips(src, sibling):
            log(rep, f"tyres: generic (note: {sibling} has car-specific tyres; if the port floats above the "
                     f"ground, set the registry's tires_from)")
        return
    log(rep, f"tyres: {why}")
    for x, (game, zp) in sorted(chosen.items()):
        dst = stage / "media" / "wheels" / f"Tire{x}{media}"
        dst.mkdir(parents=True, exist_ok=True)
        z = FZip(zp)
        models = {}
        for info in z.infos():
            base = info.filename.split("/")[-1]
            low = base.lower()
            if is_dropped(base) or low.endswith((".html", ".txt", ".xml")):
                continue
            data = z.read(info)
            if low.endswith(".carbin"):
                models[f"tire{x.lower()}{media.lower()}.carbin"] = data
            else:
                (dst / low).write_bytes(data)
        z.close()
        if game == "horizon":
            models = convert_models(models, material_map, False, rep, known, allow_unknown)
        for name, data in models.items():
            if remap:
                t = carbin.Carbin.parse(data)
                hzmodelfix.remap_tyre_template(t, *remap, log=lambda line: log(rep, line))
                # The game's small_rim hook draws aftermarket rims at the car's own size (a rim morph
                # below 14"), which reaches this tyre too: its rim channel is made neutral
                hzmodelfix.neutral_rim_channel(t, log=lambda line: log(rep, line))
                data = t.to_bytes()
                for p in carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4):
                    raise SystemExit(f"{name}: remapped tyre fails the FM4 checks: {p}")
            (dst / name).write_bytes(data)
        log(rep, f"  Tire{x}{media}\\: {zp.name} ({game}), {len(list(dst.iterdir()))} files")

















def apply_kit_fixes(args, media, models, rep, known, car_dir=None):
    """The registry's kit_fixes (kitfix.py): the named fixes of this car's table applied to its converted
    body models (brake files untouched); without the key the models are returned as they are."""
    names = [f for f in (getattr(args, "kit_fixes", None) or "").split(",") if f]
    if not names:
        return models
    import kitfix
    body = OrderedDict((n, d) for n, d in models.items() if not re.search(r"caliper|rotor", n))
    krep = Counter()
    try:
        body = kitfix.apply(media, names, body, krep, known=known)
    except carbin.CarbinError as e:
        raise SystemExit(f"{media}: kit_fixes: {e}")
    if car_dir is not None:
        try:
            kitfix.apply_textures(media, names, car_dir, krep)       # swatches the fixes sample (written sheets)
        except carbin.CarbinError as e:
            raise SystemExit(f"{media}: kit_fixes: {e}")
    for k, v in sorted(krep.items()):
        log(rep, f"  kit fixes: {k}: {v:,}")
    out = OrderedDict()
    for n, d in models.items():
        out[n] = body.get(n, d)
    return out


def apply_split_pieces(args, models, rep, known):
    """Every subsection of more than 20,000 indices split as FM4's own cars are built
    (carcut.split_pieces): FM4 draws a bigger one in chunks, and a chunk starting inside a
    strip run on an odd triangle leaves a hole. On unless --split-pieces off (the
    registry's split_pieces false: the ports converted before the split, kept as they are)."""
    if getattr(args, "split_pieces", "on") == "off":
        return models
    import carcut
    srep = Counter()
    out = OrderedDict()
    for n, d in models.items():
        c = carbin.Carbin.parse(d)
        try:
            added = carcut.split_pieces(c, report=srep, name=n)
        except carbin.CarbinError as e:
            raise SystemExit(f"split_pieces: {e}")
        if added:
            d = c.to_bytes()
            for p in carbin.check(carbin.Carbin.parse(d), strict_rev=carbin.FM4, known_materials=known):
                raise SystemExit(f"{n}: the piece split fails the FM4 checks: {p}")
        out[n] = d
    for k, v in sorted(srep.items()):
        log(rep, f"  split pieces: {k}: {v:,}")
    return out


def build_files(src, media, car_id, stage, material_map, args, rep, known):
    """Write media\\cars\\<media>, media\\wheels\\<media>, audio XML and thumbnail into `stage`.  Returns the car's
    lamp file (bytes, or None: lamp_step) for the package's loose folder (finish_pack)."""
    lamp_file = None
    car_dir = stage / "media" / "cars" / media
    wheel_dir = stage / "media" / "wheels" / media
    log(rep, f"car files from media\\cars\\{media}.zip")
    z = src.hz_zip("cars", f"{media}.zip")
    models = {}
    fm4_sib = None
    sib = args.sibling or CARS.get(media, {}).get("sibling")
    if sib:
        fm4_sib = src.fm4_zip("cars", f"{sib}.zip")
    tokens = fm4_shader_tokens(src)
    dash = {"files": 0, "nodes": 0, "fonts": 0, "fbf": 0}
    for info in z.infos():
        rel = info.filename.replace("\\", "/")
        base = rel.split("/")[-1]
        low_rel = rel.lower()
        if is_dropped(base):
            log(rep, f"  dropped {rel}")
            continue
        if low_rel.startswith("digitalgauge/") and args.without_dash:
            log(rep, f"  dropped {rel} (--without-dash)")
            continue
        data = z.read(info)
        if low_rel.startswith("digitalgauge/"):
            # the dash scene: .fbf down to FM4's revision, fonts renamed; the .bsg
            # and the .xds textures are FM4's format already
            try:
                if low_rel.endswith(".fbf"):
                    data, n = hzdash.fbf_down(data)
                    dash["nodes"] += n
                    dash["fbf"] += 1
                elif low_rel.endswith(".bgf"):
                    data, n = hzdash.bgf_fonts(data)
                    dash["fonts"] += n
                elif not low_rel.endswith((".bsg", ".xds")):
                    raise hzdash.DashError("not a dash scene or texture file")
            except hzdash.DashError as e:
                raise SystemExit(f"{rel}: digital dash: {e} (--without-dash leaves the dash out)")
            dash["files"] += 1
        if base.lower().endswith(".carbin"):
            models[base.lower()] = data
            continue
        if base.lower() == "carattribs.xml":
            ref = None
            if fm4_sib:
                ref = fm4_sib.read(next(fm4_sib.infos(["carattribs.xml"]))).decode("latin-1")
            text = hands_placement(convert_carattribs(data.decode("latin-1"), rep, ref), args, rep)
            text = driver_seat(text, args, rep)
            if getattr(args, "damage_table", None):
                text = damage_table(text, src, args.damage_table, rep)
            data = backfire_direction(text, args, rep).encode("latin-1")
        elif base.lower() == "shadersettings.xml":
            text = convert_shadersettings(data.decode("latin-1"), known, tokens, rep)
            if getattr(args, "window_glass", None):
                text = window_glass(text, args.window_glass, rep)
            data = text.encode("latin-1")
        elif base.lower() == "masks.xml":
            data = drop_repeated_attributes(data.decode("latin-1"), rep, rel).encode("latin-1")
        out = car_dir / low_rel
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_bytes(data)
    z.close()
    if dash["fbf"]:
        log(rep, f"  digital dash converted (.fbf 0x3F0 -> 0x3EF: {dash['nodes']} text nodes; "
                 f"{dash['fonts']} .bgf font names renamed; {dash['files']} files)")
    elif dash["files"]:
        raise SystemExit("digitalgauge\\ without a .fbf scene")
    add_blank_mask(car_dir, rep)
    material_map = dict(material_map)
    if args.models_from_fm4:
        # control pack: the FM4 sibling's own models under the port's names, so that an in-game test
        # can tell a model-conversion problem from a package / database / string problem
        donor = args.models_from_fm4
        fz = src.fm4_zip("cars", f"{donor}.zip")
        for info in fz.infos(["*.carbin"]):
            base = info.filename.split("/")[-1].lower()
            new = base.replace(donor.lower(), media.lower())
            (car_dir / new).write_bytes(fz.read(info))
            log(rep, f"  CONTROL: {new} = FM4 {donor} {base}")
        for info in fz.infos(["*.xds"]):               # textures the donor's models may name
            rel = info.filename.lower()
            if "/" in rel or (car_dir / rel).exists():
                continue
            (car_dir / rel).write_bytes(fz.read(info))
            log(rep, f"  CONTROL: {rel} added from FM4 {donor}")
        fz.close()
    else:
        under = [m for m in (getattr(args, "underside_from", None) or "").split(",") if m]
        lod0 = None
        built = OrderedDict()
        for name, data in convert_models(models, material_map, not args.keep_headlights_in_cockpit, rep, known,
                                         args.allow_unknown_materials).items():
            if under and not carbin.is_cockpit_name(name):
                # the drop shadow is not cast by these materials (registry underside_from)
                c = carbin.Carbin.parse(data)
                if c.kind == carbin.KIND_BODY:
                    log(rep, f"  {name}: underside of {', '.join(under)} -> {hzmodelfix.UNDERSIDE_MATERIAL} "
                             f"(registry underside_from)")
                    hzmodelfix.underside(c, under, log=lambda line: log(rep, line))
                    data = c.to_bytes()
                    for p in carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4, known_materials=known):
                        raise SystemExit(f"{name}: underside fix fails the FM4 checks: {p}")
            if getattr(args, "needle_material", None) and carbin.is_cockpit_name(name):
                c = carbin.Carbin.parse(data)
                if needle_material(c, args.needle_material, rep, name):
                    data = c.to_bytes()
                    for p in carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4, known_materials=known):
                        raise SystemExit(f"{name}: needle material fails the FM4 checks: {p}")
            if getattr(args, "shadow_parts", None) and not carbin.is_cockpit_name(name) and \
                    not name.endswith("_lod0.carbin"):
                c = carbin.Carbin.parse(data)
                if c.kind == carbin.KIND_BODY and shadow_parts(c, args.shadow_parts.split(","), rep, name):
                    data = c.to_bytes()
                    for p in carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4, known_materials=known):
                        raise SystemExit(f"{name}: shadow parts fail the FM4 checks: {p}")
            if getattr(args, "part_uv", None):
                c = carbin.Carbin.parse(data)
                if c.kind == carbin.KIND_BODY and part_uv(c, parse_part_uv(args.part_uv), rep, name):
                    data = c.to_bytes()
                    for p in carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4, known_materials=known):
                        raise SystemExit(f"{name}: part_uv fails the FM4 checks: {p}")
            built[name] = data
            if name.endswith("_lod0.carbin") and not re.search(r"caliper|rotor", name):
                lod0 = data
        built = apply_kit_fixes(args, media, built, rep, known, car_dir)
        built = apply_split_pieces(args, built, rep, known)
        built = apply_dents(args, src, media, sib, built, rep, known)
        built = apply_exhaust(args, built, rep, known)
        built = apply_part_materials(args, built, rep, known)
        for name, data in built.items():
            (car_dir / name).write_bytes(data)
        if getattr(args, "shader_values", None):
            shader_values(car_dir, json.loads(args.shader_values), known, tokens, rep)
        if getattr(args, "colour_shader_values", None):
            colour_shader_values(car_dir, json.loads(args.colour_shader_values), known, tokens, rep)
        if getattr(args, "shader_drop", None):
            shader_drop(car_dir, args.shader_drop.split(","), rep)
        shader_case_check(car_dir, built, rep)








    fix_placeholder_collision(src, media, car_dir, sib, rep, getattr(args, "collision_from", None))
    if getattr(args, "collision_refit", False):
        # registry flag collision-refit: the donor's own collision brought to the refit standard
        md_path = car_dir / "physics" / "maxdata.xml"
        md_text = md_path.read_bytes().decode("latin-1")
        P = body_points(carbin.Carbin.parse((car_dir / f"{media.lower()}_lod0.carbin").read_bytes()),
                        collision_frame_z(md_text))
        md_text, line = refit_collision(md_text, P)
        md_path.write_bytes(md_text.encode("latin-1"))
        log(rep, "  " + line + " (registry flag collision-refit)")
    if getattr(args, "livery_masks", False):
        # registry flag livery-masks: the donor ships no mask pictures; livery masks made from the car's
        # own body (its painted triangles' flat-view layout), in place of the donor's Masks.xml and the blank picture
        files, lines = liverymask.generate(car_dir, media, getattr(args, "livery_masks_displaced", False))
        liverymask.write(car_dir, files)
        log(rep, "  liverymasks: made from the car's body (registry flag livery-masks): "
                 + ", ".join(sorted(n for n in files if n.endswith(".tga"))))
        for line in lines:
            log(rep, "    " + line)

    log(rep, f"wheel files from media\\wheels\\{media}.zip")
    z = src.hz_zip("wheels", f"{media}.zip")
    wheel_models = {}
    for info in z.infos():
        base = info.filename.split("/")[-1]
        low = base.lower()
        if is_dropped(base):
            log(rep, f"  dropped {base}")
            continue
        if re.match(r"^wheel\d_lod0\.xds$", low):
            log(rep, f"  dropped {base} (Horizon-only per-spoke LOD0 texture; FM4 reads wheel0-3.xds)")
            continue
        data = z.read(info)
        if low.endswith(".carbin"):
            wheel_models[low] = data
            continue
        wheel_dir.mkdir(parents=True, exist_ok=True)
        (wheel_dir / low).write_bytes(data)
    z.close()
    if args.models_from_fm4:
        donor = args.models_from_fm4
        fz = src.fm4_zip("wheels", f"{donor}.zip")
        for info in fz.infos(["*.carbin"]):
            base = info.filename.split("/")[-1].lower()
            new = base.replace(donor.lower(), media.lower())
            (wheel_dir / new).write_bytes(fz.read(info))
            log(rep, f"  CONTROL: wheel {new} = FM4 {donor} {base}")
        fz.close()
    remap = None
    if not args.models_from_fm4:
        for name, data in convert_models(wheel_models, material_map, False, rep, known,
                                         args.allow_unknown_materials).items():
            c = carbin.Carbin.parse(data)
            fit = hzmodelfix.fit_small_rim(c, getattr(args, "stock_rim_in", None), log=lambda line: log(rep, line))
            if fit:
                # The stock wheel's face flush with the tyre's sidewall (FM4's generic tyre template, which
                # build_tires remaps radially only)
                tz = FZip(src.fm4 / "media" / "wheels" / "TireA.zip")
                tx = hzmodelfix.tyre_xmin(carbin.Carbin.parse(tz.read(next(
                    i for i in tz.infos() if i.filename.lower().endswith(".carbin")))))
                tz.close()
                k = hzmodelfix.flush_factor(c, tx)
                if k:
                    hzmodelfix.scale_lod0_x(c, k, log=lambda line: log(rep, line))
                data = c.to_bytes()
                for p in carbin.check(carbin.Carbin.parse(data), strict_rev=carbin.FM4, known_materials=known):
                    raise SystemExit(f"{name}: small-rim fix fails the FM4 checks: {p}")
                remap = fit
                # The loose marker the game's small_rim hook reads (finish_pack): aftermarket rims on this
                # car are drawn at its own rim size, each with its depth factor so its face sits flush with the tyre
                factors = hzmodelfix.depth_factors(args.stock_rim_in)
                args.small_rim_xml = hzmodelfix.small_rim_xml(factors)
                log(rep, f"  {hzmodelfix.SMALL_RIM_MARKER} (loose): aftermarket rims drawn at the stock "
                         f"{args.stock_rim_in:g}\", {len(factors)} with a depth factor")
            (wheel_dir / name).write_bytes(data)

    build_tires(src, media, getattr(args, "tires_from", None), sib, stage, material_map, rep, known,
                args.allow_unknown_materials, remap=remap)

    log(rep, "audio tuning")
    cmt = src.hz_zip("audio", "cars", "CarModelTuning.zip")
    info = next(cmt.infos([f"{media}_CMT.xml"]))
    p = stage / "media" / "audio" / "cars" / "CarModelTuning" / f"{media}_CMT.xml"
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(cmt.read(info))
    log(rep, f"  {p.name} copied")
    et = src.hz_zip("audio", "cars", "Engines", "EngineTuning.zip")
    text = et.read(next(et.infos([f"{media}_ET.xml"]))).decode("latin-1")
    text = convert_engine_tuning(text, rep)
    p = stage / "media" / "audio" / "cars" / "Engines" / "EngineTuning" / f"{media}_ET.xml"
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text, encoding="latin-1", newline="")
    log(rep, f"  {p.name} written")
    ht_needed = sorted(set(re.findall(r'"([^"]+_HT\.xml)"', text)))
    fm4_ht = src.fm4_zip("audio", "cars", "Engines", "harmonictuning.zip")
    fm4_ht_names = {i.filename.split("/")[-1].lower() for i in fm4_ht.infos()} if fm4_ht else set()
    hz_ht = src.hz_zip("audio", "cars", "Engines", "HarmonicTuning.zip")
    banks = src.fm4 / "media" / "audio" / "cars" / "Engines" / "soundbanks" / "lod1"
    for ht in ht_needed:
        if ht.lower() in fm4_ht_names:
            data = fm4_ht.read(next(fm4_ht.infos([ht])))
            where = "FM4 disc"
        else:
            data = hz_ht.read(next(hz_ht.infos([ht])))
            p = stage / "media" / "audio" / "cars" / "Engines" / "HarmonicTuning" / ht
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
            where = "shipped from Horizon"
        bank = re.search(rb'name="([^"]+\.fsb)"', data)
        bank_ok = bank and (banks / bank.group(1).decode().lower()).is_file()
        log(rep, f"  {ht}: {where}; bank {bank.group(1).decode() if bank else '?'} "
                 f"{'on FM4 disc' if bank_ok else 'NOT on FM4 disc (no engine sound)'}")

    build_thumbnail(src, car_id, stage, args, rep)
    return lamp_file


# ----------------------------------------------------------------------------------------------
# Forza Motorsport 3 source (--game fm3)

def fm3_tuning(root, kind, name):
    """(bytes, where) of an FM3 audio tuning XML by file name, as FM3 mounts them: the packages' tuning
    zips (Media\\DLCZips\\<kind>_pri_<n>.zip, highest priority first) and loose files, then disc 1's
    zip.  kind: EngineTuning, HarmonicTuning or CarModelTuning."""
    root = Path(root)
    low = name.lower()
    zips = []
    for z in root.glob(f"packs/*/_package/Media/DLCZips/{kind}_pri_*.zip"):
        zips.append((int(z.stem.rsplit("_", 1)[1]), z))
    for _, z in sorted(zips, reverse=True):
        fz = FZip(z)
        info = next((i for i in fz.infos() if i.filename.split("/")[-1].lower() == low), None)
        if info is not None:
            data = fz.read(info)
            fz.close()
            return data, f"{z.parents[3].name} {z.name}"
        fz.close()
    sub = "" if kind == "CarModelTuning" else "Engines/"
    for p in sorted(root.glob(f"packs/*/[Mm]edia/[Aa]udio/[Cc]ars/{sub}{kind}/*.xml")):
        if p.name.lower() == low:
            return p.read_bytes(), f"{p.parents[4 if sub else 3].name} (loose)"
    z = root / "disc1" / "Media" / "Audio" / "cars" / (f"Engines/{kind}.zip" if sub else f"{kind}.zip")
    fz = FZip(z)
    info = next((i for i in fz.infos() if i.filename.split("/")[-1].lower() == low), None)
    data = fz.read(info) if info is not None else None
    fz.close()
    return data, "FM3 disc 1" if data is not None else None


def classify_of(args):
    """The registry's explicit FM3 classification (hzcar_db.fm3_classify) from the build options."""
    return {"CarTypeID": getattr(args, "car_type", None), "FamilyModelID": getattr(args, "family_model", None),
            "FamilyBodyID": getattr(args, "family_body", None)}


def fm4_car_tuning(src, args, kind, name):
    """(bytes, where) of an FM4 car's tuning XML: FM4's disc zip (it also holds disc 2's cars), else a
    download pack's, extracted under <fm4-dlc>\\<pkg>\\main.  kind: EngineTuning or CarModelTuning."""
    z = src.fm4_zip("audio", "cars", "Engines", "enginetuning.zip") if kind == "EngineTuning" else \
        src.fm4_zip("audio", "cars", "CarModelTuning.zip")
    if z is not None:
        info = next(z.infos([name]), None)
        if info is not None:
            data = z.read(info)
            z.close()
            return data, "FM4 disc"
        z.close()
    sub = "Engines/EngineTuning" if kind == "EngineTuning" else "CarModelTuning"
    for p in sorted(Path(args.fm4_dlc).glob(f"*/main/media/audio/cars/{sub}/*.xml")):
        if p.name.lower() == name.lower():
            return p.read_bytes(), f"FM4 download pack {p.relative_to(Path(args.fm4_dlc)).parts[0]}"
    return None, None


def fm4_harmonic_tunings(src):
    """{lower HT name: (name, bank)} of FM4's disc harmonictuning.zip (it names the banks of disc 2's
    packs too)."""
    out = {}
    z = src.fm4_zip("audio", "cars", "Engines", "harmonictuning.zip")
    for info in (z.infos() if z else []):
        n = info.filename.split("/")[-1]
        m = re.search(rb'<Soundbank name="([^"]+)"', z.read(info))
        out[n.lower()] = (n, m.group(1).decode() if m else None)
    if z:
        z.close()
    return out


def substitute_banks(text, subs, fm3_root, fm4_hts, rep, pack_hts=None, prefer=()):
    """Registry `sound_substitutes` {FM3 bank: FM4 bank}: each harmonic tuning the ET names whose bank
    FM4 lacks (no registry entry needs this since fsb3to4.py converts FM3's banks) is replaced by an FM4 harmonic
    tuning of the substitute bank: the one the FM4 sibling's ET uses (prefer), else FM4's
    <bank>_HT.xml, else the first FM4 one that names it, on FM4's disc, else in one of FM4's download
    packs (pack_hts: fm4packs.py's index; that file is then shipped in the port, as FM4 ships it with
    the bank).  A harmonic tuning describes its bank's loops (and FM4 keeps per-car copies), so it
    goes with the bank.  Returns (text, [records], {HT name: (bytes, where)} to ship)."""
    prefer = {p.lower() for p in prefer}
    if not subs:
        return text, [], {}
    want = {k.lower(): v for k, v in subs.items()}
    by_bank = {}
    for low, (n, bank) in sorted(fm4_hts.items()):
        if bank:
            by_bank.setdefault(bank.lower(), []).append(n)
    pack_by_bank = {}
    for low, rec in sorted((pack_hts or {}).items()):
        if rec.get("bank") and low not in fm4_hts:
            pack_by_bank.setdefault(rec["bank"].lower(), []).append(rec)
    done, used, ship = [], set(), {}
    for ht in sorted(set(re.findall(r'"([^"]+_HT\.xml)"', text))):
        if ht.lower() in fm4_hts:
            bank = fm4_hts[ht.lower()][1]
        else:
            data, _ = fm3_tuning(fm3_root, "HarmonicTuning", ht)
            m = re.search(rb'<Soundbank name="([^"]+)"', data or b"")
            bank = m.group(1).decode() if m else None
        if not bank or bank.lower() not in want:
            continue
        target = want[bank.lower()]
        plain = f"{target.rsplit('.', 1)[0]}_HT.xml".lower()
        cands = by_bank.get(target.lower(), [])
        recs = pack_by_bank.get(target.lower(), [])
        sib_disc = next((c for c in cands if c.lower() in prefer), None)
        sib_pack = next((r for r in recs if r["name"].lower() in prefer), None)
        rec = None
        if sib_disc:
            new, src = sib_disc, "FM4 disc, the sibling's"
        elif sib_pack:
            rec = sib_pack
        elif cands:
            new, src = next((c for c in cands if c.lower() == plain), cands[0]), "FM4 disc"
        elif recs:
            rec = next((r for r in recs if r["name"].lower() == plain), recs[0])
        if rec is not None:
            new = rec["name"]
            src = f"FM4's {rec['display']}, shipped" + (", the sibling's" if rec is sib_pack else "")
            if new not in ship:
                import fm4packs
                import model3car
                ship[new] = (fm4packs.read_entry(rec, store=model3car.FM4_STORE),
                             f"FM4's {rec['display']} ({rec['entry']})")
        elif not (sib_disc or cands):
            raise SystemExit(f"sound substitute {target}: no harmonic tuning on FM4's disc or in its packs names it")
        n = text.count(f'"{ht}"')
        text = text.replace(f'"{ht}"', f'"{new}"')
        used.add(bank.lower())
        done.append({"ht": ht, "bank": bank, "to_ht": new, "to_bank": target, "references": n})
        log(rep, f"  sound substitute: {ht} ({bank}, FM3 only) -> {new} ({target}; {src}), {n} reference(s) "
                 f"(registry sound_substitutes)")
    for k, v in subs.items():
        if k.lower() not in used:
            log(rep, f"  WARNING sound substitute {k} -> {v}: the engine tuning names no harmonic tuning of {k}")
    return text, done, ship


FM4_ET_DSP = ("HarmonicTunings", "FocusPEQ", "Distortion", "Compressor", "ShiftVolumeScalar", "HeavyBraking", "TrashDSP")


def convert_engine_tuning_fm3(text, sibling_text, rep):
    """FM3 _ET.xml -> FM4: FM3's settings, volumes and harmonic-tuning upgrades unchanged (the same
    format), plus the DSP blocks every one of FM4's 501 disc ETs has after <Exhaust> (HarmonicTunings,
    FocusPEQ, Distortion, Compressor, ShiftVolumeScalar, HeavyBraking, TrashDSP), copied from the FM4
    sibling's ET: FM3's ETs have none, and whether FM4 runs without them is untested [I]."""
    if not sibling_text:
        log(rep, "  engine tuning: FM3's as it is (no FM4 sibling ET for the DSP blocks)")
        return text
    m = re.search(r"(</Exhaust>\s*\r?\n)(.*?)(</Engine>)", sibling_text, re.S)
    if not m or any(f"<{t}" in text for t in FM4_ET_DSP):
        return text
    dsp = m.group(2)
    nl = "\r\n" if "\r\n" in text else "\n"
    if nl == "\r\n" and "\r\n" not in dsp:
        dsp = dsp.replace("\n", "\r\n")
    out, n = re.subn(r"(</Exhaust>\s*\r?\n)", lambda mm: mm.group(1) + dsp, text, count=1)
    if n:
        log(rep, f"  engine tuning: FM4's DSP blocks added from the sibling's ET "
                 f"({', '.join(t for t in FM4_ET_DSP if f'<{t}' in dsp)})")
    return out


def fm3_wheel_media(h, car_id):
    """MediaName of the car's stock wheel in FM3 (34 of the 84 cars use another car's wheel)."""
    r = h.execute("SELECT w.MediaName FROM Data_Car c JOIN List_Wheels w ON w.ID=c.StockWheelID WHERE c.Id=?",
                  (car_id,)).fetchone()
    return r[0] if r else None


def fm3_dash(src, media, args, car_dir, rep, h, fm3_root):
    """The FM3 car's digital dash into car_dir\\digitalgauge\\ (hzdash.py).  FM3 names the scene
    in the database (Data_Car.GaugeID -> List_DigitalGauges); FM4 finds digitalgauge\\dash_<media>.* by
    file name, and a cockpit whose `digital_gauge` screen has no scene stays black (the Volvo #24 S60 R).
    The .fbf goes to FM4's revision; its textures are FM4's Shared.zip copies where FM4 has them, else FM3's
    own, copied into the car's folder with FM4's header.  A scene or texture FM3's sources lack leaves the
    dash out (WARNING), the car builds without it."""
    import fm3conv
    if getattr(args, "without_dash", False):
        log(rep, "  digital dash: left out (--without-dash)")
        return
    r = h.execute("SELECT g.MediaName FROM Data_Car c JOIN List_DigitalGauges g ON g.GaugeID = c.GaugeID "
                  "WHERE c.Id = ?", (args.hz_car_id,)).fetchone()
    if getattr(args, "dash_from", None):
        if r is not None:
            raise SystemExit(f"dash_from {args.dash_from}: FM3 gives the car a scene of its own ({r[0]})")
        fm4_dash_scene(src, media, args.dash_from, car_dir, rep, args)
        return
    if dash_page_of(args):
        if r is not None:
            raise SystemExit(f"dash_page: FM3 gives the car a scene of its own ({r[0]})")
        files = dash_page_scene(dash_page_of(args), media)
        (car_dir / "digitalgauge").mkdir(parents=True, exist_ok=True)
        for n, data in sorted(files.items()):
            (car_dir / "digitalgauge" / n).write_bytes(data)
        log(rep, f"  digital dash: the car's own page (registry dash_page; {len(files)} files, "
                 f"{sum(len(d) for d in files.values()):,} bytes)")
        return
    if r is None:
        log(rep, "  digital dash: none in FM3 (GaugeID -1)")
        return
    name = r[0]
    sc = hzdash.fm3_scene_source(fm3_root, name)
    if sc is None or not {".fbf", ".bgf", ".bsg"} <= set(sc):
        log(rep, f"  WARNING digital dash left out: FM3's scene {name} is not in the FM3 sources")
        return
    try:
        fbf, nodes, placed = hzdash.fbf_from_fm3(hzdash.read_source(sc[".fbf"]), media, hzdash.fm4_shared_names(src.fm4))
        bgf = hzdash.read_source(sc[".bgf"])
        hzdash.bgf_fonts(bgf)                       # the string pool walks (FM3's .bgf is FM4's format)
    except hzdash.DashError as e:
        log(rep, f"  WARNING digital dash left out: {name}: {e}")
        return
    textures = {}
    for (folder, tex), own in placed.items():
        if own is None:
            continue
        where = hzdash.fm3_texture_source(fm3_root, folder, tex)
        if where is None:
            log(rep, f"  WARNING digital dash left out: FM3's texture {folder}\\{tex} is not in the FM3 sources")
            return
        data, _ = fm3conv.patch_xds(hzdash.read_source(where), tex)
        textures[f"{tex.lower()}.xds"] = data
    out = car_dir / "digitalgauge"
    out.mkdir(parents=True, exist_ok=True)
    low = media.lower()
    (out / f"dash_{low}.fbf").write_bytes(fbf)
    (out / f"dash_{low}.bgf").write_bytes(bgf)
    (out / f"dash_{low}.bsg").write_bytes(hzdash.read_source(sc[".bsg"]))
    for n, data in sorted(textures.items()):
        (out / n).write_bytes(data)
    shared = sum(1 for v in placed.values() if v is None)
    log(rep, f"  digital dash: FM3's {name} (.fbf 0x3EE -> 0x3EF: {nodes} text nodes; {len(placed)} textures: "
             f"{shared} FM4's shared, {len(textures)} FM3's copied into the car)")


def fm4_dash_scene(src, media, donor, car_dir, rep, args=None):
    """FM4 car `donor`'s dash scene into car_dir\\digitalgauge\\ as the car's (registry dash_from): FM3 gives
    the car no scene (GaugeID -1) though its cockpit has the `digital_gauge` screen, which then shows the sheet's
    static picture. The .fbf's car textures move to the car's folder (hzdash.fbf_for_car), FM4's Shared.zip ones stay;
    read from the player's FM4 files on every build (FM4's disc, else the FM4 package carrying the car)."""
    got = fm4_car_entries(src, args, donor, lambda rel: rel.startswith("digitalgauge/"))
    if not got:
        raise SystemExit(f"dash_from {donor}: " + fm4_car_lacks(src, args, donor, "digitalgauge\\ files"))
    files = {rel.split("/", 1)[1]: data for rel, data in got.items()}
    want = f"dash_{donor.lower()}"
    if not all(want + e in files for e in (".fbf", ".bgf", ".bsg")):
        raise SystemExit(f"dash_from {donor}: no digitalgauge\\{want}.fbf / .bgf / .bsg")
    try:
        fbf, names = hzdash.fbf_for_car(files[want + ".fbf"], donor, media)
    except hzdash.DashError as e:
        raise SystemExit(f"dash_from {donor}: {e}")
    low = media.lower()
    out = {f"dash_{low}.fbf": fbf}
    for e in (".bgf", ".bsg"):
        if donor.upper().encode() in files[want + e].upper():
            raise SystemExit(f"dash_from {donor}: its {e} names the car")
        out[f"dash_{low}{e}"] = files[want + e]
    for old, new in sorted(names.items()):
        if f"{old}.xds" not in files:
            raise SystemExit(f"dash_from {donor}: the scene loads {old}.tga, which digitalgauge\\ lacks")
        out[f"{new}.xds"] = files[f"{old}.xds"]
    left = sorted(set(files) - {want + e for e in (".fbf", ".bgf", ".bsg")} - {f"{o}.xds" for o in names})
    for n, data in out.items():
        for p in hzdash.check_fm4(n, data) if n.endswith((".fbf", ".bgf")) else []:
            raise SystemExit(f"dash_from {donor}: {n}: {p}")
    d = car_dir / "digitalgauge"
    d.mkdir(parents=True, exist_ok=True)
    for n, data in sorted(out.items()):
        (d / n).write_bytes(data)
    log(rep, f"  digital dash: FM4's {donor} scene (registry dash_from; {len(names)} car textures renamed to the car's "
             f"folder, {len(hzdash.shared_refs(fbf))} of FM4's shared)" + (f"; not used: {', '.join(left)}" if left else ""))


DASH_SCREEN_MATERIAL = "digital_gauge"


def _screen_points(c):
    """[(part, subsection, sorted vertex indices, [positions])] of a cockpit's LOD0 digital_gauge subsections."""
    out = []
    for p in c.model.parts:
        off, hm = hzmodelfix.part_scale(p)
        for s in p.subs:
            if s.lod != 0 or s.material.lower() != DASH_SCREEN_MATERIAL:
                continue
            idx = sorted({i for t in carcut_strip_tris(s) for i in t})
            if idx:
                out.append((p, s, idx, [hzmodelfix.read_pos(p.pool_lod0, i, off, hm) for i in idx]))
    return out


def carcut_strip_tris(s):
    """Triangles (vertex index triples) of a subsection: a strip with restarts (primitive 6) or a list (4)."""
    idx = s.ib.indices()
    restart = 0xFFFF if s.ib.size == 2 else 0x00FFFFFF
    if s.prim == 4:
        return [tuple(idx[k:k + 3]) for k in range(0, len(idx) - 2, 3)]
    out, run = [], []
    for v in idx:
        if v == restart or v == 0xFFFFFFFF:
            run = []
            continue
        run.append(v)
        if len(run) >= 3 and len({run[-3], run[-2], run[-1]}) == 3:
            out.append((run[-3], run[-2], run[-1]))
    return out


def _screen_plane(pts):
    """(centre, right, up) of a screen's points: right = model +x laid in the plane, up toward +y (the driver's view)."""
    n = len(pts)
    cx, cy, cz = (sum(p[k] for p in pts) / n for k in range(3))
    # the plane's normal: the cross product of the two longest spans through the centre's extremes
    far = max(pts, key=lambda p: (p[0] - cx) ** 2 + (p[1] - cy) ** 2 + (p[2] - cz) ** 2)
    a = (far[0] - cx, far[1] - cy, far[2] - cz)
    other = max(pts, key=lambda p: sum(v * v for v in _cross(a, (p[0] - cx, p[1] - cy, p[2] - cz))))
    nrm = _unit(_cross(a, (other[0] - cx, other[1] - cy, other[2] - cz)))
    x = (1.0, 0.0, 0.0)
    d = sum(x[k] * nrm[k] for k in range(3))
    right = _unit(tuple(x[k] - d * nrm[k] for k in range(3)))
    up = _cross(nrm, right)
    if up[1] < 0:
        up = tuple(-v for v in up)
    return (cx, cy, cz), right, up


def _cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def _unit(v):
    L = math.sqrt(sum(x * x for x in v))
    if L < 1e-12:
        raise SystemExit("dash_from: the screen is not a surface")
    return tuple(x / L for x in v)


def _plane_coords(pts, plane):
    (cx, cy, cz), r, u = plane
    return [((p[0] - cx) * r[0] + (p[1] - cy) * r[1] + (p[2] - cz) * r[2],
             (p[0] - cx) * u[0] + (p[1] - cy) * u[1] + (p[2] - cz) * u[2]) for p in pts]


def _uv0(p, s, i):
    tr = struct.unpack(">8f", s.uvx)
    ru, rv = struct.unpack_from(">2H", p.pool_lod0.data, i * p.pool_lod0.stride + 8)
    return tr[0] + ru / 65535 * tr[1], tr[2] + rv / 65535 * tr[3]


def _solve_affine(ab, uv):
    """(u0, ua, ub, v0, va, vb) least squares of u = u0 + ua a + ub b (and v) over the points."""
    def solve(vals):
        n = len(ab)
        sa = sum(a for a, _ in ab); sb = sum(b for _, b in ab)
        saa = sum(a * a for a, _ in ab); sbb = sum(b * b for _, b in ab); sab = sum(a * b for a, b in ab)
        sy = sum(vals); say = sum(a * y for (a, _), y in zip(ab, vals)); sby = sum(b * y for (_, b), y in zip(ab, vals))
        M = [[n, sa, sb, sy], [sa, saa, sab, say], [sb, sab, sbb, sby]]
        for col in range(3):
            piv = max(range(col, 3), key=lambda r: abs(M[r][col]))
            M[col], M[piv] = M[piv], M[col]
            if abs(M[col][col]) < 1e-12:
                raise SystemExit("dash_from: the donor's screen UVs do not fit a plane mapping")
            for r in range(3):
                if r != col:
                    f = M[r][col] / M[col][col]
                    M[r] = [M[r][k] - f * M[col][k] for k in range(4)]
        return tuple(M[k][3] / M[k][k] for k in range(3))
    return solve([w[0] for w in uv]) + solve([w[1] for w in uv])


def _dark_clear_texel(car_dir):
    """UV (centre of a 4 x 4 block) of the interior sheet where every texel has alpha 0 and is dark: FM4 shows a
    digital_gauge screen's scene only where its UV1 texel's alpha is 0 (fm23car DASH_SCREEN_TEXEL)."""
    sheet = next((p for p in car_dir.iterdir() if p.name.lower() == "interior_lod0.xds"), None)
    if sheet is None:
        raise SystemExit("dash_from: the car has no interior_lod0.xds")
    w, h, px = xds.Xds(sheet.read_bytes()).decode_rgba()
    px = bytes(px)
    got = car_native.dark_block(px, w, h, DASH_DARK, lambda: dark_block_py(px, w, h, DASH_DARK))
    if got is None:
        raise SystemExit("dash_from: the interior sheet has no dark clear (alpha 0) 4 x 4 block for the screen")
    x, y = got
    return (x + 2) / w, (y + 2) / h, (x, y, w, h)


DASH_DARK = 24


def dark_block_py(px, w, h, dark):
    """The Python reference of fm4native's fm4cars_dark_block."""
    for y in range(0, h - 3, 4):
        for x in range(0, w - 3, 4):
            if all(not px[4 * (yy * w + xx) + 3] and max(px[4 * (yy * w + xx):4 * (yy * w + xx) + 3]) <= dark
                   for yy in range(y, y + 4) for xx in range(x, x + 4)):
                return x, y
    return None


def apply_dash_screen(args, src, media, models, car_dir, rep, known):
    """The cockpit's digital_gauge screen fitted onto the dash_from scene's window (registry dash_from): FM3's
    screen maps its UV0 to a strip of the sheet (the Commodore VE '09: the whole width, V 0.03-0.17) that the scene's
    1280 x 720 page does not fill. Each screen vertex's UV0 becomes where the FM4 car's own screen would show that point:
    the FM4 screen's UVs as a plane mapping of its surface (least squares), applied to this screen's surface with the
    two screens' centres and extents matched. UV1 goes to a dark, clear texel of the sheet, where FM4 draws the scene
    (the Commodore's pointed at an opaque green picture of a lit screen). The screen's vertices must be its own."""
    donor = getattr(args, "dash_from", None)
    if not donor:
        return apply_dash_page(args, media, models, car_dir, rep, known) if dash_page_of(args) else models
    if getattr(args, "dash_screen", None):
        return apply_screen_islands(args, src, media, models, car_dir, rep, known)
    name = f"{media.lower()}_cockpit.carbin"
    if name not in models:
        raise SystemExit(f"dash_from: no {name}")
    z = src.fm4_zip("cars", f"{donor}.zip")
    info = next(z.infos(["*_cockpit.carbin"]), None) if z is not None else None
    if info is None:
        raise SystemExit(f"dash_from {donor}: no cockpit model on FM4's disc")
    dc = carbin.Carbin.parse(z.read(info))
    z.close()
    dscr = _screen_points(dc)
    if not dscr:
        raise SystemExit(f"dash_from {donor}: its cockpit has no {DASH_SCREEN_MATERIAL} screen")
    dpts = [q for _, _, _, pts in dscr for q in pts]
    duv = [_uv0(p, s, i) for p, s, idx, _ in dscr for i in idx]
    dplane = _screen_plane(dpts)
    dab = _plane_coords(dpts, dplane)
    aff = _solve_affine(dab, duv)
    c = carbin.Carbin.parse(models[name])
    scr = _screen_points(c)
    if not scr:
        raise SystemExit(f"dash_from: the car's cockpit has no {DASH_SCREEN_MATERIAL} screen")
    pts = [q for _, _, _, P in scr for q in P]
    ab = _plane_coords(pts, _screen_plane(pts))
    span = lambda v, k: (min(x[k] for x in v), max(x[k] for x in v))  # noqa: E731
    (da0, da1), (db0, db1) = span(dab, 0), span(dab, 1)
    (a0, a1), (b0, b1) = span(ab, 0), span(ab, 1)
    sa, sb = (da1 - da0) / (a1 - a0), (db1 - db0) / (b1 - b0)
    u1, v1, where = _dark_clear_texel(car_dir)
    k = 0
    for p, s, idx, _ in scr:
        others = {i for t in p.subs if t is not s and t.lod == 0 for tri in carcut_strip_tris(t) for i in tri}
        if others & set(idx):
            raise SystemExit(f"dash_from: the screen's vertices in part {p.name} are shared with another subsection")
        s.uvx = struct.pack(">8f", 0.0, 1.0, 0.0, 1.0, 0.0, 1.0, 0.0, 1.0)
        buf = bytearray(p.pool_lod0.data)
        for i in idx:
            a, b = ab[k]
            k += 1
            a = (da0 + da1) / 2 + (a - (a0 + a1) / 2) * sa
            b = (db0 + db1) / 2 + (b - (b0 + b1) / 2) * sb
            u = aff[0] + aff[1] * a + aff[2] * b
            v = aff[3] + aff[4] * a + aff[5] * b
            struct.pack_into(">4H", buf, i * p.pool_lod0.stride + 8, *(max(0, min(65535, int(round(t * 65535))))
                                                                         for t in (u, v, u1, v1)))
        p.pool_lod0.data = bytes(buf)
    d = c.to_bytes()
    for prob in carbin.check(carbin.Carbin.parse(d), strict_rev=carbin.FM4):
        raise SystemExit(f"{name}: the dash screen fit fails the FM4 checks: {prob}")
    out = OrderedDict(models)
    out[name] = d
    log(rep, f"  dash screen: {k} vertices of {DASH_SCREEN_MATERIAL} fitted onto {donor}'s screen window (its "
             f"{(da1 - da0) * 100:.1f} x {(db1 - db0) * 100:.1f} cm, this car's {(a1 - a0) * 100:.1f} x "
             f"{(b1 - b0) * 100:.1f} cm); UV1 on the sheet's dark clear texels at {where[0]}, {where[1]} of "
             f"{where[2]} x {where[3]} (registry dash_from)")
    return out


def fm4_car_entries(src, args, donor, pred):
    """{path inside media\\cars\\<donor>\\ (lower case): bytes} of an FM4 car's files whose path passes pred: from FM4's
    disc, else from the FM4 package that carries the car (fm4packs.py's index: disc 2's packs and the downloads, read in
    place; on a player's PC, Setup's content store, build --fm4-store).  {} when none has the car."""
    z = src.fm4_zip("cars", f"{donor}.zip")
    if z is not None:
        out = {}
        for info in z.infos():
            rel = info.filename.replace("\\", "/").lower()
            if pred(rel):
                out[rel] = z.read(info)
        z.close()
        return out
    import fm4packs
    import model3car
    rec = fm4packs.load(getattr(args, "fm4_packs", None) or fm4packs.INDEX).get(donor.lower())
    if rec is None:
        return {}
    got = fm4packs.main_zip(rec, store=model3car.FM4_STORE)
    if got is None:
        return {}
    z, close = got
    try:
        pre = f"media/cars/{donor.lower()}/"
        out = {}
        for info in z.infos():
            low = info.filename.replace("\\", "/").lower()
            if low.startswith(pre) and pred(low[len(pre):]):
                out[low[len(pre):]] = z.read(info)
    finally:
        close()
    return out


def fm4_car_lacks(src, args, donor, what):
    """Why fm4_car_entries found nothing: the FM4 car's file is there without them, or it isn't there at all (the
    two read the same before)."""
    import fm4packs
    import model3car
    if src.fm4.joinpath("media", "cars", f"{donor}.zip").is_file():
        return f"FM4's media\\cars\\{donor}.zip has no {what}"
    rec = fm4packs.load(getattr(args, "fm4_packs", None) or fm4packs.INDEX).get(donor.lower())
    if rec is None:
        return f"FM4's media\\cars\\{donor}.zip isn't there"
    got = fm4packs.main_zip(rec, store=model3car.FM4_STORE)
    if got is None:
        return f"FM4's {rec['display']} isn't there ({rec['package']}, {rec['zip']})"
    got[1]()
    return f"FM4's {rec['display']} has no {what} of {donor} ({rec['package']}, {rec['zip']})"


# Screens and shift lights from the FM4 car's cockpit (registry dash_screen with dash_from). FM4 drives every screen
# of a race car's cockpit, the wheel LCDs and the shift lights included, from one dash scene drawn on the cockpit's
# digital_gauge pieces: each piece maps its UV0 onto its own rectangle of the scene's 1280 x 720 page, UV1 on a
# clear texel of the interior sheet. FM3 modelled the same cockpits but only the big windows as digital_gauge; the
# shift lights and the MoTeC glass are reflector pieces at FM4's places (the same 21-vertex islands within 0.1 mm).
# The step: the cockpit offset between the two models solved from the screens (the converter shifts a port's model),
# then every connected piece of the port's digital_gauge and of the listed materials whose vertices all lie within
# the tolerance of the FM4 car's digital_gauge surface becomes digital_gauge, each vertex's UV0 the FM4 surface's UV
# at the nearest point (barycentric), UV1 a dark clear texel; add_missing copies FM4's screen pieces the port lacks
# (in the same part, by name). The plane fit of apply_dash_screen is not used.
SCREEN_CELL = 0.02


def _tri_closest(p, a, b, c):
    """(squared distance, barycentric (u, v, w)) of the point of triangle abc nearest p (Ericson's method)."""
    ab = (b[0] - a[0], b[1] - a[1], b[2] - a[2])
    ac = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
    ap = (p[0] - a[0], p[1] - a[1], p[2] - a[2])
    dot = lambda x, y: x[0] * y[0] + x[1] * y[1] + x[2] * y[2]  # noqa: E731
    d1, d2 = dot(ab, ap), dot(ac, ap)
    if d1 <= 0 and d2 <= 0:
        bc = (1.0, 0.0, 0.0)
    else:
        bp = (p[0] - b[0], p[1] - b[1], p[2] - b[2])
        d3, d4 = dot(ab, bp), dot(ac, bp)
        cp = (p[0] - c[0], p[1] - c[1], p[2] - c[2])
        d5, d6 = dot(ab, cp), dot(ac, cp)
        vc, vb, va = d1 * d4 - d3 * d2, d5 * d2 - d1 * d6, d3 * d6 - d5 * d4
        if d3 >= 0 and d4 <= d3:
            bc = (0.0, 1.0, 0.0)
        elif d6 >= 0 and d5 <= d6:
            bc = (0.0, 0.0, 1.0)
        elif vc <= 0 and d1 >= 0 and d3 <= 0:
            v = d1 / (d1 - d3)
            bc = (1 - v, v, 0.0)
        elif vb <= 0 and d2 >= 0 and d6 <= 0:
            w = d2 / (d2 - d6)
            bc = (1 - w, 0.0, w)
        elif va <= 0 and (d4 - d3) >= 0 and (d5 - d6) >= 0:
            w = (d4 - d3) / ((d4 - d3) + (d5 - d6))
            bc = (0.0, 1 - w, w)
        else:
            den = 1.0 / (va + vb + vc)
            v, w = vb * den, vc * den
            bc = (1 - v - w, v, w)
    q = tuple(bc[0] * a[k] + bc[1] * b[k] + bc[2] * c[k] for k in range(3))
    return sum((p[k] - q[k]) ** 2 for k in range(3)), bc


def _darkest_clear_texel(car_dir):
    """As _dark_clear_texel when the sheet has no dark clear block: the clear (alpha 0) 4 x 4 block of the lowest
    brightness (the Calsonic GT-R '08's sheet: 33 of 255, the 911 GT3 Cup the 69)."""
    sheet = next((p for p in car_dir.iterdir() if p.name.lower() == "interior_lod0.xds"), None)
    if sheet is None:
        raise SystemExit("dash_screen: the car has no interior_lod0.xds")
    w, h, px = xds.Xds(sheet.read_bytes()).decode_rgba()
    px = bytes(px)
    best = None
    for y in range(0, h - 3, 4):
        for x in range(0, w - 3, 4):
            if all(not px[4 * (yy * w + xx) + 3] for yy in range(y, y + 4) for xx in range(x, x + 4)):
                mx = max(max(px[4 * (yy * w + xx):4 * (yy * w + xx) + 3]) for yy in range(y, y + 4) for xx in range(x, x + 4))
                if best is None or mx < best[0]:
                    best = (mx, x, y)
    if best is None:
        raise SystemExit("dash_screen: the interior sheet has no clear (alpha 0) 4 x 4 block for the screen")
    _, x, y = best
    return (x + 2) / w, (y + 2) / h, (x, y, w, h, f"brightness {best[0]}")


class _ScreenSurface:
    """The FM4 car's digital_gauge triangles (positions, UV0 per corner) with a grid for nearest-point queries."""

    def __init__(self, tris):
        self.tris = tris                                    # [((a, b, c), (uva, uvb, uvc), part name)]
        self.grid = {}
        for k, ((a, b, c), _, _) in enumerate(tris):
            lo = [min(a[i], b[i], c[i]) for i in range(3)]
            hi = [max(a[i], b[i], c[i]) for i in range(3)]
            for gx in range(int(math.floor(lo[0] / SCREEN_CELL)), int(math.floor(hi[0] / SCREEN_CELL)) + 1):
                for gy in range(int(math.floor(lo[1] / SCREEN_CELL)), int(math.floor(hi[1] / SCREEN_CELL)) + 1):
                    for gz in range(int(math.floor(lo[2] / SCREEN_CELL)), int(math.floor(hi[2] / SCREEN_CELL)) + 1):
                        self.grid.setdefault((gx, gy, gz), []).append(k)

    def nearest(self, p, reach):
        """(distance, uv, triangle index) of the surface point nearest p within `reach` metres, or None."""
        r = int(math.ceil(reach / SCREEN_CELL))
        g = [int(math.floor(p[i] / SCREEN_CELL)) for i in range(3)]
        seen, best = set(), None
        for dx in range(-r, r + 1):
            for dy in range(-r, r + 1):
                for dz in range(-r, r + 1):
                    for k in self.grid.get((g[0] + dx, g[1] + dy, g[2] + dz), ()):
                        if k in seen:
                            continue
                        seen.add(k)
                        (a, b, c), uv, _ = self.tris[k]
                        d2, bc = _tri_closest(p, a, b, c)
                        if best is None or d2 < best[0]:
                            best = (d2, bc, k)
        if best is None or best[0] > reach * reach:
            return None
        d2, bc, k = best
        uv = self.tris[k][1]
        return (math.sqrt(d2), tuple(bc[0] * uv[0][j] + bc[1] * uv[1][j] + bc[2] * uv[2][j] for j in range(2)), k)


def _donor_screen(dc):
    """The FM4 cockpit's LOD0 digital_gauge triangles: [((a, b, c), (uva, uvb, uvc), part name)], and per part the
    pieces [(part name, [triangle index ...])] (connected by shared vertices)."""
    import carcut
    tris, pieces = [], []
    e = carcut.ModelEdit(dc)
    for pi, p in enumerate(dc.model.parts):
        for v in e.subs(p.name, materials=None, lods=[0]):
            if v.material.lower() != DASH_SCREEN_MATERIAL:
                continue
            for group in v.pieces():
                idx = []
                for t in group:
                    a, b, c = v.tris[t]
                    idx.append(len(tris))
                    tris.append(((v.vp.pos[a], v.vp.pos[b], v.vp.pos[c]),
                                 (_uv0(p, v.sub, a), _uv0(p, v.sub, b), _uv0(p, v.sub, c)), p.name,
                                 (v, (a, b, c))))
                pieces.append((p.name, idx))
    return [t[:3] for t in tris], pieces, [t[3] for t in tris]


def apply_screen_islands(args, src, media, models, car_dir, rep, known):
    import carcut
    cfg = json.loads(args.dash_screen) if isinstance(args.dash_screen, str) else args.dash_screen
    donor = args.dash_from
    tol = float(cfg.get("tolerance_mm", 4)) / 1000.0
    mats = {m.lower() for m in cfg.get("islands_from", ["reflector"])} | {DASH_SCREEN_MATERIAL}
    name = f"{media.lower()}_cockpit.carbin"
    if name not in models:
        raise SystemExit(f"dash_screen: no {name}")
    files = fm4_car_entries(src, args, donor, lambda rel: rel.endswith("_cockpit.carbin"))
    if not files:
        raise SystemExit(f"dash_screen {donor}: " + fm4_car_lacks(src, args, donor, "cockpit model"))
    dc = carbin.Carbin.parse(next(iter(files.values())))
    dtris, dpieces, dsrc = _donor_screen(dc)
    if not dtris:
        raise SystemExit(f"dash_screen {donor}: its cockpit has no {DASH_SCREEN_MATERIAL}")
    c = carbin.Carbin.parse(models[name])
    e = carcut.ModelEdit(c, name)
    cand = []                                               # (view, piece triangle ids, vertex set)
    for p in c.model.parts:
        for v in e.subs(p.name, lods=[0]):
            if v.material.lower() in mats:
                for group in v.pieces():
                    cand.append((v, group, sorted({i for t in group for i in v.tris[t]})))
    if not cand:
        raise SystemExit("dash_screen: the cockpit has no candidate piece")
    # the cockpit offset: the translation that puts most candidate vertices on the FM4 screen surface, tried from every
    # pair of piece centres (port digital_gauge / candidate, FM4 screen piece), then refined by the mean residual
    surf0 = _ScreenSurface(dtris)
    cen = lambda pts: tuple(sum(q[k] for q in pts) / len(pts) for k in range(3))  # noqa: E731
    dcen = [cen([q for k in idx for q in dtris[k][0]]) for _, idx in dpieces]
    anchor = [x for x in cand if x[0].material.lower() == DASH_SCREEN_MATERIAL] or cand
    pcen = [cen([v.vp.pos[i] for i in vs]) for v, _, vs in anchor]
    sample = [v.vp.pos[i] for v, _, vs in anchor for i in vs[::max(1, len(vs) // 12)]][:400]
    best = None
    for pc in pcen:
        for d in dcen:
            t = (d[0] - pc[0], d[1] - pc[1], d[2] - pc[2])
            hits = [surf0.nearest((q[0] + t[0], q[1] + t[1], q[2] + t[2]), tol) for q in sample]
            score = (sum(1 for h in hits if h), -sum(h[0] for h in hits if h))
            if best is None or score > best[0]:
                best = (score, t)
    t = best[1]
    for _ in range(3):
        res = []
        for v, _, vs in cand:
            for i in vs:
                q = v.vp.pos[i]
                hit = surf0.nearest((q[0] + t[0], q[1] + t[1], q[2] + t[2]), tol)
                if hit is not None:
                    a, b, cc = dtris[hit[2]][0]
                    _, bc = _tri_closest((q[0] + t[0], q[1] + t[1], q[2] + t[2]), a, b, cc)
                    np_ = tuple(bc[0] * a[k] + bc[1] * b[k] + bc[2] * cc[k] for k in range(3))
                    res.append(tuple(np_[k] - q[k] for k in range(3)))
        if not res:
            break
        # only the in-plane residual is trusted along each axis's median
        t = tuple(sorted(r[k] for r in res)[len(res) // 2] for k in range(3))
    try:
        u1, v1, where = _dark_clear_texel(car_dir)
    except SystemExit:
        u1, v1, where = _darkest_clear_texel(car_dir)
    uv1raw = (max(0, min(65535, int(round(u1 * 65535)))), max(0, min(65535, int(round(v1 * 65535)))))
    screens, kept, worst = [], 0, 0.0
    for v, group, vs in cand:
        hits = {}
        for i in vs:
            q = v.vp.pos[i]
            hits[i] = surf0.nearest((q[0] + t[0], q[1] + t[1], q[2] + t[2]), tol)
        if all(h is not None for h in hits.values()):
            screens.append((v, group, vs, hits))
            worst = max(worst, max(h[0] for h in hits.values()))
        elif v.material.lower() == DASH_SCREEN_MATERIAL:
            miss = sum(1 for h in hits.values() if h is None)
            raise SystemExit(f"dash_screen: a {DASH_SCREEN_MATERIAL} piece of {v.part.name} ({len(vs)} vertices, {miss} "
                             f"off it) is not on {donor}'s screen surface within {tol * 1000:.0f} mm")
        else:
            kept += 1
    # the vertices other (non-screen) triangles of the same pool use: copied for the screen
    screen_tris = {(id(v), tt) for v, group, _, _ in screens for tt in group}
    used = {}
    for (pi, si), w in list(e.views.items()):
        if w.lod != 0:
            continue
        for tt in w.ids():
            if (id(w), tt) not in screen_tris:
                for i in w.tris[tt]:
                    used.setdefault(id(w.vp), set()).add(i)
    dg_of = {}                                              # part index -> the digital_gauge SubView receiving pieces
    moved = Counter()
    written = {}                                            # every subsection whose vertices now carry raw page UVs
    for v, group, vs, hits in screens:
        if v.material.lower() == DASH_SCREEN_MATERIAL:
            dst = v
            dg_of.setdefault(v.pi, v)
            written[id(v)] = v
        else:
            dst = dg_of.get(v.pi)
            if dst is None:
                dst = dg_of[v.pi] = e.new_sub(v, DASH_SCREEN_MATERIAL)
            moved[f"{v.part.name}/{v.material}"] += 1
        vp = v.vp
        shared = used.get(id(vp), set())
        remap = {}
        for i in vs:
            j = i
            if i in shared:
                if vp.limit is not None and vp.n + 1 >= vp.limit:
                    raise SystemExit(f"dash_screen: {v.part.name}: more than {vp.limit - 1} vertices for 16-bit indices")
                j = vp.n
                vp.data += vp.data[i * 32:i * 32 + 32]
                if vp.aux is not None:
                    vp.aux += vp.aux[i * vp.aux_stride:(i + 1) * vp.aux_stride]
                vp.pos.append(vp.pos[i])
                vp.n += 1
            remap[i] = j
            u, vv = hits[i][1]
            struct.pack_into(">4H", vp.data, j * 32 + 8, max(0, min(65535, int(round(u * 65535)))),
                             max(0, min(65535, int(round(vv * 65535)))), *uv1raw)
        if dst is not v or any(remap[i] != i for i in vs):
            for tt in group:
                a, b, cc = v.tris[tt]
                dst.add_tri(remap[a], remap[b], remap[cc])
            v.drop(group)
        vp.turned = True
    # the raw UVs written above are the page's: every subsection that holds them (the port's own digital_gauge ones as
    # well as the new ones; the GT-R '03's windows kept FM3's transform and drew an empty part of the page)
    for w in list(dg_of.values()) + list(written.values()):
        w.sub.uvx = struct.pack(">8f", 0.0, 1.0, 0.0, 1.0, 0.0, 1.0, 0.0, 1.0)
    # FM4's screen pieces the port has no piece on
    added = 0
    if cfg.get("add_missing"):
        covered = set()
        for v, group, vs, hits in screens:
            for h in hits.values():
                covered.add(h[2])
        for pname, idx in dpieces:
            if covered & set(idx):
                continue
            pi = e.part_index(pname)
            if pi is None:
                raise SystemExit(f"dash_screen add_missing: the cockpit has no part {pname}")
            dst = dg_of.get(pi)
            if dst is None:
                like = next((w for w in e.subs(pname, lods=[0])), None)
                dst = dg_of[pi] = e.new_sub(like, DASH_SCREEN_MATERIAL)
                dst.sub.uvx = struct.pack(">8f", 0.0, 1.0, 0.0, 1.0, 0.0, 1.0, 0.0, 1.0)
            vp = dst.vp
            new = {}
            for k in idx:
                w, corners = dsrc[k]
                ids = []
                for ci in corners:
                    if (id(w), ci) not in new:
                        q = w.vp.pos[ci]
                        n, tg = w.vp.frame(ci)
                        u, vv = _uv0(w.part, w.sub, ci)
                        raw = struct.pack(">4H", max(0, min(65535, int(round(u * 65535)))),
                                          max(0, min(65535, int(round(vv * 65535)))), *uv1raw)
                        sh = bytes(w.vp.data[ci * 32 + 24:ci * 32 + 32])
                        new[(id(w), ci)] = vp.add((q[0] - t[0], q[1] - t[1], q[2] - t[2]), n, raw, t=tg, sh=sh)
                    ids.append(new[(id(w), ci)])
                dst.add_tri(*ids)
            added += 1
    rp = Counter()
    e.commit(rp)
    d = c.to_bytes()
    for prob in carbin.check(carbin.Carbin.parse(d), strict_rev=carbin.FM4, known_materials=known):
        raise SystemExit(f"{name}: dash_screen fails the FM4 checks: {prob}")
    out = OrderedDict(models)
    out[name] = d
    log(rep, f"  dash screen: {len(screens)} pieces on {donor}'s screen surface (cockpit offset "
             f"({t[0]:.4f}, {t[1]:.4f}, {t[2]:.4f}) m, farthest vertex {worst * 1000:.1f} mm); turned into "
             f"{DASH_SCREEN_MATERIAL}: " + (", ".join(f"{k} {n}" for k, n in sorted(moved.items())) or "none")
             + f"; {kept} candidate pieces left as they are; {added} of FM4's screen pieces added; UV1 on the sheet's "
               f"dark clear texels at {where[0]}, {where[1]} (registry dash_screen)")
    return out


# A dash scene of the car's own (registry dash_page), for a cockpit that no FM4 car has (dash_from needs one)
# and that FM3 gives no scene: the car's small windows and its shift light lenses, drawn from one page that is described
# in the registry.  Nothing of an FM4 scene is in it; the scene is anark.DashBuilder's, FM4's dash fonts are named.
#   {"screens": [{"at": [x, y, z], "page": [x0, y0, x1, y1]}, ...],
#    "texts": [{"value": "TEXT_GEAR", "at": [x, baseline y], "size": 80, "font": "dg5", "align": "center",
#               "color": [r, g, b]}, ...],
#    "lights": {"from": "plastic", "cells": [x0, y0, size, step], "flash_ms": [lit, whole],
#               "lamps": [{"at": [x, y, z], "color": [r, g, b], "on": 0.75}, ...]}}
# Page places are canvas units of the 1280 x 720 page from its top left corner, y down; "at" of a
# piece is the centre of its bounding box in the cockpit model, meters. A screen is a
# digital_gauge piece, laid whole on its rectangle; a lamp a piece of the material "from", turned
# into digital_gauge with every vertex on the middle of its cell; "on" the share of the fill (0 a
# standing engine, 1 = 90 % of the car's maximum engine speed, above it the lamps flash).
DASH_PAGE_REACH = 0.002                                     # a piece's centre from its "at", meters
DASH_LAMP_UNLIT = 0.06                                      # an unlit lamp's share of its color
DASH_LAMP_STEP = 4                                          # ms of the 1000 ms fill a lamp takes to light
DASH_ALIGN = {"left": 0, "center": 1, "right": 2}


def dash_page_of(args):
    cfg = getattr(args, "dash_page", None)
    return json.loads(cfg) if isinstance(cfg, str) else cfg


def dash_page_scene(cfg, media):
    """{file name: bytes} of the scene a registry dash_page describes."""
    import anark
    b = anark.DashBuilder(media)
    W, H = b.width, b.height
    b.rect(b.layer, "BACK", (0.0, 0.0), (W, H), z=0.0, colour=(0, 0, 0))
    lights = cfg.get("lights")
    if lights:
        x0, y0, size, step = lights["cells"]
        lit, whole = lights["flash_ms"]
        meter = b.shift_lights(b.layer, "METER_SHIFT_LIGHTS", progress_end=1000, flash_end=whole)
        for i, lamp in enumerate(lights["lamps"]):
            g = b.group(meter, f"LIGHT_{i + 1}")
            at = (x0 + i * step + size / 2 - W / 2, H / 2 - y0 - size / 2)
            b.rect(g, "OFF", at, (size, size), z=-1.0, colour=tuple(c * DASH_LAMP_UNLIT for c in lamp["color"]))
            on = b.rect(g, "ON", at, (size, size), z=-2.0, colour=tuple(lamp["color"]))
            t = int(round(1000 * lamp["on"]))
            b.animate(meter, on, "opacity", [(t - DASH_LAMP_STEP, 0.0), (t, 100.0)])
            b.animate(meter, on, "opacity", [(0, 100.0), (lit, 100.0), (lit + DASH_LAMP_STEP, 0.0)], slide="FLASH")
        b.bind("CONTROL_SHIFT_LIGHTS", meter)
    for t in cfg.get("texts", []):
        x, base = t["at"]
        font, size = t.get("font", "dg1"), t["size"]
        node = b.text(b.layer, t["value"], (x - W / 2, H / 2 - base + anark.text_baseline(font, size)), size, font=font,
                      halign=DASH_ALIGN[t.get("align", "center")], colour=tuple(t["color"]), z=-10.0)
        b.bind(t["value"], node)
    files = b.build()
    for p in anark.check_built(files, media):
        raise SystemExit(f"dash_page: {p}")
    return files


def apply_dash_page(args, media, models, car_dir, rep, known):
    """The cockpit's side of dash_page: the windows' UV0 on their rectangles, the lamps turned into digital_gauge."""
    import carcut
    cfg = dash_page_of(args)
    name = f"{media.lower()}_cockpit.carbin"
    if name not in models:
        raise SystemExit(f"dash_page: no {name}")
    c = carbin.Carbin.parse(models[name])
    e = carcut.ModelEdit(c, name)
    lamps = cfg.get("lights", {}).get("lamps", [])
    mats = {DASH_SCREEN_MATERIAL} | ({cfg["lights"]["from"].lower()} if lamps else set())
    pieces = {m: [] for m in mats}                          # material -> [(view, triangles, vertices, lo, hi)]
    for p in c.model.parts:
        for v in e.subs(p.name):
            m = v.material.lower()
            if m == DASH_SCREEN_MATERIAL and v.lod != 0:
                raise SystemExit(f"dash_page: a {DASH_SCREEN_MATERIAL} at LOD {v.lod} (LOD0 only is handled)")
            if m in mats and v.lod == 0:
                for group in v.pieces():
                    lo, hi = v.bbox(group)
                    pieces[m].append((v, group, sorted({i for t in group for i in v.tris[t]}), lo, hi))

    def at(material, want, what):
        hit = [x for x in pieces[material] if all(abs((x[3][k] + x[4][k]) / 2 - want[k]) <= DASH_PAGE_REACH for k in range(3))]
        if len(hit) != 1:
            raise SystemExit(f"dash_page: {len(hit)} pieces of {material} at {want} ({what})")
        return hit[0]

    try:
        u1, v1, where = _dark_clear_texel(car_dir)
    except SystemExit:
        u1, v1, where = _darkest_clear_texel(car_dir)
    raw = lambda t: max(0, min(65535, int(round(t * 65535))))  # noqa: E731
    W, H = 1280.0, 720.0
    screens = [at(DASH_SCREEN_MATERIAL, s["at"], f"screen {i + 1}") for i, s in enumerate(cfg["screens"])]
    if len(screens) != len(pieces[DASH_SCREEN_MATERIAL]):
        raise SystemExit(f"dash_page: the cockpit has {len(pieces[DASH_SCREEN_MATERIAL])} {DASH_SCREEN_MATERIAL} pieces, "
                         f"{len(screens)} are on the page")
    views = {id(x[0]): x[0] for x in screens}
    if len(views) != 1:
        raise SystemExit(f"dash_page: the screens lie in {len(views)} subsections (one is handled)")
    dst = screens[0][0]
    for (v, _, vs, _, _), s in zip(screens, cfg["screens"]):
        x0, y0, x1, y1 = s["page"]
        P = [v.vp.pos[i] for i in vs]
        ab = _plane_coords(P, _screen_plane(P))
        a0, a1 = min(a for a, _ in ab), max(a for a, _ in ab)
        b0, b1 = min(b for _, b in ab), max(b for _, b in ab)
        for i, (a, b) in zip(vs, ab):
            struct.pack_into(">4H", v.vp.data, i * 32 + 8, raw((x0 + (a - a0) / (a1 - a0) * (x1 - x0)) / W),
                             raw((y0 + (b1 - b) / (b1 - b0) * (y1 - y0)) / H), raw(u1), raw(v1))
    moved = [at(cfg["lights"]["from"].lower(), x["at"], f"lamp {i + 1}") for i, x in enumerate(lamps)]
    turned = {(id(x[0]), t) for x in moved for t in x[1]}
    if len(turned) != sum(len(x[1]) for x in moved):
        raise SystemExit("dash_page: two lamps are the same piece")
    others = {}
    for v in list(e.views.values()):
        if v.lod == 0:
            others.setdefault(id(v.vp), set()).update(i for t in v.ids() if (id(v), t) not in turned for i in v.tris[t])
    for i, (v, group, vs, _, _) in enumerate(moved):
        if v.vp is not dst.vp:
            raise SystemExit("dash_page: a lamp in another part than the screens")
        if others[id(v.vp)] & set(vs):
            raise SystemExit(f"dash_page: lamp {i + 1} shares vertices with another piece")
        x0, y0, size, step = cfg["lights"]["cells"]
        uv = raw((x0 + i * step + size / 2) / W), raw((y0 + size / 2) / H), raw(u1), raw(v1)
        for j in vs:
            struct.pack_into(">4H", v.vp.data, j * 32 + 8, *uv)
        for t in group:
            dst.add_tri(*v.tris[t])
        v.drop(group)
    dst.vp.turned = True
    dst.sub.uvx = struct.pack(">8f", 0.0, 1.0, 0.0, 1.0, 0.0, 1.0, 0.0, 1.0)
    e.commit(Counter())
    d = c.to_bytes()
    for prob in carbin.check(carbin.Carbin.parse(d), strict_rev=carbin.FM4, known_materials=known):
        raise SystemExit(f"{name}: dash_page fails the FM4 checks: {prob}")
    out = OrderedDict(models)
    out[name] = d
    log(rep, f"  dash screen: {len(screens)} windows on the car's own page, {len(moved)} pieces of "
             f"{cfg['lights']['from'] if lamps else '-'} turned into {DASH_SCREEN_MATERIAL} shift lights; UV1 on the sheet's "
             f"dark clear texels at {where[0]}, {where[1]} (registry dash_page)")
    return out


# The cockpit needles' emission (cockpit_gauge_needle GaugeEmissiveScale, pixel constant c14.x of the needle
# shader) is on another scale in each game: FM3's ShaderSettings\Normal.xml defaults it to 5.0, FM4's
# (Shared.zip ShaderSettings/Normal.xml) to 0.009; FM4's own cars that set it use 0.004 - 0.17 (9 of 256 disc
# cars).  FM3's value carried over as it is draws the needle up to ~1000x FM4's default: blown out to white
# with a glow round it (the 2003 Dodge SRT-4: 5.0 = FM3's default, F10 frame-7701; its needles red at 0.009,
# as FM4's SRT4 ACR '05 draws them with no setting of its own).  FM4 left FM3's values out on the cars it
# took over (the GT-R Spec V '10: FM3 8.5, FM4 none).
FM3_NEEDLE_EMISSION_DEFAULT = 5.0
FM4_NEEDLE_EMISSION_DEFAULT = 0.009


def fm4_needle_emission(text, rep, fixed=None):
    """Registry flag fm4-needle-emission (FM3 ports): every GaugeEmissiveScale in <cockpit_gauge_needle> of the
    converted shadersettings.xml times FM4's default over FM3's, so FM3's default lands on FM4's and a car's
    own brighter or dimmer needles stay so by the same factor.  `fixed` (registry needle_emission): this value
    instead, for a car whose rescaled value would read wrong (the Corvette Z06 '03's 0.65 -> 0.00117, well below
    FM4's lowest own 0.004)."""
    k = FM4_NEEDLE_EMISSION_DEFAULT / FM3_NEEDLE_EMISSION_DEFAULT

    def block(m):
        def value(v):
            old = float(v.group(2))
            if fixed is not None:
                new = f"{fixed:.6f}"
                how = f"registry needle_emission; rescaled it would be {old * k:.6f}"
            else:
                new = f"{old * k:.6f}"
                how = f"FM3's scale to FM4's: x {FM4_NEEDLE_EMISSION_DEFAULT} / {FM3_NEEDLE_EMISSION_DEFAULT}"
            log(rep, f"  shadersettings: <cockpit_gauge_needle>/<GaugeEmissiveScale> {v.group(2)} -> {new} ({how})")
            return f"{v.group(1)}{new}{v.group(3)}"
        return re.sub(r'(<GaugeEmissiveScale value=")([^"]*)(")', value, m.group(0))
    return re.sub(r"<cockpit_gauge_needle>.*?</cockpit_gauge_needle>", block, text, flags=re.S)


# FM4's cockpit metal (pixel shader 37AF896A2CBCE528) multiplies the sheet's colour by PaintScale, pixel constant
# c81.x, and never reads the texel's alpha.  FM4's default is 0.002 (Shared.zip ShaderSettings/Normal.xml), so the
# colour is gone and only the highlights and a dim reflection are left; its own cars that show the colour set 0.01 -
# 0.6, nearly all at most 0.3 (31 of 256 disc cars).  FM3's cockpit_metal has no such scale, so FM3's silver draws
# near-black in FM4.  0.25: the SRT-4's silver stack surround and gauge rings read silver, not blown out (F10
# frame-7701 rendered at 0.002 / 0.1 / 0.25 / 0.5).  9.15.
FM3_METAL_PAINT_SCALE = 0.25


def fm4_metal_paint(car_dir, rep):
    """Registry flag fm4-metal-paint (FM3 ports): <cockpit_metal><PaintScale> in the car's shadersettings.xml, a
    new file for a car without one (FM3 ships none for 30 of the 93 ports)."""
    path = car_dir / "shadersettings.xml"
    root = ET.fromstring(path.read_text(encoding="latin-1")) if path.is_file() else ET.Element("ShaderSettings")
    block = root.find("cockpit_metal")
    if block is None:
        block = ET.SubElement(root, "cockpit_metal")
    param = block.find("PaintScale")
    if param is None:
        param = ET.SubElement(block, "PaintScale")
    param.set("value", f"{FM3_METAL_PAINT_SCALE:.6f}")
    ET.indent(root, space="  ")
    path.write_text(ET.tostring(root, encoding="unicode") + "\n", encoding="latin-1", newline="\n")
    log(rep, f"  shadersettings: <cockpit_metal>/<PaintScale> {FM3_METAL_PAINT_SCALE:.6f} (FM4's default 0.002 hides "
             "FM3's metal colour)")


def shader_values(car_dir, items, known_materials, tokens, rep, file_name="shadersettings.xml", key="shader_values"):
    """Registry shader_values {material: {parameter: number}}: those values set in the car's shadersettings.xml (a
    block or parameter added when missing; a new file for a car without one), after every other step.  For a look FM4's
    defaults give a port wrongly that FM4's own cars set per car (FM3's Solstice's reversing lamps: FM4's default
    reverse_light_lod0 PaintScale 0.3 draws the unlit lamp nearly white; FM4's own cars set 0.1-1.3).  With `file_name`
    another of the car's settings files (colour_shader_values: colorshadersettings<n>.xml, one factory colour's)."""
    path = car_dir / file_name
    root = ET.fromstring(path.read_text(encoding="latin-1")) if path.is_file() else ET.Element("ShaderSettings")
    for material, params in items.items():
        if material.lower() not in known_materials and material not in tokens:
            raise SystemExit(f"{key}: material {material!r} unknown to FM4")
        block = root.find(material)
        if block is None:
            block = ET.SubElement(root, material)
        for name, value in params.items():
            if name not in tokens:
                raise SystemExit(f"{key}: parameter {name!r} unknown to FM4's shaders")
            p = block.find(name)
            if isinstance(value, list):              # a colour: [r, g, b, a] (ReverseLightColor, BrakeColor, ...)
                if len(value) != 4:
                    raise SystemExit(f"{key}: {material}/{name}: a colour takes four numbers (r, g, b, a)")
                old = ",".join(p.get(k, "?") for k in "rgba") if p is not None else "unset"
                if p is None:
                    p = ET.SubElement(block, name)
                new = [f"{float(x):.6f}" for x in value]
                for k, x in zip("rgba", new):
                    p.set(k, x)
                log(rep, f"  {path.stem}: <{material}>/<{name}> {old} -> {','.join(new)} (registry {key})")
                continue
            old = p.get("value") if p is not None else "unset"
            if p is None:
                p = ET.SubElement(block, name)
            p.set("value", f"{float(value):.6f}")
            log(rep, f"  {path.stem}: <{material}>/<{name}> {old} -> {float(value):.6f} (registry {key})")
    ET.indent(root, space="  ")
    path.write_text(ET.tostring(root, encoding="unicode") + "\n", encoding="latin-1", newline="\n")


def colour_shader_values(car_dir, items, known_materials, tokens, rep):
    """Registry colour_shader_values {"<colour Sequence>": {material: {parameter: number}}}: shader_values for one factory
    colour's colorshadersettings<n>.xml.  Forza Horizon's matte colours set broad highlights (SpecularAmount2 / 3) that
    FM4's paint shader tints with the paint colour: values tuned on a dark matte blow a white one out to a glare in
    sunlight (the Gallardo LP570-4 Spyder Performante's matte white, F10 frame-62103)."""
    for n, colour_items in sorted(items.items(), key=lambda kv: int(kv[0])):
        if not (car_dir / f"colorshadersettings{int(n)}.xml").is_file():
            raise SystemExit(f"colour_shader_values: the car has no colorshadersettings{int(n)}.xml")
        shader_values(car_dir, colour_items, known_materials, tokens, rep, f"colorshadersettings{int(n)}.xml",
                      "colour_shader_values")


def build_files_fm3(src, media, car_id, stage, args, rep, known, h):
    """Write media\\cars\\<media>, media\\wheels\\<wheel>, audio XML and thumbnail of an FM3 car into `stage`:
    models through fm3conv (car-level damage flags), colour textures header-patched, carattribs.xml as
    FM3 has it (Version 15, which FM4 itself ships for 25 of 64 sampled disc cars), shadersettings.xml
    without what FM4's shaders lack, physics, livery masks and colour shader settings copied."""
    import fm3conv
    fm3_root = Path(getattr(args, "fm3_root", None) or hzcar_db.FM3_ROOT)
    car_src = fm3conv.fm3_source(media)
    if car_src is None:
        raise SystemExit(f"{media}: no FM3 car files under {fm3_root}")
    log(rep, f"car files from {car_src.relative_to(fm3_root)}")
    files = fm3conv.read_files(car_src)
    car_dir = stage / "media" / "cars" / media
    sib = args.sibling or CARS.get(media, {}).get("sibling")
    fm4_sib = src.fm4_zip("cars", f"{sib}.zip") if sib else None
    tokens = fm4_shader_tokens(src)
    models = OrderedDict()
    for rel, data in files.items():
        base = rel.split("/")[-1]
        low_rel = rel.lower()
        if is_dropped(base):
            log(rep, f"  dropped {rel}")
            continue
        if base.lower().endswith(".carbin"):
            models[base] = data
            continue
        if base.lower().endswith(".xds"):
            data, ch = fm3conv.patch_xds(data, base)
            log(rep, f"  texture {base}: " + (f"format {ch[0]} -> {ch[1]}, gamma fields set" if ch else "unchanged"))
        elif base.lower() == "carattribs.xml":
            info = next(fm4_sib.infos(["carattribs.xml"]), None) if fm4_sib else None   # FM4's V8 Supercars have none
            ref = fm4_sib.read(info).decode("latin-1") if info is not None else ""
            ver = re.search(r'<CarAttributes Version="(\d+)"', data.decode("latin-1"))
            sver = re.search(r'<CarAttributes Version="(\d+)"', ref)
            log(rep, f"  carattribs: FM3's (Version {ver.group(1) if ver else '?'}) kept, as FM4 keeps Version 15 "
                     f"for many of its own cars (sibling: Version {sver.group(1) if sver else '-'})")
            if getattr(args, "model_cut", None):
                import carcut                           # registry model_cut: e.g. OpenCockpit="1"
                crep = Counter()
                data = carcut.carattribs(args.model_cut, data.decode("latin-1"), crep).encode("latin-1")
                for k in sorted(crep):
                    log(rep, f"  carattribs: {k} (model cut {args.model_cut})")
            text = driver_seat(hands_placement(data.decode("latin-1"), args, rep), args, rep)
            data = backfire_direction(text, args, rep).encode("latin-1")
        elif base.lower() == "shadersettings.xml":
            text = convert_shadersettings(data.decode("latin-1"), known, tokens, rep)
            if getattr(args, "fm4_needle_emission", False):
                text = fm4_needle_emission(text, rep, getattr(args, "needle_emission", None))
            data = text.encode("latin-1")
        elif base.lower() == "masks.xml":
            data = drop_repeated_attributes(data.decode("latin-1"), rep, rel).encode("latin-1")
        out = car_dir / low_rel
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_bytes(data)
    if getattr(args, "driver_seat", None) and not (car_dir / "carattribs.xml").exists():
        log(rep, "  carattribs: the car has none; written with <Driver> alone")
        (car_dir / "carattribs.xml").write_bytes(driver_seat(DRIVER_ONLY, args, rep).encode("latin-1"))
    if getattr(args, "fm4_metal_paint", False):
        fm4_metal_paint(car_dir, rep)
    # cockpit head flag: the FM4 sibling's (FM4 writes 1 for 45 of 313 disc cockpits, race cars mostly);
    # a sibling that lives in one of FM4's packages has its flag in the package index (fm4packs.py)
    cockpit_flag, flag_how = 0, "no FM4 sibling: 0"
    if fm4_sib:
        ck = next(fm4_sib.infos(["*_cockpit.carbin"]), None)
        if ck is not None:
            cockpit_flag = carbin.Carbin.parse(fm4_sib.read(ck)).body_flag or 0
            flag_how = "the sibling's"
    elif sib:
        import fm4packs
        rec = fm4packs.load(getattr(args, "fm4_packs", None) or fm4packs.INDEX).get(sib.lower())
        if rec and rec.get("cockpit_flag") is not None:
            cockpit_flag = rec["cockpit_flag"]
            flag_how = f"the sibling's, from its FM4 package ({rec['display']})"
        else:
            flag_how = f"0: the sibling {sib} is neither on FM4's disc nor in the package index (fm4packs.py index)"
            log(rep, f"  WARNING cockpit head flag {flag_how}")
    report = Counter()
    try:
        conv = fm3conv.convert_car(models, report, cockpit_flag=cockpit_flag, known=known)
    except carbin.CarbinError as e:
        raise SystemExit(f"{media}: {e}")
    if getattr(args, "model_cut", None):
        # registry model_cut: a rule that cuts / adds geometry on every build (carcut.py)
        import carcut
        crep = Counter()
        try:
            conv = carcut.apply(args.model_cut, conv, crep, known=known)
        except carbin.CarbinError as e:
            raise SystemExit(f"{media}: model cut {args.model_cut}: {e}")
        for k, v in sorted(crep.items()):
            log(rep, f"  model cut {args.model_cut}: {k}: {v:,}")
    conv = apply_kit_fixes(args, media, conv, rep, known, car_dir)
    conv = apply_split_pieces(args, conv, rep, known)
    conv = apply_dash_screen(args, src, media, conv, car_dir, rep, known)
    conv = apply_exhaust(args, conv, rep, known)
    conv = apply_part_materials(args, conv, rep, known)
    if getattr(args, "shader_values", None):
        shader_values(car_dir, json.loads(args.shader_values), known, tokens, rep)
    if getattr(args, "colour_shader_values", None):
        colour_shader_values(car_dir, json.loads(args.colour_shader_values), known, tokens, rep)
    if getattr(args, "shader_drop", None):
        shader_drop(car_dir, args.shader_drop.split(","), rep)
    shader_case_check(car_dir, conv, rep)
    fm3_sizes = {fm3conv.fm4_file_name(n): len(d) for n, d in models.items()}
    for name, data in conv.items():
        (car_dir / name).write_bytes(data)
        log(rep, f"  {name}: {len(data):,} bytes (FM3 {fm3_sizes.get(name, 0):,})")
    if getattr(args, "collision_from", None):
        # registry collision_from on an FM3 car (the GTO Hardtop '68's PosScale 1.06): as the Horizon path
        fix_placeholder_collision(src, media, car_dir, None, rep, args.collision_from)
    for k, v in sorted(report.items()):
        log(rep, f"  models: {k}: {v:,}")
    log(rep, f"  cockpit head flag {cockpit_flag} ({flag_how})")
    if fm4_sib:
        fm4_sib.close()
    fm3_dash(src, media, args, car_dir, rep, h, fm3_root)

    # wheel: the car's FM3 stock wheel, unless FM4's disc has a wheel of that name (then FM4's is used)
    wmedia = fm3_wheel_media(h, args.hz_car_id) or media
    if src.fm4_zip("wheels", f"{wmedia}.zip") is not None:
        log(rep, f"wheel {wmedia}: on FM4's disc, FM4's model is used (not shipped)")
    else:
        wsrc = fm3conv.fm3_source(wmedia, "wheels")
        if wsrc is None:
            raise SystemExit(f"{media}: FM3 wheel {wmedia} not extracted")
        log(rep, f"wheel files from {wsrc.relative_to(fm3_root)}")
        wdir = stage / "media" / "wheels" / wmedia
        wdir.mkdir(parents=True, exist_ok=True)
        wfiles = fm3conv.read_files(wsrc)
        wmodels = OrderedDict()
        for rel, data in wfiles.items():
            base = rel.split("/")[-1]
            if is_dropped(base):
                continue
            if base.lower().endswith(".carbin"):
                wmodels[base] = data
                continue
            if base.lower().endswith(".xds"):
                data, _ = fm3conv.patch_xds(data, base)
            (wdir / rel.lower()).parent.mkdir(parents=True, exist_ok=True)
            (wdir / rel.lower()).write_bytes(data)
        wrep = Counter()
        wconv = fm3conv.convert_car(wmodels, wrep, known=known)
        if getattr(args, "model_cut", None):
            # registry model_cut: the recipe's wheel material renames, when it has any (carcut.py)
            import carcut
            wcrep = Counter()
            try:
                wconv = carcut.apply_wheel(args.model_cut, wconv, wcrep, known=known)
            except carbin.CarbinError as e:
                raise SystemExit(f"{media}: model cut {args.model_cut}: {e}")
            for k, v in sorted(wcrep.items()):
                log(rep, f"  model cut {args.model_cut}: {k}: {v:,}")
        for name, data in wconv.items():
            (wdir / name).write_bytes(data)
            log(rep, f"  {name}: {len(data):,} bytes")
        for k, v in sorted(wrep.items()):
            if "morph" in k:                          # a template rim
                log(rep, f"  models: {k}: {v:,}")
    log(rep, "tyres: generic (FM3 ships no car-specific tyres: its disc has only tirea / TireB / TireC)")

    log(rep, "audio tuning")
    sound_from = getattr(args, "sound_from", None)
    cmt, where = fm3_tuning(fm3_root, "CarModelTuning", f"{media}_CMT.xml")
    if cmt is None:
        # FM3's sources lack it: the FM4 sibling's (the same body, mostly), else the sound_from car's
        for donor in [x for x in (sib, sound_from) if x]:
            cmt, w = fm4_car_tuning(src, args, "CarModelTuning", f"{donor}_CMT.xml")
            if cmt is not None:
                where = f"{w}: {donor}_CMT.xml (FM3's sources have no {media}_CMT.xml)"
                break
    if cmt is not None:
        p = stage / "media" / "audio" / "cars" / "CarModelTuning" / f"{media}_CMT.xml"
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(cmt)
        log(rep, f"  {p.name} from {where}")
    else:
        log(rep, f"  WARNING no {media}_CMT.xml in FM3's sources")
    et, where = fm3_tuning(fm3_root, "EngineTuning", f"{media}_ET.xml")
    if sound_from:
        # registry sound_from: an FM4 car's whole engine tuning (its banks, harmonic tunings and DSP)
        data, w = fm4_car_tuning(src, args, "EngineTuning", f"{sound_from}_ET.xml")
        if data is None:
            raise SystemExit(f"{media}: sound_from {sound_from}: no {sound_from}_ET.xml on FM4's disc or in its packs")
        text = data.decode("latin-1")
        where = (f"{w}: FM4's {sound_from}_ET.xml (registry sound_from; "
                 + ("FM3's sources have no engine tuning for this car)" if et is None else "instead of FM3's)"))
        ship = {}
    else:
        if et is None:
            raise SystemExit(f"{media}: no engine tuning in FM3's sources (registry `sound_from` an FM4 car)")
        import fm4packs
        sib_et = None
        if sib:
            sib_et, _ = fm4_car_tuning(src, args, "EngineTuning", f"{sib}_ET.xml")
            sib_et = sib_et.decode("latin-1") if sib_et is not None else None
        text, _, ship = substitute_banks(et.decode("latin-1"), getattr(args, "sound_substitutes", None), fm3_root,
                                         fm4_harmonic_tunings(src), rep,
                                         fm4packs.load(getattr(args, "fm4_packs", None) or fm4packs.INDEX,
                                                       "harmonic_tunings"),
                                         prefer=re.findall(r'"([^"]+_HT\.xml)"', sib_et or ""))
        text = convert_engine_tuning_fm3(text, sib_et, rep)
    p = stage / "media" / "audio" / "cars" / "Engines" / "EngineTuning" / f"{media}_ET.xml"
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text, encoding="latin-1", newline="")
    log(rep, f"  {p.name} from {where}")
    fm4_ht = src.fm4_zip("audio", "cars", "Engines", "harmonictuning.zip")
    fm4_ht_names = {i.filename.split("/")[-1].lower() for i in fm4_ht.infos()} if fm4_ht else set()
    for ht in sorted(set(re.findall(r'"([^"]+_HT\.xml)"', text))):
        if ht.lower() in fm4_ht_names:
            log(rep, f"  {ht}: FM4 disc")
            continue
        if ht in ship:
            # a substitute bank whose harmonic tuning FM4 keeps in a download pack: FM4's own file
            p = stage / "media" / "audio" / "cars" / "Engines" / "HarmonicTuning" / ht
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(ship[ht][0])
            log(rep, f"  {ht}: shipped, FM4's own from {ship[ht][1]}")
            continue
        data, where = fm3_tuning(fm3_root, "HarmonicTuning", ht)
        if data is None:
            raise SystemExit(f"{media}: harmonic tuning {ht} in neither FM4 nor FM3")
        p = stage / "media" / "audio" / "cars" / "Engines" / "HarmonicTuning" / ht
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        log(rep, f"  {ht}: shipped from {where} (the same format in both games)")
    build_thumbnail_fm3(src, car_id, sib, stage, args, rep)


def build_thumbnail_fm3(src, car_id, sibling, stage, args, rep):
    """Thumbnail_<Id>.xds for an FM3 port: the art PNG (--thumbnail, or art\\Thumbnail_<Id>.png: FM4's
    own render), else the FM4 sibling's thumbnail as a placeholder (FM3's are
    512 x 256 in another layout).  The sibling's file is the template either way (FM4's constant)."""
    log(rep, "thumbnail")
    tz = src.fm4_zip("ui", "Textures.zip")
    sid = None
    f, _ = hzcar_db.fm4_db(args)
    r = f.execute("SELECT Id FROM Data_Car WHERE MediaName=?", (sibling,)).fetchone() if sibling else None
    sid = r[0] if r else 1131
    info = next(tz.infos([f"Thumbnails/Thumbnail_{sid}.xds"]), None)
    if info is None:
        # a sibling from one of FM4's download packs has its thumbnail in the pack, not on the disc
        log(rep, f"  the sibling's Thumbnail_{sid} is not on FM4's disc: Thumbnail_1131 is the template")
        sid, sibling = 1131, "the 458 Italia"
        info = next(tz.infos(["Thumbnails/Thumbnail_1131.xds"]))
    data = tz.read(info)
    tz.close()
    tmpl = xds.Xds(data, f"FM4 Thumbnail_{sid}.xds")
    if tmpl.fetch.dwords != THUMB_FETCH:
        raise SystemExit(f"FM4's Thumbnail_{sid}.xds is not in the thumbnail layout")
    art = stage.parent / "art" / f"Thumbnail_{car_id}.png"
    png = Path(args.thumbnail) if args.thumbnail else (art if art.is_file() else None)
    if png is not None:
        w, h, rgba, has_alpha = xds.read_png(png)
        if (w, h) != THUMB_SIZE:
            raise SystemExit(f"{png}: {w}x{h}; a thumbnail is {THUMB_SIZE[0]}x{THUMB_SIZE[1]}")
        for line in thumbnail_layout(w, h, rgba, has_alpha):
            log(rep, "  " + line)
        data = tmpl.encode_rgba(w, h, rgba)
        what = f"from {png} (art)"
    else:
        what = (f"PLACEHOLDER: the FM4 sibling's ({sibling}, Thumbnail_{sid}); render the car with "
                f"fm4_debug_render_thumbnails and rebuild")
    p = stage / "media" / "UI" / "Textures" / "Thumbnails" / f"Thumbnail_{car_id}.xds"
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(data)
    log(rep, f"  Thumbnail_{car_id}.xds {len(data):,} bytes, {what}")


# ----------------------------------------------------------------------------------------------
# Thumbnail

def _alpha_box(w, alpha, box, thr=1):
    """(x0, y0, x1, y1) inclusive of the pixels with alpha >= thr inside box, or None."""
    bx0, by0, bx1, by1 = box
    found = None
    for y in range(by0, by1):
        row = alpha[y * w + bx0:y * w + bx1]
        if max(row) < thr:
            continue
        xs = [i for i, a in enumerate(row) if a >= thr]
        x0, x1 = bx0 + xs[0], bx0 + xs[-1]
        found = [x0, y, x1, y] if found is None else [min(found[0], x0), found[1], max(found[2], x1), y]
    return found


def thumbnail_layout(w, h, rgba, has_alpha=True):
    """Lines describing an atlas against FM4's layout; lines starting with WARNING need a fix."""
    alpha = rgba[3::4]
    out = []
    if not has_alpha or min(alpha) == 255:
        out.append("WARNING: no transparent pixels; the background must be transparent (alpha 0)")
    b34 = _alpha_box(w, alpha, THUMB_34_BOX)
    solid = _alpha_box(w, alpha, THUMB_34_BOX, 250)
    gap = _alpha_box(w, alpha, (THUMB_SIDE_BOX[0], 0, THUMB_SIDE_HEADROOM, h))
    side = _alpha_box(w, alpha, THUMB_SIDE_BOX)
    side_solid = _alpha_box(w, alpha, THUMB_SIDE_BOX, 250)
    t = FM4_34_TYPICAL
    if b34:
        out.append(f"main profile shot (3/4 view): x {b34[0]}..{b34[2]}, y {b34[1]}..{b34[3]}"
                   + (f", solid bottom y {solid[3]}" if solid else "")
                   + f" (FM4 median x {t['x0'][1]}..{t['x1'][1]}, solid bottom y {t['bottom'][1]}, "
                     f"centre x {(t['x0'][1] + t['x1'][1]) // 2})")
        if solid and not t["bottom"][0] - 3 <= solid[3] <= t["bottom"][2] + 3:
            out.append(f"note: the car's solid bottom is at y {solid[3]}; FM4's wheels stand at y "
                       f"{t['bottom'][0]}..{t['bottom'][2]}")
    else:
        out.append("WARNING: the main profile shot box (3/4 view, x 0..607) is empty: the big car-select view "
                   "would be blank")
    if gap:
        out.append(f"note: pixels in x {gap[0]}..{gap[2]}: x 608..639 is the side view's headroom above the roof; "
                   f"empty in all of FM4's thumbnails, and the car-select strip does not show it")
    if side:
        st = FM4_SIDE_TYPICAL
        out.append(f"dealership/strip side profile (rotated 90 deg CCW): x {side[0]}..{side[2]}, y {side[1]}..{side[3]}"
                   + (f", roof x {side_solid[0]}, wheels x {side_solid[2]}" if side_solid else "")
                   + f" (FM4 median roof x {st['roof x'][1]}, wheels x {st['wheels x'][1]}, nose y "
                     f"{st['front y'][1]}, tail y {st['rear y'][1]})")
        c = THUMB_STRIP_CROP
        if side[1] < c[1] or side[3] > c[3] or side[2] > c[2]:
            out.append(f"note: the strip tile shows x {c[0]}..{c[2]}, y {c[1]}..{c[3]} of the side box; "
                       f"pixels outside are cut off in game")
    else:
        out.append("WARNING: the side-profile box (x 608..767) is empty: the car-select strip and dealership "
                   "thumbnails would be blank")
    return out


def mirror_box(w, rgba, box):
    """Mirror the pixels of box (x0, y0, x1, y1) left-right in place of an RGBA buffer."""
    x0, y0, x1, y1 = box
    out = bytearray(rgba)
    for y in range(y0, y1):
        row = rgba[(y * w + x0) * 4:(y * w + x1) * 4]
        out[(y * w + x0) * 4:(y * w + x1) * 4] = b"".join(row[i:i + 4] for i in range(len(row) - 4, -4, -4))
    return bytes(out)


# Flat colours of the drawn placeholder thumbnail, by FM4 material name (the paint is the car's first
# factory colour): glass dark as model3car.thumbnail draws it, chrome light, trim and undersides dark.
DRAWN_GLASS = (30, 40, 52)
DRAWN_COLOURS = (("taillight", (110, 18, 18)), ("tail_light", (110, 18, 18)), ("headlight", (196, 198, 200)),
                 ("oldhead", (196, 198, 200)), ("chrome", (186, 186, 190)), ("badge", (150, 150, 152)),
                 ("emblem", (150, 150, 152)), ("reflector", (150, 150, 152)), ("mirror", (120, 124, 130)))
DRAWN_DEFAULT = (34, 34, 37)
# Body parts left out of the drawn picture: race / sport upgrades, roll cages, the low-LOD wheel and the
# parts the (opaque) windows hide (a part named <base>b ... is an upgrade when <base>a, the stock one,
# exists).  The engine stays: a blower through the hood shows.
DRAWN_SKIP = re.compile(r"(race|sport)$|^cage|^wheel$|^seat|^steering|^interior")


def paint_colour(h, hz_id):
    """The car's first factory colour (donor Combo_Colors, 0xRRGGBB), lifted a little so a black car
    still reads on the dark car-select background; None when the donor lists none."""
    try:
        r = h.execute("SELECT RGB FROM Combo_Colors WHERE Ordinal=? ORDER BY Sequence LIMIT 1", (hz_id,)).fetchone()
    except Exception:                                                  # noqa: BLE001
        return None
    if not r or r[0] is None:
        return None
    v = int(r[0])
    return tuple(int(28 + c * 0.89) for c in ((v >> 16) & 255, (v >> 8) & 255, v & 255))


def drawn_thumbnail(stage, media, h, hz_id, rep):
    """FM4's 768 x 288 car-select picture drawn from the converted body model (its LOD1, stock parts) on
    tyre discs at the donor's wheel positions, with model3car.py's rasteriser and framing (as fm23car.py
    draws its ports' pictures): a placeholder for a donor without a picture of the car, until FM4's own
    garage render (art\\Thumbnail_<Id>.png) replaces it."""
    import model3car
    body = stage / "media" / "cars" / media / f"{media.lower()}.carbin"
    c = carbin.Carbin.parse(body.read_bytes())
    paint = paint_colour(h, hz_id) or (150, 16, 20)
    names = {p.name for p in c.model.parts}
    glass = {m.lower() for m in carbin.TRANSPARENT_MATERIALS} | {"glass", "window"}

    def colour(mat):
        m = mat.lower()
        if m in ("paint", "body") or m.startswith("paint"):
            return paint
        if m in glass or "glass" in m:
            return DRAWN_GLASS
        return next((c for k, c in DRAWN_COLOURS if k in m), DRAWN_DEFAULT)

    items, used = [], Counter()
    for p in c.model.parts:
        base = re.sub(r"[b-f]$", "", p.name)
        if DRAWN_SKIP.search(p.name.lower()) or (base != p.name and base + "a" in names):
            continue
        pool = p.pool_lod if p.pool_lod.count else p.pool_lod0
        if not pool.count:
            continue
        lods = sorted({s.lod for s in p.subs if s.lod > 0}) or [s.lod for s in p.subs][:1]
        off, hm = hzmodelfix.part_scale(p)
        cache = {}
        for s in p.subs:
            if s.lod != lods[0]:
                continue
            col = colour(s.material)
            for a, b, d in hzmodelfix.tris(s):
                if max(a, b, d) >= pool.count:
                    continue
                pts = []
                for i in (a, b, d):
                    if i not in cache:
                        cache[i] = hzmodelfix.read_pos(pool, i, off, hm)
                    pts.append(cache[i])
                n = model3car.cross(model3car.vsub(pts[1], pts[0]), model3car.vsub(pts[2], pts[0]))
                ln = math.sqrt(model3car.dot(n, n))
                if ln < 1e-12:
                    continue
                items.append([tuple(pts), col, model3car.vscale(n, 1.0 / ln)])
                used[p.name] += 1
    if not items:
        raise SystemExit(f"{body.name}: no triangles to draw a thumbnail from")
    # winding: outward normals point away from the model's centre on the whole (area-weighted)
    allp = [q for it in items for q in it[0]]
    ctr = tuple(sum(q[k] for q in allp) / len(allp) for k in range(3))
    out_sum = sum(model3car.dot(it[2], model3car.vsub(it[0][0], ctr)) for it in items)
    if out_sum < 0:
        for it in items:
            it[2] = model3car.vscale(it[2], -1.0)
    # tyre discs at the donor's wheel centres (CarPartPositions 5-8, physics space: model z = -z)
    wheels = h.execute("SELECT PartId, PartPosX, PartPosY, PartPosZ FROM CarPartPositions WHERE Ordinal=? AND "
                       "PartId BETWEEN 5 AND 8", (hz_id,)).fetchall()
    tyre = h.execute("SELECT FrontTireWidthMM, FrontTireAspect, FrontWheelDiameterIN, RearTireWidthMM, "
                     "RearTireAspect, RearWheelDiameterIN FROM Data_Car WHERE Id=?", (hz_id,)).fetchone()
    for _, x, y, z, in wheels:
        front = z > 0
        w_mm, asp, rim = tyre[0:3] if front else tyre[3:6]
        r = rim * 0.0254 / 2 + w_mm / 1000 * asp / 100
        side = 1.0 if x > 0 else -1.0
        nx = (side, 0.0, 0.0)
        cx = x + side * w_mm / 2000
        seg = 32
        for i in range(seg):
            a0, a1 = 2 * math.pi * i / seg, 2 * math.pi * (i + 1) / seg
            for rad, col, lift in ((r, (22, 22, 22), 0.0), (r * 0.66, (120, 120, 124), 0.002)):
                c0 = (cx + side * lift, y, -z)
                p0 = (c0[0], y + rad * math.sin(a0), -z + rad * math.cos(a0))
                p1 = (c0[0], y + rad * math.sin(a1), -z + rad * math.cos(a1))
                tri = (c0, p0, p1) if model3car.dot(model3car.cross(model3car.vsub(p0, c0), model3car.vsub(p1, c0)),
                                                    nx) > 0 else (c0, p1, p0)
                items.append([tri, col, nx])
    items = [tuple(it) for it in items]
    allp = [q for it in items for q in it[0]]
    atlas = (bytes(4), 1)
    pic = bytearray(THUMB_SIZE[0] * THUMB_SIZE[1] * 4)

    def view_image(view, W, H, fit):
        dv = model3car.norm(view)
        rv = model3car.norm(model3car.cross(model3car.vscale(dv, -1.0), (0.0, 1.0, 0.0)))
        uv = model3car.cross(rv, model3car.vscale(dv, -1.0))
        xs = [model3car.dot(q, rv) for q in allp]
        ys = [model3car.dot(q, uv) for q in allp]
        return model3car.rasterise(items, [atlas], view, 2 * W, 2 * H, fit(min(xs), max(xs), min(ys), max(ys)))

    def fit34(x0, x1, y0, y1):
        # FM4's framing (x 50..555, wheels at y 279); a tall car is fitted to the height (8 px headroom)
        # and centred on x 302 instead of reaching above the picture
        s = min(2 * 505.0 / (x1 - x0), 2 * 271.0 / (y1 - y0))
        left = 2 * 302.5 - (x1 - x0) * s / 2
        return lambda sx, sy: (left + (sx - x0) * s, 2 * 279 - (sy - y0) * s)
    big = model3car.half_rgba(view_image((1.0, 0.42, -1.25), 608, 288, fit34), 1216, 576)
    for y in range(288):
        pic[y * 768 * 4:(y * 768 + 608) * 4] = big[y * 608 * 4:(y + 1) * 608 * 4]

    def fitside(x0, x1, y0, y1):
        # nose to tail over 171 px, wheels at 144; below x 640 of the atlas (the headroom FM4 leaves empty)
        s = min(2 * 171.0 / (x1 - x0), 2 * 110.0 / (y1 - y0))
        left = 2 * 144.5 - (x1 - x0) * s / 2
        return lambda sx, sy: (left + (sx - x0) * s, 2 * 144 - (sy - y0) * s)
    side_img = model3car.half_rgba(view_image((1.0, 0.0, 0.0), 288, 160, fitside), 576, 320)
    for y in range(160):
        for x in range(288):
            o = (y * 288 + x) * 4
            q = ((287 - x) * 768 + 608 + y) * 4
            pic[q:q + 4] = side_img[o:o + 4]
    log(rep, f"  drawn from {body.name} ({sum(used.values()):,} triangles of {len(used)} parts), paint "
             f"#{paint[0]:02X}{paint[1]:02X}{paint[2]:02X}, {len(wheels)} tyre discs")
    return bytes(pic)


def build_thumbnail(src, car_id, stage, args, rep):
    """Thumbnail_<Id>.xds: the user's PNG (--thumbnail, or art\\Thumbnail_<Id>.png next to the stage
    folder), Horizon's with the 3/4 view mirrored (--mirror-thumbnail), or Horizon's as it is.
    The PNG is encoded into Horizon's file as the template (header and fetch constant = FM4's). A
    donor with no picture of the car (Forza Horizon 2 Presents Fast & Furious ships none of its
    new cars'): without art, a picture drawn from the converted model (drawn_thumbnail), also
    written to <out>\\<MediaName>\\Thumbnail_<Id>.png, in FM4's thumbnail texture."""
    log(rep, "thumbnail")
    hz_id = getattr(args, "hz_car_id", None) or car_id          # Horizon's id when the port is renumbered
    tpath = src.hz.joinpath("media", "ui", "Textures.zip")
    data = None
    if tpath.is_file():
        tz = FZip(tpath)
        info = next(tz.infos([f"Thumbnails/Thumbnail_{hz_id}.xds"]), None)
        data = tz.read(info) if info is not None else None
        tz.close()
    if data is None:
        import model3car
        art = stage.parent / "art" / f"Thumbnail_{car_id}.png"
        png = Path(args.thumbnail) if args.thumbnail else (art if art.is_file() else None)
        if png is not None:
            w, h_, rgba, has_alpha = xds.read_png(png)
            if (w, h_) != THUMB_SIZE:
                raise SystemExit(f"{png}: {w}x{h_}; a thumbnail is {THUMB_SIZE[0]}x{THUMB_SIZE[1]}")
            for line in thumbnail_layout(w, h_, rgba, has_alpha):
                log(rep, "  " + line)
            what = f"from {png} (user art)"
        else:
            if args.mirror_thumbnail:
                raise SystemExit(f"--mirror-thumbnail: the donor has no Thumbnail_{hz_id}.xds")
            log(rep, f"  the donor has no Thumbnail_{hz_id}.xds: drawn from the model")
            h, _ = hzcar_db.donor_db(args, getattr(args, "game", "fh1"))
            rgba = drawn_thumbnail(stage, stage.parent.name, h, hz_id, rep)
            xds.write_png(stage.parent / f"Thumbnail_{car_id}.png", THUMB_SIZE[0], THUMB_SIZE[1], rgba)
            for line in thumbnail_layout(THUMB_SIZE[0], THUMB_SIZE[1], rgba):
                log(rep, "  " + line)
            what = ("PLACEHOLDER: drawn from the model (flat colours, tyre discs; no art\\Thumbnail_<Id>.png yet: "
                    "FM4's own garage render replaces it)")
        data = model3car.thumbnail_xds(rgba)
        p = stage / "media" / "UI" / "Textures" / "Thumbnails" / f"Thumbnail_{car_id}.xds"
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        log(rep, f"  Thumbnail_{car_id}.xds {len(data):,} bytes, {what}")
        return
    tmpl = xds.Xds(data, f"Horizon Thumbnail_{hz_id}.xds")
    if tmpl.fetch.dwords != THUMB_FETCH:
        raise SystemExit(f"Horizon's Thumbnail_{hz_id}.xds has fetch constant {data[0x1C:0x34].hex()}, "
                         f"not FM4's thumbnail constant")
    art = stage.parent / "art" / f"Thumbnail_{car_id}.png"
    png = Path(args.thumbnail) if args.thumbnail else None
    if png is None and not args.mirror_thumbnail and art.is_file():
        png = art
    if png is not None:
        w, h, rgba, has_alpha = xds.read_png(png)
        if (w, h) != THUMB_SIZE:
            raise SystemExit(f"{png}: {w}x{h}; a thumbnail is {THUMB_SIZE[0]}x{THUMB_SIZE[1]}")
        for line in thumbnail_layout(w, h, rgba, has_alpha):
            log(rep, "  " + line)
        data = tmpl.encode_rgba(w, h, rgba)
        what = f"from {png} (user art)"
    elif args.mirror_thumbnail:
        w, h, rgba = tmpl.decode_rgba()
        data = tmpl.encode_rgba(w, h, mirror_box(w, rgba, THUMB_34_BOX))
        what = ("Horizon's with the 3/4 view mirrored to face right like FM4's (--mirror-thumbnail; "
                "badges, lettering and the steering-wheel side are mirrored too)")
    else:
        what = "Horizon's, unchanged (3/4 view faces left, unlike FM4's)"
    p = stage / "media" / "UI" / "Textures" / "Thumbnails" / f"Thumbnail_{car_id}.xds"
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(data)
    log(rep, f"  Thumbnail_{car_id}.xds {len(data):,} bytes, {what}")


def _over(rgba, w, box, bg):
    """RGB of box composited over a grey level (straight alpha, as the game's SrcAlpha blend)."""
    x0, y0, x1, y1 = box
    out = bytearray()
    for y in range(y0, y1):
        for x in range(x0, x1):
            r, g, b, a = rgba[(y * w + x) * 4:(y * w + x) * 4 + 4]
            out += bytes(((c * a + bg * (255 - a)) // 255) for c in (r, g, b)) + b"\xFF"
    return out


def thumbnail_cmd(args):
    w, h, rgba, has_alpha = xds.read_png(args.png)
    print(f"{args.png}: {w}x{h}" + ("" if has_alpha else " (no alpha channel)"))
    if (w, h) != THUMB_SIZE:
        print(f"  WARNING: a thumbnail is {THUMB_SIZE[0]}x{THUMB_SIZE[1]}")
        return 1
    lines = thumbnail_layout(w, h, rgba, has_alpha)
    for line in lines:
        print("  " + line)
    if args.preview:
        # big view (3/4 box at 1:1) above the strip tile (strip crop rotated 90 degrees clockwise)
        bw = THUMB_34_BOX[2]
        big = _over(rgba, w, THUMB_34_BOX, 128)
        c = THUMB_STRIP_CROP
        crop = _over(rgba, w, (c[0], c[1], c[2] + 1, c[3] + 1), 96)
        cw, ch = c[2] + 1 - c[0], c[3] + 1 - c[1]
        tw, th = ch, cw                                       # rotated: width = crop height
        img = bytearray(b"\x20\x20\x20\xFF" * (bw * (h + 8 + th)))
        for y in range(h):
            img[y * bw * 4:(y + 1) * bw * 4] = big[y * bw * 4:(y + 1) * bw * 4]
        for ty in range(th):                                  # clockwise: tile (tx, ty) <- crop (ty, ch-1-tx)
            for tx in range(tw):
                s = ((ch - 1 - tx) * cw + ty) * 4
                o = ((h + 8 + ty) * bw + tx) * 4
                img[o:o + 4] = crop[s:s + 4]
        xds.write_png(args.preview, bw, h + 8 + th, bytes(img))
        print(f"  preview: {args.preview} (top: big car-select view, {bw}x{h}; bottom: strip tile, {tw}x{th})")
    return 1 if any(line.startswith("WARNING") for line in lines) else 0


# ----------------------------------------------------------------------------------------------
# Strings

def build_strings(src, car_id, dc_names, out_zip, rep, base=None):
    """FM4's newest string tables for every language, plus the car's two names from Horizon.
    The tables are whole-table replacements, so the pack of highest string priority must hold every
    ported car's names: `base` (--strings-base) builds on another port's string zip instead."""
    if base:
        base_zip = Path(base)
        pri = int(base_zip.stem.rsplit("_", 1)[1])
        log(rep, f"strings: base {base_zip} (priority {pri}, given with --strings-base)")
    else:
        pri, base_zip = src.newest_fm4_strings()
        log(rep, f"strings: base {base_zip.name} (priority {pri}, the newest FM4 tables)")
    z = FZip(base_zip)
    entries = []
    added = Counter()
    for info in z.infos():
        data = z.read(info)
        lang, _, table = info.filename.partition("/")
        if table.lower() == "data_car.str":
            t = strtable.StrTable(data)
            hz_zip = src.hz.joinpath("media", "stringtables", f"{lang}.zip")
            if not hz_zip.is_file():
                hz_zip = next((p for p in (src.hz / "media" / "stringtables").glob("*.zip")
                               if p.stem.lower() == lang.lower()), None)
            if hz_zip is None:
                # FH2-360 ships 12 of FM4's 16 languages (no cz, HU, KO, nl); FM4's own car names in
                # those four are its EN ones
                hz_zip = src.hz.joinpath("media", "stringtables", "EN.zip")
                log(rep, f"  strings: {lang}: no such table in the donor game, its EN names")
            hz_tab = None
            if hz_zip:
                hz_z = FZip(hz_zip)
                hz_tab = strtable.StrTable(hz_z.read(next(hz_z.infos(["Data_Car.str"]))))
                hz_z.close()
            for name, sid, hz_sid in dc_names:
                key = int(sid[2:]) & 0xFFFF
                if strtable.key_hash(name) != key:
                    raise SystemExit(f"{name}: Horizon key 0x{key:04X} is not the hash of the name")
                # the text the car's own Data_Car reference names (FH1's Civic Si '86 and FH2's Mustang '69
                # point at IDS_DisplayName_1<id>)
                text = hz_tab.text.get(int(hz_sid[2:]) & 0xFFFF) if hz_tab else None
                if not text:
                    raise SystemExit(f"{lang}: {name} has no text in Horizon's table")
                t.add(name, text)
                added[lang] += 1
            data = t.to_bytes()
            check = strtable.StrTable(data)
            for name, sid, _ in dc_names:
                assert check.names.get(int(sid[2:]) & 0xFFFF) == name
        entries.append((info.filename, data))
    z.close()
    write_zip(out_zip, entries)
    n = check_layout(out_zip)
    langs = sorted(added)
    log(rep, f"  {out_zip.name}: {n} tables; Data_Car.str + {len(dc_names)} names in {len(langs)} languages "
             f"({', '.join(langs)})")
    return pri, base_zip


# ----------------------------------------------------------------------------------------------
# Package

def content_header(package, display, license_mask):
    """The .header the runtime's ContentManager writes next to an installed package:
    XCONTENT_AGGREGATE_DATA (0x148 bytes, big-endian fields) + the license mask (native u32)."""
    b = bytearray(0x148)
    struct.pack_into(">II", b, 0, 1, 2)                     # device id (HDD), content type 2
    disp = display.encode("utf-16-be")[:254]
    b[8:8 + len(disp)] = disp
    fn = package.encode("ascii")
    if len(fn) > 42:
        raise SystemExit("package name longer than 42 characters")
    b[0x108:0x108 + len(fn)] = fn
    struct.pack_into(">Q", b, 0x138, 0)                     # xuid 0: marketplace content is shared
    struct.pack_into(">I", b, 0x140, TITLE_ID)
    return bytes(b) + (struct.pack("<I", license_mask) if license_mask else b"")


def countdown_anchor_of(args, media, game):
    """(registry countdown_anchor, the donor cockpit's grips' midpoint) for hzcar_db.convert, or None."""
    rule = getattr(args, "countdown_anchor", None)
    return (rule, hzcar_db.donor_cockpit_grips(media, game, args.hz_root)) if rule else None


def build(args):
    if getattr(args, "fm4_store", None):
        # FM4ever Setup: the FM4 packs as installed in the content store, where a donor not on disc 1 is read
        # (model3car.fm4_pack_zip: fix_placeholder_collision's sibling)
        import model3car
        model3car.FM4_STORE = args.fm4_store
    src = Sources(args)
    media = args.media
    cfg = CARS.get(media, {})
    out_root = Path(args.out) / (media + args.tag)
    stage = out_root / "stage"
    pack_root = out_root / "pack"
    package = args.package
    pkg = pack_root / package
    for d in (stage, pkg):
        if d.exists():
            shutil.rmtree(d)
    rep = []
    game = getattr(args, "game", "fh1")
    donor = "Forza Horizon" if game != "fm3" else hzcar_db.GAME_NAMES[game]
    log(rep, f"== {media}: {donor} -> FM4 ({args.offer}.puboffer, package {package})")
    if dash_page_of(args) and (game != "fm3" or getattr(args, "dash_from", None)):
        raise SystemExit("dash_page: for an FM3 port, and not together with dash_from")
    if game == "fm3" and not args.no_strings:
        raise SystemExit("an FM3 port takes its names from the shared strings pack: add --no-strings")

    # database first: it names the car id and fails early on clashes
    f, fp = hzcar_db.fm4_db(args)
    h, hp = hzcar_db.donor_db(args, game)
    hz_id = hzcar_db.car_id_of(h, media)
    car_id = args.car_id or hz_id                      # FM4 id: Horizon's unless renumbered (13.2)
    args.hz_car_id = hz_id
    if car_id != hz_id and not args.no_strings:
        raise SystemExit("a renumbered car takes its names from the shared strings pack: add --no-strings")
    others = hzcar_db.ports_db(args.other_patches) if args.other_patches else None
    db_rep = OrderedDict()
    rows = hzcar_db.convert(f, h, hz_id, args.offer, int(args.offer_id, 16), [args.mapping_id], db_rep,
                            new_id=car_id, others=others, names=args.string_names, pi_display=args.pi_display,
                            pi_index=args.pi_index,
                            sibling=args.sibling or cfg.get("sibling"), pi_offset=args.pi_offset,
                            sibling_variant=args.sibling_variant, make=args.make, game=game,
                            classify=classify_of(args),
                            stripe_tints=carbin.parse_map(getattr(args, "stripe_tints", None)) or None,
                            drag_from_sibling=getattr(args, "drag_from_sibling", None),
                            torque_from_sibling=getattr(args, "torque_from_sibling", None),
                            card_ratings=getattr(args, "card_ratings", None),
                            chase_camera=getattr(args, "chase_camera", None),
                            countdown_anchor=countdown_anchor_of(args, media, game),
                            tire_compounds_from=getattr(args, "tire_compounds_from", None),
                            rows_from_sibling_groups=(json.loads(args.rows_from_sibling)
                                                      if getattr(args, "rows_from_sibling", None) else None),
                            kit_maker_fix=getattr(args, "kit_maker_rule", False),
                            kit_makers=json.loads(args.kit_makers) if getattr(args, "kit_makers", None) else None,
                            kit_parts=json.loads(args.kit_parts) if getattr(args, "kit_parts", None) else None,
                            countdown_forward=getattr(args, "countdown_forward", None),
                            eye_raise=getattr(args, "eye_raise", None))
    if args.string_names and not args.no_strings:
        raise SystemExit("--string-names are the shared strings pack's names: add --no-strings")
    patch = stage / "media" / "db" / "patch" / f"{args.offer * 1000}_merge.slt"
    hzcar_db.write_patch(f, rows, patch)
    log(rep, f"database: {patch.name}, {db_rep['fm4 rows']} rows in {db_rep['fm4 tables']} tables "
             f"(from {db_rep['horizon rows']} {'Horizon' if game != 'fm3' else 'FM3'} rows)")
    for k in ("car id renumbered", "make", "family ids FM4 does not list", "strings", "renumbered",
              "shared engines kept as FM4 has them", "shared drivetrains kept as FM4 has them", "leaf rows renumbered",
              "IsUnicorn", "PI", "ratings to FM4's scale", "steering", "classification", "FM3 fills", "cockpit eye",
              "spec columns the donor leaves at -1", "chase camera", "countdown camera", "countdown camera forward",
              "cockpit eye moved") \
            + hzcar_db.PHYSICS_REPORT_KEYS:
        if k in db_rep:
            log(rep, f"  {k}: {db_rep[k]}")
    dc = rows["Data_Car"][0]
    args.stock_rim_in = min(dc["FrontWheelDiameterIN"], dc["RearWheelDiameterIN"])   # hzmodelfix.fit_small_rim
    hz_sids = h.execute("SELECT DisplayName, ModelShort FROM Data_Car WHERE Id=?", (hz_id,)).fetchone()
    dc_names = [(f"IDS_DisplayName_{car_id}", dc["DisplayName"], hz_sids[0]),
                (f"IDS_ModelShort_{car_id}", dc["ModelShort"], hz_sids[1])]

    # models and files
    known = carbin.known_materials_from(src.fm4, [args.materials] if Path(args.materials).is_file() else [])
    if game == "fm3":
        build_files_fm3(src, media, car_id, stage, args, rep, known, h)
        return finish_pack(args, src, media, car_id, cfg, stage, pkg, pack_root, out_root, package, rep, dc_names)
    material_map = dict(carbin.HZ_MATERIAL_MAP)
    sib = args.sibling or cfg.get("sibling")
    if sib:
        material_map.update(sibling_overrides(src, sib, rep))
    if args.material_map:
        # per-car choices of the registry (material_map), after the sibling's: e.g. the Alpine A110's
        # LOD0 lamp interiors in FH2's retired `deprecated` material
        for a, b in carbin.parse_map(args.material_map).items():
            material_map[a] = b or None
            log(rep, f"  material map (this car): {a} -> {b or 'dropped'}")
    lamp_file = build_files(src, media, car_id, stage, material_map, args, rep, known)
    return finish_pack(args, src, media, car_id, cfg, stage, pkg, pack_root, out_root, package, rep, dc_names,
                       lamp_file=lamp_file)


def finish_pack(args, src, media, car_id, cfg, stage, pkg, pack_root, out_root, package, rep, dc_names,
                lamp_file=None):
    """The package around the staged files: main zip, loose folder, strings (or none), .header, report.  `lamp_file`
    (lamp_step), when there is one, goes to the loose folder."""
    dz = pkg / "Media" / "DLCZips"
    dz.mkdir(parents=True, exist_ok=True)
    (pkg / "Media" / f"{args.offer}.puboffer").write_bytes(b" \r\n")
    main_zip = dz / f"{args.offer}_pri_65.zip"
    ents = []
    for p in sorted((p for p in stage.rglob("*") if p.is_file()), key=lambda p: p.relative_to(stage).as_posix().lower()):
        ents.append((p.relative_to(stage).as_posix(), p.read_bytes()))
    n = write_zip(main_zip, ents, deflate=CAR_PACKAGE_DEFLATE)  # Deflate: FM4 reads car packages so
    check_layout(main_zip)
    log(rep, f"package: {main_zip.name} {n} entries, {main_zip.stat().st_size:,} bytes (stored)")
    # The loose folder of the same name, as every FM4 pack has (theirs hold FMOD banks).  The game
    # mounts it as a host-directory device next to the zip (0x8243253C loop), and the database-patch
    # and badge scans then log NtCreateFile probes for it; zip devices answer from their central
    # directory and log nothing.  Empty here: it only gives the run log a line per mounted pack.
    (dz / f"{args.offer}_pri_65").mkdir(exist_ok=True)
    if getattr(args, "small_rim_xml", None):
        # Read by the host (fm4\src\game\small_rim.cpp), beside the package's zip
        dst = dz / f"{args.offer}_pri_65" / "Media" / "Wheels" / media / hzmodelfix.SMALL_RIM_MARKER
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(args.small_rim_xml)







    if args.no_strings:
        # The names come from the shared strings pack (hzstrings.py); with no
        # string zip the pack has neither zipmount.xml nor stringtables.xml, like the unicorn pack
        # (confirmed in game) - nothing else in it is named by either file.
        nm = args.string_names or (f"IDS_DisplayName_{car_id}", f"IDS_ModelShort_{car_id}")
        log(rep, f"strings: none in this pack (--no-strings); {nm[0]} / {nm[1]} come from the shared strings pack")
    else:
        str_pri = 25000 + args.offer
        pri, base_zip = build_strings(src, car_id, dc_names, dz / f"StringTables_pri_{str_pri}.zip", rep,
                                      base=args.strings_base)
        if str_pri <= pri:
            raise SystemExit(f"string priority {str_pri} does not beat the newest FM4 tables ({pri})")
        shutil.copyfile(base_zip.parent / "stringtables.xml", dz / "stringtables.xml")
        (dz / "zipmount.xml").write_text(
            '<?xml version="1.0" ?>\r\n<zipmount>\r\n'
            f'   <zip Name="StringTables_pri_{str_pri}.zip" Mount="game:\\Media\\StringTables\\"  />\r\n'
            '</zipmount>\r\n', encoding="ascii", newline="")
    display = args.display or cfg.get("display", media)
    hdr = pack_root / f"{package}.header"
    hdr.write_bytes(content_header(package, display, args.license))
    log(rep, f"  {hdr.name}: '{display}', license mask {args.license}")
    (out_root / "report.txt").write_text("\n".join(rep) + "\n", encoding="utf-8")
    print(f"pack: {pkg}")
    return 0


# ----------------------------------------------------------------------------------------------
# Verify / install

# The countdown's in-car camera: FM4's 321Cams.xml cut at PartId 9 +
# hzcar_db.COUNTDOWN_OFFSET.  Measured as the elevation of the cockpit's steering_wheel top from it, FM4's 313 disc cars
# lie at median -4.1 degrees, 95 % -2.3, max +0.8; above that the camera looks through the wheel's top.
COUNTDOWN_RIM_LIMIT = 0.8


def countdown_rim_elevation(cb, p9):
    """Degrees above the countdown camera's level of the highest steering_wheel point more than 15 cm ahead of it
    (cockpit model `cb`, PartId 9 `p9` in physics space), or None without one."""
    o = hzcar_db.COUNTDOWN_OFFSET
    cam = (p9[0] + o[0], p9[1] + o[1], -(p9[2] + o[2]))          # model space, front -z
    best = None
    for p in cb.model.parts:
        if p.name.lower() != "steering_wheel":
            continue
        pool = p.pool_lod0 if p.pool_lod0.count else p.pool_lod
        if not pool.count:
            continue
        f = p.floats()
        mag = math.sqrt(sum(x * x for x in f[6:9]))
        n = pool.stride // 2
        vals = struct.unpack(f">{pool.count * n}h", pool.data[:pool.count * pool.stride])
        for i in range(pool.count):
            x, y, z, w = (v / 32767.0 for v in vals[i * n:i * n + 4])
            fwd = cam[2] - (f[2] + z * w * mag)
            if fwd > 0.15:
                e = math.degrees(math.atan2(f[1] + y * w * mag - cam[1], fwd))
                best = e if best is None else max(best, e)
    return best


def verify(args):
    pkg = Path(args.pack)
    problems = []
    print(f"== verify {pkg}")
    pub = list((pkg / "Media").glob("*.puboffer"))
    if len(pub) != 1 or pub[0].read_bytes() != b" \r\n":
        problems.append("Media\\<n>.puboffer missing or not the 3-byte marker")
    offer = int(pub[0].stem) if pub else None
    dz = pkg / "Media" / "DLCZips"
    for x in ("zipmount.xml", "stringtables.xml"):
        if not (dz / x).exists():
            print(f"  {x}: none (a pack without strings, built with --no-strings)")
            continue
        try:
            ET.parse(dz / x)
        except Exception as e:                                  # noqa: BLE001
            problems.append(f"{x}: {e}")
    mounts = [z.get("Name") for z in ET.parse(dz / "zipmount.xml").getroot()] if (dz / "zipmount.xml").exists() else []
    for m in mounts:
        if not (dz / m).exists():
            problems.append(f"zipmount.xml names {m}, which is missing")
    main = dz / f"{offer}_pri_65.zip"
    n = check_layout(main)
    print(f"  {main.name}: {n} entries, CRC-32 and 0x1123 offsets OK")
    if not (dz / f"{offer}_pri_65").is_dir():
        problems.append(f"loose folder {offer}_pri_65 missing (no run-log probe line without it)")
    pri_names = [p.name for p in dz.iterdir() if "_pri_" in p.name]
    for nm in pri_names:
        stem = nm.split("_pri_", 1)[1].split(".", 1)[0]
        if not stem.isdigit() or int(stem) == 0:
            problems.append(f"{nm}: the game reads the priority after _pri_ up to '.' (0x8243253C); got {stem!r}")
    print(f"  DLCZips entries the game mounts: {', '.join(sorted(pri_names))}")
    z = FZip(main)
    names = [i.filename for i in z.infos()]
    known = carbin.known_materials_from(args.fm4_root, [args.materials] if Path(args.materials).is_file() else [])
    media = next((nm.split("/")[2] for nm in names if nm.lower().startswith("media/cars/")), None)
    sib = args.sibling or CARS.get(media, {}).get("sibling")
    sib_zip = Path(args.fm4_root) / "media" / "cars" / f"{sib}.zip" if sib else None
    sib_models = {}
    if sib_zip and sib_zip.is_file():
        sz = FZip(sib_zip)
        for i in sz.infos(["*.carbin"]):
            sib_models[i.filename.split("/")[-1].lower().replace(sib.lower(), "@")] = carbin.Carbin.parse(sz.read(i))
    bodies = {}
    for info in z.infos(["*.carbin"]):
        c = carbin.Carbin.parse(z.read(info))
        parts = info.filename.lower().split("/")
        if len(parts) == 4 and parts[:2] == ["media", "cars"] and parts[3] == f"{parts[2]}_lod0.carbin":
            bodies[parts[2]] = c
        probs = carbin.check(c, strict_rev=carbin.FM4, known_materials=known)
        st = carbin.stats(c)
        key = info.filename.split("/")[-1].lower().replace(media.lower(), "@") if media else None
        like = sib_models.get(key) if "/cars/" in info.filename.lower() else None
        extra = ""
        if like is not None:
            ls = carbin.stats(like)
            extra = (f"; FM4 {sib}: {ls['parts']} parts, {ls['subsections']} subsections, "
                     f"{ls['pool_lod0_vertices'] + ls['pool_lod_vertices']:,} vertices, "
                     f"index sizes {dict(ls['index_sizes'])}")
        print(f"  {info.filename}: FM4 walk OK, {st['parts']} parts, {st['subsections']} subsections, "
              f"{st['pool_lod0_vertices'] + st['pool_lod_vertices']:,} vertices, index sizes "
              f"{dict(st['index_sizes'])}{extra}")
        for p in probs:
            problems.append(f"{info.filename}: {p}")
    for x in ("carattribs.xml", "shadersettings.xml", "physics/maxdata.xml", "liverymasks/masks.xml"):
        ent = [nm for nm in names if nm.lower().endswith(x) and "/cars/" in nm.lower()]
        for e in ent:
            ET.fromstring(z.read(e))
    # FM4's livery load waits for Masks.xml and at least one mask picture (BLANK_MASK_NAME); every port's car
    # folder has both
    for car in sorted({nm.split("/")[2] for nm in names
                       if nm.lower().startswith("media/cars/") and nm.count("/") == 3 and nm.lower().endswith(".carbin")}):
        masks = [nm for nm in names if nm.lower().startswith(f"media/cars/{car.lower()}/liverymasks/")]
        if not any(nm.lower().endswith("/masks.xml") for nm in masks):
            problems.append(f"{car}: liverymasks\\masks.xml missing (the paint shop's livery load has no mask layout)")
        if not mask_pictures(masks):
            problems.append(f"{car}: liverymasks\\ has no mask picture: FM4's livery load never finishes (the paint "
                            "shop stays on its loading screen)")
        # FM4 collides the body through maxdata.xml's spheres (MIN_COLL_SPHERES)
        md = next((nm for nm in names if nm.lower() == f"media/cars/{car.lower()}/physics/maxdata.xml"), None)
        md_text = z.read(md).decode("latin-1") if md else ""
        sph = game_spheres(md_text)
        if len(sph) > MAX_COLL_SPHERES:
            print(f"  note: {car}: {len(sph)} collision spheres; FM4 reads the first {MAX_COLL_SPHERES}")
        if md is None:
            problems.append(f"{car}: physics\\maxdata.xml missing (no body collision)")
        elif len(sph) < MIN_COLL_SPHERES or not any(s[4] & 2 for s in sph):
            problems.append(f"{car}: physics\\maxdata.xml has {len(sph)} collision spheres"
                            f"{'' if any(s[4] & 2 for s in sph) else ', none a body sphere (Flags 2)'}: the body "
                            f"goes through walls and cars (FM4's own cars have 26-42; Horizon's placeholder has 4)")
        else:
            body = bodies.get(car.lower())
            P = body_points(body, collision_frame_z(md_text)) if body is not None else []
            if not P:
                problems.append(f"{car}: no LOD0 body model to check the collision spheres against")
            else:
                walls = wall_sectors(wall_intrusion(wall_profile(P), sph), heights=(0.6, None))
                over = {k: v for k, v in walls.items() if v > COLL_WALL_LIMIT[k]}
                if over:
                    problems.append(f"{car}: a wall reaches deeper into the body before it meets a collision sphere "
                                    "than on any of FM4's own cars: " + ", ".join(
                                        f"{k} {v:.2f} m (FM4's worst {COLL_WALL_LIMIT[k]})" for k, v in over.items()))
                gap = coll_gaps(wall_intrusion(wall_profile(P), sph))
                wide = {k: v for k, v in gap.items() if v > COLL_GAP_LIMIT[k]}
                if wide:
                    print(f"  note: {car}: walls stop further short of the body than on any of FM4's own cars: "
                          + ", ".join(f"{k} {v:.2f} m (FM4's worst {COLL_GAP_LIMIT[k]})" for k, v in wide.items()))
    # the digital dash (hzdash.py): FM4's .fbf revision and fonts, every texture the scene loads present
    dash = [nm for nm in names if media and nm.lower().startswith(f"media/cars/{media.lower()}/digitalgauge/")]
    if dash:
        lower = {nm.lower() for nm in names}
        refs = 0
        shared = None
        for nm in dash:
            data = z.read(nm)
            # args.dash_defaults (fm23car verify, registry dash_static_texts): the scene's text nodes may keep a default
            # text on purpose - the AMG ONE's "0.0" in its centre screen, which FM4 drew only that way
            problems += [f"{nm}: {p}" for p in hzdash.check_fm4(nm, data, bool(getattr(args, "dash_defaults", False)))]
            if nm.lower().endswith(".fbf"):
                for car, tex in hzdash.texture_refs(data):
                    refs += 1
                    if f"media/cars/{car}/digitalgauge/{tex}.xds".lower() not in lower:
                        problems.append(f"{nm}: loads {car}\\DigitalGauge\\{tex}, which the pack does not have")
                # FM3 scenes also load FM4's own shared dash textures (media\cars\Shared.zip)
                for rel in hzdash.shared_refs(data):
                    refs += 1
                    if shared is None:
                        try:
                            shared = hzdash.fm4_shared_names(args.fm4_root)
                        except hzdash.DashError as e:
                            problems.append(f"{nm}: {e}")
                            shared = {}
                    if shared and rel not in shared:
                        problems.append(f"{nm}: loads Shared\\Dashboards\\{rel}, which FM4's Shared.zip does not have")
        if not any(nm.lower().endswith(f"/dash_{media.lower()}.fbf") for nm in dash):
            problems.append(f"digitalgauge\\ has no dash_{media.lower()}.fbf (the name the game loads)")
        print(f"  digital dash: {len(dash)} files; FM4's .fbf revision and fonts; {refs} texture references present")
    patch = next((nm for nm in names if nm.lower().startswith("media/db/patch/")), None)
    if patch is None:
        problems.append("no database patch in the main zip")
    else:
        tmp = Path(args.tmp) / Path(patch).name
        tmp.parent.mkdir(parents=True, exist_ok=True)
        tmp.write_bytes(z.read(patch))
        f, _ = hzcar_db.fm4_db(args)
        pdb = hzcar_db.connect_ro(tmp)
        car = pdb.execute("SELECT Id, DisplayName, ModelShort FROM Data_Car").fetchone()
        p9 = pdb.execute("SELECT PartPosX, PartPosY, PartPosZ FROM CarPartPositions WHERE Ordinal=? AND PartId=9",
                         (car[0],)).fetchone()
        pdb.close()
        # the countdown's in-car camera against the steering wheel
        ck = next((nm for nm in names if media and nm.lower() == f"media/cars/{media.lower()}/{media.lower()}_cockpit.carbin"),
                  None)
        if ck and p9:
            ck_model = carbin.Carbin.parse(z.read(ck))













            el = countdown_rim_elevation(ck_model, p9)
            if el is None:
                print("  countdown camera: no steering_wheel part ahead of it to check")
            elif el > COUNTDOWN_RIM_LIMIT:
                problems.append(f"the countdown's in-car camera sees the steering wheel's top {el:+.1f} degrees above its "
                                f"level, higher than on any of FM4's own cars ({COUNTDOWN_RIM_LIMIT:+.1f}): it looks through "
                                "the wheel (PartId 9 off the cockpit's grips; registry countdown_anchor)")
            else:
                print(f"  countdown camera: the steering wheel's top {el:+.1f} degrees "
                      + ("(above FM4's 95 %, -2.3)" if el > -2.3 else "(FM4's median -4.1)"))
        sid = f.execute("SELECT Id FROM Data_Car WHERE MediaName=?", (sib,)).fetchone() if sib else None
        probs, notes = hzcar_db.check_car(f, tmp, car[0], sid[0] if sid else None)
        for nn in notes:
            print("  " + nn)
        problems += probs
        sz = next((m for m in mounts if m.lower().startswith("stringtables_pri_")), None)
        if sz:
            s = FZip(dz / sz)
            langs = 0
            for i in s.infos(["*/Data_Car.str"]):
                t = strtable.StrTable(s.read(i))
                for col in (car[1], car[2]):
                    k = int(col[2:]) & 0xFFFF
                    if k not in t.text:
                        problems.append(f"{i.filename}: string {col} missing")
                langs += 1
            print(f"  {sz}: the car's names present in {langs} languages; EN: "
                  f"{strtable.StrTable(s.read('EN/Data_Car.str')).text.get(int(car[1][2:]) & 0xFFFF)!r} / "
                  f"{strtable.StrTable(s.read('EN/Data_Car.str')).text.get(int(car[2][2:]) & 0xFFFF)!r}")
        thumb = f"media/UI/Textures/Thumbnails/Thumbnail_{car[0]}.xds"
        if thumb.lower() not in {nm.lower() for nm in names}:
            problems.append(f"{thumb} missing from the main zip")
        else:
            tx = xds.Xds(z.read(thumb), thumb)
            if tx.fetch.dwords != THUMB_FETCH or len(tx.data) != 0x34 + tx.level_bytes:
                problems.append(f"{thumb}: not FM4's thumbnail layout (768x288 k_8_8_8_8, 884,788 bytes)")
            else:
                tw, th, trgba = tx.decode_rgba()
                lines = thumbnail_layout(tw, th, trgba)
                print(f"  {thumb}: FM4 thumbnail constant, decodes; " + "; ".join(lines[:2]))
                problems += [f"{thumb}: {line}" for line in lines if line.startswith("WARNING")]
    hdr = pkg.parent / f"{pkg.name}.header"
    if hdr.is_file():
        h = hdr.read_bytes()
        ok = len(h) in (0x148, 0x14C) and struct.unpack_from(">II", h, 0) == (1, 2) and \
            h[0x108:0x108 + len(pkg.name)].decode("ascii") == pkg.name and struct.unpack_from(">I", h, 0x140)[0] == TITLE_ID
        print(f"  {hdr.name}: {'OK' if ok else 'BAD'} ({len(h)} bytes, license "
              f"{struct.unpack_from('<I', h, 0x148)[0] if len(h) == 0x14C else 0})")
        if not ok:
            problems.append(".header is not an XCONTENT_AGGREGATE_DATA for this package")
    else:
        problems.append(f"{hdr} missing")
    for p in problems:
        print("  PROBLEM " + p)
    print("OK" if not problems else f"{len(problems)} problem(s)")
    return 1 if problems else 0


RACETEST_PACKAGE = "4d530910480f4198"
RACETEST_OFFER = 4198


def racetest(args):
    """A TEST-ONLY package that puts a port on the grid of the test profile's opening race (event 500,
    Races 1053, the first-run flow a scripted run reaches): `UPDATE EventParticipants SET
    Ordinal=<car id> WHERE EventID=500` in a loose <offer>_pri_65\\media\\db\\patch\\<n>_execute.sql, as
    fm3track.py's track test pack does for the race's track.  The player's own car
    there is FM4's 458 Italia, which no database row of the event names (ForzaProfile.sch's ShowroomCar
    default is 1131, likely the source [I]); the seven AI cars are the event's participants."""
    out = Path(args.out) / "_racetest"
    pkg = out / "pack" / RACETEST_PACKAGE
    if pkg.exists():
        shutil.rmtree(pkg)
    media = pkg / "Media"
    patch = media / "DLCZips" / f"{RACETEST_OFFER}_pri_65" / "media" / "db" / "patch"
    patch.mkdir(parents=True, exist_ok=True)
    (media / f"{RACETEST_OFFER}.puboffer").write_bytes(b" \r\n")
    n = RACETEST_OFFER * 1000 + 999          # above every car pack's patch (offer x 1000), below 900000000
    sql = f"UPDATE EventParticipants SET Ordinal={args.car_id} WHERE EventID={args.event};"
    (patch / f"{n}_execute.sql").write_bytes(sql.encode("ascii"))
    (out / "pack" / f"{RACETEST_PACKAGE}.header").write_bytes(
        content_header(RACETEST_PACKAGE, f"FM4ever TEST: car {args.car_id} in event {args.event}", 1))
    print(f"built {pkg}\n  {n}_execute.sql: {sql}")
    return 0


def long_path(p):
    """Windows: `p` as an absolute \\\\?\\ path, so files deeper than MAX_PATH open without the system's
    long-path setting (off by default). An installed pack's files reach 178 characters below the
    user folder, so a portable install in a folder of ~80 characters or more failed (a tester's
    Downloads\\FM4ever_test_build_0.4.10\\FM4ever_test_build_0.4.10\\). Elsewhere: as is."""
    if os.name != "nt":
        return Path(p)
    s = os.path.abspath(str(p))
    if s.startswith("\\\\?\\"):
        return Path(s)
    return Path("\\\\?\\UNC\\" + s[2:] if s.startswith("\\\\") else "\\\\?\\" + s)


def content_paths(root, package):
    base = long_path(root) / "0000000000000000" / f"{TITLE_ID:08X}"
    return base / "00000002" / package, base / "Headers" / "00000002" / f"{package}.header"


def guard_profile(root, allow):
    r = Path(root).resolve()
    if r == (DATA / "user").resolve() and not allow:
        raise SystemExit("refusing to touch data\\user (the player's save); use data\\user-test, or pass "
                         "--allow-player-profile if the user asked for it")


def install(args):
    guard_profile(args.root, args.allow_player_profile)
    pkg = long_path(args.pack)  # the built pack: as deep as the install below the converter's folder
    dst, hdr = content_paths(args.root, pkg.name)
    from pack_install import replace_package
    replace_package(pkg, dst)  # the installed one stays until the new copy is complete
    hdr.parent.mkdir(parents=True, exist_ok=True)
    src_hdr = pkg.parent / f"{pkg.name}.header"
    data = src_hdr.read_bytes()
    if args.license is not None:
        data = data[:0x148] + (struct.pack("<I", args.license) if args.license else b"")
    hdr.write_bytes(data)
    print(f"installed {pkg.name} -> {dst}\n  header -> {hdr}")
    return 0


def uninstall(args):
    guard_profile(args.root, args.allow_player_profile)
    dst, hdr = content_paths(args.root, args.package)
    if dst.exists():
        shutil.rmtree(dst)
    if hdr.exists():
        hdr.unlink()
    print(f"removed {dst} and {hdr}")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)

    def common(p):
        p.add_argument("--hz-root", default=str(DATA / "horizon" / "disc"))
        p.add_argument("--fm4-root", default=str(DATA / "extracted" / "disc1"))
        p.add_argument("--fm4-dlc", default=str(DATA / "horizon" / "fm4dlc"),
                       help="FM4 car packs, each extracted with Media\\DLCZips and main\\media\\db\\patch")
        p.add_argument("--materials", default=str(DATA / "horizon" / "fm4_material_names.txt"),
                       help="material names used by FM4's own car models (one per line)")
        hzcar_db.add_common(p)

    b = sub.add_parser("build")
    b.add_argument("media")
    b.add_argument("--out", default=str(DATA / "mods" / "horizon"))
    b.add_argument("--offer", type=int, default=40)
    b.add_argument("--offer-id", default="4D53091048000614")
    b.add_argument("--mapping-id", type=int, default=15560)
    b.add_argument("--package", default="4d53091048000614", help="installed folder name (<= 42 chars)")
    b.add_argument("--license", type=int, default=1, help="license mask in the .header (default 1)")
    b.add_argument("--sibling", help="FM4 car used to choose lamp materials (default from CARS)")
    b.add_argument("--fm4-store", help="a content store's 00000002 folder: FM4 packs read there when the dev tree "
                                       "has no copy (FM4ever Setup; model3car.fm4_pack_zip)")
    b.add_argument("--tires-from", metavar="MEDIANAME",
                   help="ship this car's car-specific tyre models (Tire<A|B|C><MEDIANAME>.zip, Horizon side "
                        "first, then FM4) as the port's; for tall tyres the generic one floats the car")
    b.add_argument("--without-dash", action="store_true",
                   help="leave the digital dash (DigitalGauge\\) out; by default it is converted (hzdash.py)")
    b.add_argument("--keep-headlights-in-cockpit", action="store_true")
    b.add_argument("--collision-refit", action="store_true",
                   help="the donor's collision brought to the refit standard (refit_collision)")
    b.add_argument("--models-from-fm4", metavar="FM4_MEDIANAME",
                   help="control pack: use this FM4 car's own .carbin models instead of converted ones")
    b.add_argument("--tag", default="", help="suffix of the output folder (e.g. _control)")
    b.add_argument("--strings-base", metavar="ZIP",
                   help="build the string tables on this zip (another port's StringTables_pri_*.zip) "
                        "instead of FM4's newest: the highest-priority pack must hold every port's names")
    b.add_argument("--no-strings", action="store_true",
                   help="no string tables in this pack: the names come from the shared strings pack "
                        "(hzstrings.py / hzbatch.py)")
    b.add_argument("--car-id", type=int,
                   help="FM4 car id when Horizon's is an FM4 car (needs --no-strings; hzbatch.py allocates it)")
    b.add_argument("--other-patches", nargs="*", default=None, metavar="SLT",
                   help="database patches of the other ports: ids they use count as taken")
    b.add_argument("--display", help="display name written to the .header")
    b.add_argument("--pi-display", type=int,
                   help="the PI FM4 itself shows for the owned car (measured in game); replaces the estimate")
    b.add_argument("--pi-index", type=float,
                   help="the PerformanceIndex the game computes for the owned car (measured in game); stored "
                        "as it is, which also keeps its class where two classes share a display PI")
    b.add_argument("--sibling-variant", action="store_true",
                   help="the sibling is the same model as the port (ratings to FM4's scale by ratio)")
    b.add_argument("--make", type=int, help="FM4 make id when FM4 has no make of the car's manufacturer")
    b.add_argument("--pi-offset", type=float,
                   help="display PI added to the estimate so the dealership matches the owned car (hzbatch.py "
                        "passes the mean of the measured ports)")
    b.add_argument("--string-names", nargs=2, metavar=("DISPLAYNAME", "MODELSHORT"),
                   help="the car's string names in the shared strings pack (default IDS_DisplayName_<id> / "
                        "IDS_ModelShort_<id>; hzbatch.py picks others when FM4's table has those keys)")
    b.add_argument("--stripe-tints", metavar="TEXTURE=RRGGBB[,...]",
                   help="StripeColors rows for the factory colours on these body textures (hzbatch.py "
                        "passes the registry's stripe_tints)")   # found with
    b.add_argument("--material-map", metavar="HZ=FM4[,HZ=FM4]",
                   help="this car's material choices after the sibling's (an empty FM4 name drops the subsections; "
                        "hzbatch.py passes the registry's material_map)")
    b.add_argument("--underside-from", metavar="MATERIAL[,MATERIAL]",
                   help="the body's underside in these materials becomes undercarriage, which casts FM4's drop "
                        "shadow (hzmodelfix.underside; hzbatch.py passes the registry's underside_from)")
    b.add_argument("--allow-unknown-materials", action="store_true",
                   help="keep material names FM4's own models never use (FM4 itself ships exporter "
                        "defaults such as caliperLF_LOD0, so the engine must fall back somehow) [I]")
    b.add_argument("--thumbnail", metavar="PNG",
                   help="car-select thumbnail art, 768x288 RGBA (default: <out>\\<MediaName>\\art\\"
                        "Thumbnail_<Id>.png if it exists, else Horizon's thumbnail)")
    b.add_argument("--mirror-thumbnail", action="store_true",
                   help="stopgap without art: Horizon's thumbnail with its 3/4 view mirrored to face right "
                        "like FM4's (mirrors badges and lettering too)")
    b.add_argument("--sound-substitutes", type=lambda s: dict(kv.split("=", 1) for kv in s.split(",") if kv),
                   metavar="FM3BANK=FM4BANK[,...]",
                   help="FM3 only: replace each harmonic tuning of an FM3-only bank by FM4's of this bank "
                        "(hzbatch.py passes the registry's sound_substitutes; none since fsb3to4.py)")
    b.add_argument("--sound-from", metavar="FM4_MEDIANAME",
                   help="FM3 only: this FM4 car's engine tuning instead of FM3's (registry sound_from)")
    b.add_argument("--shader-values", metavar="JSON",
                   help='values set in the car\'s shadersettings.xml after every other step, as '
                        '{"material": {"Parameter": number}} (registry shader_values)')
    b.add_argument("--colour-shader-values", metavar="JSON",
                   help='values set in one factory colour\'s colorshadersettings<n>.xml after every other step, as '
                        '{"<n>": {"material": {"Parameter": number}}} (registry colour_shader_values)')
    b.add_argument("--kit-fixes", metavar="FIX,...",
                   help="the car's kit-part / bumper-shade fixes of kitfix.py's table (registry kit_fixes)")
    b.add_argument("--split-pieces", choices=("on", "off"), default="on",
                   help="split every model subsection of more than 20,000 indices as FM4's own cars are built "
                        "(default on; off: the registry's split_pieces false, ports converted before it)")
    b.add_argument("--damage-table", metavar="FM4_MEDIANAME",
                   help="this FM4 disc car's damage response (DamageScalars, DamageScrape, PartDropGlobalScalar, "
                        "CarDebris) in carattribs.xml instead of the source's; the source's partDrop rows kept "
                        "(registry damage_table)")
    b.add_argument("--dash-from", metavar="FM4_MEDIANAME",
                   help="FM3 only, a car FM3 gives no dash scene (GaugeID -1) whose cockpit has a digital_gauge screen: "
                        "this FM4 car's dash scene, its screen's UVs fitted onto the scene's window (registry "
                        "dash_from)")
    b.add_argument("--dents", choices=("synth", "sibling"),
                   help="the body's per-vertex dent words made by dentsynth.py instead of the source's (synth), or "
                        "taken from the FM4 sibling's own models where a vertex sits on one of the same part, made "
                        "elsewhere (sibling); outside parts without words get them (registry dents)")
    b.add_argument("--model-cut", metavar="RECIPE",
                   help="FM3 only: a carcut.py recipe applied to the converted models and carattribs.xml on "
                        "every build (registry model_cut; e.g. boxster986_roadster)")
    b.add_argument("--fm4-needle-emission", action="store_true",
                   help="FM3 only: the car's cockpit_gauge_needle GaugeEmissiveScale moved from FM3's scale to "
                        "FM4's (registry flag; the SRT-4's glowing needles)")
    b.add_argument("--fm4-metal-paint", action="store_true",
                   help="FM3 only: cockpit_metal PaintScale set so FM3's metal colour shows (FM4's default "
                        "draws it near-black; registry flag fm4-metal-paint)")
    b.add_argument("--needle-emission", type=float, metavar="VALUE",
                   help="with --fm4-needle-emission: this GaugeEmissiveScale instead of the rescaled one "
                        "(registry needle_emission)")
    b.add_argument("--car-type", type=int, help="FM3 only: Data_Car.CarTypeID (registry car_type)")
    b.add_argument("--family-model", type=int, help="FM3 only: Data_Car.FamilyModelID (registry family_model)")
    b.add_argument("--family-body", type=int, help="FM3 only: Data_Car.FamilyBodyID (registry family_body)")
    b.add_argument("--drag-from-sibling", metavar="EVIDENCE",
                   help="the FM4 sibling is the same body: take its Data_Car.GameDragScale (registry "
                        "drag_from_sibling)")
    b.add_argument("--torque-from-sibling", metavar="EVIDENCE",
                   help="a race livery of the FM4 sibling with its engine data: take its Data_Car.GameTorqueScale "
                        "too (registry torque_from_sibling)")
    b.add_argument("--tire-compounds-from", metavar="MEDIANAME",
                   help="the tyre-compound rows (stock and upgrades) of this FM4 car instead of the donor's "
                        "(registry tire_compounds_from)")
    b.add_argument("--rows-from-sibling", metavar="JSON",
                   help='physics rows of the FM4 sibling, {"<group>": "<evidence>"} with the groups of '
                        "hzcar_db.SIBLING_ROW_GROUPS (registry rows_from_sibling)")
    b.add_argument("--kit-makers", metavar="JSON",
                   help='a chosen part maker on kit rows, {"<upgrade table>": {"<level>": maker}} (registry kit_makers)')
    b.add_argument("--kit-parts", metavar="JSON",
                   help='a chosen part string on bumper rows, {"<upgrade table>": {"<level>": List_PartsStrings id}} '
                        '(registry kit_parts)')
    b.add_argument("--kit-maker-rule", action="store_true",
                   help="kit rows on part maker 1 ('Stock', FM4's HPD logo) take FM4's maker (registry kit_maker_rule)")
    b.add_argument("--countdown-anchor", choices=hzcar_db.COUNTDOWN_ANCHORS,
                   help="PartId 9 from the cockpit's grips so the countdown's in-car camera looks over the wheel, the "
                        "race eye kept (registry countdown_anchor; hzcar_db.apply_countdown_anchor)")
    b.add_argument("--countdown-forward", type=float, metavar="M",
                   help="PartId 9 that far forward after --countdown-anchor so the countdown's in-car camera is in front "
                        "of the seat, the race eye kept (registry countdown_forward_m; "
                        "hzcar_db.apply_countdown_forward)")
    b.add_argument("--eye-raise", type=float, metavar="M",
                   help="the race cockpit eye that far up (negative: down), PartId 9 kept (registry eye_raise_m; hzcar_db.apply_eye_raise)")
    b.add_argument("--dash-page", metavar="JSON",
                   help="a dash scene of the car's own and the cockpit pieces it shows on (registry dash_page; dash_page_scene)")
    b.add_argument("--hands-offset", metavar="X,Y,Z",
                   help="carattribs DriverHandsOffset, model space metres (registry hands_offset; set)")
    b.add_argument("--hands-spread", type=float,
                   help="carattribs DriverHandsSteeringWheelOverride (registry hands_spread)")
    b.add_argument("--hands-scale", type=float, help="carattribs DriverHandsScale (registry hands_scale)")
    b.add_argument("--driver-seat", metavar="JSON",
                   help="carattribs ButtOffsetLOD0, ButtOffset, BodyLean, BodyScale: the driver seen from outside "
                        "(registry driver_seat: butt_lod0, butt, lean, scale)")
    b.add_argument("--card-ratings", metavar="COL=V,...", type=hzcar_db.parse_card_ratings,
                   help="the five ratings the game computes for the owned car (registry card_ratings)")
    b.add_argument("--livery-masks", action="store_true",
                   help="livery masks (vinyl sides) made from the car's own body instead of the donor's (registry "
                        "flag livery-masks; liverymask.py)")
    b.add_argument("--livery-masks-displaced", action="store_true",
                   help="with --livery-masks: painted parts laid out apart from their side's view (the 'Cuda's bumper "
                        "bars) join that side (registry flag livery-masks-displaced)")
    b.add_argument("--needle-material", choices=NEEDLE_MATERIALS,
                   help="the cockpit's needle parts (speed_/tach_/fuel_... _min/_mid/_max) from gauge_emissive to "
                        "this material, FM4's for needles (registry needle_material)")
    b.add_argument("--window-glass", metavar="fm4|ALPHA",
                   help="fm4: drop the car's <window><GlassColor> (FM4's default glass); a number: that alpha, the "
                        "car's tint kept (registry window_glass)")
    b.add_argument("--shadow-parts", metavar="PART,...",
                   help="clear FM4's RemoveFromShadow on these parts in the LOD1-5 body model, so they cast the "
                        "car's race sun shadow as in photo mode (registry shadow_parts)")
    b.add_argument("--part-uv", metavar="PART/MATERIAL=U:V[,...]",
                   help="one part's subsections of one material drawn with one texel (UV0 offset U, V, scale 0) in "
                        "every body model (registry part_uv)")
    b.add_argument("--part-materials", metavar="JSON",
                   help='[{"part", "from", "to", "files": [lod0|lod1|cockpit]}]: one part\'s subsections of one material '
                        "renamed (registry part_materials)")
    b.add_argument("--uv-windows", metavar="JSON",
                   help='[{"part", "material", "from": [u0, v0, u1, v1], "to": [...]}]: those triangles mapped from one UV '
                        "rectangle onto another (registry uv_windows)")
    b.add_argument("--shader-drop", metavar="BLOCK,...",
                   help="these shadersettings.xml blocks removed (registry shader_drop)")
    b.add_argument("--collision-from", metavar="FM4_MEDIANAME",
                   help="this FM4 car's collision spheres mapped onto the body whatever the donor's sphere count "
                        "(registry collision_from)")
    b.add_argument("--dash-screen", metavar="JSON",
                   help="with --dash-from: the cockpit's screen pieces (digital_gauge and the listed materials' pieces "
                        "on the FM4 car's screen surface) mapped point by point from the FM4 car's screens, "
                        '{"islands_from": [...], "tolerance_mm": n, "add_missing": bool} (registry dash_screen)')
    b.add_argument("--exhaust-points", metavar="JSON",
                   help="the LOD1-5 body model's backfire points replaced by these 1-2 [x, y, z] model-space points "
                        "(registry exhaust_points)")
    b.add_argument("--lod0-from-lod1", metavar="PART,...",
                   help="parts the source carries only at LOD1-5 copied into the LOD0 body model from their LOD1 "
                        "subsections (registry lod0_from_lod1)")
    b.add_argument("--backfire-yaw", type=float, metavar="RADIANS",
                   help="carattribs <General> OverrideBackireDirection 1 with this BackfireYaw, pitch 0: the flames "
                        "turned from the box face FM4 picks (registry backfire_yaw)")
    b.add_argument("--chase-camera", choices=hzcar_db.CHASE_CAMERA_CHOICES,
                   help="fm4 (default): CameraOverrides' six chase columns at 0, so the chase cameras use FM4's "
                        "default framing; sibling: the FM4 sibling's values; donor: the donor's row as it is "
                        "(registry chase_camera)")
    b.add_argument("--fm4-packs", default=None,
                   help="index of FM4's package cars (fm4packs.py index; default data\\horizon\\fm4packs.json)")
    common(b)
    v = sub.add_parser("verify")
    v.add_argument("pack")
    v.add_argument("--sibling")
    v.add_argument("--tmp", default=str(DATA / "mods" / "horizon" / "tmp"))
    common(v)
    i = sub.add_parser("install")
    i.add_argument("pack")
    i.add_argument("root")
    i.add_argument("--license", type=int, default=None)
    i.add_argument("--allow-player-profile", action="store_true")
    u = sub.add_parser("uninstall")
    u.add_argument("package")
    u.add_argument("root")
    u.add_argument("--allow-player-profile", action="store_true")
    t = sub.add_parser("thumbnail")
    t.add_argument("png")
    t.add_argument("--preview", metavar="OUT_PNG", help="write the big car-select view and the strip tile")
    r = sub.add_parser("racetest", help="TEST-ONLY pack: a port as every AI car of the opening race")
    r.add_argument("car_id", type=int)
    r.add_argument("--event", type=int, default=500, help="career event (default 500, the first-run race)")
    r.add_argument("--out", default=str(DATA / "mods" / "horizon"))
    args = ap.parse_args()
    if args.cmd == "thumbnail":
        return thumbnail_cmd(args)
    if args.cmd == "racetest":
        return racetest(args)
    if args.cmd == "build":
        if args.thumbnail and args.mirror_thumbnail:
            ap.error("--thumbnail and --mirror-thumbnail exclude each other")
        car_native.setup()                         # the converter's C: required when there is a library
        return build(args)
    if args.cmd == "verify":
        car_native.setup()
        return verify(args)
    if args.cmd == "install":
        return install(args)
    return uninstall(args)


if __name__ == "__main__":
    sys.exit(main())
