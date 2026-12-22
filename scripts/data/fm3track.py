#!/usr/bin/env python3
"""Forza Motorsport 3 track layouts that FM4 dropped, as FM4 content packs (feasibility stage).

    python fm3track.py list                                  the tracks this tool knows (registry below)
    python fm3track.py build <track> [--out data\\mods\\fm3tracks] [--no-strings]
        write the installed-form pack <out>\\<track>\\pack\\<package>\\Media\\... + <package>.header
        and <out>\\<track>\\report.txt (every file: from FM3, already in FM4, or BORROWED from FM4)
    python fm3track.py verify <track> [--out ...]            offline: the database patch merged into
                                                             FM4's database answers the game's track
                                                             queries; every file the track loader
                                                             opens exists in the pack or on FM4's disc
    python fm3track.py testpack <track> [--race 1053]        a test-only pack whose <n>_execute.sql
                                                             moves one Races row (default: the opening
                                                             race of a new profile) onto the track
    python fm3track.py install <track>|test <content root>   copy into a profile's content store
    python fm3track.py uninstall <track>|test <content root> (data\\user-test; never data\\user)
    python fm3track.py cams <fm3.xml> <out.xml>              one FM3 camera file -> FM4 Version 3
    python fm3track.py blockers <track>                      a new base ribbon: the donor layout's objects
                                                             its derived .pvs would draw across this
                                                             layout's road with no FM3 collision there
                                                             (checks the registry's hide_models)

Rules:
  * A derived ribbon (reverse / stage of a base ribbon FM4 still has) needs only its own files:
    AI line, cameras, CollObjs.xml, audio XML, UI ribbon art, and its Tracks row; the base ribbon's
    collision, visibility, lighting probes and crowds are FM4's.  A new base ribbon also needs
    those four (registry `base_files`).
  * The Tracks row is FM3's with FM4's extra columns; FM4-only values (rich presence, Kinect lap
    count, satellite image, real-world flag) come from a donor FM4 layout of the same place and
    are listed as borrowed.  Aux rows (grid, splits, drift zones, start merges, pit zones,
    TurnSections) are added only where FM4's database has none for the track.
  * Camera XML: FM3's <Cam> lacks FM4's Version="3" attributes; the converter adds them with the
    values FM4's own camera files use most (counted over every FM4 disc camera file).
  * CollObjs.xml: GraphicsName "#n" is an environment-wide object number (the same object has the
    same number in every ribbon's file); FM4 renumbered them, so FM3 numbers are mapped to FM4's
    by position through the ribbons both games have, and unmatched objects are dropped.
  * Packs follow the Launch Track Pack (offer 21) layout: Media\\<offer>.puboffer,
    DLCZips\\<offer>_pri_65.zip (DB patch, track/ribbon files, UI art; stored), the loose folder
    DLCZips\\<offer>_pri_65\\Media\\ (AI, audio, collision), an optional string zip mounted by
    zipmount.xml.  (The environment ports, fm3env.py / fm1env.py, put the UI art in a zip of its own:
    write_offer_zips.)
Stdlib only.  Nothing here is copied from other tools.
"""
import argparse
import json
import math
import re
import shutil
import sqlite3
import struct
import os
import sys
import xml.etree.ElementTree as ET
from collections import Counter, OrderedDict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from fzip import FZip, write_zip, check_layout    # noqa: E402
from strtable import StrTable, key_hash           # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
# FM4_DATA: another folder laid out like data\ (FM4ever Setup's staging on a player's PC);
# unset, data\ as always.
DATA = Path(os.environ["FM4_DATA"]) if os.environ.get("FM4_DATA") else ROOT / "data"
FM4_MEDIA = DATA / "extracted" / "disc1" / "media"
FM4_DB = FM4_MEDIA / "db" / "gamedb.slt"
FM4_TEXTURES = FM4_MEDIA / "UI" / "Textures.zip"
FM4_TU_MEDIA = DATA / "update" / "tu00000008" / "disc001" / "media.zip"     # title update 0.0.4.8
FM3_DISC = DATA / "fm3" / "disc1" / "Media"
FM3_DB = FM3_DISC / "DB" / "gamedb.slt"
FM3_STRINGS = FM3_DISC / "StringTables"
FM3_PACKS = DATA / "fm3" / "packs"          # FM3's DLC packages, extracted


def first_pack(packs):
    """(Media folder, db patch, string tables) of the first FM3 content pack of `packs` ((folder under FM3_PACKS, its
    db patch's file name), in order of preference) whose db patch is here; the first pack's when none is."""
    name, patch = next(((n, p) for n, p in packs if (FM3_PACKS / n / "Media" / "db" / "patch" / p).is_file()), packs[0])
    media = FM3_PACKS / name / "Media"
    return media, media / "db" / "patch" / patch, media / "StringTables"


# Sidewinder Proving Grounds' FM3 pack: the Motorsport Legends download, or the FM3 Ultimate Collection
# Disc 2's Forza Ultimate Track Pack (fm3.pack.0045), whichever is here (FM4ever Setup stages one). The
# track files are byte for byte the same; the Track Pack's db patch (4069_merge.slt) gives the same
# rows for environment 22 and tracks 49-66 (IsPurchased 1 where Motorsport Legends has 0, which every
# port sets to FM4's 1), and its string tables the same names (only Location 22's placeholder text
# differs, which ENV_PORTS replaces by EN's in every language). (Media folder, db patch, string tables)
SIDEWINDER_PACK = first_pack([("MotorsportLegends", "5005_merge.slt"), ("UltimateTrackPack", "4069_merge.slt")])
# FM4's newest Tracks.str: the July Car Pack's (offer 37, priority 25037); later packs carry none.
TRACKS_STR_BASE = DATA / "horizon" / "fm4dlc" / "319143B0" / "Media" / "DLCZips" / "StringTables_pri_25037.zip"
TITLE_ID = 0x4D530910
# Sidewinder's layouts under FM2's snake names: (name, (track id, its reverse's id)), FM3's layouts A-I by id
SIDEWINDER_SNAKES = [("King Cobra", (49, 58)), ("Boomslang", (50, 59)), ("Death Adder", (51, 60)),
                     ("Russell's Viper", (52, 61)), ("Copperhead", (53, 62)), ("Malayan Krait", (54, 63)),
                     ("Diamondback", (55, 64)), ("Inland Taipan", (56, 65)), ("Black Mamba", (57, 66))]
OPENING_RACE = 1053         # Races row of the first-run race (event 500, CareerTypeId 40, Alps 240)

# -- registry -------------------------------------------------------------------------------------
# One entry per ported layout.  `borrowed` documents what the pack takes from FM4 as a temporary
# stand-in (the build log lists what it actually borrowed).
TRACKS = OrderedDict({
    # TEST ONLY: the feasibility test of a derived ribbon; not ported,
    # not part of the release set.  Kept so the derived-ribbon path stays reproducible.
    "camino-xr-test": {
        "test_only": True,
        "id": 170, "env": "CrownJewel", "offer": 4100, "package": "4d53091054001004",
        "display": "TEST ONLY - FM3 track: Camino Viejo Extreme Circuit Reverse",
        "fm3": FM3_DISC, "ribbon": 19, "base": 9, "reverse": True, "thumb": "OldCourse",
        "donor_track": 160,                      # Camino Viejo Extreme (forward), FM4
        "art_donor_ribbon": 9,                   # RIB_OldCourse10
        "borrowed": [
            "Tracks.RichPresence 70 (FM4's Camino Viejo Extreme; FM3's 108 indexes FM3's own presence strings)",
            "Tracks.QuickRaceLapCountKinect / SatImageName / IsRealWorld from FM4 track 160",
            "UI ribbon art RIB_OldCourse20 = FM4's RIB_OldCourse10 (forward Extreme) in 4 folders",
            "audio decision zones (music cues) = FM4 ribbon 9's, mirrored to the reverse lap",
            "TurnSections = FM4 track 160's, mirrored",
        ],
    },
    "bugatti": {
        "id": 102, "env": "LeMans", "offer": 4101, "package": "4d53091054001005",
        "display": "FM3 track: Le Mans Bugatti Circuit",
        "fm3": FM3_DISC, "ribbon": 0, "base": 0, "reverse": False, "thumb": "LeMans",
        "donor_track": 100,                      # La Sarthe, FM4 (same start line, same grid 100)
        "art_donor_ribbon": 1,
        "base_files": True,                      # ribbon 0 is a new base ribbon in FM4's LeMans
        "pvs": "derive:1",                       # derive_pvs from La Sarthe's (a PVS is required)
        # Pop-in (none on La Sarthe).
        # Measured on the section lists along each lap: objects dropped and listed again 50-200 m later (pop out,
        # pop back in) 252 per km against La Sarthe's 134; with gaps of up to 3 sections bridged, none.  Objects
        # within 400 m (was 250): no big object (over 8 m) first listed nearer than 250 m (was 20 %).  Cost:
        # 1,521 instances per section (median; max 1,823) against 1,177 before; FM4's largest section 2,068.
        "pvs_params": {"radius": 250.0, "bridge": 3, "own_radius": 100.0},
        "pvspatch": "derive:1",                  # the title update's walls (derive_pvspatch)
        "sh": "resample:1,2",                    # lighting probes by position from ribbons 1 and 2
        "strings": "shared",                     # names in the shared strings pack (hzstrings.py)
        "crowd": "fm3",
        # Render objects (model = render file number) hidden on this layout only.  Evidence: `fm3track.py
        # blockers bugatti`: La Sarthe's closures of the two junctions
        # ("Ribbon01" in the name; FM3's own Bugatti .pvs lists none of them, its La Sarthe and Mulsanne
        # ones list them all), lying across the Bugatti road.  The barriers have no FM3 collision wall
        # within 0.75 m of their road points and were seen driven through in game; the lines are La
        # Sarthe's edge lines painted across the Bugatti road.
        "hide_models": {
            1340: "BARR_LMAN_PT05_ConcreteBarrier_Ribbon01_001",   # 1,408-1,410 m of the lap, full width
            1330: "BARR_YellowBlueTireCover_Ribbon01_002",         # 1,408-1,410 m, full width
            317: "BARR_LMAN_PT11_Ribbon01_001",                    # 3,806-3,807 m, full width
            517: "BARR_Lman_PT11_TwallCover_004",                  # 3,904-3,909 m, full width
            1306: "RDLINE_LMAN_PT05_Ribbon01_001",                 # line, 1,260-1,290 m
            4850: "RDLINE_LMAN_PT11_Ribbon01_003",                 # line, 3,812-3,813 m
            448: "RDLINE_LMAN_PT11_Ribbon01_001",                  # line, 3,927-3,958 m
            449: "RDLINE_LMAN_PT11_Ribbon01_005",                  # line, 3,934-3,935 m
        },
        # Hidden too, though off the road (so `blockers` does not list them): the
        # rest of a closure. Evidence: 1,407 m, 16 m left of the road in the run-off,
        # in line with the hidden barrier and tyre cover; drawn as a black bar across
        # the gravel in game; FM3's Bugatti .pvs lists no "Ribbon01" object.
        "hide_also": {
            1329: "BARR_LMAN_PT05_ConcreteBarrier_Ribbon01_002",   # 40 m long, 1.5 m high
        },
        # Road lightmaps (texture slots, kind 12) swapped on this layout only, through the derived
        # .pvspatch's slot remap (the title update remaps kind-12 slots the same way): old slot -> new
        # slot. Evidence: the three road pieces under the hidden closures carry the closures' baked
        # shadow as a dark band across their lightmap (_0x6bd u 0.045-0.11, _0x5b9 u 0.56-0.65, _0x2d1 u
        # 0.875-1.0); every other texel of the three is 255 white (std <= 0.4). The new slot is the next
        # road piece's lightmap (ROAD_LMAN_PT11_004, _0x2d3, 512x256), white all over (std <= 0.6). The
        # closures' shadow beside the road (a thin dark line on the grass and gravel at the three
        # junction spots). Evidence: the hidden closures (hide_models / hide_also) cast a shadow baked
        # into these lightmaps; texels placed in the world through each receiver's lightmap coordinates
        # and tested against the closures' triangles toward the baked sun (`sun`) correlate with the
        # dark texels at 0.82-0.96 (5 receivers fitted jointly). Each lightmap gets a Bugatti-only copy
        # (same id, patch_bin\) with only the closures' shadow filled in; every other texel kept. The
        # three road pieces keep `relight` (their lightmaps are white apart from the band).
        "sun": (140.0, 45.0),        # azimuth from +x toward +z, elevation (render frame), fitted
        # FM3 objects FM4 dropped on the stretch behind the paddock (14.3): converted by
        # scripts\tracks\track_models.py and added after the title update's last model (5112).
        # the test: FM3's barriers missing at the junctions and the hairpin
        # too, so every FM3 object FM3's Bugatti draws and FM4 lacks, the whole lap (grass tufts excepted: FM4
        # draws its own grass)
        "convert_models": {"stretches": [[0, 4200]], "reach": 2000, "exclude": ["GRASS"], "first_model": 5113},
        # sections follow FM3's own Bugatti visibility for every object FM3 also has
        "pvs_fm3": True,
        # the converted objects join the sections within this many metres (at 250 m some
        # sections listed more models than the game draws, and objects went missing)
        "added_radius": 100.0,
        "new_textures": {
            2705: {"id": 0x5cf, "receiver": 1018, "unshadow": [1340, 1330, 1329]},   # SHLDR_LMAN_PT05_001, 1,408 m
            2710: {"id": 0x5d8, "receiver": 1023, "unshadow": [1340, 1330, 1329]},   # SHLDR_LMAN_PT05_006
            2711: {"id": 0x5da, "receiver": 1024, "unshadow": [1340, 1330, 1329]},   # SHLDR_LMAN_PT05_007
            2335: {"id": 0x33c, "receiver": 471, "unshadow": [317, 517]},            # TERR_LMAN_PT11_001, 3,806 m
            2522: {"id": 0x47b, "receiver": 682, "unshadow": [317, 517]},            # TERR_LMAN_PT10_001
            4438: {"id": 0x1157, "receiver": 4707, "unshadow": [317, 517]},          # SHLDR_LMAN_PT11_002
            4439: {"id": 0x1158, "receiver": 4708, "unshadow": [317, 517]},          # SHLDR_LMAN_PT11_006
            2311: {"id": 0x2df, "receiver": 428, "unshadow": [317, 517]},            # ROAD_LMAN_PT11_014, 3,904 m
            2322: {"id": 0x318, "receiver": 456, "unshadow": [317, 517]},            # SHLDR_LMAN_PT11_005
            2323: {"id": 0x31b, "receiver": 457, "unshadow": [317, 517]},            # SHLDR_LMAN_PT11_007
            4443: {"id": 0x1165, "receiver": 4716, "unshadow": [317, 517]},          # SHLDR_LMAN_PT11_RUM_040
            4456: {"id": 0x1180, "receiver": 4845, "unshadow": [317, 517]},          # ROAD_LMAN_PT11_002
        },
        "relight": {
            2857: 2305,     # _0x6bd ROAD_LMAN_PT05_006 (+ its RDLINE): the shadow at 1,408 m
            2696: 2305,     # _0x5b9 ROAD_LMAN_PT11_001 (+ its RDLINE): 3,806 m
            2304: 2305,     # _0x2d1 ROAD_LMAN_PT11_003 (+ its RDLINEs): 3,904 m
        },
        # Pre-race cameras in FM4's rhythm (13.2, 14.1): these FM3 cuts as the vistas (index in FM3's file, its
        # own on-screen time), then FM4 ribbon `car_cuts`'s cuts from its first car-space cut on (the car parked
        # on the shared pit straight, as every FM4 layout's intro does).  One vista, as 112 of FM4's 114 files:
        # FM3's, the control tower and grandstands over the Ford chicane (wide; one wide shot,
        # no low-resolution close-up, no missing ground).
        "prerace": {"vistas": [5], "car_cuts": 1},
        "borrowed": [
            "Tracks.RichPresence / QuickRaceLapCountKinect / SatImageName / IsRealWorld from FM4 track 100",
            "lighting probes LeMans_ribbon00.sh resampled by position from FM4's ribbons 1 and 2",
            "visibility lemans_00.pvs derived from FM4's lemans_01.pvs (tables kept, sections rebuilt)",
            "World Tour SAT_RIBBONS RIB_LeMans1 = FM4's RIB_LeMans2",
            "pre-race car cuts (and their car marker on the pit straight) = FM4 La Sarthe's PreRaceCams.xml",
        ],
    },
})

# Whole FM3 environments ported as new FM4 environments (scripts\tracks\fm3env.py builds them); listed here for
# the shared strings pack: the environment's names and its layouts' names, FM3's text per language.
ENV_PORTS = OrderedDict({
    # FM3 has no environment descriptions: New York's is
    # written in the tone of FM4's own (the port's content
    # package (fm3env.py), for leaving out the names of a
    # port that isn't installed (track_name_packages)
    "newyork": {"env_id": 12, "tracks": [22, 23, 24, 25], "package": "4d53091054001007",
                "description": "Known as Longacre Square until 1904, Times Square took its name from the newspaper "
                               "that moved into its tallest tower. Four years later, it served as the starting line "
                               "of the great 1908 New York to Paris auto race."},
    # Le Mans Bugatti as an environment of its own (fm3env.py "lemansbugatti"): no FM3 text for a new environment, so
    # its names are given (the same in every language) and the location is FM3's Le Mans one.
    # Environment id 64, the first above every id in use (as Rally di Positano took 63): FM4's disc
    # (1-61), its title update (no Environments rows), its download packs and Disc 2's (only the Launch Track Pack's
    # 14 and 62, FM4_PACK_ENVS), the other ports (12, 22, 63) and the homespace slots (36-61, homespace.slot_ids);
    # FM3's own ids (0-35) stay free for ports that keep them. It was 14, FM4's Test Track (Benchmark), whose four
    # names this port's then replaced. Hosted under Le Mans (Tracks 102 in environment 8), the
    # port has no Environments row: the id names only these strings.
    "lemansbugatti": {"env_id": 64, "tracks": [102], "location_from": 8, "package": "4d53091054001008",
                "names": {"DisplayName": "Le Mans - Bugatti Circuit", "ShortDisplayName": "Le Mans Bugatti"}},
    # Rally di Positano (fm3env.py "positano"): FM3's environment 0 under id 63 (decision 9.2), FM3's names; FM4's
    # description of its environment 32, which was written for the rally ("The Rally di Positano winds along ...")
    "positano": {"env_id": 63, "fm3_env": 0, "tracks": [120, 122, 123, 124, 125, 126, 128, 129, 130, 131],
                 "package": "4d53091054001006",
                 "description_fm4": 32},
    # Sidewinder Proving Grounds (fm3env.py "sidewinder"): FM3's environment 22 and tracks 49-66 under their own
    # ids. FM3's DLC (the Motorsport Legends pack or the Forza Ultimate Track Pack: SIDEWINDER_PACK): its rows are in
    # the pack's db patch, its text in the pack's loose string tables. FM3's location is placeholder text ("desert,
    # dirtland, dryland") in Motorsport Legends' tables in every language but EN / JP / DEV: EN's "Tuscany, Italy" in
    # all. FM3 has no description: ours, in the tone of FM4's (the same English text in every language, as New
    # York's).
    # The layouts take FM2's names (FM2's "Test Track Infield" layouts, each matched to ours by length, FM3's
    # own Chinese strings agree): given, the same in every language, over FM3's
    # "Layout A" text, so they need nothing of FM3 and a player without FM3's disc gets them too (given_strings).
    "sidewinder": {"env_id": 22, "tracks": list(range(49, 67)), "package": "4d53091054001009",
                   "fm3_db": SIDEWINDER_PACK[1],
                   "fm3_strings": SIDEWINDER_PACK[2],
                   "track_names": {tid: {"DisplayName": snake + (" Reverse" if tid >= 58 else ""),
                                         "ShortDisplayName": "Sidewinder " + snake + (" - R" if tid >= 58 else "")}
                                   for snake, ids in SIDEWINDER_SNAKES for tid in ids},
                   "en_text": {"IDS_Location_22": None},
                   "description": "A manufacturer's proving ground in the Tuscan hills: a web of private test roads, "
                                  "from fast open sweepers to tight technical sections, joined into nine layouts that "
                                  "can each be run in either direction."},
    # Tokyo Circuit (scripts\tracks\fm1env.py "tokyo"): Forza Motorsport 1's, an environment of its own under
    # id 65, track 656 (fm1env.ENVS). Not from FM3: its names, location and description are given, the same in every
    # language ("location" in place of FM3's `location_from`; "track_names" for the layout, which has no FM3 row).
    "tokyo": {"env_id": 65, "tracks": [656], "package": "4d5309105400100b",
              "names": {"DisplayName": "Tokyo Circuit", "ShortDisplayName": "Tokyo"},
              "location": "Tokyo, Japan",
              "description": "A street circuit through the heart of Tokyo at sunset, past glowing shop signs and city "
                             "blocks, under a railway bridge and through a tunnel, first seen in the original Forza "
                             "Motorsport.",
              "track_names": {656: {"DisplayName": "Full Circuit", "ShortDisplayName": "Tokyo Full"}}},
})


def _private_ports():
    """Ports not released yet (a development folder setup never stages),
    merged into ENV_PORTS only with FM4EVER_UNRELEASED=1 in the environment, so no ordinary strings build (and nothing
    made for a release) holds their names."""
    import importlib.util
    d = Path(__file__).resolve().parents[1] / "tracks" / "fm1_private"
    if os.environ.get("FM4EVER_UNRELEASED") != "1" or not d.is_dir():
        return
    for p in sorted(d.glob("*.py")):
        spec = importlib.util.spec_from_file_location(f"fm1_private_ports_{p.stem}", p)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        for k, v in getattr(mod, "ENV_PORTS", {}).items():
            if k in ENV_PORTS:
                raise SystemExit(f"{p.name}: ENV_PORTS key {k!r} is already fm3track's")
            ENV_PORTS[k] = v


_private_ports()


def given_text(text, langs):
    """{LANG: text} of a given name: the same text in every language, ({"fm4": (table, name)}) FM4's own string of
    that name in each language (EN where a language has none), or ({"langs": {LANG: text}}) the given text per language
    (EN where one is missing). Either dict may add "format": the text put into it at "{}" (a layout named after its
    time of day, "<name> (<FM4's Morning>)", as FM4 writes a time of day after a name). ({"parts": [given, ...],
    "format": "{} ({})"}): several given texts, each per language, put into the format in order."""
    if isinstance(text, dict) and "parts" in text:
        parts = [given_text(p, langs) for p in text["parts"]]
        return {lang: text["format"].format(*(p[lang] for p in parts)) for lang in langs}
    if isinstance(text, dict) and ("fm4" in text or "langs" in text):
        d = fm4_strings(*text["fm4"]) if "fm4" in text else text["langs"]
        fmt = text.get("format", "{}")
        return {lang: fmt.format(d.get(lang, d.get("EN"))) for lang in langs}
    return {lang: text for lang in langs}

# Environment ids FM4 uses outside its disc's database (so a check of the disc's Environments does not see them): the
# Launch Track Pack's (offer 21, 21000_merge.slt; the disc's EnvironmentTimeOfDay already has rows for both). No
# other FM4 download pack, Disc 2 pack or title-update patch has Environments rows. A port's id must be none of these.
FM4_PACK_ENVS = {14: "PhysicsTrack (Test Track, Benchmark; Launch Track Pack)", 62: "Soccer (Launch Track Pack)"}

# The name swap (decision 9.1.2): FM4's environment 32 (the short AmalfiGP circuit) took
# the rally's name "Rally di Positano"; with the rally ported it gets FM3's "Amalfi Coast" back, and its layouts'
# short names FM3's "Amalfi Full" / "Amalfi - R". (table, name): FM3's string of that name, per language.
RENAMES = [("Environments", "IDS_DisplayName_32"), ("Environments", "IDS_ShortDisplayName_32"),
           ("Tracks", "IDS_ShortDisplayName_121"), ("Tracks", "IDS_ShortDisplayName_127")]
# FM4's description of environment 32 is the rally's (it moves to environment 63); the circuit's own (ours, the
# same in every language, for the player to approve)
RENAME_TEXT = [("Environments", "IDS_Description_32",
                "A short, tight circuit carved out of the Positano coast road: narrow streets between the town's "
                "terraced houses, a run along the cliffs above the Tyrrhenian Sea, and hardly a straight to rest on.")]

# Ids of the database rows a track port numbers itself. The game merges every
# db patch with INSERT OR REPLACE in ascending patch number, so a primary key two
# sources share keeps only the later row: the ids "FM4 disc's MAX(ID) + 1" gave Rally di Positano and New York the
# same SplitPoints 453-460, and the Launch Track Pack owns 453 / 454; "disc MAX(Id) + 1 + offer" gave Tokyo's
# ContentOffersMapping 5520, a car port's (car id x 10). In use [V, every patch of the disc, title update, the 16
# download packs, Disc 2's packs, the car and track ports]: SplitPoints up to 454, GraffitiPoints up to
# 2,063, ContentOffersMapping up to 1,882 (FM4's) and car id x 10 (car ports, hzcar_db) or homespace offer x 10 + k.
# Ranges no other source reaches:
#   SplitPoints of an FM3 environment (fm3env): one block of 1,000 per track, 1 TTT kkk (track id TTT 0-999, row k)
#   rows of a port's pack in a table it numbers (fm1env's SplitPoints, fm3env's GraffitiPoints, the older
#     single-layout packs): offer x 1,000 + k, one block per pack (offers 4100-4999)
#   ContentOffersMapping of a track pack: offer x 1,000 (the pack's one environment row)
TRACK_ROW_BASE = 1_000_000


def track_row_id(track_id, k):
    """Id of a track's k-th new row (k from 1) in a table keyed by a plain row id (SplitPoints)."""
    if not (0 <= track_id < 1000 and 1 <= k < 1000):
        raise SystemExit(f"track {track_id} row {k}: outside its id block (fm3track.track_row_id)")
    return TRACK_ROW_BASE + track_id * 1000 + k


def pack_row_id(offer, k):
    """Id of a pack's k-th new row (k from 1) in a table it numbers itself: its offer's block."""
    if not (4100 <= offer < 5000 and 1 <= k < 1000):
        raise SystemExit(f"offer {offer} row {k}: outside its id block (fm3track.pack_row_id)")
    return offer * 1000 + k


def mapping_id(offer):
    """ContentOffersMapping Id of a track pack's environment row."""
    if not 4100 <= offer < 5000:
        raise SystemExit(f"offer {offer}: outside the track packs' offers (fm3track.mapping_id)")
    return offer * 1000


# -- career Event List races on the ported tracks --------
# A track pack adds races to existing Event List events: a new Races row as the event's last race, and the event's
# NumberOfRaces recounted. Adds only, never a swap; no new event, string, poster or banner. The rows travel in the
# track's own package as one loose patch, Media\DLCZips\<offer>_pri_65\Media\db\patch\<offer x 1000 + 101>_execute.sql
# (loose, as the built-in packages' patches: the pack's zips stay as they were), so the races exist only while the
# track is installed. Race ids: the pack's block, offer x 1,000 + k with k 101-199 (EVENT_RACE_K; the packs'
# own rows in other tables stay below). FM4ever's ENHANCEMENTS > PORTED TRACK RACES OFF removes every race of that
# range again after all patches (fm4\src\fm4_app.cpp, InstallBuiltinContent), so the range is fixed.
# Rules (R2.3; a development check proves them on the merged
# database): World Tour untouched - no change to any event's GroupMask, Level, EventOrder, CareerTypeId or
# TargetClass, none of the 30 events of the 12 track-filtered stops (400-417, 440-449, 743, 746), and the track-match
# key of every (event, stop) pair the same; one race per (event, track); at most one change per event.
EVENT_RACE_K = (101, 199)
EVENT_RACES_PATCH_K = 101
# offer: [(k, event, race number, track, laps, on)]. Laps from the event's own race lengths (R2.7). The two stage
# races (point-to-point, RibbonConfiguration 2) wait for the test: switch `on` to True to add
# them. Laps 2 as FM4's own stages in a laps event (728 and 737, a Nordschleife stage at 2 laps; R2.4).
EVENT_RACES = {
    4102: [  # Rally di Positano
        (101, 78, 5, 126, 1, True),     # Ferrari Production Showcase (R3): Full Circuit Reverse
        (102, 10, 4, 122, 2, False),    # Impreza Club (B): Stage A
        (103, 11, 4, 124, 2, False),    # EVO Club (B): Stage C
    ],
    4103: [  # New York Circuit
        (101, 104, 4, 22, 4, True),     # Camaro Club (B): Old
        (102, 107, 4, 23, 4, True),     # Mustang Modern Club (A): Full
        (103, 108, 4, 25, 4, True),     # CTS-V Club (A): Full Reverse
        (104, 109, 4, 24, 3, True),     # Corvette Club (S): Old Reverse
    ],
    4104: [  # Le Mans - Bugatti Circuit: only the European tours that already race at Le Mans (World Tour, R2.3)
        (101, 226, 6, 102, 4, True),    # Class S European Tour
        (102, 227, 6, 102, 4, True),    # V8 Supercars Tour
        (103, 228, 6, 102, 4, True),    # DTM Tour
        (104, 229, 6, 102, 4, True),    # Class R1 European Tour
    ],
    4107: [  # Tokyo Circuit (FM1)
        (101, 233, 4, 656, 3, True),    # Class C Asian Tour
        (102, 235, 4, 656, 3, True),    # Class A Asian Tour
        (103, 237, 4, 656, 3, True),    # Class R3 Asian Tour
    ],
}


def event_races_sql(offer):
    """(patch name, SQL bytes) of a track pack's Event List races, or None when it has none switched on. One
    statement per row (the game's SQLite predates multi-row VALUES), CRLF, no comments."""
    rows = [r for r in EVENT_RACES.get(offer, []) if r[5]]
    if not rows:
        return None
    lo, hi = EVENT_RACE_K
    sql = []
    for k, event, number, track, laps, _on in rows:
        if not lo <= k <= hi:
            raise SystemExit(f"offer {offer} race k {k}: outside {lo}-{hi} (fm3track.EVENT_RACE_K)")
        sql.append("INSERT OR REPLACE INTO Races (Id, EventId, RaceNumber, TrackId, NumLaps, ModeRaceNumber, "
                   f"TimeOfDayIndex) VALUES ({pack_row_id(offer, k)}, {event}, {number}, {track}, {laps}, 0, 0);")
    events = ", ".join(str(r[1]) for r in rows)
    sql.append("UPDATE Events SET NumberOfRaces = (SELECT COUNT(*) FROM Races WHERE EventId = Events.Id) "
               f"WHERE Id IN ({events});")
    return f"{pack_row_id(offer, EVENT_RACES_PATCH_K)}_execute.sql", ("\r\n".join(sql) + "\r\n").encode("ascii")


def event_races_loose(offer, rep):
    """The loose files ({path under <offer>_pri_65\\Media: bytes}) carrying a pack's Event List races."""
    p = event_races_sql(offer)
    if p is None:
        return {}
    on = [r for r in EVENT_RACES[offer] if r[5]]
    off = len(EVENT_RACES[offer]) - len(on)
    log(rep, f"career Event List: {len(on)} race{'' if len(on) == 1 else 's'} added (events {', '.join(str(r[1]) for r in on)})"
             + (f", {off} switched off" if off else "") + f": db/patch/{p[0]}")
    return {f"db/patch/{p[0]}": p[1]}


AUX_TABLES = [  # (table, key column, which Tracks column holds the key; None = the track id)
    ("StartGridPositions", "id", "DefaultStartGridPositionsId"),
    ("FlyingStartPositions", "id", "FlyingStartPosId"),
    ("SplitPoints", "TrackId", None),
    ("GraffitiPoints", "TrackId", None),
    ("TrackStartingMerges", "Tracks_id", None),
    ("TrackPittingZones", "Tracks_id", None),
    ("TurnSections", "TrackId", None),
]


def log(rep, line):
    rep.append(line)
    print(line)


def ro(path):
    return sqlite3.connect(f"file:{Path(path).as_posix()}?mode=ro&immutable=1", uri=True)


def fm3_ro(patch=None):
    """FM3's database, read-only. With `patch` (an FM3 content pack's db\\patch\\<n>_merge.slt), every table the
    patch has reads as the disc's rows plus the patch's (a TEMP view of the same name, which SQLite resolves before
    the disc's table): Sidewinder's Environments / Tracks / grid / split rows are only in the Motorsport Legends
    pack's 5005_merge.slt, not on FM3's disc. A table whose columns differ from the disc's reads the patch's rows
    only."""
    db = ro(FM3_DB)
    if not patch:
        return db
    db.execute("ATTACH DATABASE ? AS pk", (f"file:{Path(patch).as_posix()}?mode=ro&immutable=1",))
    for (t,) in db.execute("SELECT name FROM pk.sqlite_master WHERE type='table'").fetchall():
        c_disc = [r[1] for r in db.execute(f"PRAGMA main.table_info([{t}])")]
        c_pack = [r[1] for r in db.execute(f"PRAGMA pk.table_info([{t}])")]
        src = f"SELECT * FROM main.[{t}] UNION ALL SELECT * FROM pk.[{t}]" if c_disc == c_pack else f"SELECT * FROM pk.[{t}]"
        db.execute(f"CREATE TEMP VIEW [{t}] AS {src}")
    return db


def rows(db, sql, args=()):
    c = db.execute(sql, args)
    cols = [d[0] for d in c.description]
    return [OrderedDict(zip(cols, r)) for r in c.fetchall()]


def ci(folder, *names):
    """Case-insensitive path join (FM3 / FM4 trees mix cases; also right off Windows)."""
    p = Path(folder)
    for n in names:
        q = p / n
        if not q.exists() and p.is_dir():
            low = n.lower()
            q = next((c for c in p.iterdir() if c.name.lower() == low), q)
        p = q
    return p


def ai_name(env, ribbon, reverse):
    return f"{env}_{ribbon:02d}" + ("_R" if reverse else "")


# -- camera XML ------------------------------------------------------------------------------------
CAM_ORDER = ["Version", "Group", "Type", "StartCut", "CameraManShakeOn", "CameraManShakeAngVelModOn",
             "AutoZoomOn", "TargetSmoothingOn", "OverrideShakyCamParams", "OverrideTargetSmoothingParams",
             "AutoZoomScale", "AllowSeemlessTransition"]
CAM_NEW = {"Version": "3", "CameraManShakeAngVelModOn": "0", "TargetSmoothingOn": "0",
           "OverrideShakyCamParams": "0", "OverrideTargetSmoothingParams": "0", "AllowSeemlessTransition": "0"}
ANIM_ORDER = ["PosAnimType", "RotAnimType", "RotAnimPartToTarget", "TimeAnimType", "IsInCockpit",
              "ConstVelCamSpeed", "EaseIn", "EaseOut", "NumKeys"]
# Most common TimeAnimType in FM4's disc camera files per queue and position space
TIME_ANIM = {("Time", "WorldSpace"): "PathIndependent", ("Time", "BoundingBoxSpace"): "PathIndependent",
             ("Time", "CarSpace"): "AffectsPath", ("Time", "PartSpace"): "AffectsPath"}
CHILD_ORDER = ["ShakyCamParams", "TargetSmoothingParams", "Anim", "PostEffectsAnim", "FadeInOptions",
               "FadeOutOptions", "CameraPhysics", "CarPositioning", "DynamicLimiting"]
DYNAMIC_LIMITING = OrderedDict([("JumpPredictionTime", "0.000000"), ("DynamicLimitCurrentZoneForward", "0.000000"),
                                ("DynamicLimitNextZoneForward", "0.000000")])


def ordered(attrib, order):
    out = OrderedDict((k, attrib[k]) for k in order if k in attrib)
    out.update((k, v) for k, v in attrib.items() if k not in out)
    return out


def xml_out(elem, depth, nl, lines):
    pad = "  " * depth
    attrs = "".join(f' {k}="{v}"' for k, v in elem.attrib.items())
    if len(elem):
        lines.append(f"{pad}<{elem.tag}{attrs}>")
        for c in elem:
            xml_out(c, depth + 1, nl, lines)
        lines.append(f"{pad}</{elem.tag}>")
    else:
        lines.append(f"{pad}<{elem.tag}{attrs}/>")


def convert_cams(text, stats=None):
    """FM3 <Cams> text -> FM4 (Version 3) text."""
    root = ET.fromstring(text)
    queue = root.get("CutQueueType", "Time")
    st = stats if stats is not None else Counter()
    for cam in root:
        if cam.tag != "Cam":
            continue
        if cam.get("Version"):
            st["already versioned"] += 1
            continue
        a = OrderedDict(cam.attrib)
        for k, v in CAM_NEW.items():
            a.setdefault(k, v)
        cam.attrib.clear()
        cam.attrib.update(ordered(a, CAM_ORDER))
        anim = cam.find("Anim")
        if anim is not None:
            b = OrderedDict(anim.attrib)
            b.setdefault("TimeAnimType", TIME_ANIM.get((queue, b.get("PosAnimType")), "AffectsPath"))
            b.setdefault("IsInCockpit", "0")
            anim.attrib.clear()
            anim.attrib.update(ordered(b, ANIM_ORDER))
            for key in anim:
                key.attrib.setdefault("TimeC0", "0")
        if cam.find("DynamicLimiting") is None:
            dl = ET.SubElement(cam, "DynamicLimiting")
            dl.attrib.update(DYNAMIC_LIMITING)
        kids = sorted(list(cam), key=lambda c: CHILD_ORDER.index(c.tag) if c.tag in CHILD_ORDER else 99)
        for c in list(cam):
            cam.remove(c)
        cam.extend(kids)
        st["converted"] += 1
    root.set("NumCams", str(sum(1 for c in root if c.tag == "Cam")))
    lines = [""]
    xml_out(root, 0, "\r\n", lines)
    return "\r\n".join(lines) + "\r\n"


CAR_SPACES = ("CarSpace", "PartSpace", "BoundingBoxSpace")


KEY_VALUES = ("PosX", "PosY", "PosZ", "Yaw", "Pitch", "Roll", "FOV")


def window_keys(cam, t0, t1, seconds):
    """Re-key a world cut to the stretch `t0`..`t1` s of its own key path, played over `seconds`: two keys, the
    path's poses at t0 and t1 (linear between its keys, as the survey reads them), at 0
    and `seconds`. The cut's other children (fades, effects, physics) stay as they are."""
    anim = cam.find("Anim")
    keys = [k for k in anim if k.tag == "Key"]
    times = [float(k.get("Time")) for k in keys]

    def pose(t):
        j = max(0, min(len(keys) - 2, sum(1 for x in times[1:-1] if x <= t)))
        f = (t - times[j]) / (times[j + 1] - times[j])
        return {a: float(keys[j].get(a)) + f * (float(keys[j + 1].get(a)) - float(keys[j].get(a))) for a in KEY_VALUES}

    new = []
    for t, p in ((0.0, pose(t0)), (seconds, pose(t1))):
        k = ET.Element("Key", OrderedDict(keys[0].attrib))
        k.set("Time", f"{t:.6f}")
        for a, v in p.items():
            k.set(a, f"{v:.6f}")
        new.append(k)
    for k in keys:
        anim.remove(k)
    anim.extend(new)
    anim.set("NumKeys", "2")


def prerace_fm4_rhythm(fm3_text, fm4_text, vistas, rep, windows=None):
    """Pre-race cuts in FM4's rhythm.  Every FM4 disc layout's PreRaceCams.xml opens with one world-space
    vista and then cuts round the car parked at a marker (`<CarPositioning>`), the last cut a ResetPlayback
    with no animation (228 of 228 files: 224 start W, then C/P/B cuts).  FM3's files are all world-space
    vistas with no marker.  Here: the chosen FM3 cuts (converted, each kept for its own FM3 on-screen
    time, the time to the next cut in FM3's file), then the FM4 file's cuts from its first car-space cut
    on, shifted to follow, its closing cut included. `windows` {FM3 cut index: (t0, t1, seconds)}: that cut
    shows only t0..t1 s of its key path, slowed to `seconds` on screen (window_keys)."""
    r3 = ET.fromstring(fm3_text)
    r4 = ET.fromstring(fm4_text)
    c3 = [c for c in r3 if c.tag == "Cam"]
    c4 = [c for c in r4 if c.tag == "Cam"]
    first_car = next(i for i, c in enumerate(c4) if c.find("Anim") is not None
                     and c.find("Anim").get("PosAnimType") in CAR_SPACES)
    out = ET.Element("Cams", OrderedDict(r4.attrib))
    t = 0.0
    picked = []
    for i in vistas:
        cam = c3[i]
        dur = float(c3[i + 1].get("StartCut")) - float(cam.get("StartCut"))
        if windows and i in windows:
            t0, t1, dur = windows[i]
            window_keys(cam, t0, t1, dur)
            log(rep, f"  pre-race: FM3 cut #{i} re-keyed to {t0:.2f}-{t1:.2f} s of its path over {dur:.1f} s")
        cam.set("StartCut", f"{t:.6f}")
        out.append(cam)
        picked.append(f"#{i} {dur:.0f} s")
        t += dur
    orig = float(c4[first_car].get("StartCut"))
    shift = t - orig
    for cam in c4[first_car:]:
        cam.set("StartCut", f"{float(cam.get('StartCut')) + shift:.6f}")
        out.append(cam)
    out.set("NumCams", str(len(out)))
    lines = [""]
    xml_out(out, 0, "\r\n", lines)
    log(rep, f"  pre-race: FM3 vistas {', '.join(picked)} (of {len(c3) - 1} cuts), then FM4's {len(c4) - first_car} "
             f"cuts from {orig:.0f} s on, shifted by {shift:+.0f} s "
             f"(loop {float(out[-1].get('StartCut')):.0f} s)")
    return "\r\n".join(lines) + "\r\n"


# -- CollObjs.xml ----------------------------------------------------------------------------------
OBJ_RE = re.compile(r'<(Obj\d+) PhysicsType="([^"]+)" GraphicsName="([^"]+)">(.*?)</\1>', re.S)
POS_RE = re.compile(r'<Pos x="([^"]+)" y="([^"]+)" z="([^"]+)"')


def collobjs(text):
    out = []
    for m in OBJ_RE.finditer(text):
        p = POS_RE.search(m.group(4))
        out.append({"type": m.group(2), "gfx": m.group(3), "body": m.group(4),
                    "pos": tuple(float(v) for v in p.groups())})
    return out


def collobj_map(fm3_tracks, fm4_tracks, rep):
    """FM3 GraphicsName -> FM4 GraphicsName, by identical positions in the ribbons both have."""
    votes = {}
    pairs = 0
    for d3 in sorted(p for p in Path(fm3_tracks).iterdir() if p.is_dir() and p.name.lower().startswith("ribbon_")):
        d4 = ci(fm4_tracks, d3.name)
        f3, f4 = ci(d3, "CollObjs.xml"), ci(d4, "CollObjs.xml")
        if not (f3.is_file() and f4.is_file()):
            continue
        pairs += 1
        b = collobjs(f4.read_text(encoding="latin-1"))
        for o in collobjs(f3.read_text(encoding="latin-1")):
            best = min(b, key=lambda q: math.dist(q["pos"], o["pos"]), default=None)
            if best and best["type"] == o["type"] and math.dist(best["pos"], o["pos"]) < 0.05:
                votes.setdefault(o["gfx"], Counter())[best["gfx"]] += 1
    m = {k: v.most_common(1)[0][0] for k, v in votes.items()}
    clash = sum(1 for v in votes.values() if len(v) > 1)
    log(rep, f"  CollObjs number map FM3 -> FM4: {len(m)} objects from {pairs} ribbon pairs"
             + (f" ({clash} with conflicting votes, majority kept)" if clash else ""))
    return m


def convert_collobjs(text, gmap, rep):
    kept, dropped = [], []
    for o in collobjs(text):
        if o["gfx"] in gmap:
            o["gfx"] = gmap[o["gfx"]]
            kept.append(o)
        else:
            dropped.append(o["gfx"])
    lines = ['<?xml version="1.0" ?>', "<CollObjs>"]
    for i, o in enumerate(kept):
        lines.append(f'\t<Obj{i} PhysicsType="{o["type"]}" GraphicsName="{o["gfx"]}">{o["body"]}</Obj{i}>')
    lines.append("</CollObjs>")
    log(rep, f"  CollObjs.xml: {len(kept)} objects kept (renumbered to FM4), {len(dropped)} dropped "
             f"(their FM3 object is not in FM4's environment): {' '.join(dropped) or '-'}")
    return "\r\n".join(lines) + "\r\n"


# -- audio decision zones --------------------------------------------------------------------------
ZONE_RE = re.compile(r'<Zone\d+\s+active="([^"]+)" simplechangezone="([^"]+)" enterzone="([^"]+)" '
                     r'exitzone="([^"]+)" enterzonemusicparam="([^"]+)" exitzonemusicparam="([^"]+)"/>')


def mirror_zones(text):
    zones = []
    for m in ZONE_RE.finditer(text):
        act, simple, en, ex, pen, pex = m.groups()
        if act == "1":
            zones.append((act, simple, 1.0 - float(ex), 1.0 - float(en), pex, pen))
    zones.sort(key=lambda z: z[2])
    lines = ["", "<DecisionZones>"]
    for i, (act, simple, en, ex, pen, pex) in enumerate(zones):
        lines.append(f'  <Zone{i} active="{act}" simplechangezone="{simple}" enterzone="{en:.6f}" '
                     f'exitzone="{ex:.6f}" enterzonemusicparam="{pen}" exitzonemusicparam="{pex}"/>')
    lines.append(f'  <Zone{len(zones)} active="0" simplechangezone="0" enterzone="99.000000" exitzone="99.000000" '
                 'enterzonemusicparam="0.000000" exitzonemusicparam="0.000000"/>')
    lines.append("</DecisionZones>")
    return "\r\n".join(lines) + "\r\n"


# -- database -------------------------------------------------------------------------------------
def convert_rows(cfg, rep, borrowed):
    f3, f4 = ro(FM3_DB), ro(FM4_DB)
    tid = cfg["id"]
    if f4.execute("SELECT 1 FROM Tracks WHERE id=?", (tid,)).fetchone():
        raise SystemExit(f"FM4 already has Tracks row {tid}")
    r3 = rows(f3, "SELECT * FROM Tracks WHERE id=?", (tid,))[0]
    donor = rows(f4, "SELECT * FROM Tracks WHERE id=?", (cfg["donor_track"],))[0]
    cols4 = [r[1] for r in f4.execute("PRAGMA table_info(Tracks)")]
    row = OrderedDict()
    for c in cols4:
        if c in r3:
            row[c] = r3[c]
            # A column FM4 gives one value on every row follows FM4's convention.  XMirror321 is 1 on 39 of
            # FM3's 109 tracks (Le Mans included) and 0 on all 127 of FM4's: kept at 1 it mirrors FM4's 3-2-1
            # cockpit cut (321Cams.xml, PartSpace "handsAnchor") to the passenger side.
            same = f4.execute(f"SELECT COUNT(DISTINCT [{c}]), MIN([{c}]) FROM Tracks").fetchone()
            if same[0] == 1 and r3[c] != same[1]:
                row[c] = same[1]
                log(rep, f"Tracks.{c}: FM3's {r3[c]!r} -> {same[1]!r}, the value of every FM4 track")
        else:
            row[c] = donor[c]
            if c in ("QuickRaceLapCountKinect", "SatImageName", "IsRealWorld"):
                borrowed.append(f"Tracks.{c} = {donor[c]!r} (FM4 track {donor['id']})")
    row["IsReverse"] = 1 if cfg["reverse"] else 0
    row["IsHomespace"] = 0
    row["CarsPerUniverse"] = 0
    row["MiniRibbonPath"] = (f"GAME:\\Media\\UI\\Textures\\UI4\\Logos\\Mini_Track_Ribbons\\"
                             f"RIB_{cfg['thumb']}{cfg['ribbon'] + 1}.tga")
    row["RichPresence"] = donor["RichPresence"]
    borrowed.append(f"Tracks.RichPresence = {donor['RichPresence']} (FM4 track {donor['id']}; FM3's "
                    f"{r3['RichPresence']} indexes FM3's own presence strings)")
    for c, want in (("RibbonIndex", cfg["ribbon"]), ("ReverseIndex", cfg["base"]), ("MediaName", cfg["env"])):
        if row[c] != want:
            raise SystemExit(f"registry and FM3 row disagree on {c}: {row[c]!r} / {want!r}")
    dropped = [c for c in r3 if c not in cols4]
    log(rep, f"Tracks {tid}: FM3's row; FM3-only columns dropped: {', '.join(dropped)}")
    out = OrderedDict([("Tracks", [row])])
    for t, key, col in AUX_TABLES:
        kv = row[col] if col else tid
        have = f4.execute(f"SELECT COUNT(*) FROM [{t}] WHERE [{key}]=?", (kv,)).fetchone()[0]
        if have:
            log(rep, f"  {t} {key}={kv}: FM4 already has {have} row(s) (kept from FM3 by Turn 10)")
            continue
        if t == "TurnSections":
            if cfg["reverse"]:
                src = rows(f4, "SELECT * FROM TurnSections WHERE TrackId=?", (cfg["donor_track"],))
                new = [OrderedDict([("TrackId", tid), ("Begin", round(1 - r["End"], 3)),
                                    ("End", round(1 - r["Begin"], 3)), ("Apex", round(1 - r["Apex"], 3))])
                       for r in src]
                new.sort(key=lambda r: r["Begin"])
                out[t] = new
                borrowed.append(f"TurnSections: {len(new)} = FM4 track {cfg['donor_track']}'s, mirrored")
                log(rep, f"  {t}: {len(new)} rows mirrored from FM4 track {cfg['donor_track']}")
            else:
                log(rep, f"  {t}: none (GAP: no FM3 source)")
            continue
        src = rows(f3, f"SELECT * FROM [{t}] WHERE [{key}]=?", (kv,))
        if not src:
            log(rep, f"  {t} {key}={kv}: none in FM3 either")
            continue
        if t == "StartGridPositions":
            raise SystemExit(f"grid {kv}: FM3 absolute grid -> FM4 slots not implemented yet")
        cols_t = [r[1] for r in f4.execute(f"PRAGMA table_info([{t}])")]
        new = []
        for r in src:
            n = OrderedDict()
            for c in cols_t:
                if c == "ID" and c not in r:
                    # the track's block for its splits, the pack's for any other table (not FM4 disc's MAX + 1)
                    k = len(new) + 1
                    n[c] = track_row_id(tid, k) if t == "SplitPoints" else pack_row_id(cfg["offer"], k)
                else:
                    n[c] = r[c]
            new.append(n)
        out[t] = new
        log(rep, f"  {t}: {len(new)} rows from FM3")
    return out


def write_patch(out, path):
    f4 = ro(FM4_DB)
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists():
        path.unlink()
    db = sqlite3.connect(str(path))
    db.execute("PRAGMA page_size=1024")
    db.execute("PRAGMA encoding='UTF-8'")
    for t, rs in out.items():
        cols = [(r[1], r[2]) for r in f4.execute(f"PRAGMA table_info([{t}])")]
        # FM4's patches declare the columns without a primary key
        db.execute(f"CREATE TABLE [{t}] (" + ",".join(f"[{c}] {ty}".rstrip() for c, ty in cols) + ")")
        db.executemany(f"INSERT INTO [{t}] VALUES ({','.join('?' * len(cols))})",
                       [[r[c] for c, _ in cols] for r in rs])
    db.commit()
    db.execute("VACUUM")
    db.close()


# -- strings --------------------------------------------------------------------------------------
def fm3_track_strings(names, root=None):
    """{lang: {name: text}} from FM3's disc string zips (one zip per language, bare Tracks.str), or with `root`
    from an FM3 content pack's loose tables (<root>\\<LANG>\\Tracks.str)."""
    return fm3_strings("Tracks.str", names, root)


def fm4_languages():
    """FM4's string table languages (upper case), from its newest table set (as fm4_table_bytes finds it)."""
    if TRACKS_STR_BASE.is_file():
        return sorted({i.filename.partition("/")[0].upper() for i in FZip(TRACKS_STR_BASE).infos()
                       if i.filename.partition("/")[2].lower() == "tracks.str"})
    return sorted(p.stem.upper() for p in FM4_DISC_STRINGS.glob("*.zip"))


def given_strings():
    """shared_strings' form with only the ports whose names are all given, so they need nothing of FM3 (a port not from FM3:
    fm1env.py's Tokyo Circuit): the same text in every language of FM4's own tables. For a player without FM3's disc."""
    out = {}
    langs = fm4_languages()
    for port in ENV_PORTS.values():
        if set(port["tracks"]) - set(port.get("track_names", {})):
            continue
        for t, cols in port["track_names"].items():
            for col, text in cols.items():
                out.setdefault("Tracks", []).append((f"IDS_{col}_{t}", given_text(text, langs)))
        # a port with given layout names only (Sidewinder's) leaves its environment's text to FM3's, the names
        # cache or the installed pack
        if "names" not in port or "location" not in port:
            continue
        for col, text in list(port["names"].items()) + [("Location", port["location"]), ("Description", port["description"])]:
            out.setdefault("Environments", []).append((f"IDS_{col}_{port['env_id']}", given_text(text, langs)))
    return out


def port_table_strings(installed=None):
    """{table: [(name, {LANG: text})]}: strings a port adds to tables FM4's string zips already carry (ENV_PORTS
    "table_strings": {table: {name: {LANG: text}}}; a country name for a List_Country row of the port's own). With
    `installed` (a content store's package folder names, lower case) only the installed ports'."""
    out = {}
    for port in ENV_PORTS.values():
        if installed is not None and port["package"].lower() not in installed:
            continue
        for table, names in port.get("table_strings", {}).items():
            for name, texts in names.items():
                out.setdefault(table, []).append((name, dict(texts)))
    return out


def ports_without_fm3_pack():
    """The packages of the ports whose FM3 content pack (db patch and string tables) isn't here: shared_strings
    leaves their names out."""
    return {p["package"] for p in ENV_PORTS.values()
            if p.get("fm3_db") and not (Path(p["fm3_db"]).is_file() and Path(p["fm3_strings"]).is_dir())}


def shared_strings():
    """{"Tracks": [(name, {LANG: text})]}: the layout names of every released registry track that
    FM4's newest Tracks.str lacks, in FM3's text per language (EN where FM3 has no such language),
    for the shared strings pack (hzstrings.py, decision 9.4).  Tracks.str is a whole-table
    replacement, so per-track string zips would hide each other's names."""
    for key, port in ENV_PORTS.items():
        if port["env_id"] in FM4_PACK_ENVS:
            raise SystemExit(f"{key}: environment id {port['env_id']} is FM4's {FM4_PACK_ENVS[port['env_id']]}")
    if not (FM3_DISC / "DB" / "gamedb.slt").is_file():
        # FM3 not here (FM4ever Setup on a player's PC): only the names that need nothing of it
        return given_strings()
    # FM4's newest Tracks.str: the July pack's, or without that pack the disc's (FM4ever
    # Setup on a player's PC without it, the ported tracks still get their names)
    en4 = StrTable(fm4_table_bytes("EN", "Tracks.str")).text
    want = []
    # A port whose FM3 content pack isn't here (FM4ever Setup on a player's PC without
    # it; a tester without the Motorsport Legends pack) is left out, its environment's
    # and layouts' names with it (hzstrings.extra_tables then keeps an earlier build's).
    left_out = ports_without_fm3_pack()
    ports = [p for p in ENV_PORTS.values() if p["package"] not in left_out]
    skipped = {t for p in ENV_PORTS.values() if p not in ports for t in p["tracks"]}
    # where each layout's FM3 row and text are: FM3's disc, or an FM3 content pack (its db patch and loose tables)
    src = OrderedDict((cfg["id"], (None, None)) for cfg in TRACKS.values()
                      if not cfg.get("test_only") and cfg["id"] not in skipped)
    for port in ports:
        for t in port["tracks"]:
            if t in port.get("track_names", {}):
                continue                        # a layout with no FM3 row: its names are given (below)
            src.setdefault(t, (port.get("fm3_db"), port.get("fm3_strings")))
    dbs = {}
    for tid, (patch, root) in src.items():
        if patch not in dbs:
            dbs[patch] = fm3_ro(patch)
        f3 = dbs[patch]
        r = rows(f3, "SELECT DisplayName, ShortDisplayName FROM Tracks WHERE id=?", (tid,))[0]
        for col in ("DisplayName", "ShortDisplayName"):
            name, sid = f"IDS_{col}_{tid}", r[col]
            if key_hash("Tracks") << 16 | key_hash(name) != int(sid[2:]):
                raise SystemExit(f"{name}: string id {sid} is not the hash of the name")
            if (int(sid[2:]) & 0xFFFF) not in en4:
                want.append((name, root))
    out = {}
    if want:
        fm3 = {root: fm3_track_strings({n for n, r in want if r == root}, root) for root in {r for _n, r in want}}
        out["Tracks"] = [(n, {lang: t[n] for lang, t in fm3[root].items() if t.get(n)}) for n, root in want]
    langs = None
    for port in ENV_PORTS.values():
        # given layout names (a port not from FM3: fm1env.py's; Sidewinder's, even without its FM3 pack here:
        # they need nothing of it), the same in every language FM3's tables have
        for t, cols in port.get("track_names", {}).items():
            if langs is None:
                langs = fm3_strings("Tracks.str", set())
            for col, text in cols.items():
                out.setdefault("Tracks", []).append((f"IDS_{col}_{t}", given_text(text, langs)))
    env_items = []
    for port in ports:
        e = port["env_id"]
        if "fm3_env" in port:
            # FM3's environment under a new id: FM3's strings of its own id, FM4's description of another
            f = port["fm3_env"]
            fm3 = fm3_strings("Environments.str", {f"IDS_{c}_{f}" for c in ("DisplayName", "ShortDisplayName", "Location")})
            for c in ("DisplayName", "ShortDisplayName", "Location"):
                env_items.append((f"IDS_{c}_{e}", {lang: t[f"IDS_{c}_{f}"] for lang, t in fm3.items() if t.get(f"IDS_{c}_{f}")}))
            d4 = fm4_strings("Environments", f"IDS_Description_{port['description_fm4']}")
            env_items.append((f"IDS_Description_{e}", d4))
            continue
        if "names" in port and "location" in port:
            # a new environment not from FM3: given names, location and description, the same in every language
            langs = fm3_strings("Environments.str", set())
            for col, text in list(port["names"].items()) + [("Location", port["location"]),
                                                             ("Description", port["description"])]:
                env_items.append((f"IDS_{col}_{e}", given_text(text, langs)))
            continue
        if "names" in port:
            # a new environment: given names, FM3's location of `location_from`
            lf = port["location_from"]
            fm3 = fm3_strings("Environments.str", {f"IDS_Location_{lf}"})
            for col, text in port["names"].items():
                env_items.append((f"IDS_{col}_{e}", {lang: text for lang in fm3}))
            for col in ("Location", "Description"):
                env_items.append((f"IDS_{col}_{e}", {lang: t[f"IDS_Location_{lf}"] for lang, t in fm3.items()
                                                     if t.get(f"IDS_Location_{lf}")}))
            continue
        names = [f"IDS_DisplayName_{e}", f"IDS_ShortDisplayName_{e}", f"IDS_Location_{e}"]
        fm3 = fm3_strings("Environments.str", set(names), port.get("fm3_strings"))
        for n in names:
            texts = {lang: t[n] for lang, t in fm3.items() if t.get(n)}
            # FM3's placeholder text in some languages (`en_text`: name -> those languages, None = all): EN's
            for lang in (port.get("en_text", {}).get(n, ()) or texts) if n in port.get("en_text", {}) else ():
                texts[lang] = texts["EN"]
            env_items.append((n, texts))
        # FM4's Environments.Description (FM3 has none): the port's own text, else the location text
        if "description" in port:
            env_items.append((f"IDS_Description_{e}", {lang: port["description"] for lang in fm3}))
        else:
            env_items.append((f"IDS_Description_{e}", {lang: t[f"IDS_Location_{e}"] for lang, t in fm3.items()
                                                       if t.get(f"IDS_Location_{e}")}))
    if env_items:
        out["Environments"] = env_items
    # the name swap: FM3's text (Amalfi Coast) for FM4's strings of the short circuit
    for table, name in RENAMES:
        fm3 = fm3_strings(f"{table}.str", {name})
        out.setdefault(table, []).append((name, {lang: t[name] for lang, t in fm3.items() if t.get(name)}))
    for table, name, text in RENAME_TEXT:
        out.setdefault(table, []).append((name, {lang: text for lang in fm3_strings(f"{table}.str", set())}))
    return out


def track_name_packages():
    """{(table, name): {package}}: the track port(s) each name of shared_strings belongs to - a layout's names
    its TRACKS entry's and its ENV_PORTS port's packages, an environment's its port's, the Amalfi rename
    Rally di Positano's (the circuit takes FM3's name only when the rally takes FM4's)."""
    out = {}
    for cfg in TRACKS.values():
        for col in ("DisplayName", "ShortDisplayName"):
            out.setdefault(("Tracks", f"IDS_{col}_{cfg['id']}"), set()).add(cfg["package"])
    for port in ENV_PORTS.values():
        for t in port["tracks"]:
            for col in ("DisplayName", "ShortDisplayName"):
                out.setdefault(("Tracks", f"IDS_{col}_{t}"), set()).add(port["package"])
        for col in ("DisplayName", "ShortDisplayName", "Location", "Description"):
            out.setdefault(("Environments", f"IDS_{col}_{port['env_id']}"), set()).add(port["package"])
    for table, name in RENAMES + [(t, n) for t, n, _ in RENAME_TEXT]:
        out.setdefault((table, name), set()).add(ENV_PORTS["positano"]["package"])
    return out


def track_packages():
    """Every track port's package (TRACKS and ENV_PORTS)."""
    return {p for ps in track_name_packages().values() for p in ps}


def only_installed(tables, installed):
    """shared_strings' {table: [(name, texts)]} without the names of track ports not installed: a player
    without a port must keep FM4's own text (an outside tester, Benchmark listed as "Le Mans -
    Bugatti Circuit", when Le Mans Bugatti still had FM4 Test Track's environment id 14), and the
    Amalfi rename is the rally's. `installed`: the content store's package folder names (lower case)."""
    owners = track_name_packages()
    return {tab: [(n, t) for n, t in items if not owners.get((tab, n)) or owners[(tab, n)] & installed]
            for tab, items in tables.items()}


FM4_DISC_STRINGS = FM4_MEDIA / "StringTables"     # the disc's <LANG>.zip, tables at the root


def fm4_table_bytes(lang, table):
    """One table of FM4's newest table set: TRACKS_STR_BASE's <LANG>/<table> when that pack is here, else the
    disc's <LANG>.zip (FM4ever Setup on a player's PC without FM4's July pack)."""
    if TRACKS_STR_BASE.is_file():
        z = FZip(TRACKS_STR_BASE)
        want = f"{lang}/{table}".lower()
        return z.read(next(i for i in z.infos() if i.filename.lower() == want))
    z = FZip(next(p for p in sorted(FM4_DISC_STRINGS.glob("*.zip")) if p.stem.lower() == lang.lower()))
    return z.read(next(i for i in z.infos() if i.filename.lower() == table.lower()))


def fm4_strings(table, name):
    """{LANG: text} of one string of FM4's newest table set (TRACKS_STR_BASE: <LANG>/<table>.str; without that pack,
    the disc's <LANG>.zip)."""
    out = {}
    if TRACKS_STR_BASE.is_file():
        z = FZip(TRACKS_STR_BASE)
        srcs = [(i.filename.partition("/")[0], z, i) for i in z.infos()
                if i.filename.partition("/")[2].lower() == f"{table.lower()}.str"]
    else:
        srcs = []
        for p in sorted(FM4_DISC_STRINGS.glob("*.zip")):
            z = FZip(p)
            srcs += [(p.stem, z, i) for i in z.infos() if i.filename.lower() == f"{table.lower()}.str"]
    for lang, z, i in srcs:
        t = StrTable(z.read(i.filename))
        s = t.text.get(key_hash(name))
        if s:
            out[lang.upper()] = s
    return out


def fm3_strings(table, names, root=None):
    """{lang: {name: text}} of one FM3 string table: FM3's disc string zips (bare <table> at the root), or with
    `root` an FM3 content pack's loose tables (<root>\\<LANG>\\<table>: the pack's whole table, disc strings
    included)."""
    out = {}
    if root:
        srcs = [(d.name, ci(d, table).read_bytes()) for d in sorted(Path(root).iterdir()) if ci(d, table).is_file()]
    else:
        srcs = [(z.stem, FZip(z).read(table)) for z in sorted(Path(FM3_STRINGS).glob("*.zip"))]
    for lang, data in srcs:
        t = StrTable(data)
        out[lang.upper()] = {n: t.text[k] for k, n in t.names.items() if n in names}
    return out


def build_strings(row, out_zip, rep):
    names = {}
    for col in ("DisplayName", "ShortDisplayName"):
        names[f"IDS_{col}_{row['id']}"] = row[col]
    for n, v in names.items():
        if key_hash("Tracks") << 16 | key_hash(n) != int(v[2:]):
            raise SystemExit(f"{n}: string id {v} is not the hash of the name")
    z = FZip(TRACKS_STR_BASE)
    en = StrTable(z.read("EN/tracks.str")).text
    if all((int(v[2:]) & 0xFFFF) in en for v in names.values()):
        log(rep, f"strings: none needed: FM4's Tracks.str still has {', '.join(names)} "
                 f"({en[int(row['DisplayName'][2:]) & 0xFFFF]!r} / {en[int(row['ShortDisplayName'][2:]) & 0xFFFF]!r})")
        return False
    fm3 = fm3_track_strings(set(names))
    ents = []
    for info in z.infos(["*/tracks.str"]):
        lang = info.filename.split("/")[0]
        t = StrTable(z.read(info))
        src = fm3.get(lang.upper()) or fm3["EN"]
        for n in names:
            t.add(n, src.get(n) or fm3["EN"][n])
        ents.append((f"{lang}/Tracks.str", t.to_bytes()))
    write_zip(out_zip, ents)
    check_layout(out_zip)
    log(rep, f"strings: {out_zip.name}: Tracks.str of FM4's newest table set ({TRACKS_STR_BASE.name}) in "
             f"{len(ents)} languages + {', '.join(names)} (EN: {fm3['EN'][list(names)[0]]!r} / "
             f"{fm3['EN'][list(names)[1]]!r}); FM3's text per language, EN where FM3 has no such language")
    return True


# -- build ----------------------------------------------------------------------------------------
def tex_zip():
    z = FZip(FM4_TEXTURES)
    return z, {i.filename.lower(): i for i in z.infos()}


RIB_FOLDERS = ["UI4/Logos/Mini_Track_Ribbons", "UI4/Logos/Track_Ribbons_LG", "UI4/Logos/Track_Ribbons_Kinect",
               "UI4/World_Tour/SAT_RIBBONS"]


def build(args):
    cfg = dict(TRACKS[args.track])
    cfg["_track"] = args.track
    for k in ("crowd", "pvs", "pvspatch", "sh"):
        if getattr(args, k, None):
            cfg[k] = getattr(args, k)
    env, rib, base = cfg["env"], cfg["ribbon"], cfg["base"]
    out_root = Path(args.out) / args.track
    pack_root = out_root / "pack"
    pkg = pack_root / cfg["package"]
    if pkg.exists():
        shutil.rmtree(pkg)
    rep, borrowed = [], []
    log(rep, f"== {args.track}: FM3 track {cfg['id']} ({env} ribbon {rib}, base ribbon {base}) -> "
             f"offer {cfg['offer']}, package {cfg['package']}")
    main = OrderedDict()           # main zip entries
    loose = OrderedDict()          # loose folder entries (under Media\)
    fm3 = Path(cfg["fm3"])
    fm3_env = ci(fm3, "Tracks", env)
    fm4_env = ci(FM4_MEDIA, "tracks", env)
    rdir = f"Ribbon_{rib:02d}"

    # database
    out = convert_rows(cfg, rep, borrowed)
    patch = out_root / "stage" / f"{cfg['offer'] * 1000}_merge.slt"
    write_patch(out, patch)
    main[f"media/db/patch/{patch.name}"] = patch.read_bytes()
    log(rep, f"database: {patch.name}, " + ", ".join(f"{t} {len(r)}" for t, r in out.items()))

    # ribbon files: cameras, CollObjs
    st = Counter()
    for name in ("PreRaceCams.xml", "TrackSegCams.xml"):
        src = ci(fm3_env, rdir, name)
        main[f"media/Tracks/{env}/{rdir}/{name}"] = convert_cams(src.read_text(encoding="latin-1"), st).encode("latin-1")
    log(rep, f"cameras: FM3 {rdir}\\PreRaceCams.xml, TrackSegCams.xml -> FM4 Version 3 ({st['converted']} cameras)")
    pr = cfg.get("prerace")
    if pr:
        key = f"media/Tracks/{env}/{rdir}/PreRaceCams.xml"
        fm4_pr = ci(fm4_env, f"Ribbon_{pr['car_cuts']:02d}", "PreRaceCams.xml")
        main[key] = prerace_fm4_rhythm(main[key].decode("latin-1"), fm4_pr.read_text(encoding="latin-1"),
                                       pr["vistas"], rep).encode("latin-1")
        borrowed.append(f"pre-race car cuts = FM4 ribbon {pr['car_cuts']}'s PreRaceCams.xml (its car marker)")
    gmap = collobj_map(fm3_env, fm4_env, rep)
    main[f"media/Tracks/{env}/{rdir}/CollObjs.xml"] = convert_collobjs(
        ci(fm3_env, rdir, "CollObjs.xml").read_text(encoding="latin-1"), gmap, rep).encode("latin-1")

    # new textures (this layout's own copies of environment textures)
    tex_files = OrderedDict()
    if getattr(args, "no_new_textures", False):
        cfg["new_textures"] = {}
    if cfg.get("new_textures"):
        tdir = out_root.parent / args.track / "textures"
        cfg["_new_textures"] = {}
        for old, spec in sorted(cfg["new_textures"].items()):
            tid = spec["id"]
            for suffix in (".bix", "_B.bix"):
                p = tdir / f"_0x{tid:08x}{suffix}"
                if not p.is_file():
                    # made by <track>
                    raise SystemExit(f"{p} missing: the track's textures are not made ({args.track})")
                tex_files[f"_0x{tid:08x}{suffix}"] = p.read_bytes()
            cfg["_new_textures"][old] = (tid, spec.get("kind"))
        log(rep, f"textures: {len(cfg['_new_textures'])} new ({', '.join(f'{t:#x}' for t, _k in cfg['_new_textures'].values())}) "
                 f"from {tdir}")

    # converted FM3 objects (scripts\tracks\track_models.py: files and manifest)
    if cfg.get("convert_models") and not getattr(args, "no_models", False):
        mdir = out_root.parent / args.track / "models"
        if not (mdir / "manifest.json").is_file():
            raise SystemExit(f"{mdir}\\manifest.json missing: make it with scripts\\tracks\\track_models.py {args.track}")
        man = json.loads((mdir / "manifest.json").read_text())
        cfg["_models"] = man
        for o in man["objects"]:
            tex_files[o["file"]] = (mdir / o["file"]).read_bytes()
        tdir = out_root.parent / args.track / "textures"
        for tid in man["textures"]:
            for suffix in (".bix", "_B.bix"):
                tex_files[f"_0x{int(tid):08x}{suffix}"] = (tdir / f"_0x{int(tid):08x}{suffix}").read_bytes()
        log(rep, f"models: {len(man['objects'])} converted FM3 objects, {len(man['textures'])} of FM3's textures "
                 f"(from {mdir})")
        # FM3's lightmaps for FM4 objects FM4 shipped none for (track_models.py)
        cfg.setdefault("_new_textures", {})
        for e in man.get("lightmaps", []):
            if e["slot"] in cfg["_new_textures"]:
                continue
            for suffix in (".bix", "_B.bix"):
                tex_files[f"_0x{e['tid']:08x}{suffix}"] = (tdir / f"_0x{e['tid']:08x}{suffix}").read_bytes()
            cfg["_new_textures"][e["slot"]] = (e["tid"], 12)
        if man.get("lightmaps"):
            log(rep, f"lightmaps: {len(man['lightmaps'])} FM4 objects without a lightmap file get FM3's "
                     f"({', '.join(sorted({e['name'] for e in man['lightmaps']})[:6])}, ...)")

    # base-ribbon files of a new base ribbon
    if cfg.get("base_files"):
        build_base_files(cfg, fm3_env, fm4_env, main, loose, rep, borrowed)

    # AI
    ai = ai_name(env, rib, cfg["reverse"])
    fm3_ai = ci(fm3, "AI", "Tracks")
    n_ai = 0
    for ext in (".geo", ".seg", ".irt", ".pit"):
        p = ci(fm3_ai, ai + ext)
        if p.is_file():
            loose[f"AI/Tracks/{ai}{ext}"] = p.read_bytes()
            n_ai += 1
    for lvl in ("Level1", "Level2", "Level3"):
        loose[f"AI/Tracks/{lvl}/{ai}.bin"] = ci(fm3_ai, lvl, ai + ".bin").read_bytes()
        n_ai += 1
    loose[f"AI/Tracks/SegmentProfiles/{ai}/default.bin"] = ci(fm3_ai, "SegmentProfiles", ai, "Default.bin").read_bytes()
    n_ai += 1
    log(rep, f"AI: {n_ai} FM3 files {ai}.* (.geo .seg .irt .pit, Level1-3, SegmentProfiles; same MLP schemas as FM4)")

    # audio
    fm4_aud = ci(FM4_MEDIA, "audio", "tracks", env, f"ribbon_{rib:02d}")
    fm3_aud = ci(fm3, "Audio", "tracks", env, f"Ribbon_{rib:02d}")
    stem = f"{env.lower()}ribbon_{rib:02d}"
    for suffix in ("", "reverb"):
        if ci(fm4_aud, f"{stem}{suffix}.xml").is_file():
            log(rep, f"audio: {stem}{suffix}.xml is on FM4's disc (kept from FM3 by Turn 10)")
        elif ci(fm3_aud, f"{stem}{suffix}.xml").is_file():
            loose[f"Audio/Tracks/{env}/ribbon_{rib:02d}/{stem}{suffix}.xml"] = ci(fm3_aud, f"{stem}{suffix}.xml").read_bytes()
            log(rep, f"audio: {stem}{suffix}.xml from FM3")
        else:
            log(rep, f"audio: {stem}{suffix}.xml: GAP (neither game has it)")
    dz = f"{stem}decisionzones.xml"
    if not ci(fm4_aud, dz).is_file():
        donor = ci(FM4_MEDIA, "audio", "tracks", env, f"ribbon_{base:02d}", f"{env.lower()}ribbon_{base:02d}decisionzones.xml")
        if cfg["reverse"] and donor.is_file():
            loose[f"Audio/Tracks/{env}/ribbon_{rib:02d}/{dz}"] = mirror_zones(donor.read_text(encoding="latin-1")).encode("latin-1")
            borrowed.append(f"audio {dz} = FM4 ribbon {base}'s decision zones, mirrored")
            log(rep, f"audio: {dz} BORROWED: FM4 ribbon {base}'s music zones mirrored to the reverse lap")
        else:
            log(rep, f"audio: {dz}: none (GAP: FM3 has no music zones; the bank plays without zone changes [I])")

    # UI ribbon art
    tz, tidx = tex_zip()
    nm = f"RIB_{cfg['thumb']}{rib + 1}.xds"
    dn = f"RIB_{cfg['thumb']}{cfg['art_donor_ribbon'] + 1}.xds"
    for folder in RIB_FOLDERS:
        if f"{folder}/{nm}".lower() in tidx:
            log(rep, f"art: {folder}/{nm} is on FM4's disc")
            continue
        d = tidx.get(f"{folder}/{dn}".lower())
        if d is None:
            log(rep, f"art: {folder}/{nm}: none (FM4 has no {dn} there either; the game falls back [I])")
            continue
        main[f"media/UI/Textures/{folder}/{nm}"] = tz.read(d)
        borrowed.append(f"art {folder}/{nm} = FM4's {dn}")
        log(rep, f"art: {folder}/{nm} BORROWED = FM4's {dn}")

    # package
    dzd = pkg / "Media" / "DLCZips"
    dzd.mkdir(parents=True, exist_ok=True)
    (pkg / "Media" / f"{cfg['offer']}.puboffer").write_bytes(b" \r\n")
    main_zip = dzd / f"{cfg['offer']}_pri_65.zip"
    write_zip(main_zip, sorted(main.items(), key=lambda e: e[0].lower()))
    check_layout(main_zip)
    log(rep, f"package: {main_zip.name}: {len(main)} entries, {main_zip.stat().st_size:,} bytes (stored)")
    lroot = dzd / f"{cfg['offer']}_pri_65" / "Media"
    for rel, data in loose.items():
        p = lroot / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
    log(rep, f"package: loose {cfg['offer']}_pri_65\\Media\\: {len(loose)} files")
    mounts = []
    if tex_files:
        # The game reads a patch slot's texture from game:\Media\tracks\<env>\patch_bin\ (sub_8291E208,
        # container 1); the title update mounts its patch_bin.zip there (tu_mount.xml), and this zip is
        # mounted at the same place beside it.
        tz_name = f"{cfg['env']}Tex_pri_65.zip"
        write_zip(dzd / tz_name, sorted(tex_files.items(), key=lambda e: e[0].lower()))
        check_layout(dzd / tz_name)
        mounts.append((tz_name, f"game:\\Media\\Tracks\\{cfg['env']}\\patch_bin\\", True))
        log(rep, f"package: {tz_name}: {len(tex_files)} texture files, {(dzd / tz_name).stat().st_size:,} bytes, "
                 f"mounted at Media\\Tracks\\{cfg['env']}\\patch_bin\\")
    # Per-track string zip (temporary; decision 9.4 moves track names into the shared strings pack).
    # Tracks.str is a whole-table replacement: priority 25100+ beats pack 37's 25037, the newest FM4
    # table, and the shared strings pack (25999) carries no Tracks.str.  Two track packs with their
    # own zips hide each other's names: install one at a time until the shared pack has them.
    sz = dzd / f"StringTables_pri_{25100 + cfg['offer'] - 4100}.zip"
    if cfg.get("strings") == "shared" and not args.own_strings:
        suffix = "_%d" % cfg["id"]
        names = [n for items in shared_strings().values() for n, _ in items if n.endswith(suffix)]
        log(rep, f"strings: none in this pack: the layout's names ({', '.join(names)}) are in the shared "
                 f"strings pack (hzstrings.py build; decision 9.4)")
    elif args.no_strings:
        log(rep, "strings: none (--no-strings): the layout's names show blank until the shared strings pack has them")
    elif build_strings(out["Tracks"][0], sz, rep):
        (dzd / "stringtables.xml").write_bytes(b'<?xml version="1.0" ?>\r\n<stringtables>\r\n'
                                               b'   <table Name="Tracks" />\r\n</stringtables>\r\n')
        mounts.insert(0, (sz.name, "game:\\Media\\StringTables\\", False))
    if mounts:
        lines = ['<?xml version="1.0" ?>', "<zipmount>"]
        for name, mount, alt in mounts:
            extra = f' AltRootPath="{mount}" ShouldCache="0"' if alt else " "
            lines.append(f'   <zip Name="{name}" Mount="{mount}"{extra} />')
        lines.append("</zipmount>")
        (dzd / "zipmount.xml").write_bytes(("\r\n".join(lines) + "\r\n").encode("ascii"))
    hdr = pack_root / f"{cfg['package']}.header"
    hdr.write_bytes(content_header(cfg["package"], cfg["display"], 1))
    log(rep, f"  {hdr.name}: '{cfg['display']}', license mask 1")
    log(rep, "BORROWED from FM4 (temporary stand-ins):")
    for b in borrowed:
        log(rep, f"  - {b}")
    (out_root / "report.txt").write_text("\n".join(rep) + "\n", encoding="utf-8")
    (out_root / "borrowed.json").write_text(json.dumps(borrowed, indent=1), encoding="utf-8")
    print(f"pack: {pkg}")
    return 0


def build_base_files(cfg, fm3_env, fm4_env, main, loose, rep, borrowed):
    """Collision, crowds, visibility and lighting probes of a new base ribbon (Le Mans Bugatti)."""
    from fm4track import read_mlp         # local import, as derive_pvs
    env, b = cfg["env"], cfg["base"]
    rdir = f"Ribbon_{b:02d}"
    col = ci(fm3_env, rdir, f"{env.lower()}_track_{b:02d}.col")
    loose[f"Tracks/{env}/{rdir}/{env.lower()}_track_{b:02d}.col"] = col.read_bytes()
    log(rep, f"base: {col.name} from FM3 ({col.stat().st_size:,} bytes; same header layout as FM4's)")
    crowd_mode = cfg.get("crowd", "fm3")
    crowd_name = f"{env.lower()}_track_{b:02d}.crowd"
    if crowd_mode == "fm3":
        crowd = ci(fm3_env, rdir, crowd_name)
        main[f"media/Tracks/{env}/{rdir}/{crowd_name}"] = crowd.read_bytes()
        log(rep, f"base: {crowd.name} from FM3 (version 2, as FM4's)")
    elif crowd_mode.startswith("fm4:"):
        r = int(crowd_mode[4:])
        donor = ci(fm4_env, f"Ribbon_{r:02d}", f"{env.lower()}_track_{r:02d}.crowd")
        main[f"media/Tracks/{env}/{rdir}/{crowd_name}"] = donor.read_bytes()
        borrowed.append(f"crowds {crowd_name} = FM4's {donor.name}")
        log(rep, f"base: {crowd_name} BORROWED = FM4's {donor.name} ({donor.stat().st_size:,} bytes)")
    else:
        log(rep, f"base: {crowd_name}: none shipped (crowd stand-in: none)")
    pvs_name = f"{env.lower()}_{b:02d}.pvs"
    pvs = make_pvs(cfg, fm3_env, fm4_env, rep, borrowed)
    if pvs is not None:
        main[f"media/Tracks/{env}/{rdir}/{pvs_name}"] = pvs
    patch = make_pvspatch(cfg, rep, borrowed)
    if patch is not None:
        main[f"media/Tracks/{env}/{rdir}/{pvs_name}patch"] = patch
    sh_name = f"{env}_ribbon{b:02d}.sh"
    mode = cfg.get("sh", f"fm4:{cfg['art_donor_ribbon']}")
    if mode.startswith("resample:"):
        donors = []
        for r in (int(x) for x in mode.split(":")[1].split(",")):
            g = read_mlp(ci(FM4_MEDIA, "AI", "Tracks", f"{env}_{r:02d}.geo").read_bytes())
            sh = ci(fm4_env, f"{env}_ribbon{r:02d}.sh").read_bytes()
            if write_sh(read_sh(sh)) != sh:
                raise SystemExit(f"{env}_ribbon{r:02d}.sh: the .sh writer does not reproduce the file")
            donors.append((g, read_sh(sh)))
        tgeo = read_mlp(ci(cfg["fm3"], "AI", "Tracks", f"{env}_{b:02d}.geo").read_bytes())
        main[f"media/Tracks/{env}/{sh_name}"] = write_sh(resample_sh(donors, tgeo, rep))
        names = " and ".join(f"{env}_ribbon{int(x):02d}.sh" for x in mode.split(":")[1].split(","))
        borrowed.append(f"lighting probes {sh_name} RESAMPLED by position from FM4's {names} (each probe the "
                        f"blend of the 4 nearest FM4 probes; FM3 has no probes)")
        log(rep, f"base: {sh_name} RESAMPLED by position from FM4's {names}")
    else:
        sh_donor = ci(fm4_env, f"{env}_ribbon{int(mode.split(':')[1]):02d}.sh")
        main[f"media/Tracks/{env}/{sh_name}"] = sh_donor.read_bytes()
        borrowed.append(f"lighting probes {sh_name} = FM4's {sh_donor.name}")
        log(rep, f"base: {sh_name} BORROWED = FM4's {sh_donor.name}")


def make_pvspatch(cfg, rep, borrowed):
    """The title update's visibility patch for a derived .pvs: derive:<r> takes FM4 ribbon r's
    pvspatch (title update media.zip) and rebuilds its per-section part along this ribbon
    (derive_pvspatch).  Without one, the base ribbon keeps the disc's walls and buildings where the
    title update replaced them (its patch_bin objects are listed only by the patches)."""
    mode = cfg.get("pvspatch")
    if not mode or mode == "none" or "_pvs_derived" not in cfg:
        log(rep, f"base: {cfg['env'].lower()}_{cfg['base']:02d}.pvspatch: none (the disc's walls where the title "
                 f"update replaced them)")
        return None
    r = int(mode.split(":")[1])
    src, derived, pr = cfg["_pvs_derived"]
    if pr != r:
        raise SystemExit(f"pvspatch donor ribbon {r} differs from the .pvs donor ribbon {pr}")
    env = cfg["env"]
    name = f"tracks/{env.lower()}/ribbon_{r:02d}/{env.lower()}_{r:02d}.pvspatch"
    z = FZip(FM4_TU_MEDIA)
    info = next(i for i in z.infos() if i.filename.lower() == name)
    data = z.read(info)
    dp = PvsPatch(data)
    if dp.to_bytes() != data:
        raise SystemExit(f"{name}: the pvspatch writer does not reproduce the file")
    new_tex = cfg.get("_new_textures", {})
    if new_tex:
        # New texture slots of this layout alone: each a copy of the old slot's record
        # (resident atlas page, atlas tile, kind) with the new texture's id, appended to the patch's slot
        # table; the slots the patch adds belong to the patch container (sub_8288E308), so the game reads
        # their files from patch_bin\ (sub_8291E208), where this pack's texture zip is mounted.
        donor_tex = src.middle
        n_tex = struct.unpack_from(">I", donor_tex, 0)[0]
        used = {struct.unpack_from(">I", t, 0)[0] for t in dp.textures}
        remap = {}
        for old, (tid, kind) in sorted(new_tex.items()):
            if tid in used:
                raise SystemExit(f"new texture id {tid:#x} is already a patch_bin texture of the title update")
            rec = bytearray(donor_tex[4 + 28 * old:4 + 28 * old + 28])
            struct.pack_into(">I", rec, 0, tid)
            if kind is not None:
                # e.g. a kind-9 lightmap (an atlas tile only, never streamed) made a kind-12 one (the atlas
                # tile until the streamed texture is in)
                struct.pack_into(">I", rec, 24, kind)
            slot = n_tex + len(dp.textures)
            dp.textures = dp.textures + [bytes(rec)]
            dp.add_tex = dp.add_tex + [slot]
            remap[old] = slot
            used.add(tid)
        if set(remap) & ({a for a, _ in dp.tex_map} | set(dp.rm_tex) | set(cfg.get("relight", {}))):
            raise SystemExit("new_textures: a slot the title update or relight already remaps")
        dp.tex_map = dp.tex_map + sorted(remap.items())
        dp.rm_tex = dp.rm_tex + sorted(remap)
        dp.new_slots = set(remap.values())
        log(rep, f"  new textures: slots {', '.join(f'{a} -> {b} (id {new_tex[a][0]:#x})' for a, b in sorted(remap.items()))} "
                 f"(this layout only; files in patch_bin\\)")
    if cfg.get("_models"):
        # Converted FM3 objects (scripts\tracks\track_models.py): their texture slots (FM3's
        # lightmaps and diffuse maps as new patch slots, else the template's), model records and one world-space
        # instance each, appended to the patch's tables as the title update appends its 138 objects.
        man = cfg["_models"]
        donor_tex = src.middle
        n_tex = struct.unpack_from(">I", donor_tex, 0)[0]
        slot_of = {}
        for tid, spec in sorted(man["textures"].items(), key=lambda kv: int(kv[0])):
            rec = bytearray(donor_tex[4 + 28 * spec["like"]:4 + 28 * spec["like"] + 28])
            struct.pack_into(">I", rec, 0, int(tid))
            struct.pack_into(">I", rec, 24, spec["kind"])
            slot = n_tex + len(dp.textures)
            dp.textures = dp.textures + [bytes(rec)]
            dp.add_tex = dp.add_tex + [slot]
            slot_of[int(tid)] = slot
        nb_models, nb_inst = len(src.models), len(src.instances)
        weights = {}
        keys_added = {}
        for o in man["objects"]:
            tex = [slot_of[t["new"]] if isinstance(t, dict) else t for t in o["tex"]]
            raw = (struct.pack(f">I{len(tex)}I", len(tex), *tex) + struct.pack(f">I{len(o['other'])}I", len(o["other"]), *o["other"])
                   + struct.pack(">16f", *o["mat"]) + struct.pack(">4f", *o["ext"]))
            if nb_models + len(dp.models) != o["model"]:
                raise SystemExit(f"converted model {o['model']} would get table index {nb_models + len(dp.models)}")
            dp.models = dp.models + [(tex, tuple(o["mat"]), tuple(o["ext"]), raw)]
            dp.add_models = dp.add_models + [o["model"]]
            if o.get("placed"):
                continue                      # its instances: man["placed"] below
            rec = bytearray(bytes.fromhex(o["inst"]))
            struct.pack_into(">H", rec, 0, o["model"])
            i = nb_inst + len(dp.instances)
            dp.instances = dp.instances + [bytes(rec)]
            dp.add_inst = dp.add_inst + [i]
            weights[i] = 4000
            keys_added[i] = ("3", o["fm3_model"])        # FM3's own visibility lists it under its FM3 model
        # placed instances FM3's layout draws and FM4 lacks: FM3's record in FM4's layout (FM4
        # inserts 12 zero bytes at 14; position at 38, rotation after it, the same values), the model FM4's of that
        # name or the converted one; the leading words (flags, instance id) of an FM4 instance of that model
        sample = {}
        for i in range(nb_inst):
            sample.setdefault(src.inst_model(i), src.instances[i])
        for e in man.get("placed", []):
            r3 = bytes.fromhex(e["rec"])
            rec = bytearray(r3[:14] + bytes(12) + r3[14:])
            if not e["converted"] and e["model"] in sample:
                rec[2:14] = sample[e["model"]][2:14]
            struct.pack_into(">H", rec, 0, e["model"])
            i = nb_inst + len(dp.instances)
            dp.instances = dp.instances + [bytes(rec)]
            dp.add_inst = dp.add_inst + [i]
            weights[i] = 4000
            keys_added[i] = tuple(e["key"])
        if man.get("placed"):
            log(rep, f"  placed instances: {len(man['placed'])} ({sum(1 for e in man['placed'] if not e['converted'])} "
                     f"of FM4's models, the rest of converted ones)")
        dp.new_inst_weight = weights
        dp.added_keys = keys_added
        log(rep, f"  converted objects: {len(man['objects'])} models ({man['objects'][0]['model']}.."
                 f"{man['objects'][-1]['model']}), {len(slot_of)} new texture slots (FM3's lightmaps / diffuse maps)")
    relight = cfg.get("relight", {})
    if relight:
        # The title update's own pattern: every slot it remaps (tex_map) it also drops from the sections'
        # lists (rm_tex); derive_pvspatch then lists the new slot wherever the old one was streamed.
        if set(relight) & ({a for a, _ in dp.tex_map} | set(dp.rm_tex)):
            raise SystemExit("relight: a slot the title update already remaps or drops")
        dp.tex_map = dp.tex_map + sorted(relight.items())
        dp.rm_tex = dp.rm_tex + sorted(relight)
        log(rep, f"  relight: lightmap slots {', '.join(f'{a} -> {b}' for a, b in sorted(relight.items()))} "
                 f"(this layout only, through the pvspatch's slot remap)")
    dp.fm3vis = cfg.get("_fm3vis")
    out = derive_pvspatch(dp, src, derived, rep, radius=cfg.get("added_radius", 250.0))
    log(rep, f"base: {env.lower()}_{cfg['base']:02d}.pvspatch DERIVED from the title update's {Path(name).name} "
             f"(FM4's own update of the environment, not a stand-in)")
    return out.to_bytes()


class _Rd:
    def __init__(self, d):
        self.d, self.o = d, 0

    def take(self, fmt):
        v = struct.unpack_from(">" + fmt, self.d, self.o)
        self.o += struct.calcsize(">" + fmt)
        return v if len(v) > 1 else v[0]

    def vec(self, fmt):
        n = self.take("I")
        v = list(struct.unpack_from(f">{n}{fmt}", self.d, self.o))
        self.o += n * struct.calcsize(fmt)
        return v

    def blob_vec(self, item):
        """Skip a vector whose items `item()` consumes; returns (count, raw bytes incl. count)."""
        start = self.o
        n = self.take("I")
        for _ in range(n):
            item()
        return n, self.d[start:self.o]

    def string(self):
        n = self.take("I")
        self.o += n
        return self.d[self.o - n:self.o]


class Pvs:
    """FM4 visibility file, FPVS version 27 (the serializer 0x82899B20, read through the stream's
    u32 / u16 / u8 / float / string / vector primitives; every FM4 disc .pvs we tried parses to the
    last byte).  Layout:

      'FPVS', u32 version 27, u32 X (differs per ribbon), u32 Y (per environment), u16 ribbon, u16 25
      sections: vec of {vec<u16> A visible instances, vec<u16> B their models (= the set of A's
                models), vec<u32> C texture slots to stream, vec<u8> D a flag per C}; section j
                covers metres 50 j .. 50 (j+1) along the ribbon's own AI line (checked: visible
                instances lie a median 200-350 m from that point; reversed mapping: kilometres)
      textures (28 bytes: u32, u32, 4 floats UV scale/offset, u32), shader names (strings),
      instances (68 bytes: u16 model = render file number, u32 flags, u32, u32, 16 bytes, u16,
                3 halves, float3 position (render x, y, z with z = +AI y), 3x3 halves rotation),
      models (vec<u32> texture slots, vec<u32>, 4x4 matrix, float4 extents; render frame z = -AI y),
      3 vec<u16>, 68-byte instance records (environment), the render file stem, 2 bytes, strings,
      and per section a vec<u16> parallel to A (a weight per visible instance; up to 57600 = 240^2,
      [I] a pixel count from the visibility render).
    """

    def __init__(self, data):
        r = _Rd(data)
        self.magic, self.version, self.x = r.take("III")
        if self.magic != 0x46505653 or self.version != 27:
            raise ValueError(f"not an FPVS version 27 file ({self.version})")
        self.y, self.ribbon, self.half = r.take("IHH")
        self.sections = []
        for _ in range(r.take("I")):
            self.sections.append((r.vec("H"), r.vec("H"), r.vec("I"), r.vec("B")))
        mid = r.o
        # the track importers' C (track_native) once a track builder turned it on (xds.use_native): the same values
        nat = getattr(sys.modules.get("xds"), "_NATIVE", None)
        n_tex = struct.unpack_from(">I", data, r.o)[0] if nat is not None and r.o + 4 <= len(data) else None
        if n_tex is not None and r.o + 4 + 28 * n_tex <= len(data):
            self.n_textures, r.o = n_tex, r.o + 4 + 28 * n_tex      # blob_vec's records, 28 bytes each, skipped
        else:
            self.n_textures, _ = r.blob_vec(lambda: r.take("IIffffI"))
        self.shaders = [r.string() for _ in range(r.take("I"))]
        inst_start = r.o + 4
        self.instances = [data[inst_start + 68 * i: inst_start + 68 * (i + 1)] for i in range(r.take("I"))]
        r.o = inst_start + 68 * len(self.instances)
        nm = r.take("I")
        got = nat.pvs_models(data, r.o, nm) if nat is not None else None
        if got is None or nat.CHECK:
            self.models = []
            for _ in range(nm):
                tex, other = r.vec("I"), r.vec("I")
                mat = r.take("16f")
                ext = r.take("4f")
                self.models.append((tex, other, mat, ext))
            if got is not None:
                nat.check("pvs_models", list(got), [self.models, r.o])
        else:
            self.models, r.o = got
        for _ in range(3):
            r.vec("H")
        r.o += 4 + 68 * r.take("I")
        self.stem = r.string()
        r.o += 2
        for _ in range(r.take("I")):
            r.string()
        self.middle = data[mid:r.o]
        self.weights = [r.vec("H") for _ in range(r.take("I"))] if r.o < len(data) else None
        if r.o != len(data):
            raise ValueError(f"PVS parse stopped at {r.o:#x} of {len(data):#x}")

    def inst_model(self, i):
        return struct.unpack_from(">H", self.instances[i], 0)[0]

    def inst_pos(self, i):
        """AI-frame (x, y) of an instance: its own position, or its model's centre."""
        x, y, z = struct.unpack_from(">3f", self.instances[i], 38)
        if (x, y, z) != (0.0, 0.0, 0.0):
            return (x, z), 0.0
        tex, other, mat, ext = self.models[self.inst_model(i)]
        return (mat[12], -mat[14]), math.hypot(ext[0], ext[1], ext[2])

    def to_bytes(self):
        out = bytearray(struct.pack(">IIIIHH", self.magic, self.version, self.x, self.y, self.ribbon, self.half))
        out += struct.pack(">I", len(self.sections))
        for a, b, c, d in self.sections:
            for fmt, v in (("H", a), ("H", b), ("I", c), ("B", d)):
                out += struct.pack(f">I{len(v)}{fmt}", len(v), *v)
        out += self.middle
        if self.weights is not None:
            out += struct.pack(">I", len(self.weights))
            for w in self.weights:
                out += struct.pack(f">I{len(w)}H", len(w), *w)
        return bytes(out)


def _along(pts):
    acc = [0.0]
    for i in range(1, len(pts)):
        acc.append(acc[-1] + math.dist(pts[i - 1][:2], pts[i][:2]))
    return acc


def _point_at(pts, acc, s):
    import bisect
    i = min(max(bisect.bisect_left(acc, s), 1), len(pts) - 1)
    t = (s - acc[i - 1]) / max(acc[i] - acc[i - 1], 1e-6)
    return (pts[i - 1][0] + t * (pts[i][0] - pts[i - 1][0]), pts[i - 1][1] + t * (pts[i][1] - pts[i - 1][1]))


def _bridge_gaps(sections, gap, cap, model_slots, streamed, tex_cap):
    """Hysteresis for derived sections (a closed lap): an instance listed by sections j and j+k (k - 1 <=
    `gap` sections apart, wrapping) is listed by the sections between too, with the smaller weight of the
    two, and its model's streamed texture slots; no section grows past `cap` instances.  Without it an
    object listed, dropped and listed again 50-150 m later pops out and back in (the derived sets come from
    different donor sections side by side).  sections: [(instance -> weight, slot -> flag)].  Returns the
    number of entries added."""
    n = len(sections)
    where = {}
    for j, (a_w, _c) in enumerate(sections):
        for i in a_w:
            where.setdefault(i, []).append(j)
    added = 0
    for i, js in where.items():
        if len(js) == n:
            continue
        for x, j0 in enumerate(js):
            j1 = js[(x + 1) % len(js)]
            k = (j1 - j0) % n
            if k < 2 or k - 1 > gap:
                continue
            w = min(sections[j0][0][i], sections[j1][0][i])
            for m in range(1, k):
                a_w, c_f = sections[(j0 + m) % n]
                if i in a_w or len(a_w) >= cap:
                    continue
                a_w[i] = w
                added += 1
                for t in model_slots(i):
                    if t in streamed and len(c_f) < tex_cap:
                        c_f.setdefault(t, streamed[t])
    return added


def read_pvs24(data):
    """FM3's FPVS version 24: sections (instances, models, slots, flags), texture slots, shader names,
    instances (56 bytes: u16 model, ..., float3 position at 26, zero for world-space objects), models."""
    r = _Rd(data)
    r.take("III")
    r.take("HH")
    secs = [(r.vec("H"), r.vec("H"), r.vec("I"), r.vec("B")) for _ in range(r.take("I"))]
    nt = r.take("I")
    tex = [struct.unpack_from(">IIffffI", data, r.o + 28 * t) for t in range(nt)]
    r.o += 28 * nt
    shaders = [r.string() for _ in range(r.take("I"))]
    ni = r.take("I")
    inst = [data[r.o + 56 * i:r.o + 56 * (i + 1)] for i in range(ni)]
    r.o += 56 * ni
    models = []
    for _ in range(r.take("I")):
        tl, ot = r.vec("I"), r.vec("I")
        models.append((tl, ot, r.take("16f"), r.take("4f")))
    return {"sections": secs, "tex": tex, "shaders": shaders, "inst": inst, "models": models}


def _box_area(v):
    return max(1e-6, v["max"][0] - v["min"][0]) * max(1e-6, v["max"][2] - v["min"][2])


def _box_inter(a, b):
    w = max(0.0, min(a["max"][0], b["max"][0]) - max(a["min"][0], b["min"][0]))
    h = max(0.0, min(a["max"][2], b["max"][2]) - max(a["min"][2], b["min"][2]))
    return w * h


class Identity:
    """The same object in FM3's and FM4's version of an environment [V]: a world-space
    render object by its name and box (FM4's over at least half of FM3's), else (FM4 renumbered many: FM3's
    ..._ConcreteBarrier_014 is FM4's ..._010) by its type prefix and box overlap (IoU >= 0.6); a placed
    instance (a position in its record: FM3's at byte 26, FM4's at 38, the same values) by name and position.
    Model boxes come from the render-object header caches scripts\\tracks\\track_models.py writes."""

    def __init__(self, cfg, track, extra4=None):
        cache = DATA / "mods" / "fm3tracks" / track / "cache"
        try:
            self.h3 = {int(k): v for k, v in json.loads((cache / "fm3_headers.json").read_text()).items()}
            self.h4 = {int(k): v for k, v in json.loads((cache / "fm4_headers.json").read_text()).items()}
        except FileNotFoundError:
            raise SystemExit(f"{cache}: header caches missing: run scripts\\tracks\\track_models.py {track} first")
        from fm4track import rmb_header
        env = cfg["env"]
        tu = FZip(ci(DATA / "update" / "tu00000008" / "disc001" / "Media" / "tracks", env, "patch_bin.zip"))
        for i in tu.infos(["*.rmb.bin"]):
            parts = i.filename.lower().split(".")
            if parts[1].isdigit():
                _v, mn, mx, name = rmb_header(tu.read(i, check=False))
                self.h4[int(parts[1])] = {"name": name, "min": mn, "max": mx}
        for m, v in (extra4 or {}).items():
            self.h4[m] = v
        try:                          # the FM3 objects track_models.py converted (None: not known yet)
            man = json.loads((DATA / "mods" / "fm3tracks" / track / "models" / "manifest.json").read_text())
            self.converted = {o["fm3_model"] for o in man["objects"]}
        except FileNotFoundError:
            self.converted = None
        # FM4 objects whose streamed lightmap (kind 12) FM4 shipped no file for: objects La Sarthe never shows (the
        # Bugatti-only shoulders, PT06-PT10); the game leaves them undrawn (grey ground, in game). Their lightmap
        # coordinates are FM3's, so FM3's lightmap of the same object takes the slot on this layout
        # (track_models.py `lightmaps`)
        have = {i.filename.lower() for i in tu.infos()}
        have |= {i.filename.lower() for i in FZip(ci(FM4_MEDIA, "tracks", env, "bin.zip")).infos()}
        p4 = Pvs(ci(FM4_MEDIA, "tracks", env, "Ribbon_01", f"{env.lower()}_01.pvs").read_bytes())
        nt = struct.unpack_from(">I", p4.middle, 0)[0]
        tex = [struct.unpack_from(">IIffffI", p4.middle, 4 + 28 * t) for t in range(nt)]
        placed = {p4.inst_model(i) for i in range(len(p4.instances))
                  if struct.unpack_from(">3f", p4.instances[i], 38) != (0.0, 0.0, 0.0)}
        self.stripped = {m for m, (tl, _o, _x, _e) in enumerate(p4.models)
                         if m not in placed and any(tex[t][6] == 12 and f"_0x{tex[t][0]:08x}.bix" not in have for t in tl)}
        self.grid = {}
        self.by_name = {}
        for m, v in self.h4.items():
            self.by_name.setdefault(v["name"], []).append(m)
            for gx in range(int(v["min"][0] // 50), int(v["max"][0] // 50) + 1):
                for gz in range(int(v["min"][2] // 50), int(v["max"][2] // 50) + 1):
                    self.grid.setdefault((gx, gz), []).append(m)

    def fm4_of_fm3(self, m3):
        """The FM4 model that is FM3 model m3, or None."""
        v = self.h3.get(m3)
        if v is None:
            return None
        for m4 in self.by_name.get(v["name"], []):
            if _box_inter(v, self.h4[m4]) / _box_area(v) >= 0.5:
                return m4
        if "ribbon" in v["name"].lower() and (self.converted is None or m3 in self.converted):
            # a layout's own variant (..._ribbon0_...): only by name; FM4's same-box object is another layout's.
            # When the variant could not be converted, that object stands in for it (below)
            return None
        pre = v["name"].split("_")[0].upper()
        best = None
        for gx in range(int(v["min"][0] // 50), int(v["max"][0] // 50) + 1):
            for gz in range(int(v["min"][2] // 50), int(v["max"][2] // 50) + 1):
                for m4 in self.grid.get((gx, gz), ()):
                    w = self.h4[m4]
                    if w["name"].split("_")[0].upper() != pre or "ribbon" in w["name"].lower():
                        continue
                    i = _box_inter(v, w)
                    iou = i / (_box_area(v) + _box_area(w) - i)
                    if iou >= 0.6 and (best is None or iou > best[0]):
                        best = (iou, m4)
        return best[1] if best else None


def fm3_keys(cfg, track, rep):
    """FM3's own visibility of a layout (its .pvs, version 24) as identity keys per section: ("w", FM4 model) for a
    world-space object (its FM4 counterpart), ("p", name, x, y, z) for a placed instance, ("3", FM3 model) for an
    FM3 object FM4 lacks (a converted one carries that key). Returns (keys per section, Identity, FM3 pvs)."""
    p3 = read_pvs24(ci(cfg["fm3"], "Tracks", cfg["env"], f"Ribbon_{cfg['base']:02d}",
                       f"{cfg['env'].lower()}_{cfg['base']:02d}.pvs").read_bytes())
    ident = Identity(cfg, track)
    m4of = {}

    def key3(i):
        r = p3["inst"][i]
        m3 = struct.unpack_from(">H", r, 0)[0]
        x, y, z = struct.unpack_from(">3f", r, 26)
        if (x, y, z) != (0.0, 0.0, 0.0):
            return ("p", ident.h3.get(m3, {}).get("name"), round(x, 1), round(y, 1), round(z, 1))
        if m3 not in m4of:
            m4of[m3] = ident.fm4_of_fm3(m3)
        return ("w", m4of[m3]) if m4of[m3] is not None else ("3", m3)
    keys = [{key3(i) for i in a} for a, _b, _c, _d in p3["sections"]]
    # every FM3 object of the environment (every render object; the placed instances of every FM3 ribbon's .pvs):
    # an FM4 object that is one of them but that FM3's layout never lists stays hidden (La Sarthe's own
    # barriers, far tree versions)
    every = set()
    for m3 in ident.h3:
        m4 = ident.fm4_of_fm3(m3)
        every.add(("w", m4) if m4 is not None else ("3", m3))
    for d in sorted(ci(cfg["fm3"], "Tracks", cfg["env"]).iterdir()):
        if not d.is_dir() or not d.name.lower().startswith("ribbon_"):
            continue
        for f in d.iterdir():
            if f.suffix.lower() == ".pvs":
                pr = read_pvs24(f.read_bytes())
                for r in pr["inst"]:
                    x, y, z = struct.unpack_from(">3f", r, 26)
                    if (x, y, z) != (0.0, 0.0, 0.0):
                        m3 = struct.unpack_from(">H", r, 0)[0]
                        every.add(("p", ident.h3.get(m3, {}).get("name"), round(x, 1), round(y, 1), round(z, 1)))
    keys.append(every)
    log(rep, f"  FM3's own visibility: {len(keys)} sections, {sum(len(k) for k in keys) // max(1, len(keys))} objects a "
             f"section; {sum(1 for v in m4of.values() if v is not None)} of {len(m4of)} world-space FM3 objects have "
             f"an FM4 counterpart")
    return keys, ident, p3, m4of


def fm4_key(ident, rec, model, fm4_world):
    """Identity key of an FM4 instance record (68 bytes) of `model`: placed -> ("p", name, pos), world-space ->
    ("w", model) when some FM3 object is that model (`fm4_world`), else None (FM4's own object)."""
    x, y, z = struct.unpack_from(">3f", rec, 38)
    if (x, y, z) != (0.0, 0.0, 0.0):
        return ("p", ident.h4.get(model, {}).get("name"), round(x, 1), round(y, 1), round(z, 1))
    return ("w", model) if model in fm4_world else None


def derive_pvs(donor, donor_geo, target_geo, ribbon, rep, near=60.0, radius=250.0, common=0.8, cap=1800,
               tex_radius=150.0, tex_cap=640, hide=(), bridge=0, bridge_cap=2068, near_weight=(50.0, 4000),
               fm3=None, own_radius=150.0):
    """A PVS for a new base ribbon of an FM4 environment, from a donor ribbon's PVS of the same
    environment: the donor's instance, model and texture tables unchanged, and one section per
    50 m of the target ribbon's AI line holding (1) the union of the donor sections within `near`
    m, (2) every instance whose position (or model bounds) lies within `radius` m, (3) the
    instances the donor sees from at least `common` of its sections (terrain, sky).  Texture
    slots: the donor sections' plus those of added instances' models (with the flag the donor
    gives that slot most often); weights: the donor section's, else the instance's largest.  Instances of
    the models in `hide` are left out of every section (objects of the donor's layout that lie across
    this one's road: `hide_models`, road_blockers).  `bridge` > 0: gaps of up to that many sections in an
    instance's listing are filled (_bridge_gaps), up to `bridge_cap` instances per section."""
    from fm4track import geo_points       # local import: fm4track pulls in fzip / strtable too
    hidden = {i for i in range(len(donor.instances)) if donor.inst_model(i) in set(hide)}
    dp = geo_points(donor_geo)
    tp = geo_points(target_geo)
    dacc, tacc = _along(dp), _along(tp)
    n = math.ceil(tacc[-1] / 50.0)
    dcent = [_point_at(dp, dacc, (k + 0.5) * dacc[-1] / len(donor.sections)) for k in range(len(donor.sections))]
    seen = Counter()
    best_w = {}
    for (a, _, _, _), w in zip(donor.sections, donor.weights):
        for i, wi in zip(a, w):
            seen[i] += 1
            best_w[i] = max(best_w.get(i, 0), wi)
    always = {i for i, c in seen.items() if c >= common * len(donor.sections)}
    flag_votes = {}
    for _, _, c, d in donor.sections:
        for t, f in zip(c, d):
            flag_votes.setdefault(t, Counter())[f] += 1
    streamed = {t: v.most_common(1)[0][0] for t, v in flag_votes.items()}
    # texture-slot kinds (last u32 of a slot) that the donor ever streams: 0, 4, 8, 12, 20 on Le Mans;
    # 9 (lightmap atlas tiles) and 1 never are.  Bugatti-only roads use slots of a streamed kind that
    # La Sarthe never needs (in game: grey road surface without them).
    n_tex = struct.unpack_from(">I", donor.middle, 0)[0]
    kind = [struct.unpack_from(">I", donor.middle, 4 + 28 * t + 24)[0] for t in range(n_tex)]
    stream_kinds = {kind[t] for t in streamed}
    pos = [donor.inst_pos(i) for i in range(len(donor.instances))]
    sections, weights = [], []
    sizes = []
    info = []
    for j in range(n):
        c = _point_at(tp, tacc, (j + 0.5) * 50.0)
        nearest = min(range(len(dcent)), key=lambda k: math.dist(dcent[k], c))
        ks = [k for k, dc in enumerate(dcent) if math.dist(dc, c) < near] or [nearest]
        if len(set().union(*(donor.sections[k][0] for k in ks))) > cap:
            ks = [nearest]      # keep sections no larger than the donor's own
        a_w = {}
        c_f = {}
        for k in ks:
            a, _, cc, dd = donor.sections[k]
            for i, wi in zip(a, donor.weights[k]):
                if i not in hidden:
                    a_w[i] = max(a_w.get(i, 0), wi)
            for t, f in zip(cc, dd):
                c_f[t] = max(c_f.get(t, 0), f)
        # never an instance no donor section lists: on Le Mans only the skydome (placed at the origin, drawn by
        # the environment itself); listed by a section it was drawn there and the sky went grey after (in game)
        geo = sorted(((math.dist(p, c) - r, i) for i, (p, r) in enumerate(pos)
                      if math.dist(p, c) - r < radius and i not in a_w and i not in hidden and i in seen))
        for i in always - hidden:
            a_w.setdefault(i, best_w.get(i, 1))
        for _, i in geo[:max(0, cap - len(a_w))]:
            a_w[i] = best_w.get(i, 1)
            for t in donor.models[donor.inst_model(i)][0]:
                if t in streamed:
                    c_f.setdefault(t, streamed[t])
        if fm3 is not None:
            # FM3's own visibility decides for every object FM3 also has: listed where FM3's
            # section lists it, nowhere else (La Sarthe's far versions of trees, its own barriers); FM4's own
            # objects keep the rule above
            keys, key_of, known, by_key = fm3
            kj = keys[j] if j < len(keys) else set()
            for i in list(a_w):
                k = key_of.get(i)
                if k is not None and k in known:
                    if k not in kj:
                        del a_w[i]
                elif i not in always and pos[i][1] < 50.0 and math.dist(pos[i][0], c) - pos[i][1] > own_radius:
                    del a_w[i]          # FM4's own small objects: only the nearby ones (sections stay FM3's size);
                    #                     large ones (terrain FM4 cut up anew) as before
            for k in kj:
                for i in by_key.get(k, ()):
                    if i not in hidden and i not in a_w:
                        a_w[i] = best_w.get(i, 1)
                        for t in donor.models[donor.inst_model(i)][0]:
                            if t in streamed:
                                c_f.setdefault(t, streamed[t])
        # weights: the donor's are its view's (FM4's own sections: the larger the nearer, 17,963 next to the
        # road); an object only this ribbon passes close by keeps the small weight of the donor's far view and
        # the game left it undrawn next to the car (Bugatti 3,300-3,450 m, in game). Within `near_weight[0]` m
        # it gets at least near_weight[1] (as the converted objects do)
        for i, (p, r) in enumerate(pos):
            if i in a_w and math.dist(p, c) - r < near_weight[0]:
                a_w[i] = max(a_w[i], near_weight[1])
        near_inst = sorted((math.dist(p, c) - r, i) for i, (p, r) in enumerate(pos)
                           if i in a_w and math.dist(p, c) - r < tex_radius)
        for _, i in near_inst:          # nearest first, so a cap keeps the close textures
            for t in donor.models[donor.inst_model(i)][0]:
                if len(c_f) >= tex_cap:
                    break
                if kind[t] in stream_kinds:
                    c_f.setdefault(t, streamed.get(t, 0))
        sections.append((a_w, c_f))
        info.append((ks, c))
    bridged = _bridge_gaps(sections, bridge, bridge_cap, lambda i: donor.models[donor.inst_model(i)][0],
                           streamed, tex_cap) if bridge else 0
    if fm3 is not None:
        keys, key_of, known, _by = fm3
        for j, (a_w, _c) in enumerate(sections):
            kj = keys[j] if j < len(keys) else set()
            for i in list(a_w):
                k = key_of.get(i)
                if k is not None and k in known and k not in kj:
                    del a_w[i]
    for j, (a_w, c_f) in enumerate(sections):
        a = list(a_w)
        models = list(dict.fromkeys(donor.inst_model(i) for i in a))
        sections[j] = (a, models, list(c_f), [c_f[t] for t in c_f])
        weights.append([a_w[i] for i in a])
        sizes.append((len(a), len(c_f)))
    out = Pvs.__new__(Pvs)
    out.__dict__.update(donor.__dict__)
    out.ribbon = ribbon
    out.sections = sections
    out.weights = weights
    out.derive_info = info          # per section: (donor sections merged, section point); derive_pvspatch
    log(rep, f"  derived PVS: {n} sections of 50 m over {tacc[-1]:,.0f} m; visible instances per section "
             f"{min(s[0] for s in sizes)}..{max(s[0] for s in sizes)} (donor {min(len(s[0]) for s in donor.sections)}.."
             f"{max(len(s[0]) for s in donor.sections)}; FM4's largest anywhere 2,068), texture slots "
             f"{min(s[1] for s in sizes)}..{max(s[1] for s in sizes)} (donor up to "
             f"{max(len(s[2]) for s in donor.sections)}; FM4's largest 672), {len(always)} seen from >= "
             f"{common:.0%} of the donor's sections")
    if bridge:
        log(rep, f"  bridged: {bridged} entries fill gaps of up to {bridge} sections (radius {radius:.0f} m)")
    if hidden:
        log(rep, f"  hidden on this layout: {len(hidden)} instances ({', '.join(str(i) for i in sorted(hidden))}) of "
                 f"models {', '.join(str(m) for m in sorted(set(hide)))}")
    return out


class PvsPatch:
    """FM4 visibility patch, `<env>_<NN>.pvspatch` next to the ribbon's .pvs (version 1; reader
    0x8289A210, read by the PVS loader 0x82931408 at 0x829318C4 when the environment has a
    patch_bin, path = the .pvs path + "patch"; applied by 0x82898F80).  The title update ships one
    for Le Mans ribbons 1 and 2 with its 138 new wall / building objects.  Layout (big-endian):

      u32 version 1
      vec<u16> rm_models    models dropped from every section's model list (0x8288E218)
      vec<u16> add_models   new render file numbers (patch_bin\\<stem>.<n>.rmb.bin)
      vec<u32> rm_tex       texture slots dropped from every section's slot list (low 24 bits)
      vec<u32> add_tex      new texture slots (appended to the slot table)
      u32 n, n x (u32 old, u32 new) tex_map   slot references of models / instances remapped
                                              (0x828947C8)
      vec<u16> rm_inst      instances dropped from every section (with their weights; 0x82895A00)
      vec<u16> add_inst     new instance numbers (appended to the instance table)
      textures (u32 n, 28 bytes each), models (as the .pvs), instances (u32 n, 68 bytes each): appended
                            to the .pvs tables (0x828917E0 / 0x828987D0 / 0x82891A00)
      per section (u32 n = the ribbon's section count): map<u16,u16> m1 (new weight of an
                            instance the section already lists, 0x82895820), map<u16,u16> m2 (weight
                            of each added instance), vec<u16> v (model numbers; not read by the
                            apply path)
      per section (u32 "ZoneCount", .pvs section records): the instances, their models and the
                            texture slots (+ flags) added to that section (0x82894658)
    """

    def __init__(self, data):
        r = _Rd(data)
        self.version = r.take("I")
        if self.version != 1:
            raise ValueError(f"not a version 1 pvspatch ({self.version})")
        self.rm_models, self.add_models = r.vec("H"), r.vec("H")
        self.rm_tex, self.add_tex = r.vec("I"), r.vec("I")
        self.tex_map = [r.take("II") for _ in range(r.take("I"))]
        self.rm_inst, self.add_inst = r.vec("H"), r.vec("H")
        n = r.take("I")
        self.textures = [data[r.o + 28 * i:r.o + 28 * (i + 1)] for i in range(n)]
        r.o += 28 * n
        self.models = []
        for _ in range(r.take("I")):
            start = r.o
            tex, _other = r.vec("I"), r.vec("I")
            mat, ext = r.take("16f"), r.take("4f")
            self.models.append((tex, mat, ext, data[start:r.o]))
        n = r.take("I")
        self.instances = [data[r.o + 68 * i:r.o + 68 * (i + 1)] for i in range(n)]
        r.o += 68 * n
        self.records = []
        for _ in range(r.take("I")):
            m1 = [r.take("HH") for _ in range(r.take("I"))]
            m2 = [r.take("HH") for _ in range(r.take("I"))]
            self.records.append((m1, m2, r.vec("H")))
        self.zones = [(r.vec("H"), r.vec("H"), r.vec("I"), r.vec("B")) for _ in range(r.take("I"))]
        if r.o != len(data):
            raise ValueError(f"pvspatch parse stopped at {r.o:#x} of {len(data):#x}")

    def to_bytes(self):
        out = bytearray(struct.pack(">I", self.version))
        for fmt, v in (("H", self.rm_models), ("H", self.add_models), ("I", self.rm_tex), ("I", self.add_tex)):
            out += struct.pack(f">I{len(v)}{fmt}", len(v), *v)
        out += struct.pack(">I", len(self.tex_map))
        for a, b in self.tex_map:
            out += struct.pack(">II", a, b)
        for v in (self.rm_inst, self.add_inst):
            out += struct.pack(f">I{len(v)}H", len(v), *v)
        out += struct.pack(">I", len(self.textures)) + b"".join(self.textures)
        out += struct.pack(">I", len(self.models)) + b"".join(m[3] for m in self.models)
        out += struct.pack(">I", len(self.instances)) + b"".join(self.instances)
        out += struct.pack(">I", len(self.records))
        for m1, m2, v in self.records:
            for m in (m1, m2):
                out += struct.pack(">I", len(m)) + b"".join(struct.pack(">HH", a, b) for a, b in m)
            out += struct.pack(f">I{len(v)}H", len(v), *v)
        out += struct.pack(">I", len(self.zones))
        for a, b, c, d in self.zones:
            for fmt, v in (("H", a), ("H", b), ("I", c), ("B", d)):
                out += struct.pack(f">I{len(v)}{fmt}", len(v), *v)
        return bytes(out)


def derive_pvspatch(dpatch, donor, derived, rep, radius=250.0):
    """A pvspatch for a ribbon whose .pvs was derived from `donor` (derive_pvs): the donor ribbon's
    patch tables unchanged (they index the same instance / model / slot tables), and per derived
    section: the donor sections' records and zones it was built from (derive_info), plus every added
    instance within `radius` m (by position, or by model bounds), the streamable texture slots of
    their models, and the new slots the remap (tex_map) gives the section's own slots."""
    nb_inst, nb_models = len(donor.instances), len(donor.models)
    n_tex = struct.unpack_from(">I", donor.middle, 0)[0]
    kind = [struct.unpack_from(">I", donor.middle, 4 + 28 * t + 24)[0] for t in range(n_tex)]
    kind += [struct.unpack_from(">I", t, 24)[0] for t in dpatch.textures]
    stream_kinds = {kind[t] for s in donor.sections for t in s[2]} | {kind[t] for z in dpatch.zones for t in z[2]}

    def inst(i):
        return donor.instances[i] if i < nb_inst else dpatch.instances[i - nb_inst]

    def model(m):
        if m < nb_models:
            tex, _o, mat, ext = donor.models[m]
            return tex, mat, ext
        return dpatch.models[m - nb_models][:3]

    def where(i):
        mdl = struct.unpack_from(">H", inst(i), 0)[0]
        x, y, z = struct.unpack_from(">3f", inst(i), 38)
        if (x, y, z) != (0.0, 0.0, 0.0):
            return mdl, (x, z), 0.0
        _t, mat, ext = model(mdl)
        return mdl, (mat[12], -mat[14]), math.hypot(ext[0], ext[1], ext[2])

    if len(dpatch.records) != len(donor.sections) or len(dpatch.zones) != len(donor.sections):
        raise SystemExit("donor pvspatch does not match the donor .pvs's sections")
    added = {i: where(i) for i in dpatch.add_inst}
    vis = getattr(dpatch, "fm3vis", None)
    added_key = dict(getattr(dpatch, "added_keys", {}))
    if vis:
        for i in added:
            if i not in added_key:
                added_key[i] = fm4_key(vis[1], inst(i), added[i][0], vis[2])
    best_w, flag = {}, {}
    for (_m1, m2, _v), z in zip(dpatch.records, dpatch.zones):
        for i, w in m2:
            best_w[i] = max(best_w.get(i, 0), w)
        for t, f in zip(z[2], z[3]):
            flag[t] = max(flag.get(t, 0), f)
    tmap = dict(dpatch.tex_map)
    rm_tex = set(dpatch.rm_tex)
    donor_streamed = {t for s in donor.sections for t in s[2]}
    ours = getattr(dpatch, "new_slots", set())
    never_streamed = {a: b for a, b in dpatch.tex_map if b in ours and a not in donor_streamed and kind[b] in stream_kinds}
    records, zones, sizes = [], [], []
    for (a, _b, c, _d), (ks, centre) in zip(derived.sections, derived.derive_info):
        sa = set(a)
        m1, za, zc, v = {}, {}, {}, set()
        for k in ks:
            km1, km2, kv = dpatch.records[k]
            for i, w in km1:
                if i in sa:
                    m1[i] = max(m1.get(i, 0), w)
            w2 = dict(km2)
            for i in dpatch.zones[k][0]:
                za[i] = max(za.get(i, 0), w2.get(i, best_w.get(i, 1)))
            for t, f in zip(dpatch.zones[k][2], dpatch.zones[k][3]):
                zc[t] = max(zc.get(t, 0), f)
            v.update(kv)
        kj = vis[0][len(records)] if vis and len(records) < len(vis[0]) else set()
        for i, (_mdl, p, r) in added.items():
            k = added_key.get(i)
            if vis and k is not None and k in vis[3]:
                # an object FM3's own visibility knows: listed where FM3 lists it
                if k in kj:
                    za[i] = max(za.get(i, 0), best_w.get(i, getattr(dpatch, "new_inst_weight", {}).get(i, 1)))
                else:
                    za.pop(i, None)
                continue
            if i not in za and math.dist(p, centre) - r < radius:
                za[i] = best_w.get(i, getattr(dpatch, "new_inst_weight", {}).get(i, 1))
        own = {t for t in c if t not in rm_tex}
        for t in c:
            if t in tmap and tmap[t] not in own:
                zc.setdefault(tmap[t], flag.get(tmap[t], 0))
        if never_streamed:
            # a new streamed slot that replaces a slot no section streams (a kind-9 atlas-only lightmap):
            # streamed wherever an instance of a model using the old slot is visible
            for i in a:
                for t in donor.models[donor.inst_model(i)][0]:
                    if t in never_streamed:
                        zc.setdefault(never_streamed[t], 0)
        for i in za:
            for t in model(added[i][0])[0]:
                t = tmap.get(t, t)
                if kind[t] in stream_kinds and t not in own:
                    zc.setdefault(t, flag.get(t, 0))
        zl = list(za)
        records.append((sorted(m1.items()), sorted(za.items()), sorted(v)))
        zones.append((zl, list(dict.fromkeys(added[i][0] for i in zl)), list(zc), [zc[t] for t in zc]))
        sizes.append((len(zl), len(zc)))
    out = PvsPatch.__new__(PvsPatch)
    out.__dict__.update(dpatch.__dict__)
    out.records, out.zones = records, zones
    # the models a section lists in all: past about 1,000 the game drew some of the last listed (the added
    # ones) not at all (FM4's own largest section lists 1)
    most = max(len(set(s[1]) | set(z[1])) for s, z in zip(derived.sections, zones))
    worst = max(range(len(zones)), key=lambda k: len(set(derived.sections[k][1]) | set(zones[k][1])))
    log(rep, f"  most models in one section (the .pvs's and the patch's): {most} (section {worst}: "
             f"{len(derived.sections[worst][1])} + {len(zones[worst][1])}; instances {len(derived.sections[worst][0])} + "
             f"{len(zones[worst][0])})")
    if most > 1031:                   # FM4's own largest section (Motegi ribbon 3)
        raise SystemExit(f"a section lists {most} models: objects would go missing; lower the registry's added_radius")
    log(rep, f"  derived pvspatch: the donor's tables ({len(dpatch.add_models)} new models, {len(dpatch.add_inst)} new "
             f"instances, {len(dpatch.rm_inst)} instances and {len(dpatch.rm_models)} models dropped, "
             f"{len(dpatch.add_tex)} new texture slots); per section {min(s[0] for s in sizes)}..{max(s[0] for s in sizes)} "
             f"added instances, {min(s[1] for s in sizes)}..{max(s[1] for s in sizes)} added slots; "
             f"{sum(1 for s in sizes if s[0])} of {len(sizes)} sections see a new object")
    return out


# -- objects of the donor layout across this layout's road ------------------------------------------
SURFACE_PREFIXES = ("ROAD", "RDLINE", "SHLDR", "TERR", "GRASS", "SKY", "RDEDG")


def _half(h):
    return struct.unpack(">e", struct.pack(">H", h))[0]


def road_blockers(cfg, rep, margin=0.5, low=0.3, high=1.2, col_dist=0.75, step=0.4, skip=SURFACE_PREFIXES):
    """Objects a derived .pvs (+ pvspatch) would draw that lie on this layout's road with no collision.
    The road: the layout's own AI line (FM3's .geo), sampled every 0.5 m, inside both the road edges
    (the normal's length) and the wall chi, less `margin`; an object point counts when it is from
    `low` m under to `high` m over the road there (car height).  Every visible object whose bounding
    sphere reaches the road is read (fm4track.rmb_mesh, placed instances by their position and
    rotation), its triangles sampled every `step` m, and each road point is checked against the base
    ribbon's collision walls (FM3's .col, near-vertical triangles; fm4track.read_col): farther than
    `col_dist` m from any = drivable through.  Returns [(model, name, n road points, n without
    collision, (s0, s1) m along the lap, (lat0, lat1) m across, right negative)]."""
    import bisect
    from fm4track import read_mlp, rmb_mesh, read_col, rmb_header
    env, b = cfg["env"], cfg["base"]
    r = int(cfg["pvs"].split(":")[1])
    fm4_env = ci(FM4_MEDIA, "tracks", env)
    donor = Pvs(ci(fm4_env, f"Ribbon_{r:02d}", f"{env.lower()}_{r:02d}.pvs").read_bytes())
    tgeo_path = ci(cfg["fm3"], "AI", "Tracks", f"{env}_{b:02d}.geo")
    dgeo_path = ci(FM4_MEDIA, "AI", "Tracks", f"{env}_{r:02d}.geo")
    quiet = []
    derived = derive_pvs(donor, dgeo_path, tgeo_path, b, quiet)            # nothing hidden
    z = FZip(FM4_TU_MEDIA)
    name = f"tracks/{env.lower()}/ribbon_{r:02d}/{env.lower()}_{r:02d}.pvspatch"
    dp = PvsPatch(z.read(next(i for i in z.infos() if i.filename.lower() == name)))
    patch = derive_pvspatch(dp, donor, derived, quiet)
    rm = set(patch.rm_inst)
    visible = set()
    for (a, _b, _c, _d), zz in zip(derived.sections, patch.zones):
        visible |= (set(a) - rm) | set(zz[0])
    insts = list(donor.instances) + list(patch.instances)
    nd_models = len(donor.models)

    def model_sphere(m):
        if m < nd_models:
            _t, _o, mat, ext = donor.models[m]
        else:
            _t, mat, ext, _raw = patch.models[m - nd_models]
        return mat, math.sqrt(ext[0] ** 2 + ext[1] ** 2 + ext[2] ** 2)

    g = read_mlp(tgeo_path.read_bytes())
    n = len(g["fWaypointX"])
    pts = list(zip(g["fWaypointX"], g["fWaypointY"]))
    acc = _along(pts)
    cl = []
    s = 0.0
    while s < acc[-1]:
        i = min(max(bisect.bisect_left(acc, s), 1), n - 1)
        t = (s - acc[i - 1]) / max(acc[i] - acc[i - 1], 1e-6)

        def f(k):
            return g[k][i - 1] + t * (g[k][i] - g[k][i - 1])
        nx, ny = f("fNormalX"), f("fNormalY")
        hw = math.hypot(nx, ny)
        cl.append((s, f("fWaypointX"), f("fWaypointY"), f("fWaypointZ"), nx / hw, ny / hw, hw,
                   abs(f("fLeftWallChi")) * hw, abs(f("fRightWallChi")) * hw))
        s += 0.5
    grid = {}
    for j, c in enumerate(cl):
        grid.setdefault((int(c[1] // 10), int(c[2] // 10)), []).append(j)

    def nearest(x, y, reach=1):
        best, bj = 1e18, -1
        for gx in range(int(x // 10) - reach, int(x // 10) + reach + 1):
            for gy in range(int(y // 10) - reach, int(y // 10) + reach + 1):
                for j in grid.get((gx, gy), ()):
                    d = (cl[j][1] - x) ** 2 + (cl[j][2] - y) ** 2
                    if d < best:
                        best, bj = d, j
        return bj, math.sqrt(best)

    def on_road(x, y, h):
        j, _d = nearest(x, y)
        if j < 0:
            return None
        s, cx, cy, ch, ux, uy, hw, lw, rw = cl[j]
        if abs((x - cx) * -uy + (y - cy) * ux) > 0.6 or not (ch - low <= h <= ch + high):
            return None
        lat = (x - cx) * ux + (y - cy) * uy
        if abs(lat) <= min(hw, lw if lat > 0 else rw) - margin:
            return s, lat
        return None

    # collision walls of the layout's own base ribbon (FM3), as 2-D segments on a 5 m grid
    walls, wgrid = [], {}
    col = ci(cfg["fm3"], "Tracks", env, f"Ribbon_{b:02d}", f"{env.lower()}_track_{b:02d}.col")
    for _kind, p3, nrm in read_col(col.read_bytes()):
        if abs(nrm[1]) > 0.5:
            continue
        a2, b2 = max(((p3[i][:2], p3[j][:2]) for i in range(3) for j in range(i + 1, 3)), key=lambda q: math.dist(*q))
        k = len(walls)
        walls.append((a2, b2, min(p[2] for p in p3), max(p[2] for p in p3)))
        for gx in range(int(min(a2[0], b2[0]) // 5) - 1, int(max(a2[0], b2[0]) // 5) + 2):
            for gy in range(int(min(a2[1], b2[1]) // 5) - 1, int(max(a2[1], b2[1]) // 5) + 2):
                wgrid.setdefault((gx, gy), []).append(k)

    def wall_dist(x, y, h):
        best = 1e9
        for k in wgrid.get((int(x // 5), int(y // 5)), ()):
            (ax, ay), (bx, by), h0, h1 = walls[k]
            if not (h0 - 1.0 <= h <= h1 + 1.0):
                continue
            dx, dy = bx - ax, by - ay
            l2 = dx * dx + dy * dy
            t = 0.0 if l2 == 0 else max(0.0, min(1.0, ((x - ax) * dx + (y - ay) * dy) / l2))
            best = min(best, math.hypot(x - ax - t * dx, y - ay - t * dy))
        return best

    zips = [FZip(ci(fm4_env, "bin.zip")), FZip(ci(DATA / "update" / "tu00000008" / "disc001" / "Media" / "tracks", env,
                                                    "patch_bin.zip"))]
    entries = {}
    for zf in zips:
        for info in zf.infos(["*.rmb.bin"]):
            entries[info.filename.lower()] = (zf, info)
    stem = donor.stem.decode("latin-1").lower()
    out, cache, read = [], {}, 0
    for i in sorted(visible):
        rec = insts[i]
        m = struct.unpack_from(">H", rec, 0)[0]
        pos = struct.unpack_from(">3f", rec, 38)
        mat, rad = model_sphere(m)
        cx, cy = (mat[12], -mat[14]) if pos == (0.0, 0.0, 0.0) else (pos[0], pos[2])
        j, d = nearest(cx, cy, reach=max(1, int(rad // 10) + 2))
        if j < 0 or d > rad + cl[j][6] + 2:
            continue
        if m not in cache:
            ent = entries.get(f"{stem}.{m:05d}.rmb.bin")
            if ent is None:
                cache[m] = None
                continue
            data = ent[0].read(ent[1], check=False)
            name = rmb_header(data)[3]
            if name.upper().startswith(skip):
                cache[m] = None
                continue
            try:
                cache[m] = (name, rmb_mesh(data))
                read += 1
            except ValueError:
                cache[m] = (name, None)
        if not cache[m] or cache[m][1] is None:
            continue
        name, (verts, tris) = cache[m]
        if pos == (0.0, 0.0, 0.0):
            frames = [[(v[0], -v[2], v[1]) for v in verts]]
        else:
            rot = [_half(h) for h in struct.unpack_from(">9H", rec, 50)]
            frames = []
            for tr in (False, True):          # the rotation's row / column order is not pinned down: both
                w = []
                for v in verts:
                    p = [pos[r_] + sum((rot[3 * q + r_] if tr else rot[3 * r_ + q]) * v[q] for q in range(3))
                         for r_ in range(3)]
                    w.append((p[0], p[2], p[1]))
                frames.append(w)
        hits = {}
        for w in frames:
            for ia, ib, ic in tris:
                A, B, C = w[ia], w[ib], w[ic]
                k = max(1, min(60, int(max(math.dist(A, B), math.dist(B, C), math.dist(C, A)) / step) + 1))
                for u_ in range(k + 1):
                    for v_ in range(k + 1 - u_):
                        u, v = u_ / k, v_ / k
                        p = tuple(A[q] * (1 - u - v) + B[q] * u + C[q] * v for q in range(3))
                        hit = on_road(*p)
                        if hit:
                            hits[(round(p[0], 1), round(p[1], 1), round(p[2], 1))] = hit + (wall_dist(*p),)
        if hits:
            hv = list(hits.values())
            out.append((m, name, len(hv), sum(1 for h in hv if h[2] > col_dist),
                        (round(min(h[0] for h in hv)), round(max(h[0] for h in hv))),
                        (round(min(h[1] for h in hv), 1), round(max(h[1] for h in hv), 1)), i))
    log(rep, f"  road blockers: {len(visible)} visible instances, {read} objects near the road read, "
             f"{len(out)} with surface on the road at car height")
    return sorted(out, key=lambda o: o[4][0])


def cmd_blockers(args):
    cfg = TRACKS[args.track]
    rep = []
    # road lines (RDLINE) are read too: painted lines of the donor layout can cross this road as well
    res = road_blockers(cfg, rep, skip=tuple(p for p in SURFACE_PREFIXES if p != "RDLINE"))
    hide = cfg.get("hide_models", {})
    print(f"objects on the {args.track} road (FM3 AI line, inside edges and walls - 0.5 m, car height; lines: "
          f"painted road lines, no collision expected):")
    for m, name, npts, nocol, srange, lat, inst in res:
        if name.upper().startswith("RDLINE"):
            verdict = "line"
        else:
            verdict = "NO COLLISION" if npts >= 20 and nocol >= 0.8 * npts else "collision" if nocol < 0.2 * npts else "partly"
        print(f"  {srange[0]:5d}-{srange[1]:5d} m  lateral {lat[0]:6.1f}..{lat[1]:5.1f} m  {npts:5d} pts, {nocol:5d} "
              f"without collision: {verdict:12s} model {m:5d} inst {inst:5d} {name}"
              + ("   [hidden: hide_models]" if m in hide else ""))
    missing = [m for m, name, npts, nocol, *_ in res if not name.upper().startswith("RDLINE")
               and npts >= 20 and nocol >= 0.8 * npts and m not in hide]
    extra = [m for m in hide if m not in {r_[0] for r_ in res}]
    print("hide_models " + ("matches the analysis" if not missing and not extra else
                            f"differs: not hidden {missing}, hidden but not found {extra}"))
    return 1 if missing or extra else 0


# -- lighting probes (.sh) --------------------------------------------------------------------------
def read_sh(data):
    """FM4 `<Env>_ribbonNN.sh` (base ribbons only; path template 0x82153684, loader 0x82931BC0):
    u32 4, u32 4, u32 N, then N records, one per 4th waypoint of the ribbon's AI line:
    u16 waypoint, u16 record number, u32 n, n probes of 13 floats = lateral position (in units of
    the waypoint's normal, as the AI file's chi values; ascending, from near the right wall to near
    the left one) and 12 lighting values (4 spherical-harmonic coefficients x RGB [I])."""
    a, b, n = struct.unpack_from(">III", data, 0)
    if (a, b) != (4, 4):
        raise ValueError(f"not a .sh file ({a}, {b})")
    o, recs = 12, []
    for i in range(n):
        wp, k, cnt = struct.unpack_from(">HHI", data, o)
        if k != i:
            raise ValueError(f".sh record {i} numbered {k}")
        o += 8
        recs.append((wp, [struct.unpack_from(">13f", data, o + 52 * j) for j in range(cnt)]))
        o += 52 * cnt
    if o != len(data):
        raise ValueError(f".sh parse stopped at {o:#x} of {len(data):#x}")
    return recs


def write_sh(recs):
    out = bytearray(struct.pack(">III", 4, 4, len(recs)))
    for i, (wp, probes) in enumerate(recs):
        out += struct.pack(">HHI", wp, i, len(probes))
        for p in probes:
            out += struct.pack(">13f", *p)
    return bytes(out)


def _probe_points(geo, wp, chis):
    x, y, z = geo["fWaypointX"][wp], geo["fWaypointY"][wp], geo["fWaypointZ"][wp]
    nx, ny = geo["fNormalX"][wp], geo["fNormalY"][wp]
    return [(x + c * nx, y + c * ny, z) for c in chis]


def probe_chis(geo, wp):
    """Lateral probe positions in the pattern of FM4's own files (at most 9): the centre, 2 m inside
    and 2 m outside each track edge (chi +-1), then up to two more towards each wall."""
    hw = max(math.hypot(geo["fNormalX"][wp], geo["fNormalY"][wp]), 0.5)
    inner, outer = max(1.0 - 2.0 / hw, 0.1), 1.0 + 2.0 / hw
    out = {0.0}
    for sgn, wall in ((-1, geo["fRightWallChi"][wp]), (1, geo["fLeftWallChi"][wp])):
        lim = abs(wall)
        out.add(sgn * inner)
        if lim <= outer:
            out.add(sgn * max(lim, inner + 0.05))
            continue
        out.add(sgn * outer)
        k = min(2, math.ceil((lim - outer) * hw / 12.0))
        out.update(sgn * (outer + (lim - outer) * q / k) for q in range(1, k + 1))
    return sorted(round(c, 4) for c in out)


def resample_sh(donors, target_geo, rep, k=4):
    """Lighting probes for a new base ribbon from FM4 ribbons of the same environment: one record per
    4th waypoint of the target AI line, probes across the track in FM4's pattern (probe_chis), each
    the inverse-distance blend of the `k` nearest donor probes by world position (AI frame, with
    height).  donors: [(geo dict, .sh records)]."""
    pts, vals = [], []
    for geo, recs in donors:
        for wp, probes in recs:
            for (px, py, pz), p in zip(_probe_points(geo, wp, [p[0] for p in probes]), probes):
                pts.append((px, py, pz))
                vals.append(p[1:])
    cell = 25.0
    grid = {}
    for i, (x, y, _z) in enumerate(pts):
        grid.setdefault((int(x // cell), int(y // cell)), []).append(i)

    def nearest(q):
        cx, cy = int(q[0] // cell), int(q[1] // cell)
        for reach in range(1, 64):
            cand = [i for gx in range(cx - reach, cx + reach + 1) for gy in range(cy - reach, cy + reach + 1)
                    for i in grid.get((gx, gy), ())]
            if len(cand) >= k:
                best = sorted((math.dist(pts[i], q), i) for i in cand)[:k]
                if best[-1][0] <= reach * cell:      # nothing outside the searched square can be closer
                    return best
        return sorted((math.dist(pts[i], q), i) for i in range(len(pts)))[:k]

    n_wp = len(target_geo["fWaypointX"])
    out, dists = [], []
    for r in range((n_wp - 1 + 3) // 4):
        wp = 4 * r
        chis = probe_chis(target_geo, wp)
        probes = []
        for c, q in zip(chis, _probe_points(target_geo, wp, chis)):
            best = nearest(q)
            dists.append(best[0][0])
            ws = [1.0 / max(d, 0.5) ** 2 for d, _ in best]
            tot = sum(ws)
            probes.append((c,) + tuple(sum(w * vals[i][j] for w, (_d, i) in zip(ws, best)) / tot for j in range(12)))
        out.append((wp, probes))
    dists.sort()
    log(rep, f"  resampled .sh: {len(out)} records over {n_wp} waypoints, {sum(len(p) for _, p in out)} probes from "
             f"{len(pts)} donor probes; nearest donor probe: median {dists[len(dists) // 2]:.1f} m, 90 % within "
             f"{dists[int(len(dists) * 0.9)]:.1f} m, worst {dists[-1]:.1f} m")
    return out


def make_pvs(cfg, fm3_env, fm4_env, rep, borrowed):
    """FM3's .pvs lists FM3's render objects, so it cannot serve FM4's environment.  Modes:
    none - no file: the loader (0x82931408) skips a missing .pvs (0x829316B8 -> 0x829317BC), but
           in game the collision streamer's next allocation then fails (null cell table, crash at
           0x8282FB88): a PVS is required;
    fm4:<r> - FM4 ribbon r's file unchanged (loads; sections then follow the wrong ribbon, so whole
           stretches draw nothing);
    derive:<r> - derive_pvs from FM4 ribbon r's file along this ribbon's own AI line."""
    mode = cfg.get("pvs", "none")
    name = f"{cfg['env'].lower()}_{cfg['base']:02d}.pvs"
    if mode == "none":
        log(rep, f"base: {name}: GAP, none shipped (the game then crashes in the collision streamer)")
        return None
    r = int(mode.split(":")[1])
    donor = ci(fm4_env, f"Ribbon_{r:02d}", f"{cfg['env'].lower()}_{r:02d}.pvs")
    if mode.startswith("fm4:"):
        borrowed.append(f"visibility {name} = FM4's {donor.name} (sections of another ribbon)")
        log(rep, f"base: {name} BORROWED = FM4's {donor.name}")
        return donor.read_bytes()
    if mode.startswith("derive:"):
        src = Pvs(donor.read_bytes())
        if src.to_bytes() != donor.read_bytes():
            raise SystemExit(f"{donor.name}: PVS writer does not reproduce the file")
        env = cfg["env"]
        dgeo = ci(FM4_MEDIA, "AI", "Tracks", f"{env}_{r:02d}.geo")
        tgeo = ci(cfg["fm3"], "AI", "Tracks", f"{env}_{cfg['base']:02d}.geo")
        fm3 = None
        if cfg.get("pvs_fm3"):
            keys, ident, _p3, m4of = fm3_keys(cfg, cfg["_track"], rep)
            fm4_world = {m for m in m4of.values() if m is not None}
            key_of = {i: fm4_key(ident, src.instances[i], src.inst_model(i), fm4_world) for i in range(len(src.instances))}
            known = set().union(*keys)
            by_key = {}
            for i, k in key_of.items():
                if k is not None and k in known:
                    by_key.setdefault(k, []).append(i)
            fm3 = (keys, key_of, known, by_key)
            cfg["_fm3vis"] = (keys, ident, fm4_world, known)
            log(rep, f"  {sum(1 for k in key_of.values() if k in known)} of {len(key_of)} FM4 instances are objects FM3's "
                     f"own visibility lists (they follow it); the rest are FM4's own (nearby rule)")
        out = derive_pvs(src, dgeo, tgeo, cfg["base"], rep,
                         hide=set(cfg.get("hide_models", {})) | set(cfg.get("hide_also", {})),
                         fm3=fm3, **cfg.get("pvs_params", {}))
        borrowed.append(f"visibility {name} DERIVED from FM4's {donor.name} (its tables; sections rebuilt along "
                        f"ribbon {cfg['base']} from nearby {donor.name} sections + objects within 250 m)")
        log(rep, f"base: {name} DERIVED from FM4's {donor.name}")
        cfg["_pvs_derived"] = (src, out, r)        # for the pvspatch (build_base_files)
        return out.to_bytes()
    raise SystemExit(f"pvs mode {mode!r} not implemented")


def content_header(package, display, license_mask):
    """XCONTENT_AGGREGATE_DATA + license mask, as hzcar.content_header writes it."""
    b = bytearray(0x148)
    struct.pack_into(">II", b, 0, 1, 2)
    disp = display.encode("utf-16-be")[:254]
    b[8:8 + len(disp)] = disp
    fn = package.encode("ascii")
    b[0x108:0x108 + len(fn)] = fn
    struct.pack_into(">Q", b, 0x138, 0)
    struct.pack_into(">I", b, 0x140, TITLE_ID)
    return bytes(b) + (struct.pack("<I", license_mask) if license_mask else b"")


# A ported track's menu pictures (media/UI/...) go in a zip of their own, <offer>UI_pri_70.zip,
# beside the offer's <offer>_pri_65.zip. FM4 mounts every content zip and loose folder in one list
# sorted by the priority in its name, highest first (sub_824321A0 reads "_pri_<n>",
# CMultiVolume::Mount sub_82978570 sorts), and finds a file by asking each entry in turn until one
# holds it (sub_82973900). Every content package's loose <offer>_pri_65 folder is an entry at 65
# that answers by asking the file system (CFileVolume, sub_82972F98; only game:\ has a file index),
# so a picture in a 65 zip was asked of ~210 package folders first, four times a step on the layout
# list (29 ms a step; FM4's own pictures sit in game:\media\ui\textures.zip at 80 and are found
# before any package). At 70 the pictures are found right after the base game's zips (80 and up),
# before every 65 entry. Exact: the pictures' names are the track's own, held by no other entry
# from 65 up (the development build's fm4_debug_ui_zip_verify checks every answer in the game),
# their bytes are the ones the offer zip held, and the offer zip keeps every other entry as before.
UI_ZIP_PRIORITY = 70


def ui_zip_name(offer):
    return f"{offer}UI_pri_{UI_ZIP_PRIORITY}.zip"


def write_offer_zips(dzd, offer, main, method):
    """<offer>_pri_65.zip with `main`'s entries ({game path: bytes}) but the menu pictures (media/UI/...), and
    ui_zip_name(offer) with those (none when there are none); each sorted by lower-case name, as before. Returns
    (offer zip, UI zip or None, entries in each)."""
    ui = {k: v for k, v in main.items() if k.lower().startswith("media/ui/")}
    rest = [(k, v) for k, v in main.items() if k not in ui]
    main_zip = dzd / f"{offer}_pri_65.zip"
    write_zip(main_zip, sorted(rest, key=lambda e: e[0].lower()), method=method)
    check_layout(main_zip)
    ui_zip = None
    if ui:
        ui_zip = dzd / ui_zip_name(offer)
        write_zip(ui_zip, sorted(ui.items(), key=lambda e: e[0].lower()), method=method)
        check_layout(ui_zip)
    return main_zip, ui_zip, len(rest), len(ui)


# -- verify ---------------------------------------------------------------------------------------
def merged(patch_bytes_list):
    mem = sqlite3.connect("file:fm3track?mode=memory&cache=private", uri=True)   # uri: ATTACH below
    ro(FM4_DB).backup(mem)
    tmp = []
    for name, data in patch_bytes_list:
        if name.endswith("_execute.sql"):
            mem.executescript(data.decode("utf-8"))
            continue
        p = DATA / "mods" / "fm3tracks" / "tmp" / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        tmp.append(p)
        mem.execute("ATTACH DATABASE ? AS filedb", (f"file:{p.as_posix()}?mode=ro&immutable=1",))
        for t in [r[0] for r in mem.execute("SELECT name FROM filedb.sqlite_master WHERE type='table'")]:
            fc = [r[1] for r in mem.execute(f"PRAGMA main.table_info([{t}])")]
            pc = [r[1] for r in mem.execute(f"PRAGMA filedb.table_info([{t}])")]
            if fc != pc:
                raise SystemExit(f"{name}: {t} columns differ from FM4's")
            mem.execute(f"INSERT OR REPLACE INTO main.[{t}] SELECT * FROM filedb.[{t}]")
        mem.commit()
        mem.execute("DETACH DATABASE filedb")
    return mem


def pack_files(pkg):
    """{lower-case game path: source} of everything the pack exposes at game:\\."""
    files = {}
    dz = pkg / "Media" / "DLCZips"
    for z in dz.glob("*_pri_*.zip"):
        if z.name.lower().startswith("stringtables_"):
            continue
        for i in FZip(z).infos():
            files[i.filename.lower()] = f"{z.name}:{i.filename}"
    for d in dz.glob("*_pri_*"):
        if d.is_dir():
            for f in d.rglob("*"):
                if f.is_file():
                    files[f.relative_to(d).as_posix().lower()] = str(f)
    return files


def verify(args):
    cfg = TRACKS[args.track]
    pkg = Path(args.out) / args.track / "pack" / cfg["package"]
    problems = []
    print(f"== verify {pkg}")
    dz = pkg / "Media" / "DLCZips"
    main_zip = dz / f"{cfg['offer']}_pri_65.zip"
    n = check_layout(main_zip)
    print(f"  {main_zip.name}: {n} entries, layout OK")
    z = FZip(main_zip)
    patches = [(Path(i.filename).name, z.read(i)) for i in z.infos(["media/db/patch/*"])]
    db = merged(patches)
    tid = cfg["id"]
    r = db.execute("SELECT Tracks.*, Environments.MediaName FROM Tracks INNER JOIN Environments ON "
                   "Tracks.EnvironmentId=Environments.Id WHERE Tracks.id=?", (tid,)).fetchall()
    print(f"  loader query (0x820132B0) for {tid}: {len(r)} row")
    if len(r) != 1:
        problems.append("loader query does not find the track")
    t = rows(db, "SELECT * FROM Tracks WHERE id=?", (tid,))[0]
    lay = db.execute("SELECT id FROM Tracks WHERE EnvironmentId=? AND Active=1 AND RibbonConfiguration<>4 "
                     "ORDER BY MPSortOrder, Id", (t["EnvironmentId"],)).fetchall()
    print(f"  layouts of environment {t['EnvironmentId']} (Free Play order): {[x[0] for x in lay]}")
    for tb, key, col in AUX_TABLES:
        kv = t[col] if col else tid
        c = db.execute(f"SELECT COUNT(*) FROM [{tb}] WHERE [{key}]=?", (kv,)).fetchone()[0]
        print(f"  {tb} {key}={kv}: {c}")
        if c == 0 and tb in ("StartGridPositions", "SplitPoints", "TrackStartingMerges"):
            problems.append(f"{tb}: no rows")
    # files the loader opens: ribbon files by RibbonIndex, base files by ReverseIndex
    env, rib, base = t["MediaName"], t["RibbonIndex"], t["ReverseIndex"]
    ai = ai_name(env, rib, bool(t["IsReverse"]))
    need = [f"media/tracks/{env}/ribbon_{rib:02d}/{n}" for n in ("preracecams.xml", "tracksegcams.xml", "collobjs.xml")]
    need += [f"media/tracks/{env}/ribbon_{base:02d}/{env}_{base:02d}.pvs",
             f"media/tracks/{env}/ribbon_{base:02d}/{env}_track_{base:02d}.col",
             f"media/tracks/{env}/ribbon_{base:02d}/{env}_track_{base:02d}.crowd",
             f"media/tracks/{env}/{env}_ribbon{base:02d}.sh"]
    if cfg.get("pvspatch"):
        need.append(f"media/tracks/{env}/ribbon_{base:02d}/{env}_{base:02d}.pvspatch")
    need += [f"media/ai/tracks/{ai}{e}" for e in (".geo", ".seg", ".irt")]
    need += [f"media/ai/tracks/level{n}/{ai}.bin" for n in (1, 2, 3)]
    need += [f"media/ai/tracks/segmentprofiles/{ai}/default.bin"]
    need += [f"media/audio/tracks/{env}/ribbon_{rib:02d}/{env}ribbon_{rib:02d}{s}.xml" for s in ("", "reverb", "decisionzones")]
    have = pack_files(pkg)
    for p in need:
        p = p.lower()
        if p in have:
            src = "pack"
        elif ci(FM4_MEDIA.parent, *p.split("/")).is_file():
            src = "FM4 disc"
        elif p.endswith(".pvs") and cfg.get("pvs", "none") == "none" and cfg.get("base_files"):
            src = "absent"           # deliberate: the loader skips a missing PVS (make_pvs)
        else:
            src = "MISSING"
            problems.append(f"{p} missing")
        print(f"  {src:9s} {p}")
    # base-ribbon files parse: the .pvs, its patch (one record per section), the probes (a record per
    # 4th waypoint of the ribbon's AI line)
    if cfg.get("base_files"):
        from fm4track import read_mlp
        get = {i.filename.lower(): i for i in z.infos()}
        pv = Pvs(z.read(get[f"media/tracks/{env}/ribbon_{base:02d}/{env}_{base:02d}.pvs".lower()]))
        print(f"  {env}_{base:02d}.pvs: {len(pv.sections)} sections, {len(pv.instances)} instances")
        pp = get.get(f"media/tracks/{env}/ribbon_{base:02d}/{env}_{base:02d}.pvspatch".lower())
        if pp is not None:
            p = PvsPatch(z.read(pp))
            print(f"  {env}_{base:02d}.pvspatch: {len(p.records)} section records, {len(p.zones)} zones, "
                  f"{len(p.add_inst)} new instances")
            if len(p.records) != len(pv.sections) or len(p.zones) != len(pv.sections):
                problems.append("pvspatch section count differs from the .pvs's")
        shi = get.get(f"media/tracks/{env}/{env}_ribbon{base:02d}.sh".lower())
        if shi is not None:
            recs = read_sh(z.read(shi))
            geo = read_mlp(ci(pkg / "Media" / "DLCZips" / f"{cfg['offer']}_pri_65" / "Media", "AI", "Tracks",
                              f"{ai}.geo").read_bytes()) if (pkg / "Media" / "DLCZips" / f"{cfg['offer']}_pri_65").is_dir() else None
            n_wp = len(geo["fWaypointX"]) if geo else 0
            ok = geo is None or (len(recs) == (n_wp + 2) // 4 and all(wp == 4 * k for k, (wp, _) in enumerate(recs)))
            print(f"  {env}_ribbon{base:02d}.sh: {len(recs)} records for {n_wp} waypoints"
                  + ("" if ok else " (PROBLEM: not one per 4th waypoint)"))
            if not ok:
                problems.append(".sh records do not follow the AI line")
    # cameras parse and carry Version 3
    for i in z.infos(["*cams.xml"]):
        root = ET.fromstring(z.read(i))
        vers = Counter(c.get("Version") for c in root)
        if set(vers) != {"3"} or int(root.get("NumCams")) != len(root):
            problems.append(f"{i.filename}: {dict(vers)} NumCams {root.get('NumCams')} / {len(root)}")
        print(f"  {i.filename}: {len(root)} cameras, versions {dict(vers)}")
    for p in problems:
        print("  PROBLEM " + p)
    print("OK" if not problems else f"{len(problems)} problem(s)")
    return 1 if problems else 0


# -- test pack, install ---------------------------------------------------------------------------
TEST_PACKAGE = "4d530910540f0001"
TEST_OFFER = 4199


def testpack(args):
    cfg = TRACKS[args.track]
    out = Path(args.out) / "_test"
    pkg = out / "pack" / TEST_PACKAGE
    if pkg.exists():
        shutil.rmtree(pkg)
    media = pkg / "Media"
    patch = media / "DLCZips" / f"{TEST_OFFER}_pri_65" / "media" / "db" / "patch"
    patch.mkdir(parents=True, exist_ok=True)
    (media / f"{TEST_OFFER}.puboffer").write_bytes(b" \r\n")
    # above every track pack's patch (offer x 1000) and below the unicorn unlock's 900000000
    n = TEST_OFFER * 1000 + 999
    tid = args.track_id or cfg["id"]          # --track-id: a control run on one of FM4's own layouts
    sql = f"UPDATE Races SET TrackId={tid} WHERE Id={args.race};"
    (patch / f"{n}_execute.sql").write_bytes(sql.encode("ascii"))
    (out / "pack" / f"{TEST_PACKAGE}.header").write_bytes(
        content_header(TEST_PACKAGE, f"FM4ever TEST: race {args.race} on track {tid}", 1))
    print(f"built {pkg}\n  {n}_execute.sql: {sql}")
    return 0


def guard(root, allow):
    if Path(root).resolve() == (DATA / "user").resolve() and not allow:
        raise SystemExit("refusing to touch data\\user (the player's save); use data\\user-test")


def content_paths(root, package):
    base = Path(root) / "0000000000000000" / f"{TITLE_ID:08X}"
    return base / "00000002" / package, base / "Headers" / "00000002" / f"{package}.header"


def pack_of(args):
    if args.track == "test":
        return Path(args.out) / "_test" / "pack" / TEST_PACKAGE
    return Path(args.out) / args.track / "pack" / TRACKS[args.track]["package"]


def install(args):
    guard(args.root, args.allow_player_profile)
    pkg = pack_of(args)
    dst, hdr = content_paths(args.root, pkg.name)
    if dst.exists():
        shutil.rmtree(dst)
    shutil.copytree(pkg, dst)
    hdr.parent.mkdir(parents=True, exist_ok=True)
    hdr.write_bytes((pkg.parent / f"{pkg.name}.header").read_bytes())
    print(f"installed {pkg.name} -> {dst}\n  header -> {hdr}")
    return 0


def uninstall(args):
    guard(args.root, args.allow_player_profile)
    pkg = pack_of(args)
    dst, hdr = content_paths(args.root, pkg.name)
    if dst.exists():
        shutil.rmtree(dst)
    if hdr.exists():
        hdr.unlink()
    print(f"removed {dst} and {hdr}")
    return 0


def cmd_list(args):
    for k, c in TRACKS.items():
        print(f"{k:10s} track {c['id']:4d}  {c['env']:11s} ribbon {c['ribbon']:2d} base {c['base']:2d}  "
              f"offer {c['offer']}  {c['display']}")
        for b in c["borrowed"]:
            print(f"             borrowed: {b}")
    return 0


def cmd_cams(args):
    st = Counter()
    Path(args.out_xml).write_bytes(convert_cams(Path(args.xml).read_text(encoding="latin-1"), st).encode("latin-1"))
    print(f"{args.xml} -> {args.out_xml}: {dict(st)}")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list")
    out_default = str(DATA / "mods" / "fm3tracks")
    for name in ("build", "verify", "testpack"):
        p = sub.add_parser(name)
        p.add_argument("track", choices=list(TRACKS))
        p.add_argument("--out", default=out_default)
        if name == "build":
            p.add_argument("--no-strings", action="store_true")
            p.add_argument("--own-strings", action="store_true",
                           help="a per-track string zip even for a track whose names are in the shared pack")
            p.add_argument("--crowd", help="new base ribbon's crowds: fm3 | fm4:<ribbon> | none")
            p.add_argument("--pvs", help="new base ribbon's visibility: none | fm4:<ribbon> | derive:<ribbon>")
            p.add_argument("--pvspatch", help="the title update's visibility patch: none | derive:<ribbon> (A/B tests)")
            p.add_argument("--sh", help="lighting probes: fm4:<ribbon> | resample:<ribbon>,<ribbon>")
            p.add_argument("--no-new-textures", action="store_true", help="A/B tests: without the new textures")
            p.add_argument("--no-models", action="store_true", help="A/B tests: without the converted FM3 objects")
        if name == "testpack":
            p.add_argument("--race", type=int, default=OPENING_RACE)
            p.add_argument("--track-id", type=int, help="control run: this FM4 track instead of the port")
    for name in ("install", "uninstall"):
        p = sub.add_parser(name)
        p.add_argument("track", choices=list(TRACKS) + ["test"])
        p.add_argument("root")
        p.add_argument("--out", default=out_default)
        p.add_argument("--allow-player-profile", action="store_true")
    p = sub.add_parser("cams")
    p.add_argument("xml")
    p.add_argument("out_xml")
    p = sub.add_parser("blockers")
    p.add_argument("track", choices=[k for k, c in TRACKS.items() if c.get("base_files")])
    args = ap.parse_args()
    return {"list": cmd_list, "build": build, "verify": verify, "testpack": testpack, "install": install,
            "uninstall": uninstall, "cams": cmd_cams, "blockers": cmd_blockers}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
